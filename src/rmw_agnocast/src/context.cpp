#include "graph.hpp"

#include <rcutils/logging.h>
#include <rmw/validate_namespace.h>
#include <rmw/validate_node_name.h>
#include <sys/eventfd.h>

#include <new>
#include <string>
using namespace rmw_agnocast;

/// Return the implementation identifier used to validate RMW handles.
const char * rmw_get_implementation_identifier()
{
  return id;
}

/// Set the severity threshold of the Agnocast logger.
rmw_ret_t rmw_set_log_severity(rmw_log_severity_t severity)
{
  switch (severity) {
    case RMW_LOG_SEVERITY_DEBUG:
    case RMW_LOG_SEVERITY_INFO:
    case RMW_LOG_SEVERITY_WARN:
    case RMW_LOG_SEVERITY_ERROR:
    case RMW_LOG_SEVERITY_FATAL:
      return rcutils_logging_set_logger_level("Agnocast", severity) == RCUTILS_RET_OK
               ? RMW_RET_OK
               : RMW_RET_ERROR;
    default:
      return RMW_RET_INVALID_ARGUMENT;
  }
}

/// Allocate a guard that can wake waiters on the supplied context.
rmw_guard_condition_t * rmw_create_guard_condition(rmw_context_t * ctx)
{
  if (!state(ctx)) return nullptr;
  auto guard = std::unique_ptr<Guard>(new (std::nothrow) Guard{state(ctx)});
  if (!guard) return nullptr;
  auto handle = new (std::nothrow) rmw_guard_condition_t{id, guard.get(), ctx};
  if (handle) guard.release();
  return handle;
}
/// Release a guard condition created by this RMW.
rmw_ret_t rmw_destroy_guard_condition(rmw_guard_condition_t * guard)
{
  if (!guard || guard->implementation_identifier != id) return RMW_RET_INVALID_ARGUMENT;
  delete static_cast<Guard *>(guard->data);
  delete guard;
  return RMW_RET_OK;
}
/// Mark the guard as triggered and wake waiters on its context.
rmw_ret_t rmw_trigger_guard_condition(const rmw_guard_condition_t * handle)
{
  if (!handle || handle->implementation_identifier != id) return RMW_RET_INVALID_ARGUMENT;
  auto guard = static_cast<Guard *>(handle->data);
  {
    std::lock_guard lock(guard->context->mutex);
    guard->triggered = true;
  }
  guard->context->waits.notify();
  return RMW_RET_OK;
}
struct LocalNode
{
  std::string name, ns;
  std::unique_ptr<rmw_guard_condition_t, decltype(&rmw_destroy_guard_condition)> graph;
  Lease lease;
  GraphWatch watch;
};
/// Create a node and return a handle to that node.
rmw_node_t * rmw_create_node(rmw_context_t * ctx, const char * name, const char * ns)
{
  auto * context = state(ctx);
  if (!context || !name || !ns) return nullptr;
  {
    std::lock_guard lock(context->mutex);
    if (context->stopped) {
      RMW_SET_ERROR_MSG("cannot create a node after shutdown");
      return nullptr;
    }
  }
  int result;
  if (rmw_validate_node_name(name, &result, nullptr) != RMW_RET_OK) return nullptr;
  if (result != RMW_NODE_NAME_VALID) {
    RMW_SET_ERROR_MSG(rmw_node_name_validation_result_string(result));
    return nullptr;
  }
  if (rmw_validate_namespace(ns, &result, nullptr) != RMW_RET_OK) return nullptr;
  if (result != RMW_NAMESPACE_VALID) {
    RMW_SET_ERROR_MSG(rmw_namespace_validation_result_string(result));
    return nullptr;
  }
  try {
    auto node = std::unique_ptr<LocalNode>(
      new LocalNode{name, ns, {rmw_create_guard_condition(ctx), rmw_destroy_guard_condition}});
    if (!node->graph) return nullptr;
    auto handle = std::unique_ptr<rmw_node_t>(
      new rmw_node_t{id, node.get(), node->name.c_str(), node->ns.c_str(), ctx});
    node->lease.announce(handle.get(), 'N');
    node->watch.start(handle.get(), node->graph.get());
    node.release();
    return handle.release();
  } catch (const std::exception & e) {
    RMW_SET_ERROR_MSG(e.what());
    return nullptr;
  }
}
/// Finalize a given node handle, reclaim the resources, and deallocate the node handle.
rmw_ret_t rmw_destroy_node(rmw_node_t * node)
{
  if (auto ret = check_initialized_handle(node); ret != RMW_RET_OK) return ret;
  delete static_cast<LocalNode *>(node->data);
  delete node;
  return RMW_RET_OK;
}
/// Return a guard condition which is triggered when the ROS graph changes.
const rmw_guard_condition_t * rmw_node_get_graph_guard_condition(const rmw_node_t * node)
{
  return node && node->implementation_identifier == id
           ? static_cast<LocalNode *>(node->data)->graph.get()
           : nullptr;
}

void rmw_agnocast::observe_event(const rmw_node_t * node, const std::shared_ptr<Event> & event)
{
  auto & watch = static_cast<LocalNode *>(node->data)->watch;
  {
    std::lock_guard lock(watch.mutex);
    watch.listeners.push_back(event);
  }
  eventfd_write(watch.stop, 1);
}
