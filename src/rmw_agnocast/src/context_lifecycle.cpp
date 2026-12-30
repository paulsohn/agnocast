#include "graph.hpp"

#include <agnocast/ipc_utils.hpp>
#include <rcutils/logging.h>
#include <rmw/domain_id.h>

#include <cerrno>
#include <memory>

using namespace rmw_agnocast;

namespace
{
/// The heap hook registers the process before any ROS context exists.
rmw_ret_t resolve_domain(const rmw_init_options_t & o, size_t & domain)
{
  if (agnocast::agnocast_fd < 0) {
    RMW_SET_ERROR_MSG(
      "rmw_agnocast: Agnocast heap hook is not initialized. Set LD_PRELOAD to the absolute "
      "path of the matching libagnocast_heaphook.so before starting the process.");
    return RMW_RET_ERROR;
  }
  const auto native_domain = agnocast::get_registered_domain_id();
  if (native_domain == UINT32_MAX) {
    RMW_SET_ERROR_MSG("native process has no registered Agnocast application domain");
    return RMW_RET_ERROR;
  }
  domain = o.domain_id == RMW_DEFAULT_DOMAIN_ID ? native_domain : o.domain_id;
  if (domain != native_domain) {
    RMW_SET_ERROR_MSG_WITH_FORMAT_STRING(
      "rmw_agnocast: requested ROS domain %zu, but this process is registered with Agnocast in "
      "domain %u. Start a separate process with ROS_DOMAIN_ID=%zu.", domain, native_domain, domain);
    return RMW_RET_UNSUPPORTED;
  }
  if (o.security_options.enforce_security) return RMW_RET_UNSUPPORTED;
  return RMW_RET_OK;
}

/// Detect deferred cleanup support once per context.
rmw_ret_t query_history_support(bool & supported)
{
#ifdef AGNOCAST_IOX_EXPERIMENT
  // The userspace publisher drains its own ledger through remove_and_release.
  supported = true;
#else
  // Stock and patched modules may report the same version. Only reserve
  // cleanup capacity for the driver that can return outstanding history.
  int rc;
  do {
    rc = ioctl(agnocast::agnocast_fd, AGNOCAST_HAS_DEFERRED_HISTORY_CMD, 0);
  } while (rc < 0 && errno == EINTR);
  if (rc < 0) {
    const int error = errno;
    if (error != EINVAL && error != ENOTTY) {
      RMW_SET_ERROR_MSG_WITH_FORMAT_STRING(
        "rmw_agnocast: cannot query publisher history support (errno %d)", error);
      return RMW_RET_ERROR;
    }
    static std::once_flag warning;
    std::call_once(warning, [] {
      RCUTILS_LOG_WARN_NAMED(
        "rmw_agnocast", "Driver lacks deferred publisher history reclamation. "
        "Repeated publisher teardown can exhaust shared memory. Use the matching patched module.");
    });
  } else {
    supported = true;
  }
#endif
  return RMW_RET_OK;
}
}  // namespace

/// Publish a complete handle only after the configured gateway is ready.
rmw_ret_t rmw_init(const rmw_init_options_t * options, rmw_context_t * ctx)
{
  if (auto ret = check_initialized_handle(options); ret != RMW_RET_OK) return ret;
  if (!options->enclave || !ctx || ctx->impl || ctx->options.implementation_identifier) {
    return RMW_RET_INVALID_ARGUMENT;
  }

  rmw_context_t pending{};
  try {
    auto ret = resolve_domain(*options, pending.actual_domain_id);
    if (ret != RMW_RET_OK) return ret;
    auto local = std::make_unique<Context>();
    ret = query_history_support(local->deferred_history);
    if (ret != RMW_RET_OK) return ret;
    local->graph_cache = make_graph_cache();
    ret = rmw_init_options_copy(options, &pending.options);
    if (ret != RMW_RET_OK) return ret;
    // Until publication, the context and the caller-allocated options have
    // independent owners. Roll back both even if gateway startup throws.
    std::unique_ptr<rmw_init_options_t, decltype(&rmw_init_options_fini)> rollback(
      &pending.options, rmw_init_options_fini);
    if (!local->gateway.join_if_configured(pending.actual_domain_id)) return RMW_RET_ERROR;

    pending.implementation_identifier = id;
    pending.instance_id = options->instance_id;
    pending.impl = reinterpret_cast<rmw_context_impl_t *>(local.release());
    rollback.release();
    *ctx = pending;
    return RMW_RET_OK;
  } catch (const std::bad_alloc &) {
    RMW_SET_ERROR_MSG("rmw_agnocast: context allocation failed");
    return RMW_RET_BAD_ALLOC;
  } catch (const std::exception & error) {
    RMW_SET_ERROR_MSG(error.what());
    return RMW_RET_ERROR;
  }
}

/// Publish the stop predicate before notifying every registered wait set.
rmw_ret_t rmw_shutdown(rmw_context_t * ctx)
{
  if (auto ret = check_initialized_handle(ctx); ret != RMW_RET_OK) return ret;
  auto s = state(ctx);
  if (!s) return RMW_RET_INVALID_ARGUMENT;
  {
    std::lock_guard lock(s->mutex);
    s->stopped = true;
  }
  s->waits.notify();
  return RMW_RET_OK;
}

/// Drain workers before releasing their context. A retiring worker cannot join
/// itself, so in that case the last worker takes over deletion.
rmw_ret_t rmw_context_fini(rmw_context_t * ctx)
{
  if (auto ret = check_initialized_handle(ctx); ret != RMW_RET_OK) return ret;
  auto s = state(ctx);
  if (!s) return RMW_RET_INVALID_ARGUMENT;
  {
    std::lock_guard lock(s->mutex);
    if (!s->stopped) return RMW_RET_INVALID_ARGUMENT;
  }
  try {
    if (s->retirement.drain()) {
      delete s;
    } else {
      s->retirement.defer(s);
    }
  } catch (const std::exception & e) {
    RMW_SET_ERROR_MSG(e.what());
    return RMW_RET_ERROR;
  }
  auto ret = rmw_init_options_fini(&ctx->options);
  *ctx = {};
  return ret;
}
