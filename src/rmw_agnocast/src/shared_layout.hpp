#pragma once

#include "endpoints.hpp"
#include <rosidl_storage_cpp/ops.hpp>
#include <agnocast/ipc_utils.hpp>
#include <rosidl_typesupport_introspection_cpp/field_types.hpp>
#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace rmw_agnocast::endpoints
{
// Restricted to generated C++ fields whose live storage can be inspected.
// An empty sequence might own a private reserve. Never infer its capacity.
struct SharedLayout
{
  using Field = rosidl_typesupport_introspection_cpp::MessageMember;
  struct Check {
    const Field * field;
    size_t offset;
    std::vector<Check> children;
  };
  std::vector<Check> checks;
  const rosidl_storage::Ops * storage{};

  /// Compile the field walk once per writer. Unsupported layouts keep local staging.
  static bool build(const MessageMembers & m, std::vector<Check> & out, int depth, size_t base = 0)
  {
    using namespace rosidl_typesupport_introspection_cpp;
    if (depth > 16) return false;
    for (size_t i = 0; i < m.member_count_; ++i) {
      const auto & f = m.members_[i];
      if (f.is_rosidl_buffer_ || f.type_id_ == ROS_TYPE_WSTRING) return false;
      const bool dynamic = f.is_array_ && (!f.array_size_ || f.is_upper_bound_);
      // Inline submessages are part of their parent. Resolve their offsets once,
      // stopping at arrays where each element has its own base address.
      if (f.offset_ > SIZE_MAX - base) return false;
      Check check{&f, base + f.offset_, {}};
      if (f.type_id_ == ROS_TYPE_MESSAGE) {
        const auto & child = *static_cast<const MessageMembers *>(f.members_->data);
        if (!f.is_array_) {
          if (!build(child, out, depth + 1, check.offset)) return false;
          continue;
        }
        if (!build(child, check.children, depth + 1)) return false;
      }
      if (!dynamic && check.children.empty() && f.type_id_ != ROS_TYPE_STRING) continue;
      if (f.is_array_ && (!f.size_function || !f.get_const_function ||
                          f.type_id_ == ROS_TYPE_BOOLEAN)) return false;
      out.push_back(std::move(check));
    }
    return true;
  }

  /// Return no plan if any dynamic field cannot be inspected safely.
  static std::unique_ptr<SharedLayout> make(const MessageMembers & members)
  {
    auto plan = std::make_unique<SharedLayout>();
    if (!build(members, plan->checks, 0) || plan->checks.empty()) return {};
    return plan;
  }

  // All live allocations must fit in the same local writable pool. The
  // transport can check the enclosing span with a single lookup.
  struct Span {
    uintptr_t lo = UINTPTR_MAX;
    uintptr_t hi = 0;
    bool add(const void * p, size_t bytes)
    {
      const auto start = reinterpret_cast<uintptr_t>(p);
      if (!p || !bytes || bytes > UINTPTR_MAX - start) return false;
      lo = std::min(lo, start);
      hi = std::max(hi, start + bytes);
      return true;
    }
    bool add_string(const void * data)
    {
      const auto & s = *static_cast<const std::string *>(data);
      return add(s.data(), s.capacity() + 1);
    }
    bool visit(const std::vector<Check> & checks, const void * obj)
    {
      using namespace rosidl_typesupport_introspection_cpp;
      for (const auto & check : checks) {
        const auto & f = *check.field;
        const void * field = static_cast<const char *>(obj) + check.offset;
        const size_t n = f.is_array_ ? f.size_function(field) : 1;
        if (!n) return false;
        // The publisher still owns a valid generated C++ object. Live
        // elements of standard non-bool vectors are contiguous.
        if (f.is_array_ && (!add(f.get_const_function(field, 0), 1) ||
                            !add(f.get_const_function(field, n - 1), 1))) return false;
        if (check.children.empty() && f.type_id_ != ROS_TYPE_STRING) continue;
        // Hoist the leaf decision out of the sequence loop. Still verify
        // every string, including its reserve, via the generated accessor.
        if (check.children.size() == 1) {
          const auto & leaf = check.children.front();
          if (!leaf.field->is_array_ && leaf.field->type_id_ == ROS_TYPE_STRING) {
            for (size_t j = 0; j < n; ++j) {
              const auto * element = static_cast<const char *>(f.get_const_function(field, j));
              if (!add_string(element + leaf.offset)) return false;
            }
            continue;
          }
        }
        for (size_t j = 0; j < n; ++j) {
          auto * data = f.is_array_ ? f.get_const_function(field, j) : field;
          if (f.type_id_ == ROS_TYPE_STRING) {
            if (!add_string(data)) return false;
          } else if (!visit(check.children, data)) return false;
        }
      }
      return true;
    }
  };

  /// A failed check always chooses the existing deep copy path.
  bool prepare_for_publish(void * msg) const noexcept
  {
    try {
      if (storage) {
        const auto pool = agnocast::local_pool_range();
        if (!pool.bytes) return false;
        const rosidl_storage::Region region{
          &pool, [](const void * context, const void * data, size_t bytes) noexcept {
            return static_cast<const agnocast::PoolRange *>(context)->contains(data, bytes);
          }};
        if (storage->inspect(msg, region)) return true;
        // Only the consumed publisher loan is mutable. A failed repair
        // preserves the value for the ordinary whole-message fallback.
        agnocast::PublisherAllocationScope scope(true);
        return storage->relocate(msg, region) && storage->inspect(msg, region);
      }
      Span span;
      return span.visit(checks, msg) && span.hi > span.lo &&
        agnocast::is_in_local_mempool(reinterpret_cast<const void *>(span.lo), span.hi - span.lo);
    } catch (...) {
      return false;
    }
  }
};
}  // namespace rmw_agnocast::endpoints
