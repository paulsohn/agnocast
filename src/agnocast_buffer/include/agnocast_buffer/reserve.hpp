#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <rosidl_buffer/buffer.hpp>

namespace agnocast_buffer
{
namespace detail
{
using Bytes = rosidl::Buffer<uint8_t>;
using Request = std::function<bool(Bytes &, size_t)>;

/// Bind the request to the field, not the movable implementation. Even if a
/// detached Buffer locks the weak reference during retirement, it cannot
/// enter the writer. Keep this check inside the request so LoanBuffer keeps
/// its original layout across separately built components.
template<class Callback>
std::shared_ptr<Request> bind_request(const Bytes & field, Callback callback)
{
  return std::make_shared<Request>(
    [original = &field, callback](Bytes & data, size_t n) {
      return &data == original && callback(data, n);
    });
}

/// Preserve CPU operations. The inherited clone() deliberately drops the capability.
// Keep this non-final. Clang can otherwise compare vtable addresses across
// independently loaded RMW and component libraries instead of using RTTI.
struct LoanBuffer : rosidl::CpuBufferImpl<uint8_t>
{
  explicit LoanBuffer(const std::shared_ptr<Request> & request) : request_(request) {}
  // Only the field still attached to the originating loan may use its request.
  bool reserve_for(Bytes & data, size_t size) const
  {
    if (data.get_impl() != this) return false;
    auto request = request_.lock();
    return request && (*request)(data, size);
  }

private:
  std::weak_ptr<Request> request_;
};
}  // namespace detail

/// Reserve writable CPU storage without changing the size or contents.
/// Success guarantees capacity, regardless of where the storage lives.
/// An accepted publisher reservation may retain the full allocation through
/// reader release, even if the final payload uses only a small fraction.
/// As with vector::reserve, growing the buffer invalidates pointers and iterators.
[[nodiscard]] inline bool try_reserve(rosidl::Buffer<uint8_t> & data, size_t size) noexcept
{
  if (!size) return true;
  try {
    auto * loan = dynamic_cast<detail::LoanBuffer*>(data.get_impl());
    if (loan && loan->reserve_for(data, size)) return true;
    data.reserve(size);
    return true;
  } catch (...) {
    return false;
  }
}
}  // namespace agnocast_buffer
