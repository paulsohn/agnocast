#pragma once
#include "segments.hpp"
#include "offer.hpp"
#include <optional>
#include <poll.h>
#include <sys/eventfd.h>

namespace
{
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
  bool stop_requested = false;
  // A slow mapper retains the newest unpublished descriptor only.
  std::optional<unsigned> deferred;
  Handle *tx = nullptr;
  State state = State::Empty;

  void attach(int fd, uint64_t generation, void *pool, int backing, int lease)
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
    Offer offer{reinterpret_cast<uintptr_t>(pool), generation};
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

  template<class Ledger> void discard(Ledger &ledger, unsigned bit)
  {
    if (deferred) {
      ledger.release(bit, 1 << *deferred);
      deferred.reset();
    }
  }

  template<class Ledger> void retire(Ledger &ledger, unsigned bit, bool dead)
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

  }
  template<class Ledger> void dispatch(Ledger &ledger, unsigned bit, pollfd *events)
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

} // namespace
