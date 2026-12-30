#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>

extern "C" {
struct Handle;
// Streams return one-based indices, with zero for no sample or eviction.
// Drain the indicated number of zero-based indices after collect or reap.
Handle * stream_open(uint64_t, bool, size_t, size_t, size_t);
int stream_send(Handle *, size_t);
int stream_take(Handle *);
bool stream_ready(const Handle *);
int stream_collect(Handle *);
int stream_reap(Handle *);
size_t stream_pop(Handle *);

Handle *probe_open(uint64_t, bool);
Handle *probe_open_segments(uint64_t, bool, size_t, size_t, uint8_t);
int probe_try_release(Handle *, size_t);
int probe_retire_orphan(Handle *, int);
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
