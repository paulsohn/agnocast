#include "fixture.hpp"
namespace
{
void write_one(int sock, const sockaddr_un &addr, uint64_t generation)
{
  while (connect(sock, reinterpret_cast<const sockaddr *>(&addr), sizeof addr)) {
    CHECK(errno == ENOENT || errno == ECONNREFUSED);
    usleep(1000);
  }
  auto tx = probe_open(generation, true);
  CHECK(tx);
  int fds[]{backing, lease, static_cast<int>(syscall(SYS_pidfd_open, getpid(), 0))};
  CHECK(fds[2] >= 0);
  Offer offer{reinterpret_cast<uintptr_t>(local.address), generation};
  CHECK(transfer(sock, offer, fds, true));
  close(fds[2]);
  wait_peer(sock);
  auto m = construct(generation, 0);
  CHECK(probe_send(tx, 0) == 0);
  signal_peer(sock);
  wait_peer(sock);
  CHECK(probe_collect(tx) == 1 && probe_collect(tx) == 0);
  delete m;
  probe_close(tx);
  close(sock);
}

struct Loan {
  int sock;
  int fds[3];
  Offer offer;
  Handle *rx;
  void *pool;
  void receive(int listener, uint64_t expected)
  {
    sock = accept(listener, nullptr, nullptr);
    CHECK(sock >= 0);
    CHECK(transfer(sock, offer, fds, false));
    CHECK(offer.generation == expected && offer.address >= base &&
          offer.address < base + slots * bytes && (offer.address - base) % bytes == 0);
    auto wanted = reinterpret_cast<void *>(offer.address);
    // Simulate an unrelated mapping at the requested address. Never replace it.
    auto guard = mmap(wanted, bytes, PROT_READ | PROT_WRITE,
                      MAP_ANONYMOUS | MAP_PRIVATE | MAP_FIXED_NOREPLACE, -1, 0);
    CHECK(guard == wanted);
    *static_cast<int *>(guard) = 12345;
    CHECK(map_pool(fds[0], wanted, PROT_READ) == MAP_FAILED && errno == EEXIST);
    CHECK(*static_cast<int *>(guard) == 12345 && munmap(guard, bytes) == 0);
    pool = map_pool(fds[0], wanted, PROT_READ);
    CHECK(pool == wanted);
    rx = probe_open(expected, false);
    CHECK(rx);
    signal_peer(sock);
    wait_peer(sock);
    CHECK(probe_take(rx) == 1);
    validate(pool, expected);
  }
  void confirm_death()
  {
    pollfd p{fds[2], POLLIN, 0};
    CHECK(poll(&p, 1, 5000) == 1 && (p.revents & POLLIN));
    CHECK(probe_writer_died(rx) == 0);
    validate(pool, offer.generation);
  }
  bool release(uint64_t generation, bool alive)
  {
    // Match the publication before touching a possibly recycled slot.
    if (!rx || generation != offer.generation)
      return false;
    validate(pool, offer.generation);
    CHECK(probe_release(rx, 0) == 0);
    probe_close(rx);
    rx = nullptr;
    CHECK(munmap(pool, bytes) == 0);
    for (auto fd : fds)
      close(fd);
    if (alive)
      signal_peer(sock);
    close(sock);
    return true;
  }
};

void read_three(int sock, const sockaddr_un &addr, uint64_t first)
{
  CHECK(bind(sock, reinterpret_cast<const sockaddr *>(&addr), sizeof addr) == 0);
  CHECK(listen(sock, 1) == 0);
  Loan old, second, third;
  old.receive(sock, first);
  puts("held");
  old.confirm_death();
  second.receive(sock, first + 1);
  CHECK(second.pool != old.pool);
  validate(old.pool, first);
  for (unsigned i = 0; i < slots; ++i)
    CHECK(reserve(i) == -1);
  auto original = old.offer.address;
  puts("full");
  CHECK(getchar() == '!');
  CHECK(old.release(first, false));
  puts("released");
  third.receive(sock, first + 2);
  CHECK(third.offer.address == original && third.offer.generation != first);
  validate(second.pool, first + 1);
  CHECK(!third.release(first, true));
  CHECK(third.release(first + 2, true));
  CHECK(second.release(first + 1, true));
  close(sock);
  CHECK(unlink(addr.sun_path) == 0);
}
} // namespace

int main(int argc, char **argv)
{
  CHECK(argc == 3 && local.address);
  setbuf(stdout, nullptr);
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  strcpy(addr.sun_path, "endpoint");
  auto sock = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
  CHECK(sock >= 0);
  auto id = strtoull(argv[2], nullptr, 10);
  puts("started");
  if (!strcmp(argv[1], "reader"))
    read_three(sock, addr, id);
  else
    write_one(sock, addr, id);
}
