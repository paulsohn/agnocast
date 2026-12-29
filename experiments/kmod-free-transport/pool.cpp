#include "pool.hpp"
#include <cerrno>
#include <sys/file.h>
#include <sys/mman.h>
#include <unistd.h>
Pool local;
int backing, lease;
thread_local uint32_t borrowing;

void *at(unsigned slot) { return reinterpret_cast<void *>(base + slot * bytes); }

// Each process starts in a private test directory shared by this trial.
// The open file description stays locked while any recipient retains a copy.
int reserve(unsigned slot)
{
  char path[] = "range0";
  path[5] += slot;
  int fd = open(path, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
  CHECK(fd >= 0);
  if (flock(fd, LOCK_EX | LOCK_NB) == 0)
    return fd;
  CHECK(errno == EWOULDBLOCK);
  close(fd);
  return -1;
}

void *map_pool(int fd, void *wanted, int prot)
{
  auto p = mmap(wanted, bytes, prot, MAP_SHARED | MAP_FIXED_NOREPLACE, fd, 0);
  if (p != MAP_FAILED && p != wanted) {
    munmap(p, bytes);
    errno = EEXIST;
    return MAP_FAILED;
  }
  return p;
}

// These are the two callbacks already expected by the unmodified heap hook.
// The fixture library defines them. Avoid heap use before main.
extern "C" uint32_t agnocast_get_borrowed_publisher_num() { return borrowing; }
extern "C" Pool initialize_agnocast(const char *, size_t)
{
  backing = memfd_create("descriptor-pool", MFD_CLOEXEC);
  if (backing < 0 || ftruncate(backing, bytes))
    _exit(70);
  for (unsigned i = 0; i < slots; ++i) {
    lease = reserve(i);
    if (lease < 0)
      continue;
    auto p = map_pool(backing, at(i), PROT_READ | PROT_WRITE);
    if (p != MAP_FAILED) {
      local = {p, bytes};
      return {static_cast<char *>(p) + prefix, bytes - prefix};
    }
    close(lease);
  }
  _exit(71);
}
