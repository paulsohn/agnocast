#include "pool.hpp"
#include <cerrno>
#include <cstring>
#include <poll.h>
#include <string>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

namespace
{
struct Row {
  std::string label;
  std::vector<uint64_t> values;
};
struct Message {
  std::string frame;
  std::vector<Row> rows;
};

void validate(const void *pool, uint64_t generation)
{
  auto &d = *static_cast<const Descriptor *>(pool);
  CHECK(d.generation == generation && d.offset >= prefix && d.offset <= bytes - sizeof(Message));
  auto inside = [&](const void *p, size_t size) {
    auto off = reinterpret_cast<uintptr_t>(p) - reinterpret_cast<uintptr_t>(pool);
    return off >= prefix && off <= bytes && size <= bytes - off;
  };
  auto &m = *reinterpret_cast<const Message *>(static_cast<const char *>(pool) + d.offset);
  CHECK(m.frame == "map" && inside(m.frame.data(), 4));
  CHECK(m.rows.size() == 3 && inside(m.rows.data(), 3 * sizeof(Row)));
  for (unsigned i = 0; i < 3; ++i) {
    auto &r = m.rows[i];
    CHECK(r.label.size() == 80 && inside(r.label.data(), 81));
    CHECK(r.label == std::string(80, 'a' + i));
    CHECK(r.values.size() == 1024 + i && inside(r.values.data(), r.values.size() * 8));
    for (auto value : r.values)
      CHECK(value == generation + i);
  }
}

struct Offer {
  uintptr_t address;
  uint64_t generation;
};
// Transfer the backing file, address lease and proof of writer identity together.
void transfer(int sock, Offer &offer, int (&fds)[3], bool sending)
{
  iovec io{&offer, sizeof offer};
  alignas(cmsghdr) char control[CMSG_SPACE(sizeof fds)]{};
  msghdr msg{};
  msg.msg_iov = &io;
  msg.msg_iovlen = 1;
  msg.msg_control = control;
  msg.msg_controllen = sizeof control;
  if (sending) {
    auto c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof fds);
    memcpy(CMSG_DATA(c), fds, sizeof fds);
    CHECK(sendmsg(sock, &msg, 0) == sizeof offer);
  } else {
    CHECK(recvmsg(sock, &msg, MSG_CMSG_CLOEXEC) == sizeof offer);
    auto c = CMSG_FIRSTHDR(&msg);
    CHECK(!(msg.msg_flags & (MSG_CTRUNC | MSG_TRUNC)) && c && c->cmsg_level == SOL_SOCKET &&
          c->cmsg_type == SCM_RIGHTS && c->cmsg_len == CMSG_LEN(sizeof fds));
    memcpy(fds, CMSG_DATA(c), sizeof fds);
  }
}

void signal_peer(int fd) { CHECK(write(fd, "!", 1) == 1); }
void wait_peer(int fd)
{
  char c;
  CHECK(read(fd, &c, 1) == 1 && c == '!');
}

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
  transfer(sock, offer, fds, true);
  close(fds[2]);
  wait_peer(sock);
  ++borrowing;
  auto m = new Message{"map", {}};
  for (unsigned i = 0; i < 3; ++i)
    m->rows.push_back({std::string(80, 'a' + i), std::vector<uint64_t>(1024 + i, generation + i)});
  --borrowing;
  new (local.address) Descriptor{generation, reinterpret_cast<uintptr_t>(m) - offer.address};
  validate(local.address, generation);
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
    transfer(sock, offer, fds, false);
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
