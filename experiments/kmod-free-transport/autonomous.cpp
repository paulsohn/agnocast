#include "segments.hpp"
#include "returns.hpp"
#include <algorithm>
#include <bit>
#include <csignal>
#include <optional>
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
  int sock = -1, death = -1, data = -1, returns = -1, space = -1;
  uint64_t identity = 0;
  unsigned offered = 0, mapped = 0;
  // A slow mapper retains the newest unpublished descriptor only.
  std::optional<unsigned> deferred;
  Handle *tx = nullptr;
  State state = State::Empty;

  void attach(int fd, uint64_t generation)
  {
    sock = fd;
    death = peer_pidfd(sock);
    data = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    returns = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    space = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    CHECK(data >= 0 && returns >= 0 && space >= 0);
    identity = generation;
    tx = probe_open_segments(generation, true, width, 1, segments);
    CHECK(tx);
    Offer offer{reinterpret_cast<uintptr_t>(local.address), generation};
    int fds[] = {backing, lease, data, returns, space};
    state = transfer(sock, offer, fds, true) ? State::Opening : State::AwaitExit;
  }
  // At most one outstanding offer per peer. A late reader catches up
  // independently. No publisher waits for a mapping acknowledgement.
  void offer_page(const Pages &pages)
  {
    if (state != State::Active || offered != mapped || offered == pages.count)
      return;
    Offer page{offered, identity};
    int file[]{pages.files[offered]};
    if (transfer(sock, page, file, true))
      ++offered;
    else
      state = State::AwaitExit;
  }

  bool eligible(unsigned slot) const
  {
    return state == State::Active && slot / width < mapped;
  }

  void discard(Claims &ledger, unsigned bit)
  {
    if (deferred) {
      ledger.release(bit, 1 << *deferred);
      deferred.reset();
    }
  }

  void retire(Claims &ledger, unsigned bit, bool dead)
  {
    discard(ledger, bit);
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
    for (int fd : {sock, death, data, returns, space})
      close(fd);
    *this = Link{};
    puts(dead ? "reaped" : "drained");
  }
  void dispatch(Claims &ledger, unsigned bit, pollfd *events)
  {
    if (!tx)
      return;
    if (events[0].revents & POLLIN) {
      retire(ledger, bit, true);
      return;
    }
    if (events[1].revents & POLLIN) {
      clear(returns);
      int collected = probe_collect(tx);
      ledger.release(bit, collected);
      if (collected) notify(space);
    }
    if (events[2].revents) {
      switch (command(sock)) {
      case 'R':
        CHECK(state == State::Opening);
        state = State::Active;
        break;
      case 'M':
        CHECK((state == State::Active || state == State::Draining) && mapped < offered);
        ++mapped;
        if (deferred && eligible(*deferred)) {
          ledger.submit(tx, bit, *deferred);
          deferred.reset();
          notify(data);
        }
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
  Claims ledger;
  Pages pages;
  pages.grow();
  // Test injection only. Withhold collection for the second connection.
  bool pause = mode == "pressure";
  unsigned published = 0;
  bool idle_reported = false, disarmed = false;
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
      e[1] = {pause && i == 1 ? -1 : l.returns, POLLIN, 0};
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
    if (disarmed && !idle_reported && ledger.freed == published && links[1].state == State::Active) {
      CHECK(links[0].state == State::Active && links[1].state == State::Active);
      printf("idle %u\n", published);
      idle_reported = true;
    }
    if (events[2].revents) {
      char request;
      CHECK(read(STDIN_FILENO, &request, 1) == 1);
      if (request == 'P') {
        CHECK(pause);
        itimerspec off{};
        CHECK(timerfd_settime(tick, 0, &off, nullptr) == 0);
        disarmed = true;
        printf("paused %u\n", published);
        continue;
      }
      if (request == 'U') {
        CHECK(pause);
        pause = false;
        continue;
      }
      CHECK(request == 'Q');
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
    for (auto &l : links)
      l.offer_page(pages);
    if (!(events[1].revents & POLLIN))
      continue;
    clear(tick);
    // Preserve the latest sample for lagging peers even if publication
    // stops before they acknowledge the new page.
    unsigned slot = 0;
    while (slot < width * pages.count && ledger.messages[slot]) ++slot;
    if (slot == width * pages.count) {
      if (pages.count < segments) {
        pages.grow();
        for (auto &l : links) l.offer_page(pages);
      }
      continue;
    }
    if (!std::any_of(std::begin(links), std::end(links),
                     [slot](const Link &l) { return l.eligible(slot); }))
      continue;
    ledger.messages[slot] = construct_at(++published, &pages.at(slot));
    for (unsigned i = 0; i < capacity; ++i) {
      auto &l = links[i];
      if (l.state != State::Active) continue;
      unsigned bit = 1u << i;
      l.discard(ledger, bit);
      if (!l.eligible(slot)) {
        ledger.owners[slot] |= bit;
        l.deferred = slot;
        continue;
      }
      ledger.send(l.tx, bit, slot);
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
  int fds[5];
  CHECK(transfer(sock, offer, fds, false));
  CHECK(offer.generation > last);
  void *pool = map_pool(fds[0], reinterpret_cast<void *>(offer.address), PROT_READ);
  CHECK(pool != MAP_FAILED);
  auto rx = probe_open_segments(offer.generation, false, width, 1, segments);
  CHECK(rx);
  if (mode == "pending") {
    puts("holding");
    raise(SIGSTOP);
  }
  if (mode == "opening")
    raise(SIGKILL);
  CHECK(control(sock, 'R'));
  Pages pages;
  Returns returns{rx};
  bool dead = false, closing = false, finished = false, report = false;
  unsigned seen = 0;
  uint64_t previous = 0;
  bool managed = mode == "persistent" || mode == "pressure";
  int input = managed ? STDIN_FILENO : -1;
  bool socket_open = true;
  for (;;) {
    // Keep one borrow credit available for the last queued sample if
    // the writer exits. A pending FIFO wakes on collection, not on data.
    pollfd events[] = {{death, POLLIN, 0},
                       {returns.pending ? -1 : fds[2], POLLIN, 0},
                       {socket_open ? sock : -1, POLLIN, 0},
                       {input, POLLIN, 0},
                       {returns.pending ? fds[4] : -1, POLLIN, 0}};
    CHECK(poll(events, 5, -1) > 0);
    if (events[0].revents & POLLIN)
      dead = finished = true;
    if (events[1].revents & POLLIN)
      clear(fds[2]);
    if (!dead && events[2].revents) {
      char peek;
      auto size = recv(sock, &peek, 1, MSG_PEEK | MSG_TRUNC);
      if (size == sizeof(Offer)) {
        Offer page;
        int file[1];
        CHECK(transfer(sock, page, file, false));
        CHECK(page.generation == offer.generation && page.address == pages.count);
        pages.map(file[0], PROT_READ);
        if (mode == "pressure" && pages.count == 2) {
          puts("mapping");
          raise(SIGSTOP);
        }
        socket_open = control(sock, 'M');
      } else if (size == 0 || (size < 0 && errno == ECONNRESET)) {
        socket_open = false;
      } else {
        CHECK(size == 1 && closing && command(sock) == 'F');
        if (returns.pending && mode == "pressure") puts("closing under pressure");
        finished = true;
      }
    }
    if (!dead && events[3].revents) {
      char c;
      CHECK(read(input, &c, 1) == 1);
      if (c == '?')
        report = true;
      else {
        CHECK(c == 'S');
        closing = true;
        input = -1;
        socket_open = control(sock, 'S');
      }
    }
    if (events[4].revents & POLLIN) {
      clear(fds[4]);
      auto before = returns.pending;
      returns.flush();
      if (returns.pending < before) notify(fds[3]);
    }
    // Retry on space even if the earlier data hint was already drained.
    // On exit the sender can no longer refill the depth-one queue.
    if (returns.pending && !dead) continue;
    if (!finished && !(events[1].revents & POLLIN) && !(events[4].revents & POLLIN))
      continue;
    while (!returns.pending || (dead && returns.pending < credits)) {
      int mask = probe_take(rx);
      CHECK(mask >= 0);
      if (!mask) break;
      CHECK(std::has_single_bit(unsigned(mask)));
      unsigned slot = std::countr_zero(unsigned(mask));
      auto &descriptor = pages.at(slot);
      auto seq = descriptor.generation;
      CHECK(seq > previous);
      validate_descriptor(pool, seq, descriptor);
      previous = seq;
      ++seen;
      if (mode == "taken")
        raise(SIGKILL);
      if (mode == "stalled" && seen == 1) {
        puts("holding");
        raise(SIGSTOP);
        validate_descriptor(pool, seq, descriptor);
      }
      returns.release(slot);
      if (mode == "released")
        raise(SIGKILL);
      if (!returns.pending)
        notify(fds[3]);
      else if (mode == "pressure" && !dead)
        puts("pending");
      if (report) {
        printf("progress %lu\n", seq);
        report = false;
      }
      if (!closing && !dead && !managed && mode != "orphan" && seen >= 8) {
        closing = true;
        socket_open = control(sock, 'S');
      }
      if (!finished) break;
    }
    if (dead || (finished && !returns.pending)) break;
  }
  if (dead) {
    if (mode == "orphan") CHECK(seen == 1 && previous == 1);
    // pidfd proved exit. No live application references may be abandoned.
    CHECK(probe_retire_orphan(rx, returns.mask()) == 0);
    printf("orphan %u %u %lu\n", pages.count, returns.pending, previous);
  } else {
    CHECK(seen > 0 && !returns.pending);
    if (mode == "pressure") printf("last %lu\n", previous);
  }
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
