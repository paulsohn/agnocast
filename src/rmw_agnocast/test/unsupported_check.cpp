#include <rmw/dynamic_message_type_support.h>
#include <rmw/error_handling.h>
#include <rmw/rmw.h>

#include <cstring>

/// These five entry points are unconditional stubs. Check the diagnostic
/// as well as the return code without loading a DynamicData provider.
bool unsupported(rmw_ret_t result, const char * operation)
{
  const bool ok = result == RMW_RET_UNSUPPORTED && rmw_error_is_set() &&
                  std::strstr(rmw_get_error_string().str, operation);
  rmw_reset_error();
  return ok;
}

int main()
{
  if (!unsupported(rmw_take_dynamic_message(nullptr, nullptr, nullptr, nullptr),
                   "rmw_take_dynamic_message"))
    return 1;
  if (!unsupported(rmw_take_dynamic_message_with_info(nullptr, nullptr, nullptr, nullptr, nullptr),
                   "rmw_take_dynamic_message_with_info"))
    return 2;
  if (!unsupported(rmw_serialization_support_init(nullptr, nullptr, nullptr),
                   "rmw_serialization_support_init"))
    return 3;
  if (!unsupported(rmw_init_publisher_allocation(nullptr, nullptr, nullptr),
                   "rmw_init_publisher_allocation"))
    return 4;
  if (!unsupported(rmw_fini_publisher_allocation(nullptr), "rmw_fini_publisher_allocation"))
    return 5;
}
