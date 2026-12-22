#pragma once
#include "events.hpp"

#include <memory>
#include <string>
#include <thread>

namespace rmw_agnocast
{
class Lease
{
  int fd = -1;
  std::string path;

public:
  Lease() = default;
  Lease(const Lease &) = delete;
  Lease & operator=(const Lease &) = delete;
  /// Borrow the descriptor until the service heartbeat stops.
  int descriptor() const { return fd; }

  /// Register this entity in the domain's graph directory and hold its lease open.
  void announce(
    const rmw_node_t * node, char kind, const std::string & name = {},
    const std::string & type = {}, const rosidl_type_hash_t * hash = nullptr,
    const rmw_qos_profile_t * qos = nullptr, const rmw_gid_t * gid = nullptr);
  /// Remove this entity's graph record and release its lease descriptor.
  ~Lease();
};
/// Check whether a matching service has a live lease and compatible QoS.
rmw_ret_t live_service_lease(
  const rmw_node_t *, const std::string &, const rosidl_type_hash_t *, const rmw_qos_profile_t &,
  bool *);
/// Count opposite endpoints with matching topic, type and compatible QoS.
rmw_ret_t count_compatible(
  const rmw_node_t *, const std::string &, const std::string &, const rmw_qos_profile_t &,
  bool publisher, size_t *);
/// All nodes in one context observe the same local domain.
std::shared_ptr<GraphCache> make_graph_cache();
struct GraphWatch
{
  int events = -1, stop = -1;
  std::atomic<bool> stopping{false};
  std::thread worker;
  std::mutex mutex;
  std::vector<std::weak_ptr<Event>> listeners;
  /// Watch graph changes and notify the node's graph guard and endpoint events.
  void start(const rmw_node_t * node, rmw_guard_condition_t * guard);
  /// Signal the graph watcher to stop and join it before closing its descriptors.
  ~GraphWatch();
};
}  // namespace rmw_agnocast
