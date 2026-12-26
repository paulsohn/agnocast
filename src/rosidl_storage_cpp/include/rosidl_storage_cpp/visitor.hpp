#pragma once
#include "rosidl_storage_cpp/ops.hpp"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace rosidl_storage
{
// Inspect the enclosing range once, including all reserved but unused slots.
// Only the caller's own valid generated objects are accepted by this visitor.
struct Inspect
{
  uintptr_t lo = UINTPTR_MAX;
  uintptr_t hi = 0;

  void range(const void * address, size_t count, size_t stride)
  {
    const auto ptr = reinterpret_cast<uintptr_t>(address);
    if (!ptr || count > (UINTPTR_MAX - ptr) / stride) {
      lo = 0;
      return;
    }
    lo = std::min(lo, ptr);
    hi = std::max(hi, ptr + count * stride);
  }

  template<typename T>
  void operator()(const std::vector<T> & v)
  {
    if (v.capacity()) range(v.data(), v.capacity(), sizeof(T));
  }

  void operator()(const std::string & s) { range(s.data(), s.capacity() + 1, 1); }

  bool valid(Region region) const
  {
    return lo && (lo == UINTPTR_MAX || (hi > lo && region.contains(region.context, reinterpret_cast<void *>(lo), hi - lo)));
  }
};

/// Find allocations that moving a parent can preserve. Only run after inspection fails.
struct ReusableStorage
{
  Region region;
  bool found = false;

  template<typename T>
  void operator()(const std::vector<T> & v)
  {
    if (!found && v.capacity()) {
      found = region.contains(region.context, v.data(), v.capacity() * sizeof(T));
    }
  }

  void operator()(const std::string & s)
  {
    if (found) return;
    // A short string inside the object moves with its parent.
    const auto data = reinterpret_cast<uintptr_t>(s.data());
    const auto object = reinterpret_cast<uintptr_t>(&s);
    if (data >= object && data - object < sizeof(s)) return;
    found = region.contains(region.context, s.data(), s.capacity() + 1);
  }
};

struct Relocate
{
  Region region;

  bool contains(const void * ptr, size_t n) const noexcept
  {
    return region.contains(region.context, ptr, n);
  }

  void operator()(std::string & s)
  {
    if (!contains(s.data(), s.capacity() + 1)) {
      std::string replacement(s);
      s.swap(replacement);
    }
  }

  template<typename T>
  void operator()(std::vector<T> & v)
  {
    if (!v.capacity() || contains(v.data(), v.capacity() * sizeof(T))) return;
    // Reserve before changing any element. Each swap preserves the message
    // value even if a later allocation fails. Move shared children intact,
    // then visit them at their new location to repair private descendants.
    static_assert(std::is_nothrow_move_constructible_v<T>);
    std::vector<T> replacement;
    replacement.reserve(v.size());
    for (auto & item : v) replacement.emplace_back(std::move(item));
    v.swap(replacement);
  }
};

/// Repair an exclusively owned value while the destination allocator is active.
/// Preserve its value even if a later allocation fails during selective repair.
template<typename Message, typename Visit>
bool repair(Message & msg, Region region, Visit visit) noexcept
{
  try {
    if constexpr (std::is_nothrow_move_assignable_v<Message>) {
      ReusableStorage shared{region};
      visit(std::as_const(msg), shared);
      if (!shared.found) {
        // Construct parents and children together. Fixed arrays can make the
        // root too large for the caller's stack. Commit only after success.
        auto replacement = std::make_unique<Message>(msg);
        msg = std::move(*replacement);
        return true;
      }
    }
    Relocate op{region};
    visit(msg, op);
    return true;
  } catch (...) {
    return false;
  }
}
}  // namespace rosidl_storage
