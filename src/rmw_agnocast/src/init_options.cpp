#include "rmw_agnocast.hpp"

#include <rcutils/strdup.h>
#include <rmw/domain_id.h>

namespace
{
/// Release every owned field and preserve the discovery error if both finalizers fail.
rmw_ret_t release_options(rmw_init_options_t & options)
{
  auto & allocator = options.allocator;
  allocator.deallocate(options.enclave, allocator.state);
  const auto security = rmw_security_options_fini(&options.security_options, &allocator);
  const auto discovery = rmw_discovery_options_fini(&options.discovery_options);
  options = {};
  return discovery != RMW_RET_OK ? discovery : security;
}
}  // namespace

/// Publish options only after discovery initialization succeeds.
rmw_ret_t rmw_init_options_init(rmw_init_options_t * options, rcutils_allocator_t allocator)
{
  if (!options || options->implementation_identifier || !rcutils_allocator_is_valid(&allocator)) {
    return RMW_RET_INVALID_ARGUMENT;
  }

  rmw_init_options_t pending{};
  pending.allocator = allocator;
  pending.domain_id = RMW_DEFAULT_DOMAIN_ID;
  pending.security_options = rmw_get_default_security_options();
  const auto result = rmw_discovery_options_init(&pending.discovery_options, 0, &pending.allocator);
  if (result != RMW_RET_OK) return result;

  pending.implementation_identifier = rmw_agnocast::id;
  *options = pending;
  return RMW_RET_OK;
}

/// Deep-copy the caller's fields without exposing a partially initialized destination.
rmw_ret_t rmw_init_options_copy(const rmw_init_options_t * source, rmw_init_options_t * destination)
{
  if (!destination || destination->implementation_identifier) return RMW_RET_INVALID_ARGUMENT;
  const auto valid = rmw_agnocast::check_initialized_handle(source);
  if (valid != RMW_RET_OK) return valid;

  rmw_init_options_t pending{};
  pending.allocator = source->allocator;
  pending.instance_id = source->instance_id;
  pending.domain_id = source->domain_id;
  auto result = rmw_discovery_options_copy(
    &source->discovery_options, &pending.allocator, &pending.discovery_options);
  if (result != RMW_RET_OK) return result;

  // Discovery now owns a valid allocation state. All later failures use the
  // same cleanup as a completed copy, even before the public handle is valid.
  result = rmw_security_options_copy(
    &source->security_options, &pending.allocator, &pending.security_options);
  if (result == RMW_RET_OK && source->enclave) {
    pending.enclave = rcutils_strdup(source->enclave, pending.allocator);
    if (!pending.enclave) result = RMW_RET_BAD_ALLOC;
  }
  if (result != RMW_RET_OK) {
    release_options(pending);
    return result;
  }

  pending.implementation_identifier = rmw_agnocast::id;
  *destination = pending;
  return RMW_RET_OK;
}

/// Leave invalid or foreign handles untouched. Clear an owned handle even on cleanup failure.
rmw_ret_t rmw_init_options_fini(rmw_init_options_t * options)
{
  const auto valid = rmw_agnocast::check_initialized_handle(options);
  if (valid != RMW_RET_OK) return valid;
  return release_options(*options);
}
