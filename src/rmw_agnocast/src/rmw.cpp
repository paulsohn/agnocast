#include "endpoints.hpp"

#include <rmw/features.h>
#include <rmw/get_network_flow_endpoints.h>

#include <type_traits>

using namespace rmw_agnocast;
using namespace rmw_agnocast::endpoints;

/// Create a publisher and return a handle to that publisher.
rmw_publisher_t * rmw_create_publisher(
  const rmw_node_t * n, const rosidl_message_type_support_t * t, const char * name,
  const rmw_qos_profile_t * q, const rmw_publisher_options_t * o)
{
  if (
    !n || n->implementation_identifier != rmw_agnocast::id || !t || !name || !q || !o ||
    (!q->avoid_ros_namespace_conventions && !valid_ros_topic(name)))
    return nullptr;
  if (
    o->require_unique_network_flow_endpoints ==
    RMW_UNIQUE_NETWORK_FLOW_ENDPOINTS_STRICTLY_REQUIRED) {
    RMW_SET_ERROR_MSG("native transport has no network flow");
    return nullptr;
  }
  try {
    return &(new Writer(n, t, name, *q, *o))->handle;
  } catch (const std::exception & e) {
    RMW_SET_ERROR_MSG(e.what());
    return nullptr;
  }
}
/// Create a subscription and return a handle to that subscription.
rmw_subscription_t * rmw_create_subscription(
  const rmw_node_t * n, const rosidl_message_type_support_t * t, const char * name,
  const rmw_qos_profile_t * q, const rmw_subscription_options_t * o)
{
  if (
    !n || n->implementation_identifier != rmw_agnocast::id || !t || !name || !q || !o ||
    (!q->avoid_ros_namespace_conventions && !valid_ros_topic(name)))
    return nullptr;
  if (
    o->require_unique_network_flow_endpoints ==
    RMW_UNIQUE_NETWORK_FLOW_ENDPOINTS_STRICTLY_REQUIRED) {
    RMW_SET_ERROR_MSG("native transport has no network flow");
    return nullptr;
  }
  try {
    return &(new Reader(n, t, name, *q, *o))->handle;
  } catch (const std::exception & e) {
    RMW_SET_ERROR_MSG(e.what());
    return nullptr;
  }
}
namespace
{
/// Validate endpoint ownership before releasing the reader or writer.
template <class Native, class Handle>
rmw_ret_t destroy_endpoint(rmw_node_t * node, Handle * handle)
{
  if (!node || !handle) {
    RMW_SET_ERROR_MSG("endpoint destruction requires a node and an endpoint");
    return RMW_RET_INVALID_ARGUMENT;
  }
  if (
    node->implementation_identifier != rmw_agnocast::id ||
    handle->implementation_identifier != rmw_agnocast::id) {
    RMW_SET_ERROR_MSG("endpoint or node belongs to a different middleware implementation");
    return RMW_RET_INCORRECT_RMW_IMPLEMENTATION;
  }
  auto * endpoint = static_cast<Native *>(handle->data);
  if (!endpoint || endpoint->owner_node != node) {
    RMW_SET_ERROR_MSG("node does not own this endpoint");
    return RMW_RET_INVALID_ARGUMENT;
  }
  if constexpr (std::is_same_v<Native, Reader>) {
    if (endpoint->transport.retire_from_worker()) return RMW_RET_OK;
  }
  delete endpoint;
  return RMW_RET_OK;
}
}  // namespace

/// Release the publisher after checking that the supplied node owns it.
rmw_ret_t rmw_destroy_publisher(rmw_node_t * node, rmw_publisher_t * publisher)
{
  return destroy_endpoint<Writer>(node, publisher);
}

/// Release the subscription after checking that the supplied node owns it.
rmw_ret_t rmw_destroy_subscription(rmw_node_t * node, rmw_subscription_t * subscription)
{
  return destroy_endpoint<Reader>(node, subscription);
}

/// Get the globally unique identifier (GID) of a publisher.
rmw_ret_t rmw_get_gid_for_publisher(const rmw_publisher_t * p, rmw_gid_t * gid)
{
  if (auto ret = check_initialized_handle(p); ret != RMW_RET_OK) return ret;
  if (!gid) return RMW_RET_INVALID_ARGUMENT;
  *gid = static_cast<Writer *>(p->data)->gid;
  return RMW_RET_OK;
}
/// Check if two globally unique identifiers (GIDs) are equal.
rmw_ret_t rmw_compare_gids_equal(const rmw_gid_t * a, const rmw_gid_t * b, bool * equal)
{
  if (!equal) return RMW_RET_INVALID_ARGUMENT;
  if (auto ret = check_initialized_handle(a); ret != RMW_RET_OK) return ret;
  if (auto ret = check_initialized_handle(b); ret != RMW_RET_OK) return ret;
  *equal = std::memcmp(a->data, b->data, sizeof(a->data)) == 0;
  return RMW_RET_OK;
}
/// Retrieve the actual qos settings of the publisher.
rmw_ret_t rmw_publisher_get_actual_qos(const rmw_publisher_t * p, rmw_qos_profile_t * q)
{
  if (auto ret = check_initialized_handle(p); ret != RMW_RET_OK) return ret;
  if (!q) return RMW_RET_INVALID_ARGUMENT;
  *q = static_cast<Writer *>(p->data)->qos;
  return RMW_RET_OK;
}
/// Retrieve the actual qos settings of the subscription.
rmw_ret_t rmw_subscription_get_actual_qos(const rmw_subscription_t * s, rmw_qos_profile_t * q)
{
  if (auto ret = check_initialized_handle(s); ret != RMW_RET_OK) return ret;
  if (!q) return RMW_RET_INVALID_ARGUMENT;
  *q = static_cast<Reader *>(s->data)->qos;
  return RMW_RET_OK;
}
/// Retrieve the number of matched subscriptions to a publisher.
rmw_ret_t rmw_publisher_count_matched_subscriptions(const rmw_publisher_t * p, size_t * count)
{
  if (auto ret = check_initialized_handle(p); ret != RMW_RET_OK) return ret;
  if (!count) return RMW_RET_INVALID_ARGUMENT;
  auto & w = *static_cast<Writer *>(p->data);
  if (!w.internal) return count_compatible(w.owner_node, w.topic, w.type, w.qos, true, count);
  *count = w.publisher.get_subscription_count();
  return RMW_RET_OK;
}
/// Retrieve the number of matched publishers to a subscription.
rmw_ret_t rmw_subscription_count_matched_publishers(const rmw_subscription_t * s, size_t * count)
{
  if (auto ret = check_initialized_handle(s); ret != RMW_RET_OK) return ret;
  if (!count) return RMW_RET_INVALID_ARGUMENT;
  *count = 0;
  auto & r = *static_cast<Reader *>(s->data);
  if (!r.internal) return count_compatible(r.owner_node, r.topic, r.type, r.qos, false, count);
  *count = r.transport.publisher_count();
  return RMW_RET_OK;
}

/// Compare the offered and requested QoS and explain any policy mismatch.
rmw_ret_t rmw_qos_profile_check_compatible(
  rmw_qos_profile_t publisher, rmw_qos_profile_t subscription,
  rmw_qos_compatibility_type_t * compatibility, char * reason, size_t reason_size)
{
  if (!compatibility || (!reason && reason_size)) {
    RMW_SET_ERROR_MSG("invalid QoS compatibility output");
    return RMW_RET_INVALID_ARGUMENT;
  }
  resolve_defaults(publisher);
  resolve_defaults(subscription);
  const bool mismatch = publisher.reliability == RMW_QOS_POLICY_RELIABILITY_BEST_EFFORT &&
                        subscription.reliability == RMW_QOS_POLICY_RELIABILITY_RELIABLE;
  *compatibility = RMW_QOS_COMPATIBILITY_OK;
  if (reason_size) reason[0] = '\0';
  size_t used = 0;
  auto report =
    [&](const char * error, rmw_qos_compatibility_type_t severity = RMW_QOS_COMPATIBILITY_ERROR) {
      if (*compatibility != RMW_QOS_COMPATIBILITY_ERROR) *compatibility = severity;
      if (used < reason_size) {
        const auto n =
          std::snprintf(reason + used, reason_size - used, "%s%s", used ? "; " : "", error);
        if (n > 0) used += static_cast<size_t>(n);
      }
    };
  auto concrete_kind = [](auto value) {
    return value == RMW_QOS_POLICY_LIVELINESS_AUTOMATIC ||
           value == RMW_QOS_POLICY_LIVELINESS_MANUAL_BY_TOPIC;
  };
  for (const auto & profile : {publisher, subscription}) {
    if (
      !concrete_kind(profile.liveliness) ||
      (profile.reliability != RMW_QOS_POLICY_RELIABILITY_RELIABLE &&
       profile.reliability != RMW_QOS_POLICY_RELIABILITY_BEST_EFFORT) ||
      (profile.durability != RMW_QOS_POLICY_DURABILITY_VOLATILE &&
       profile.durability != RMW_QOS_POLICY_DURABILITY_TRANSIENT_LOCAL)) {
      report("endpoint policy is unresolved", RMW_QOS_COMPATIBILITY_WARNING);
      break;
    }
  }
  if (
    concrete_kind(publisher.liveliness) && concrete_kind(subscription.liveliness) &&
    publisher.liveliness < subscription.liveliness)
    report("offered liveliness kind cannot satisfy the request");
  if (
    deadline_ns(publisher.liveliness_lease_duration) >
    deadline_ns(subscription.liveliness_lease_duration))
    report("offered liveliness lease exceeds requested lease");
  if (deadline_ns(publisher.deadline) > deadline_ns(subscription.deadline))
    report("offered deadline exceeds requested deadline");
  if (mismatch) report("best-effort publisher cannot satisfy reliable subscription");
  if (
    publisher.durability == RMW_QOS_POLICY_DURABILITY_VOLATILE &&
    subscription.durability == RMW_QOS_POLICY_DURABILITY_TRANSIENT_LOCAL)
    report("volatile publisher cannot satisfy transient-local subscription");
  return RMW_RET_OK;
}

/// Set the on new message callback function for the subscription.
rmw_ret_t rmw_subscription_set_on_new_message_callback(
  rmw_subscription_t * sub, rmw_event_callback_t callback, const void * data)
{
  if (!sub || sub->implementation_identifier != rmw_agnocast::id) return RMW_RET_INVALID_ARGUMENT;
  auto & r = *static_cast<Reader *>(sub->data);
  std::lock_guard lock(r.callback_mutex);
  if (callback && r.direct) {
    // An event executor needs delivery even when nobody calls rmw_wait. Keep the worker
    // after unregistering so we never have to join it from inside its own callback.
    try {
      r.transport.start();
      r.direct = false;
    } catch (const std::bad_alloc &) {
      RMW_SET_ERROR_MSG("cannot allocate subscription worker");
      return RMW_RET_BAD_ALLOC;
    } catch (const std::exception & e) {
      RMW_SET_ERROR_MSG(e.what());
      return RMW_RET_ERROR;
    }
  }
  if (callback) r.worker_only = true;
  r.callback = callback;
  r.callback_data = data;
  if (callback && r.unreported) {
    auto n = std::exchange(r.unreported, size_t{});
    callback(data, n);
  }
  return RMW_RET_OK;
}

/// Set the content filter options for the subscription.
rmw_ret_t rmw_subscription_set_content_filter(
  rmw_subscription_t * sub, const rmw_subscription_content_filter_options_t * options)
{
  if (auto ret = check_initialized_handle(sub); ret != RMW_RET_OK) return ret;
  if (!options) return RMW_RET_INVALID_ARGUMENT;
  auto & r = *static_cast<Reader *>(sub->data);
  try {
    if (!r.typed_wire()) return RMW_RET_UNSUPPORTED;
    Filter next(*r.members, *options);
    std::lock_guard lock(r.context->mutex);
    r.filter = std::move(next);
    sub->is_cft_enabled = bool(r.filter.matches);
    return RMW_RET_OK;
  } catch (const std::bad_alloc &) {
    return RMW_RET_BAD_ALLOC;
  } catch (const std::exception & e) {
    RMW_SET_ERROR_MSG(e.what());
    return RMW_RET_INVALID_ARGUMENT;
  }
}
/// Retrieve the content filter options of the subscription.
rmw_ret_t rmw_subscription_get_content_filter(
  const rmw_subscription_t * sub, rcutils_allocator_t * a,
  rmw_subscription_content_filter_options_t * options)
{
  if (auto ret = check_initialized_handle(sub); ret != RMW_RET_OK) return ret;
  if (!a || !options) return RMW_RET_INVALID_ARGUMENT;
  auto & r = *static_cast<Reader *>(sub->data);
  try {
    std::lock_guard lock(r.context->mutex);
    if (!r.filter.matches) {
      RMW_SET_ERROR_MSG("subscription has no active content filter");
      return RMW_RET_ERROR;
    }
    return r.filter.get(a, options);
  } catch (const std::bad_alloc &) {
    return RMW_RET_BAD_ALLOC;
  }
}

namespace
{
/// Bind an RMW event handle to the endpoint's status for the requested event.
rmw_ret_t init_event(rmw_event_t * handle, Endpoint & ep, bool publisher, rmw_event_type_t kind)
{
  if (!rmw_event_type_is_supported(kind) || publisher != (kind >= RMW_EVENT_LIVELINESS_LOST))
    return RMW_RET_UNSUPPORTED;
  try {
    std::lock_guard lock(ep.events_mutex);
    auto it = ep.events.find(kind);
    if (it == ep.events.end()) {
      auto event = std::shared_ptr<Event>(
        new Event{state(ep.owner_node->context), ep.topic, ep.type, publisher, ep.qos, kind});
      if (!deadline_event(kind) && kind != RMW_EVENT_MESSAGE_LOST)
        observe_event(ep.owner_node, event);
      it = ep.events.emplace(kind, event).first;
    }
    *handle = {rmw_agnocast::id, it->second.get(), kind};
    return RMW_RET_OK;
  } catch (const std::exception & e) {
    RMW_SET_ERROR_MSG(e.what());
    return RMW_RET_ERROR;
  }
}
}  // namespace
/// Initialize a rmw publisher event.
rmw_ret_t rmw_publisher_event_init(rmw_event_t * h, const rmw_publisher_t * p, rmw_event_type_t e)
{
  if (!h || !p || p->implementation_identifier != rmw_agnocast::id) return RMW_RET_INVALID_ARGUMENT;
  return init_event(h, *static_cast<Writer *>(p->data), true, e);
}
/// Initialize a rmw subscription event.
rmw_ret_t rmw_subscription_event_init(
  rmw_event_t * h, const rmw_subscription_t * s, rmw_event_type_t e)
{
  if (!h || !s || s->implementation_identifier != rmw_agnocast::id) return RMW_RET_INVALID_ARGUMENT;
  return init_event(h, *static_cast<Reader *>(s->data), false, e);
}

/// Validate the handle for a publisher using native automatic liveliness.
rmw_ret_t rmw_publisher_assert_liveliness(const rmw_publisher_t * p)
{
  if (!p) return RMW_RET_INVALID_ARGUMENT;
  if (p->implementation_identifier != rmw_agnocast::id) return RMW_RET_INCORRECT_RMW_IMPLEMENTATION;
  // Accepted native publishers use automatic liveliness with no finite lease.
  return RMW_RET_OK;
}
/// Complete immediately for best effort; reliable native publication has no per-reader acknowledgement.
rmw_ret_t rmw_publisher_wait_for_all_acked(const rmw_publisher_t * p, rmw_time_t)
{
  if (!p) return RMW_RET_INVALID_ARGUMENT;
  if (p->implementation_identifier != rmw_agnocast::id) return RMW_RET_INCORRECT_RMW_IMPLEMENTATION;
  if (static_cast<Writer *>(p->data)->qos.reliability == RMW_QOS_POLICY_RELIABILITY_BEST_EFFORT)
    return RMW_RET_OK;
  RMW_SET_ERROR_MSG("native publish completion has no per-reader acknowledgement");
  return RMW_RET_UNSUPPORTED;
}

/// Report support for publication and reception sequence numbers.
bool rmw_feature_supported(rmw_feature_t feature)
{
  return feature == RMW_FEATURE_MESSAGE_INFO_PUBLICATION_SEQUENCE_NUMBER ||
         feature == RMW_FEATURE_MESSAGE_INFO_RECEPTION_SEQUENCE_NUMBER;
}

/// Return an empty network flow array for a shared-memory publisher.
rmw_ret_t rmw_publisher_get_network_flow_endpoints(
  const rmw_publisher_t * publisher, rcutils_allocator_t * allocator,
  rmw_network_flow_endpoint_array_t * network_flow_endpoint_array)
{
  if (
    !publisher || publisher->implementation_identifier != rmw_agnocast::id || !allocator ||
    !rcutils_allocator_is_valid(allocator) || !network_flow_endpoint_array)
    return RMW_RET_INVALID_ARGUMENT;
  auto ret = rmw_network_flow_endpoint_array_check_zero(network_flow_endpoint_array);
  return ret == RMW_RET_OK
           ? rmw_network_flow_endpoint_array_init(network_flow_endpoint_array, 0, allocator)
           : ret;
}

/// Return an empty network flow array for a shared-memory subscription.
rmw_ret_t rmw_subscription_get_network_flow_endpoints(
  const rmw_subscription_t * subscription, rcutils_allocator_t * allocator,
  rmw_network_flow_endpoint_array_t * network_flow_endpoint_array)
{
  if (
    !subscription || subscription->implementation_identifier != rmw_agnocast::id || !allocator ||
    !rcutils_allocator_is_valid(allocator) || !network_flow_endpoint_array)
    return RMW_RET_INVALID_ARGUMENT;
  auto ret = rmw_network_flow_endpoint_array_check_zero(network_flow_endpoint_array);
  return ret == RMW_RET_OK
           ? rmw_network_flow_endpoint_array_init(network_flow_endpoint_array, 0, allocator)
           : ret;
}
