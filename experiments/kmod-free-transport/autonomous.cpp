#include "fixture.hpp"
#include <bit>
#include <csignal>
#include <string_view>
#include <sys/eventfd.h>
#include <sys/timerfd.h>

namespace
{
using Mode = std::string_view;
constexpr unsigned capacity = 2;
int peer_pidfd(int socket)
{
  int fd;
  socklen_t size = sizeof fd;
  CHECK(getsockopt(socket, SOL_SOCKET, SO_PEERPIDFD, &fd, &size) == 0);
  return fd;
}

void notify(int fd) { CHECK(eventfd_write(fd, 1) == 0 || errno == EAGAIN); }

void clear(int fd)
{
  eventfd_t count;
  CHECK(eventfd_read(fd, &count) == 0);
}

bool control(int fd, char op)
{
  auto n = send(fd, &op, 1, MSG_NOSIGNAL);
  if (n < 0 && (errno == EPIPE || errno == ECONNRESET))
    return false;
  CHECK(n == 1);
  return true;
}

char command(int fd)
{
  char op;
  auto n = recv(fd, &op, 1, 0);
  if (n == 0 || (n < 0 && errno == ECONNRESET))
    return 0;
  CHECK(n == 1);
  return op;
}

enum class State { Empty, Opening, Active, Draining, AwaitExit };
struct Link {
  int sock = -1, death = -1, data = -1, returns = -1;
  Handle *tx = nullptr;
  State state = State::Empty;

  void attach(int fd, uint64_t generation)
  {
    sock = fd;
    death = peer_pidfd(sock);
    data = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    returns = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    CHECK(data >= 0 && returns >= 0);
    tx = probe_open(generation, true);
    CHECK(tx);
    Offer offer{reinterpret_cast<uintptr_t>(local.address), generation};
    int fds[] = {backing, lease, data, returns};
    state = transfer(sock, offer, fds, true) ? State::Opening : State::AwaitExit;
  }
  void retire(Ledger &ledger, unsigned bit, bool dead)
  {
    if (dead)
      ledger.release(bit, probe_reap(tx));
    else
      ledger.release(bit, probe_collect(tx));
    for (auto owners : ledger.owners)
      CHECK(!(owners & bit));
    probe_close(tx);
    // Retire the old identity before the same process starts a new session.
    if (!dead)
      control(sock, 'D');
    for (int fd : {sock, death, data, returns})
      close(fd);
    *this = Link{};
    puts(dead ? "reaped" : "drained");
  }
  void dispatch(Ledger &ledger, unsigned bit, pollfd *events)
  {
    if (!tx)
      return;
    if (events[0].revents & POLLIN) {
      retire(ledger, bit, true);
      return;
    }
    if (events[1].revents & POLLIN) {
      clear(returns);
      ledger.release(bit, probe_collect(tx));
    }
    if (events[2].revents) {
      switch (command(sock)) {
      case 'R':
        CHECK(state == State::Opening);
        state = State::Active;
        break;
      case 'S':
        CHECK(state == State::Active);
        state = control(sock, 'F') ? State::Draining : State::AwaitExit;
        break;
      case 'C':
        CHECK(state == State::Draining);
        retire(ledger, bit, false);
        break;
      case 0:
        // A closed socket alone does not prove that borrowed memory is unused.
        state = State::AwaitExit;
        break;
      default:
        std::abort();
      }
    }
  }
};

void writer(int listener, uint64_t seed, Mode mode)
{
  Link links[capacity];
  Ledger ledger;
  unsigned published = 0;
  bool idle_reported = false;
  int tick = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC);
  CHECK(tick >= 0);
  itimerspec interval{{0, 2000000}, {0, 2000000}};
  CHECK(timerfd_settime(tick, 0, &interval, nullptr) == 0);
  puts("listening");
  for (;;) {
    pollfd events[3 + capacity * 3] = {
        {listener, POLLIN, 0}, {tick, POLLIN, 0}, {STDIN_FILENO, POLLIN, 0}};
    bool available = false;
    for (unsigned i = 0; i < capacity; ++i) {
      auto &l = links[i];
      available |= !l.tx;
      auto e = events + 3 + i * 3;
      e[0] = {l.death, POLLIN, 0};
      e[1] = {l.returns, POLLIN, 0};
      e[2] = {l.state == State::AwaitExit ? -1 : l.sock, POLLIN, 0};
    }
    if (!available)
      events[0].fd = -1;
    CHECK(poll(events, 3 + capacity * 3, -1) > 0);
    for (unsigned i = 0; i < capacity; ++i)
      links[i].dispatch(ledger, 1u << i, events + 3 + i * 3);
    if (mode == "idle" && !idle_reported && ledger.freed == 1) {
      CHECK(links[0].state == State::Active);
      puts("returned while idle");
      idle_reported = true;
    }
    if (events[2].revents) {
      for (auto &l : links)
        CHECK(!l.tx);
      CHECK(published == ledger.freed);
      printf("balanced %u\n", published);
      close(tick);
      return;
    }
    if (events[0].revents) {
      int fd = accept(listener, nullptr, nullptr);
      CHECK(fd >= 0);
      for (auto &l : links)
        if (!l.tx) {
          l.attach(fd, ++seed);
          break;
        }
    }
    if (!(events[1].revents & POLLIN))
      continue;
    clear(tick);
    bool active = false;
    for (auto &l : links)
      active |= l.state == State::Active;
    if (!active)
      continue;
    // Never recycle an outstanding slot. If full, wait for a return or exit.
    bool space = false;
    for (auto p : ledger.messages)
      space |= !p;
    if (!space)
      continue;
    auto slot = ledger.create(++published);
    for (unsigned i = 0; i < capacity; ++i) {
      auto &l = links[i];
      if (l.state != State::Active)
        continue;
      ledger.send(l.tx, 1u << i, slot);
      if (mode == "silent")
        raise(SIGKILL);
      notify(l.data);
    }
    if (mode == "once" || mode == "idle") {
      itimerspec off{};
      CHECK(timerfd_settime(tick, 0, &off, nullptr) == 0);
    }
  }
}

uint64_t session(const sockaddr_un &addr, Mode mode, uint64_t last)
{
  int sock = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
  CHECK(sock >= 0);
  CHECK(connect(sock, reinterpret_cast<const sockaddr *>(&addr), sizeof addr) == 0);
  int death = peer_pidfd(sock);
  Offer offer;
  int fds[4];
  CHECK(transfer(sock, offer, fds, false));
  CHECK(offer.generation > last);
  void *pool = map_pool(fds[0], reinterpret_cast<void *>(offer.address), PROT_READ);
  CHECK(pool != MAP_FAILED);
  auto rx = probe_open(offer.generation, false);
  CHECK(rx);
  if (mode == "pending") {
    puts("holding");
    raise(SIGSTOP);
  }
  if (mode == "opening")
    raise(SIGKILL);
  CHECK(control(sock, 'R'));
  bool dead = false, closing = false, finished = false, report = false;
  unsigned seen = 0;
  uint64_t previous = 0;
  int input = mode == "persistent" ? STDIN_FILENO : -1;
  bool socket_open = true;
  while (!finished) {
    pollfd events[] = {{death, POLLIN, 0},
                       {fds[2], POLLIN, 0},
                       {socket_open ? sock : -1, POLLIN, 0},
                       {input, POLLIN, 0}};
    CHECK(poll(events, 4, -1) > 0);
    if (events[0].revents & POLLIN)
      dead = finished = true;
    if (events[1].revents & POLLIN)
      clear(fds[2]);
    if (!dead && events[2].revents) {
      char op = command(sock);
      if (!op)
        socket_open = false;
      else {
        CHECK(closing && op == 'F');
        finished = true;
      }
    }
    if (events[3].revents) {
      char c;
      CHECK(read(input, &c, 1) == 1);
      if (c == '?')
        report = true;
      else {
        CHECK(c == 'S');
        closing = true;
        input = -1;
        CHECK(control(sock, 'S'));
      }
    }
    if (!finished && !(events[1].revents & POLLIN))
      continue;
    // Check the queue even on peer exit. The writer may have died between
    // committing a descriptor and incrementing the notification counter.
    for (;;) {
      int mask = probe_take(rx);
      CHECK(mask >= 0);
      if (!mask)
        break;
      CHECK(std::has_single_bit(unsigned(mask)));
      unsigned slot = std::countr_zero(unsigned(mask));
      auto seq = static_cast<const Descriptor *>(pool)[slot].generation;
      CHECK(seq > previous);
      validate(pool, seq, slot);
      previous = seq;
      ++seen;
      if (mode == "taken")
        raise(SIGKILL);
      if (mode == "stalled" && seen == 1) {
        puts("holding");
        raise(SIGSTOP);
        validate(pool, seq, slot);
      }
      CHECK(probe_release(rx, slot) == 0);
      if (mode == "released")
        raise(SIGKILL);
      notify(fds[3]);
      if (report) {
        printf("progress %lu\n", seq);
        report = false;
      }
      if (!closing && !dead && mode != "persistent" && mode != "orphan" && seen >= 8) {
        closing = true;
        CHECK(control(sock, 'S'));
      }
    }
  }
  if (dead) {
    CHECK(mode == "orphan" && seen == 1 && previous == 1);
    CHECK(probe_writer_died(rx) == 0);
  } else
    CHECK(seen > 0);
  probe_close(rx);
  CHECK(munmap(pool, bytes) == 0);
  for (int fd : fds)
    close(fd);
  if (!dead) {
    CHECK(control(sock, 'C'));
    CHECK(command(sock) == 'D');
  }
  close(death);
  close(sock);
  return offer.generation;
}
} // namespace

int main(int argc, char **argv)
{
  CHECK(argc == 4 && local.address);
  setbuf(stdout, nullptr);
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  strcpy(addr.sun_path, "autonomous");
  Mode mode = argv[2];
  if (Mode(argv[1]) == "writer") {
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    CHECK(fd >= 0 && bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) == 0);
    CHECK(listen(fd, 4) == 0);
    writer(fd, strtoull(argv[3], nullptr, 10), mode);
    close(fd);
    CHECK(unlink(addr.sun_path) == 0);
  } else {
    uint64_t id = 0;
    for (int i = 0; i < (mode == "reconnect" ? 6 : 1); ++i)
      id = session(addr, mode, id);
  }
}
