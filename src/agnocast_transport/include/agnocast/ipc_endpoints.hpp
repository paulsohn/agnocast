#pragma once

#include "agnocast/ipc_utils.hpp"

#include <sys/ioctl.h>

#include <string_view>

namespace agnocast::ipc
{
// Keep policy, tracing and ownership in the caller. The kernel overwrites
// each request with its result, so callers consume it only on success.
inline int add_publisher(
  ioctl_add_publisher_args & args, const std::string & topic, const std::string & node,
  uint32_t depth, bool transient_local, bool bridge, std::string_view type = {})
{
  args.topic_name = {topic.c_str(), topic.size()};
  args.node_name = {node.c_str(), node.size()};
  args.type_name = {type.data(), type.size()};
  args.qos_depth = depth;
  args.qos_is_transient_local = transient_local;
  args.is_bridge = bridge;
  return ioctl(agnocast_fd, AGNOCAST_ADD_PUBLISHER_CMD, &args);
}

inline int add_subscriber(
  ioctl_add_subscriber_args & args, const std::string & topic, const std::string & node,
  const rmw_qos_profile_t & qos, int fd, bool ignore_local, bool bridge,
  std::string_view type = {}, bool paused = false)
{
  args.topic_name = {topic.c_str(), topic.size()};
  args.node_name = {node.c_str(), node.size()};
  args.type_name = {type.data(), type.size()};
  args.qos_depth = static_cast<uint32_t>(qos.depth);
  args.qos_is_transient_local = qos.durability == RMW_QOS_POLICY_DURABILITY_TRANSIENT_LOCAL;
  args.qos_is_reliable = qos.reliability == RMW_QOS_POLICY_RELIABILITY_RELIABLE;
  args.ignore_local_publications = ignore_local;
  args.is_bridge = bridge;
  args.paused = paused;
  args.is_take_sub = fd < 0;
  args.eventfd = fd;
  return ioctl(agnocast_fd, AGNOCAST_ADD_SUBSCRIBER_CMD, &args);
}

inline int publish(
  ioctl_publish_msg_args & args, const std::string & topic, topic_local_id_t id, uint64_t address)
{
  args.topic_name = {topic.c_str(), topic.size()};
  args.publisher_id = id;
  args.msg_virtual_address = address;
  return ioctl(agnocast_fd, AGNOCAST_PUBLISH_MSG_CMD, &args);
}
}  // namespace agnocast::ipc
