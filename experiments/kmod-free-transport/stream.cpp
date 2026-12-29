#include "fixture.hpp"
#include <bit>
#include <csignal>
#include <string_view>

namespace
{
constexpr unsigned count = 256;
constexpr unsigned tail = 32;

// The writer alone updates the ledger. Each connection owns its own bit.
// A slot remains live until all queued and borrowed references are gone.
struct Ledger {
  Message *messages[4]{};
  unsigned owners[4]{};
  unsigned freed = 0;

  unsigned create(uint64_t seq)
  {
    for (unsigned i = 0; i < 4; ++i) {
      if (!messages[i]) {
        messages[i] = construct(seq, i);
        return i;
      }
    }
    std::abort();
  }
  void release(unsigned reader, int mask)
  {
    CHECK(mask >= 0 && mask < 16);
    for (unsigned i = 0; i < 4; ++i) {
      if (!(mask & (1 << i)))
        continue;
      CHECK(owners[i] & reader);
      owners[i] &= ~reader;
      if (!owners[i]) {
        delete messages[i];
        messages[i] = nullptr;
        ++freed;
      }
    }
  }
  int send(Handle *tx, unsigned reader, unsigned slot)
  {
    CHECK(!(owners[slot] & reader));
    owners[slot] |= reader;
    int displaced = probe_send(tx, slot);
    release(reader, displaced);
    return displaced;
  }
};

struct Peer {
  int sock, pidfd;
  Handle *tx;
  bool attach(int listener, uint64_t id)
  {
    sock = accept(listener, nullptr, nullptr);
    CHECK(sock >= 0);
    socklen_t len = sizeof pidfd;
    CHECK(getsockopt(sock, SOL_SOCKET, SO_PEERPIDFD, &pidfd, &len) == 0);
    tx = probe_open(id, true);
    CHECK(tx);
    Offer offer{reinterpret_cast<uintptr_t>(local.address), id};
    int fds[]{backing, lease, static_cast<int>(syscall(SYS_pidfd_open, getpid(), 0))};
    CHECK(fds[2] >= 0);
    transfer(sock, offer, fds, true);
    close(fds[2]);
    char c;
    auto n = read(sock, &c, 1);
    CHECK(n == 0 || (n == 1 && c == '!'));
    return n == 1;
  }
  void close_peer()
  {
    probe_close(tx);
    close(pidfd);
    close(sock);
  }
  int recover()
  {
    pollfd p{pidfd, POLLIN, 0};
    CHECK(poll(&p, 1, 5000) == 1 && (p.revents & POLLIN));
    int mask = probe_reap(tx);
    close_peer();
    return mask;
  }
};

void publish(int listener, uint64_t id, std::string_view mode)
{
  Peer fast, slow;
  CHECK(fast.attach(listener, id));
  bool active = slow.attach(listener, id + 1);
  CHECK(active == (mode != "mapped" && mode != "opened"));
  if (!active)
    CHECK(slow.recover() == 0);
  Ledger ledger;
  unsigned dropped = 0;
  for (unsigned seq = 1; seq <= count + tail; ++seq) {
    if (active && mode == "concurrent")
      ledger.release(2, probe_collect(slow.tx));
    auto slot = ledger.create(seq);
    CHECK(ledger.send(fast.tx, 1, slot) == 0);
    if (active) {
      dropped += ledger.send(slow.tx, 2, slot) != 0;
      if (seq == 1) {
        signal_peer(slow.sock);
        if (mode == "queued") {
          CHECK(slow.recover() == (1 << slot));
          ledger.release(2, 1 << slot);
          active = false;
        } else
          wait_peer(slow.sock);
      }
    }
    // Pace only the fast reader. The other may retain slot zero throughout.
    signal_peer(fast.sock);
    wait_peer(fast.sock);
    int done = probe_collect(fast.tx);
    CHECK(done == (1 << slot));
    ledger.release(1, done);
    if (seq == count && active) {
      if (mode == "concurrent") {
        unsigned seen = 0;
        CHECK(read(slow.sock, &seen, sizeof seen) == sizeof seen);
        CHECK(seen >= 2 && seen + dropped == count);
        ledger.release(2, probe_collect(slow.tx));
        CHECK(ledger.freed == count);
        signal_peer(slow.sock);
        slow.close_peer();
        active = false;
        continue;
      }
      CHECK(dropped == count - 2 && ledger.freed == count - 2);
      signal_peer(slow.sock);
      int returned;
      if (mode == "delayed") {
        wait_peer(slow.sock);
        returned = probe_collect(slow.tx);
        slow.close_peer();
      } else
        returned = slow.recover();
      CHECK(returned == (1 | (1 << slot)));
      ledger.release(2, returned);
      active = false;
      CHECK(ledger.freed == count);
    }
  }
  CHECK(ledger.freed == count + tail);
  fast.close_peer();
}

unsigned take(Handle *rx, void *pool, unsigned seq)
{
  int mask = probe_take(rx);
  CHECK(mask > 0 && std::has_single_bit(unsigned(mask)));
  unsigned slot = std::countr_zero(unsigned(mask));
  validate(pool, seq, slot);
  return slot;
}

void consume(int sock, std::string_view mode)
{
  Offer offer;
  int fds[3];
  transfer(sock, offer, fds, false);
  auto pool = map_pool(fds[0], reinterpret_cast<void *>(offer.address), PROT_READ);
  CHECK(pool != MAP_FAILED);
  if (mode == "mapped")
    raise(SIGKILL);
  auto rx = probe_open(offer.generation, false);
  CHECK(rx);
  if (mode == "opened")
    raise(SIGKILL);
  signal_peer(sock);
  if (mode == "fast") {
    for (unsigned seq = 1; seq <= count + tail; ++seq) {
      wait_peer(sock);
      CHECK(probe_release(rx, take(rx, pool, seq)) == 0);
      signal_peer(sock);
    }
  } else {
    wait_peer(sock);
    if (mode == "queued")
      raise(SIGKILL);
    unsigned first = take(rx, pool, 1);
    CHECK(first == 0);
    signal_peer(sock);
    if (mode == "concurrent") {
      // Keep the first loan, but drain newer samples on our own schedule.
      uint64_t previous = 1;
      unsigned seen = 1;
      while (previous < count) {
        int mask = probe_take(rx);
        CHECK(mask >= 0);
        if (!mask) {
          usleep(100);
          continue;
        }
        CHECK(std::has_single_bit(unsigned(mask)));
        unsigned index = std::countr_zero(unsigned(mask));
        auto seq = static_cast<const Descriptor *>(pool)[index].generation;
        CHECK(seq > previous && seq <= count);
        validate(pool, seq, index);
        validate(pool, 1, first);
        CHECK(probe_release(rx, index) == 0);
        previous = seq;
        ++seen;
      }
      CHECK(probe_release(rx, first) == 0);
      CHECK(write(sock, &seen, sizeof seen) == sizeof seen);
      wait_peer(sock);
    } else {
      wait_peer(sock);
      validate(pool, 1, first);
      if (mode == "held")
        raise(SIGKILL);
      auto latest = take(rx, pool, count);
      CHECK(probe_release(rx, latest) == 0);
      if (mode == "returned")
        raise(SIGKILL);
      CHECK(probe_release(rx, first) == 0);
      signal_peer(sock);
    }
  }
  probe_close(rx);
  CHECK(munmap(pool, bytes) == 0);
  for (int fd : fds)
    close(fd);
}
} // namespace

int main(int argc, char **argv)
{
  CHECK(argc == 4 && local.address);
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  strcpy(addr.sun_path, "stream");
  int sock = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
  CHECK(sock >= 0);
  if (std::string_view(argv[1]) == "writer") {
    CHECK(bind(sock, reinterpret_cast<sockaddr *>(&addr), sizeof addr) == 0);
    CHECK(listen(sock, 2) == 0);
    puts("listening");
    fflush(stdout);
    publish(sock, strtoull(argv[2], nullptr, 10), argv[3]);
    CHECK(unlink(addr.sun_path) == 0);
  } else {
    CHECK(connect(sock, reinterpret_cast<sockaddr *>(&addr), sizeof addr) == 0);
    puts("connected");
    fflush(stdout);
    consume(sock, argv[3]);
  }
  close(sock);
}
