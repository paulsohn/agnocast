// Lyrical RMW entry points that always return RMW_RET_UNSUPPORTED.
#include <rmw/dynamic_message_type_support.h>
#include <rmw/error_handling.h>
#include <rmw/rmw.h>

namespace
{
/// Record the operation name and return RMW_RET_UNSUPPORTED.
rmw_ret_t unsupported(const char * operation)
{
  RMW_SET_ERROR_MSG_WITH_FORMAT_STRING("rmw_agnocast does not implement %s", operation);
  return RMW_RET_UNSUPPORTED;
}
}  // namespace

/// Return RMW_RET_UNSUPPORTED for taking DynamicData samples.
rmw_ret_t rmw_take_dynamic_message(
  const rmw_subscription_t * subscription,
  rosidl_dynamic_typesupport_dynamic_data_t * dynamic_message, bool * taken,
  rmw_subscription_allocation_t * allocation)
{
  return unsupported(__func__);
}

/// Return RMW_RET_UNSUPPORTED for taking DynamicData samples with metadata.
rmw_ret_t rmw_take_dynamic_message_with_info(
  const rmw_subscription_t * subscription,
  rosidl_dynamic_typesupport_dynamic_data_t * dynamic_message, bool * taken,
  rmw_message_info_t * message_info, rmw_subscription_allocation_t * allocation)
{
  return unsupported(__func__);
}

/// Return RMW_RET_UNSUPPORTED for DynamicData serialization support.
rmw_ret_t rmw_serialization_support_init(
  const char * serialization_lib_name, rcutils_allocator_t * allocator,
  rosidl_dynamic_typesupport_serialization_support_t * serialization_support)
{
  return unsupported(__func__);
}

/// Return RMW_RET_UNSUPPORTED for publisher preallocation.
rmw_ret_t rmw_init_publisher_allocation(
  const rosidl_message_type_support_t * type_support,
  const rosidl_runtime_c__Sequence__bound * message_bounds, rmw_publisher_allocation_t * allocation)
{
  return unsupported(__func__);
}

/// Return RMW_RET_UNSUPPORTED for publisher preallocation cleanup.
rmw_ret_t rmw_fini_publisher_allocation(rmw_publisher_allocation_t * allocation)
{
  return unsupported(__func__);
}
