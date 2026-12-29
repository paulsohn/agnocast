#pragma once
#include <rosidl_typesupport_introspection_cpp/message_introspection.hpp>

#include <rmw/subscription_content_filter_options.h>

#include <functional>
#include <string>
#include <vector>
namespace rmw_agnocast
{
struct Filter
{
  std::string expression;
  std::vector<std::string> parameters;
  std::function<bool(const void *)> matches;
  /// Construct a filter with no active predicate.
  Filter() = default;
  /// Compile a content-filter expression and its parameters into a message predicate.
  Filter(
    const rosidl_typesupport_introspection_cpp::MessageMembers &,
    const rmw_subscription_content_filter_options_t &);
  /// Copy the current filter expression and parameters into allocator-owned RMW options.
  rmw_ret_t get(rcutils_allocator_t *, rmw_subscription_content_filter_options_t *) const;
};
}  // namespace rmw_agnocast
