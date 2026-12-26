#pragma once

#include <rosidl_runtime_c/type_hash.h>
#include <cstddef>
#include <cstdint>

namespace rosidl_storage
{
// The caller owns the context and keeps it valid for the synchronous visit.
struct Region
{
  const void * context;
  bool (*contains)(const void * context, const void * data, size_t bytes) noexcept;
};

struct Ops
{
  bool (*inspect)(const void *, Region) noexcept;
  // Requires exclusive ownership and the caller's target allocator active.
  // On failure the value is preserved, but some allocations may have moved.
  bool (*relocate)(void *, Region) noexcept;
};
using Resolve = const Ops * (*)(const rosidl_type_hash_t *, size_t) noexcept;
}  // namespace rosidl_storage
