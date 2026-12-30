#pragma once
#include "probe.hpp"
#include <cerrno>
#include <cstring>
#include <sys/socket.h>

namespace
{
struct Offer {
  uintptr_t address;
  uint64_t generation;
};
// Transfer the backing file, address lease and proof of writer identity together.
template <size_t N> bool transfer(int sock, Offer &offer, int (&fds)[N], bool sending)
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
    auto n = sendmsg(sock, &msg, MSG_NOSIGNAL);
    if (n < 0 && (errno == EPIPE || errno == ECONNRESET))
      return false;
    CHECK(n == sizeof offer);
  } else {
    auto n = recvmsg(sock, &msg, MSG_CMSG_CLOEXEC);
    if (n == 0 || (n < 0 && errno == ECONNRESET))
      return false;
    CHECK(n == sizeof offer);
    auto c = CMSG_FIRSTHDR(&msg);
    CHECK(!(msg.msg_flags & (MSG_CTRUNC | MSG_TRUNC)) && c && c->cmsg_level == SOL_SOCKET &&
          c->cmsg_type == SCM_RIGHTS && c->cmsg_len == CMSG_LEN(sizeof fds));
    memcpy(fds, CMSG_DATA(c), sizeof fds);
  }
  return true;
}

} // namespace
