#pragma once

#include <rmw/rmw.h>
#include <rmw/qos_policy_kind.h>
#include <rmw/time.h>

namespace rmw_agnocast
{
/// Convert a QoS duration to nanoseconds, treating zero as an unbounded deadline.
inline int64_t deadline_ns(rmw_time_t time)
{
  auto ns = rmw_time_total_nsec(time);
  return ns ? ns : INT64_MAX;
}

/// Resolve default policies before endpoint creation or public QoS comparison.
void resolve_defaults(rmw_qos_profile_t & qos);
/// Return the reason an endpoint cannot implement a policy, or nullptr.
const char * validate_endpoint_qos(const rmw_qos_profile_t & qos, bool rpc);

/// A graph event reports one policy. Public compatibility reports every mismatch.
struct TopicMismatch
{
  bool reliability, durability, deadline;
  /// Preserve the event priority when several policies disagree.
  rmw_qos_policy_kind_t policy() const
  {
    if (deadline) return RMW_QOS_POLICY_DEADLINE;
    if (durability) return RMW_QOS_POLICY_DURABILITY;
    if (reliability) return RMW_QOS_POLICY_RELIABILITY;
    return RMW_QOS_POLICY_INVALID;
  }
};
TopicMismatch topic_mismatch(const rmw_qos_profile_t & offer, const rmw_qos_profile_t & request);
}  // namespace rmw_agnocast
