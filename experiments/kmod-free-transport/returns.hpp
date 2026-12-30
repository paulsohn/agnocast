#pragma once
#include "probe.hpp"
#include <array>

namespace
{
constexpr unsigned credits = 2;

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

  int mask() const
  {
    int result = 0;
    for (unsigned i = 0; i < pending; ++i)
      result |= 1 << fifo[(head + i) % credits];
    return result;
  }
};
} // namespace
