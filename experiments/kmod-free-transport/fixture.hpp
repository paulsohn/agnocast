#pragma once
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

void validate(const void *pool, uint64_t generation, unsigned slot = 0)
{
  auto &d = static_cast<const Descriptor *>(pool)[slot];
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

Message *construct(uint64_t generation, unsigned slot)
{
  ++borrowing;
  auto m = new Message{"map", {}};
  for (unsigned i = 0; i < 3; ++i)
    m->rows.push_back({std::string(80, 'a' + i), std::vector<uint64_t>(1024 + i, generation + i)});
  --borrowing;
  new (static_cast<Descriptor *>(local.address) + slot) Descriptor{
      generation, reinterpret_cast<uintptr_t>(m) - reinterpret_cast<uintptr_t>(local.address)};
  validate(local.address, generation, slot);
  return m;
}
} // namespace
