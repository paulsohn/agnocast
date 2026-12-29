#include "probe.hpp"
#include <bit>
#include <deque>
#include <unistd.h>
#include <vector>

extern "C" Handle *probe_open_sized(uint64_t, bool, size_t, size_t);

namespace
{
constexpr unsigned limit = 2;
struct Reader {
  Handle *tx, *rx;
  std::deque<unsigned> queued;
  unsigned held = 0;

  void send(unsigned slot, unsigned depth)
  {
    int evicted = probe_send(tx, slot);
    if (queued.size() == depth) {
      CHECK(evicted == (1 << queued.front()));
      queued.pop_front();
    } else
      CHECK(evicted == 0);
    queued.push_back(slot);
  }
  unsigned take()
  {
    CHECK(!queued.empty());
    unsigned slot = queued.front();
    CHECK(probe_take(rx) == (1 << slot));
    queued.pop_front();
    held |= 1u << slot;
    return slot;
  }
  void release(unsigned slot)
  {
    CHECK(held & (1u << slot));
    CHECK(probe_release(rx, slot) == 0);
    held &= ~(1u << slot);
  }
  void finish()
  {
    while (held)
      release(std::countr_zero(held));
    CHECK(probe_collect(tx) >= 0);
    while (!queued.empty())
      release(take());
    CHECK(probe_collect(tx) >= 0);
    CHECK(probe_take(rx) == 0);
    probe_close(rx);
    probe_close(tx);
  }
};

Reader open_pair(unsigned count, unsigned depth)
{
  static uint64_t id = uint64_t(getpid()) << 32;
  ++id;
  Reader r{probe_open_sized(id, true, count, depth), probe_open_sized(id, false, count, depth)};
  CHECK(r.tx && r.rx);
  return r;
}

// Force different old loans per stalled reader. Only a common stream
// guarantees that the unread queues share one suffix.
void exercise(unsigned stalled, unsigned depth, unsigned count, bool succeeds, bool shared)
{
  std::vector<Reader> peers;
  for (unsigned i = 0; i <= stalled; ++i)
    peers.push_back(open_pair(count, depth));
  auto &fast = peers.back();
  unsigned sent = 0;
  for (; sent < 128; ++sent) {
    unsigned busy = 0;
    for (auto &r : peers) {
      busy |= r.held;
      for (auto slot : r.queued)
        busy |= 1u << slot;
    }
    auto slot = unsigned(std::countr_one(busy));
    if (slot >= count)
      break;
    fast.send(slot, depth);
    for (unsigned i = 0; i < stalled; ++i) {
      auto &r = peers[i];
      if (!shared) {
        // Select a different subset of publications for each slow reader.
        if (sent % stalled != i)
          continue;
        r.send(slot, depth);
        if (sent / stalled < limit)
          CHECK(r.take() == slot);
        continue;
      }
      r.send(slot, depth);
      if (sent / limit == i)
        CHECK(r.take() == slot);
      if (sent / limit < i) {
        r.release(r.take());
        CHECK(probe_collect(r.tx) == (1 << slot));
      }
    }
    fast.release(fast.take());
    CHECK(probe_collect(fast.tx) == (1 << slot));
  }
  CHECK(sent == (succeeds ? 128 : count));
  for (auto &r : peers)
    r.finish();
}

// With a larger descriptor table, deliberately withhold collection to
// isolate the connection's independent completion queue limit.
void completion(unsigned depth)
{
  unsigned capacity = depth + limit + 1;
  auto r = open_pair(capacity + 1, depth);
  for (unsigned i = 0; i < capacity; ++i) {
    r.send(i, depth);
    r.release(r.take());
  }
  r.send(capacity, depth);
  auto last = r.take();
  CHECK(probe_release(r.rx, last) == -1);
  CHECK(probe_collect(r.tx) == (1 << capacity) - 1);
  r.release(last);
  CHECK(probe_collect(r.tx) == (1 << last));
  r.finish();
}
} // namespace

int main()
{
  for (unsigned depth : {1, 2, 4, 8}) {
    for (unsigned stalled : {1, 2, 3, 7}) {
      unsigned bound = stalled * limit + depth + 1;
      exercise(stalled, depth, bound - 1, false, true);
      exercise(stalled, depth, bound, true, true);
      unsigned partitioned = stalled * (limit + depth) + 1;
      if (stalled > 1 && partitioned <= 31) {
        exercise(stalled, depth, partitioned - 1, false, false);
        exercise(stalled, depth, partitioned, true, false);
        printf("selective readers=%u depth=%u sustained=%u\n", stalled + 1, depth, partitioned);
      }
      printf("readers=%u depth=%u blocked=%u sustained=%u\n", stalled + 1, depth, bound - 1, bound);
    }
    completion(depth);
    printf("depth=%u return capacity=%u retry passed\n", depth, depth + limit + 1);
  }
}
