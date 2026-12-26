#include "qos.hpp"

#include <rmw/error_handling.h>
#include <rmw/qos_profiles.h>

#include <cstdio>
#include <initializer_list>

namespace rmw_agnocast
{
void resolve_defaults(rmw_qos_profile_t & qos)
{
  if (qos.history == RMW_QOS_POLICY_HISTORY_SYSTEM_DEFAULT)
    qos.history = RMW_QOS_POLICY_HISTORY_KEEP_LAST;
  // rclcpp::SystemDefaultsQoS represents default history as KeepLast with default depth.
  if (qos.history == RMW_QOS_POLICY_HISTORY_KEEP_LAST &&
      qos.depth == RMW_QOS_POLICY_DEPTH_SYSTEM_DEFAULT)
    qos.depth = rmw_qos_profile_default.depth;
  if (qos.reliability == RMW_QOS_POLICY_RELIABILITY_SYSTEM_DEFAULT)
    qos.reliability = RMW_QOS_POLICY_RELIABILITY_RELIABLE;
  if (qos.durability == RMW_QOS_POLICY_DURABILITY_SYSTEM_DEFAULT)
    qos.durability = RMW_QOS_POLICY_DURABILITY_VOLATILE;
  if (qos.liveliness == RMW_QOS_POLICY_LIVELINESS_SYSTEM_DEFAULT)
    qos.liveliness = RMW_QOS_POLICY_LIVELINESS_AUTOMATIC;
}
/// Reject QoS policies the native endpoint cannot honor.
const char * validate_endpoint_qos(const rmw_qos_profile_t & qos, bool rpc)
{
  if (
    (qos.reliability != RMW_QOS_POLICY_RELIABILITY_RELIABLE &&
     qos.reliability != RMW_QOS_POLICY_RELIABILITY_BEST_EFFORT) ||
    (!rpc && !rmw_time_equal(qos.liveliness_lease_duration, RMW_DURATION_UNSPECIFIED) &&
     !rmw_time_equal(qos.liveliness_lease_duration, RMW_DURATION_INFINITE)) ||
    qos.liveliness != RMW_QOS_POLICY_LIVELINESS_AUTOMATIC)
    return "unsupported native endpoint QoS";
  if (
    ((qos.history != RMW_QOS_POLICY_HISTORY_KEEP_LAST || !qos.depth) &&
     (rpc || qos.history != RMW_QOS_POLICY_HISTORY_KEEP_ALL)) ||
    (qos.durability != RMW_QOS_POLICY_DURABILITY_VOLATILE &&
     qos.durability != RMW_QOS_POLICY_DURABILITY_TRANSIENT_LOCAL))
    return "rmw_agnocast endpoint requires supported durability and KeepLast with positive depth";
  return nullptr;
}

TopicMismatch topic_mismatch(const rmw_qos_profile_t & offer, const rmw_qos_profile_t & request)
{
  return {
    offer.reliability == RMW_QOS_POLICY_RELIABILITY_BEST_EFFORT &&
      request.reliability == RMW_QOS_POLICY_RELIABILITY_RELIABLE,
    offer.durability == RMW_QOS_POLICY_DURABILITY_VOLATILE &&
      request.durability == RMW_QOS_POLICY_DURABILITY_TRANSIENT_LOCAL,
    deadline_ns(offer.deadline) > deadline_ns(request.deadline)};
}
}  // namespace rmw_agnocast

using namespace rmw_agnocast;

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
  const auto mismatch = topic_mismatch(publisher, subscription);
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
  if (mismatch.deadline)
    report("offered deadline exceeds requested deadline");
  if (mismatch.reliability) report("best-effort publisher cannot satisfy reliable subscription");
  if (mismatch.durability)
    report("volatile publisher cannot satisfy transient-local subscription");
  return RMW_RET_OK;
}
