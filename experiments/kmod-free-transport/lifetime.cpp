#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>

extern "C" {
struct Handle;
Handle *probe_open(uint64_t, bool);
int probe_send(Handle *, size_t);
int probe_take(Handle *);
int probe_release(Handle *, size_t);
int probe_collect(Handle *);
int probe_reap(Handle *);
int probe_writer_died(Handle *);
void probe_close(Handle *);
}

#define CHECK(expr)                                                                                \
  do {                                                                                             \
    if (!(expr)) {                                                                                 \
      std::fprintf(stderr, "failed at %d: %s\n", __LINE__, #expr);                                 \
      std::abort();                                                                                \
    }                                                                                              \
  } while (false)

struct Descriptor {
  uint64_t generation;
  uint64_t offset;
};
static_assert(sizeof(Descriptor) == 16);
struct Pool {
  Descriptor slots[4];
  uint64_t data[4];
};

void sync_send(int fd) { CHECK(write(fd, "!", 1) == 1); }

void sync_wait(int fd)
{
  char byte;
  CHECK(read(fd, &byte, 1) == 1);
}

void run(Pool &pool, uint64_t id)
{
  int fd[2];
  CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, fd) == 0);
  auto child = fork();
  CHECK(child >= 0);
  if (child == 0) {
    close(fd[0]);
    auto reader = probe_open(id, false);
    CHECK(reader);
    sync_send(fd[1]);
    sync_wait(fd[1]);
    CHECK(probe_take(reader) == 1);
    auto &held = pool.slots[0];
    CHECK(held.generation == id && pool.data[held.offset] == id);
    sync_send(fd[1]);
    sync_wait(fd[1]);
    CHECK(probe_take(reader) == 4);
    CHECK(probe_release(reader, 2) == 0);
    CHECK(probe_release(reader, 2) == -1);
    CHECK(held.generation == id && pool.data[held.offset] == id);
    sync_send(fd[1]);
    // Remain alive until killed, with slot 0 still borrowed.
    sync_wait(fd[1]);
    _exit(1);
  }
  close(fd[1]);
  sync_wait(fd[0]);
  auto writer = probe_open(id, true);
  auto other = probe_open(id + 1, true);
  auto survivor = probe_open(id + 1, false);
  CHECK(writer && other && survivor);
  for (unsigned i = 0; i < 4; ++i) {
    pool.slots[i] = {id, i};
    pool.data[i] = id + i;
  }
  CHECK(probe_send(writer, 4) == -1);
  CHECK(probe_send(writer, 0) == 0);
  CHECK(probe_send(other, 0) == 0);
  CHECK(probe_take(survivor) == 1);
  auto &alias = pool.slots[0];
  sync_send(fd[0]);
  sync_wait(fd[0]);
  CHECK(probe_send(writer, 0) == -1);
  CHECK(probe_send(writer, 1) == 0);
  CHECK(probe_send(writer, 2) == 2); // Overflow only discards queued slot 1.
  CHECK(probe_collect(writer) == 0);
  sync_send(fd[0]);
  sync_wait(fd[0]);
  CHECK(probe_send(writer, 3) == 0);
  CHECK(kill(child, SIGKILL) == 0);
  int status;
  CHECK(waitpid(child, &status, 0) == child);
  CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
  close(fd[0]);

  // Exercise both orderings of completion collection and crash cleanup.
  bool drain = (id & 2) != 0;
  if (drain)
    CHECK(probe_collect(writer) == 4);
  CHECK(probe_reap(writer) == (drain ? 9 : 13));
  CHECK(probe_send(writer, 0) == -1 && probe_reap(writer) == -1);
  probe_close(writer);

  CHECK(probe_collect(other) == 0);
  CHECK(alias.generation == id && pool.data[alias.offset] == id);
  CHECK(probe_release(survivor, 0) == 0);
  CHECK(probe_collect(other) == 1);
  CHECK(probe_collect(other) == 0);
  // Both connections are clear. Reuse with a fresh generation.
  ++pool.slots[0].generation;
  CHECK(probe_send(other, 0) == 0 && probe_take(survivor) == 1);
  CHECK(pool.slots[0].generation == id + 1);
  CHECK(probe_release(survivor, 0) == 0 && probe_collect(other) == 1);
  probe_close(survivor);
  probe_close(other);
}

void writer_exit(Pool &pool, uint64_t id)
{
  int fd[2];
  CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, fd) == 0);
  auto child = fork();
  CHECK(child >= 0);
  if (child == 0) {
    close(fd[0]);
    sync_wait(fd[1]);
    auto writer = probe_open(id, true);
    CHECK(writer);
    pool.slots[0] = {id, 3};
    pool.data[3] = id;
    CHECK(probe_send(writer, 0) == 0);
    sync_send(fd[1]);
    sync_wait(fd[1]);
    _exit(42); // No Rust or C++ cleanup.
  }
  close(fd[1]);
  auto reader = probe_open(id, false);
  CHECK(reader);
  sync_send(fd[0]);
  sync_wait(fd[0]);
  CHECK(probe_take(reader) == 1);
  auto &held = pool.slots[0];
  sync_send(fd[0]);
  int status;
  CHECK(waitpid(child, &status, 0) == child);
  CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 42);
  close(fd[0]);
  CHECK(probe_writer_died(reader) == 0);
  CHECK(held.generation == id && pool.data[held.offset] == id);
  CHECK(probe_release(reader, 0) == 0);
  probe_close(reader);
}

int main()
{
  auto area =
      mmap(nullptr, sizeof(Pool), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
  CHECK(area != MAP_FAILED);
  auto pool = std::construct_at(static_cast<Pool *>(area));
  for (unsigned i = 0; i < 32; ++i)
    run(*pool, (uint64_t(getpid()) << 32) + 2 * i);
  writer_exit(*pool, (uint64_t(getpid()) << 32) + 64);
  CHECK(munmap(area, sizeof(Pool)) == 0);
  std::puts("32 reader deaths, writer exit, overflow, fan-out, idle returns and reuse passed");
}
