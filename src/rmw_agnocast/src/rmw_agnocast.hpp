#pragma once

#include "wait_registry.hpp"

#include <poll.h>
#include <rmw/error_handling.h>
#include <rmw/event.h>
#include <rmw/init.h>
#include <rmw/rmw.h>
#include <rmw/validate_full_topic_name.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <atomic>
#include <condition_variable>
#include <list>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace rmw_agnocast
{
inline constexpr char id[] = "rmw_agnocast";
/// Resolve a generated CDR handle before shared allocation begins, if available.
const rosidl_message_type_support_t * resolve_codec_support(const rosidl_message_type_support_t * ts);

/// Check that a handle is initialized and belongs to this RMW.
template <class Handle>
rmw_ret_t check_initialized_handle(const Handle * handle)
{
  if (!handle || !handle->implementation_identifier) {
    RMW_SET_ERROR_MSG("expected an initialized RMW handle");
    return RMW_RET_INVALID_ARGUMENT;
  }
  if (handle->implementation_identifier != id) {
    RMW_SET_ERROR_MSG("handle belongs to a different middleware implementation");
    return RMW_RET_INCORRECT_RMW_IMPLEMENTATION;
  }
  return RMW_RET_OK;
}

/// Validate a fully qualified ROS topic name and record the reason on failure.
inline bool valid_ros_topic(const char * name)
{
  int result;
  if (rmw_validate_full_topic_name(name, &result, nullptr) != RMW_RET_OK) return false;
  if (result != RMW_TOPIC_VALID) {
    RMW_SET_ERROR_MSG(rmw_full_topic_name_validation_result_string(result));
    return false;
  }
  return true;
}
/// A context holds one optional lease. Only the monitor may replace it after startup.
class GatewayMembership
{
public:
  GatewayMembership() = default;
  GatewayMembership(const GatewayMembership &) = delete;
  GatewayMembership & operator=(const GatewayMembership &) = delete;
  ~GatewayMembership();

  /// Join once during initialization. Local-only contexts acquire no resources.
  bool join_if_configured(size_t domain);

private:
  int lease_ = -1;
  int stop_ = -1;
  std::thread monitor_;
};

struct GraphCache;
struct Context
{
  // When a notification releases the last reader handle, destroy_endpoint
  // transfers deletion to the worker. Each worker joins its predecessor.
  // An external finalizer joins the last worker. If a worker finalizes its
  // own context, the last worker deletes it and hands its thread to FinalJoin.
  struct ReaderRetirement
  {
    std::mutex mutex;
    std::condition_variable changed;
    size_t pending{};
    std::thread last;

    Context * deferred{};
    /// Count this worker and mark it so drain() cannot wait for itself.
    void begin_worker();
    void defer(Context * owner);
    void complete(std::thread worker);
    /// Return false when the caller must defer context deletion.
    bool drain();

  private:
    /// Count a future join without changing the caller's context marker.
    void reserve_join();
  } retirement;
  bool deferred_history{};
  std::shared_ptr<GraphCache> graph_cache;
  std::mutex mutex;
  WaitRegistry waits;
  GatewayMembership gateway;
  bool stopped = false;
};
struct Guard
{
  Context * context;
  bool triggered = false;
};
/// Return the native context state for a matching RMW handle.
inline Context * state(const rmw_context_t * ctx)
{
  return ctx && ctx->implementation_identifier == id ? reinterpret_cast<Context *>(ctx->impl)
                                                     : nullptr;
}
/// Check subscription readiness with the context mutex held.
bool ready(void * subscription);
/// A direct reader depends on polling because it has no independent worker.
bool is_direct_reader(void * sub);
/// Append routes only for direct readers or worker readers eligible for executor acquisition.
void append_routes(void * subscription, std::vector<pollfd> & descriptors);
/// Dispatch native input for the routes that poll marked readable.
bool acquire_routes(void * subscription, const pollfd * descriptors, size_t count);
/// Check the incoming RPC reader for an available request or response.
bool rpc_ready(void * endpoint);

}  // namespace rmw_agnocast
