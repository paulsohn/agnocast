#pragma once
#include "pool.hpp"
#include "offer.hpp"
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

void validate_descriptor(const void *pool, uint64_t generation, const Descriptor &d)
{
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

void validate(const void *pool, uint64_t generation, unsigned slot = 0)
{
  validate_descriptor(pool, generation, static_cast<const Descriptor *>(pool)[slot]);
}

void signal_peer(int fd) { CHECK(write(fd, "!", 1) == 1); }
void wait_peer(int fd)
{
  char c;
  CHECK(read(fd, &c, 1) == 1 && c == '!');
}

Message *construct_at(uint64_t generation, Descriptor *descriptor)
{
  ++borrowing;
  auto m = new Message{"map", {}};
  for (unsigned i = 0; i < 3; ++i)
    m->rows.push_back({std::string(80, 'a' + i), std::vector<uint64_t>(1024 + i, generation + i)});
  --borrowing;
  new (descriptor) Descriptor{
      generation, reinterpret_cast<uintptr_t>(m) - reinterpret_cast<uintptr_t>(local.address)};
  validate_descriptor(local.address, generation, *descriptor);
  return m;
}
Message *construct(uint64_t generation, unsigned slot)
{
  return construct_at(generation, static_cast<Descriptor *>(local.address) + slot);
}
// The writer alone updates the ledger. Each connection owns its own bit.
// A slot remains live until all queued and borrowed references are gone.
template <unsigned N> struct SlotLedger {
  static_assert(N > 0 && N <= 31);
  Message *messages[N]{};
  unsigned owners[N]{};
  unsigned freed = 0;

  unsigned create(uint64_t seq)
  {
    for (unsigned i = 0; i < N; ++i) {
      if (!messages[i]) {
        messages[i] = construct(seq, i);
        return i;
      }
    }
    std::abort();
  }
  void release(unsigned reader, int mask)
  {
    CHECK(mask >= 0 && unsigned(mask) < (1u << N));
    for (unsigned i = 0; i < N; ++i) {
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
    return submit(tx, reader, slot);
  }
  int submit(Handle *tx, unsigned reader, unsigned slot)
  {
    CHECK(owners[slot] & reader);
    int displaced = probe_send(tx, slot);
    release(reader, displaced);
    return displaced;
  }
};

using Ledger = SlotLedger<4>;
} // namespace
