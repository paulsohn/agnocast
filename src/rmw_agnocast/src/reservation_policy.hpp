#pragma once

#include <algorithm>
#include <array>
#include <cstddef>

namespace rmw_agnocast::endpoints
{
/// Capacity advice only. A writer must independently check its outstanding
/// budget and the identity of the storage that survives until publication.
/// All accesses are serialized by the writer's loan mutex.
class ReservationPolicy
{
public:
  static constexpr size_t budget = 8 * 1024 * 1024;

  /// Let the next application hint choose the size without competing with
  /// a speculative allocation. A missing hint can cost one copy.
  size_t automatic_capacity() const { return defer_ ? 0 : next_; }

  /// Advance in completion order, only after successful publication.
  void published(size_t bytes, bool hinted)
  {
    recent_[cursor_] = bytes <= budget ? bytes : 0;
    cursor_ = (cursor_ + 1) % recent_.size();
    next_ = predict(*std::max_element(recent_.begin(), recent_.end()), next_);
    defer_ = hinted;
  }

private:
  static size_t predict(size_t peak, size_t previous)
  {
    if (peak < 4096) {
      size_t step = 1;
      while (step <= peak / 16) step *= 2;
      return (peak + step - 1) / step * step;
    }
    if (peak <= previous && previous <= peak + peak / 8) return previous;

    // Approximate x86-64 heap hook and TLSF overhead to avoid repeatedly
    // crossing allocation classes. Correctness never relies on this estimate.
    constexpr size_t overhead = 40;
    const size_t target = peak + peak / 16;
    size_t bin = 1;
    while (bin <= target / 128) bin *= 2;
    const size_t rounded = (target + overhead + bin - 1) / bin * bin;
    return std::min(budget, rounded - overhead);
  }

  std::array<size_t, 4> recent_{};
  size_t cursor_{};
  size_t next_{};
  bool defer_{};
};
}  // namespace rmw_agnocast::endpoints
