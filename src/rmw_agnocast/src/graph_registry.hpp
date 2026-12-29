#pragma once

#include "graph.hpp"

#include <ctime>
#include <vector>

namespace rmw_agnocast
{
/// On-disk metadata shared by processes in this domain.
struct Metadata
{
  char kind{};
  rosidl_type_hash_t hash{};
  uint8_t gid[RMW_GID_STORAGE_SIZE]{};
  rmw_qos_profile_t qos{};
};
struct GraphRecord
{
  Metadata meta;
  timespec modified;
  std::string node, ns, enclave, name, type;
};

/// Keep a stable inventory while caller-provided allocators build ROS outputs.
std::shared_ptr<const std::vector<GraphRecord>> graph_snapshot(const rmw_node_t * node);
}  // namespace rmw_agnocast
