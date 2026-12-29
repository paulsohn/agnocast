#pragma once

#include <rmw/serialized_message.h>

#include <new>

namespace rmw_agnocast
{
/// Own temporary CDR storage across serialization failures and early returns.
struct SerializedMessage
{
  rmw_serialized_message_t data = rmw_get_zero_initialized_serialized_message();

  /// Start empty so the codec can allocate the exact payload size.
  SerializedMessage()
  {
    auto allocator = rcutils_get_default_allocator();
    if (rmw_serialized_message_init(&data, 0, &allocator) != RCUTILS_RET_OK) throw std::bad_alloc();
  }

  ~SerializedMessage() { (void)rmw_serialized_message_fini(&data); }
  SerializedMessage(const SerializedMessage &) = delete;
  SerializedMessage & operator=(const SerializedMessage &) = delete;
};
}  // namespace rmw_agnocast
