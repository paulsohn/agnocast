#include "fixture.hpp"

#include <array>
#include <csignal>
#include <string_view>
#include <sys/eventfd.h>

extern "C" Handle *probe_open_segments(uint64_t, bool, size_t, size_t, uint8_t);
extern "C" int probe_try_release(Handle *, size_t);

namespace
{
constexpr unsigned width = 3;
constexpr unsigned segments = 2;
constexpr unsigned credits = 2;
constexpr unsigned count = width * segments;
constexpr size_t length = width * sizeof(Descriptor);

void await(int fd)
{
  pollfd item{fd, POLLIN, 0};
  CHECK(poll(&item, 1, 3000) == 1 && (item.revents & POLLIN));
}

// Only the reader thread calls the Rust receiver. A pending return still owns
// one of its two credits, so the FIFO never needs to grow during release.
struct Returns {
  Handle *rx;
  std::array<unsigned, credits> fifo{};
  unsigned head = 0, pending = 0;

  void release(unsigned slot)
  {
    CHECK(pending < credits);
    fifo[(head + pending++) % credits] = slot;
    flush();
  }

  void flush()
  {
    while (pending) {
      int rc = probe_try_release(rx, fifo[head]);
      if (rc == 1) return;
      CHECK(rc == 0);
      head = (head + 1) % credits;
      --pending;
    }
  }

  void drain(int space, int barrier)
  {
    while (pending) {
      // Clear any old hint before checking space. A collection between
      // the failed retry and poll leaves the eventfd readable.
      eventfd_t value;
      CHECK(eventfd_read(space, &value) == 0 || errno == EAGAIN);
      flush();
      if (!pending) break;
      if (barrier >= 0) {
        // Force collection and notification in the check-to-sleep gap.
        signal_peer(barrier);
        wait_peer(barrier);
        barrier = -1;
      }
      await(space);
    }
  }
};

void writer(int sock, int death, uint64_t id, std::string_view mode)
{
  auto tx = probe_open_segments(id, true, width, 1, segments);
  CHECK(tx);
  int space = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
  CHECK(space >= 0);
  Offer offer{reinterpret_cast<uintptr_t>(local.address), id};
  int fds[]{backing, lease, space};
  CHECK(transfer(sock, offer, fds, true));
  wait_peer(sock);
  Message *objects[count]{};
  Descriptor *pages[segments]{};
  for (unsigned i = 0; i < count; ++i) {
    unsigned index = i / width;
    if (!pages[index]) {
      int fd = memfd_create("descriptors", MFD_CLOEXEC);
      CHECK(fd >= 0 && ftruncate(fd, length) == 0);
      pages[index] = static_cast<Descriptor *>(
          mmap(nullptr, length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
      CHECK(pages[index] != MAP_FAILED);
      Offer segment{index, id};
      int file[]{fd};
      CHECK(transfer(sock, segment, file, true));
      close(fd);
      wait_peer(sock); // An offset cannot be sent before the segment is mapped.
    }
    objects[i] = construct_at(i + 1, pages[index] + i % width);
    CHECK(probe_send(tx, i) == 0);
    signal_peer(sock);
    wait_peer(sock);
  }
  // No more publications. The completion queue contains four entries,
  // and the remaining two are exclusively in the reader's pending FIFO.
  auto reclaim = [&](int mask, int expected) {
    CHECK(mask == expected);
    for (unsigned i = 0; i < count; ++i) {
      if (!(mask & (1 << i))) continue;
      CHECK(objects[i]);
      validate_descriptor(local.address, i + 1, pages[i / width][i % width]);
      delete objects[i];
      objects[i] = nullptr;
    }
  };
  if (mode == "exit-full") {
    await(death);
    reclaim(probe_reap(tx), 63);
  } else {
    if (mode == "sleep" || mode == "gap") {
      signal_peer(sock);
      wait_peer(sock);
    }
    reclaim(probe_collect(tx), 15);
    if (mode == "exit-pending") {
      signal_peer(sock);
      await(death);
      reclaim(probe_reap(tx), 48);
    } else {
      CHECK(eventfd_write(space, 1) == 0);
      if (mode == "early" || mode == "gap") signal_peer(sock);
      wait_peer(sock);
      reclaim(probe_collect(tx), 48);
      signal_peer(sock);
    }
  }
  for (auto p : objects) CHECK(!p);
  for (auto p : pages) CHECK(munmap(p, length) == 0);
  probe_close(tx);
  close(space);
}

void reader(int sock, std::string_view mode)
{
  Offer offer{};
  int fds[3];
  CHECK(transfer(sock, offer, fds, false));
  auto pool = map_pool(fds[0], reinterpret_cast<void *>(offer.address), PROT_READ);
  CHECK(pool != MAP_FAILED);
  auto rx = probe_open_segments(offer.generation, false, width, 1, segments);
  CHECK(rx);
  Returns returns{rx};
  signal_peer(sock);
  const Descriptor *pages[segments]{};
  for (unsigned i = 0; i < count; ++i) {
    unsigned index = i / width;
    if (!pages[index]) {
      Offer segment{};
      int file[1];
      CHECK(transfer(sock, segment, file, false));
      CHECK(segment.generation == offer.generation && segment.address == index);
      pages[index] = static_cast<const Descriptor *>(
          mmap(nullptr, length, PROT_READ, MAP_SHARED, file[0], 0));
      CHECK(pages[index] != MAP_FAILED);
      close(file[0]);
      signal_peer(sock);
    }
    wait_peer(sock);
    CHECK(probe_take(rx) == (1 << i));
    validate_descriptor(pool, i + 1, pages[index][i % width]);
    if (i) returns.release(i);
    if (i == width) {
      // Same offset in two distinct segments. The original loan is intact.
      validate_descriptor(pool, 1, pages[0][0]);
      returns.release(0);
    }
    CHECK(returns.pending == (i < 4 ? 0 : i - 3));
    signal_peer(sock);
  }
  if (mode == "exit-full") raise(SIGKILL);
  wait_peer(sock);
  if (mode == "exit-pending") raise(SIGKILL);
  if (mode == "sleep") {
    returns.flush();
    CHECK(returns.pending == 2);
    signal_peer(sock);
  }
  if (mode == "gap") CHECK(returns.pending == credits);
  returns.drain(fds[2], mode == "gap" ? sock : -1);
  signal_peer(sock);
  wait_peer(sock);
  probe_close(rx);
  for (auto p : pages) CHECK(munmap(const_cast<Descriptor *>(p), length) == 0);
  CHECK(munmap(pool, bytes) == 0);
  for (auto fd : fds) close(fd);
}
} // namespace

int main(int argc, char **argv)
{
  CHECK(argc == 5);
  int sock = std::stoi(argv[1]);
  if (std::string_view(argv[2]) == "reader")
    reader(sock, argv[3]);
  else
    writer(sock, std::stoi(argv[2]), std::stoull(argv[4]), argv[3]);
}
