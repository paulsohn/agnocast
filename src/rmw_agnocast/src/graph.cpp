#include "graph_registry.hpp"

#include <rcutils/strdup.h>
#include <rmw/get_node_info_and_types.h>
#include <rmw/get_service_endpoint_info.h>
#include <rmw/get_service_names_and_types.h>
#include <rmw/get_topic_endpoint_info.h>
#include <rmw/get_topic_names_and_types.h>
#include <rmw/validate_full_topic_name.h>
#include <rmw/validate_namespace.h>
#include <rmw/validate_node_name.h>

#include <cstring>
#include <map>
#include <set>
#include <type_traits>

namespace
{
using namespace rmw_agnocast;

/// Run a graph query against the node's inventory and translate failures into RMW errors.
template <class F>
rmw_ret_t inspect(const rmw_node_t * node, F f)
{
  if (!node) return RMW_RET_INVALID_ARGUMENT;
  if (node->implementation_identifier != id) return RMW_RET_INCORRECT_RMW_IMPLEMENTATION;
  try {
    return f(*graph_snapshot(node));
  } catch (const std::bad_alloc &) {
    return RMW_RET_BAD_ALLOC;
  } catch (const std::exception & e) {
    RMW_SET_ERROR_MSG(e.what());
    return RMW_RET_ERROR;
  }
}
/// Copy the string list into an RMW caller's initially empty output array.
rmw_ret_t strings(
  const std::vector<std::string> & values, rcutils_allocator_t * a, rcutils_string_array_t * out)
{
  if (!a || !out || out->data || out->size) return RMW_RET_INVALID_ARGUMENT;
  auto ret = rcutils_string_array_init(out, values.size(), a);
  if (ret != RCUTILS_RET_OK) return RMW_RET_BAD_ALLOC;
  for (size_t i = 0; i < values.size(); ++i)
    if (!(out->data[i] = rcutils_strdup(values[i].c_str(), *a))) {
      (void)rcutils_string_array_fini(out);
      return RMW_RET_BAD_ALLOC;
    }
  return RMW_RET_OK;
}
/// Collect matching names and types into allocator-owned result arrays.
rmw_ret_t names(
  const rmw_node_t * n, rcutils_allocator_t * a, const char * node, const char * ns,
  const char * kinds, rmw_names_and_types_t * out)
{
  if (
    !a || !rcutils_allocator_is_valid(a) || !out ||
    rmw_names_and_types_check_zero(out) != RMW_RET_OK)
    return RMW_RET_INVALID_ARGUMENT;
  if (node) {
    int result = 0;
    if (
      !ns || rmw_validate_node_name(node, &result, nullptr) != RMW_RET_OK ||
      result != RMW_NODE_NAME_VALID || rmw_validate_namespace(ns, &result, nullptr) != RMW_RET_OK ||
      result != RMW_NAMESPACE_VALID)
      return RMW_RET_INVALID_ARGUMENT;
  }
  return inspect(n, [&](const auto & rows) -> rmw_ret_t {
    std::map<std::string, std::set<std::string>> result;
    bool found = !node;
    for (auto & r : rows) {
      if (node && (r.node != node || r.ns != ns)) continue;
      found |= r.meta.kind == 'N';
      if (std::strchr(kinds, r.meta.kind)) result[r.name].insert(r.type);
    }
    if (!found) return RMW_RET_NODE_NAME_NON_EXISTENT;
    auto ret = rmw_names_and_types_init(out, result.size(), a);
    if (ret != RMW_RET_OK) return ret;
    size_t i = 0;
    for (const auto & entry : result) {
      out->names.data[i] = rcutils_strdup(entry.first.c_str(), *a);
      ret = out->names.data[i]
              ? strings({entry.second.begin(), entry.second.end()}, a, &out->types[i])
              : RMW_RET_BAD_ALLOC;
      if (ret != RMW_RET_OK) {
        (void)rmw_names_and_types_fini(out);
        return ret;
      }
      ++i;
    }
    return RMW_RET_OK;
  });
}
/// Count graph records of the requested entity kind and name.
rmw_ret_t count(const rmw_node_t * node, const char * name, char kind, size_t * out)
{
  int valid = 0;
  if (
    !name || !out || rmw_validate_full_topic_name(name, &valid, nullptr) != RMW_RET_OK ||
    valid != RMW_TOPIC_VALID)
    return RMW_RET_INVALID_ARGUMENT;
  return inspect(node, [&](const auto & rows) {
    *out = 0;
    for (auto & r : rows)
      if (r.meta.kind == kind && r.name == name && !r.meta.qos.avoid_ros_namespace_conventions)
        ++*out;
    return RMW_RET_OK;
  });
}
/// Collect node names, namespaces and optional enclave names from the graph.
rmw_ret_t nodes(
  const rmw_node_t * node, rcutils_string_array_t * names, rcutils_string_array_t * namespaces,
  rcutils_string_array_t * enclaves)
{
  if (!names || !namespaces) return RMW_RET_INVALID_ARGUMENT;
  return inspect(node, [&](const auto & rows) -> rmw_ret_t {
    auto alloc = rcutils_get_default_allocator();
    std::vector<std::string> n, s, e;
    for (auto & r : rows)
      if (r.meta.kind == 'N') {
        n.push_back(r.node);
        s.push_back(r.ns);
        e.push_back(r.enclave);
      }
    auto ret = strings(n, &alloc, names);
    if (ret != RMW_RET_OK) return ret;
    ret = strings(s, &alloc, namespaces);
    if (ret != RMW_RET_OK) {
      (void)rcutils_string_array_fini(names);
      return ret;
    }
    if (enclaves && (ret = strings(e, &alloc, enclaves)) != RMW_RET_OK) {
      (void)rcutils_string_array_fini(names);
      (void)rcutils_string_array_fini(namespaces);
    }
    return ret;
  });
}
}  // namespace

/// Return all topic names and types for which a given remote node has subscriptions.
rmw_ret_t rmw_get_subscriber_names_and_types_by_node(
  const rmw_node_t * node, rcutils_allocator_t * allocator, const char * node_name,
  const char * node_namespace, bool no_demangle, rmw_names_and_types_t * topic_names_and_types)
{
  return (!node_name || !node_namespace)
           ? RMW_RET_INVALID_ARGUMENT
           : names(node, allocator, node_name, node_namespace, "S", topic_names_and_types);
}
/// Return all topic names and types for which a given remote node has publishers.
rmw_ret_t rmw_get_publisher_names_and_types_by_node(
  const rmw_node_t * node, rcutils_allocator_t * allocator, const char * node_name,
  const char * node_namespace, bool no_demangle, rmw_names_and_types_t * topic_names_and_types)
{
  return (!node_name || !node_namespace)
           ? RMW_RET_INVALID_ARGUMENT
           : names(node, allocator, node_name, node_namespace, "P", topic_names_and_types);
}
/// Return all service names and types for which a given remote node has servers.
rmw_ret_t rmw_get_service_names_and_types_by_node(
  const rmw_node_t * node, rcutils_allocator_t * allocator, const char * node_name,
  const char * node_namespace, rmw_names_and_types_t * service_names_and_types)
{
  return (!node_name || !node_namespace)
           ? RMW_RET_INVALID_ARGUMENT
           : names(node, allocator, node_name, node_namespace, "V", service_names_and_types);
}
/// Return all service names and types for which a given remote node has clients.
rmw_ret_t rmw_get_client_names_and_types_by_node(
  const rmw_node_t * node, rcutils_allocator_t * allocator, const char * node_name,
  const char * node_namespace, rmw_names_and_types_t * service_names_and_types)
{
  return (!node_name || !node_namespace)
           ? RMW_RET_INVALID_ARGUMENT
           : names(node, allocator, node_name, node_namespace, "C", service_names_and_types);
}
/// Return all service names and types in the ROS graph.
rmw_ret_t rmw_get_service_names_and_types(
  const rmw_node_t * node, rcutils_allocator_t * allocator,
  rmw_names_and_types_t * service_names_and_types)
{
  return names(node, allocator, nullptr, nullptr, "VC", service_names_and_types);
}
/// Return all topic names and types in the ROS graph.
rmw_ret_t rmw_get_topic_names_and_types(
  const rmw_node_t * node, rcutils_allocator_t * allocator, bool no_demangle,
  rmw_names_and_types_t * topic_names_and_types)
{
  return names(node, allocator, nullptr, nullptr, "PS", topic_names_and_types);
}
/// Return the name and namespace of all nodes in the ROS graph.
rmw_ret_t rmw_get_node_names(
  const rmw_node_t * node, rcutils_string_array_t * node_names,
  rcutils_string_array_t * node_namespaces)
{
  return nodes(node, node_names, node_namespaces, nullptr);
}
/// List the node names, namespaces and enclave strings in the local graph.
rmw_ret_t rmw_get_node_names_with_enclaves(
  const rmw_node_t * node, rcutils_string_array_t * node_names,
  rcutils_string_array_t * node_namespaces, rcutils_string_array_t * enclaves)
{
  if (!enclaves) return RMW_RET_INVALID_ARGUMENT;
  return nodes(node, node_names, node_namespaces, enclaves);
}
/// Count the number of known publishers matching a topic name.
rmw_ret_t rmw_count_publishers(const rmw_node_t * node, const char * topic_name, size_t * count)
{
  return ::count(node, topic_name, 'P', count);
}
/// Count the number of known subscribers matching a topic name.
rmw_ret_t rmw_count_subscribers(const rmw_node_t * node, const char * topic_name, size_t * count)
{
  return ::count(node, topic_name, 'S', count);
}
/// Count the number of known clients matching a service name.
rmw_ret_t rmw_count_clients(const rmw_node_t * node, const char * service_name, size_t * count)
{
  return ::count(node, service_name, 'C', count);
}
/// Count the number of known servers matching a service name.
rmw_ret_t rmw_count_services(const rmw_node_t * node, const char * service_name, size_t * count)
{
  return ::count(node, service_name, 'V', count);
}
namespace
{
/// Populate RMW endpoint information from matching graph records.
template <class Array>
rmw_ret_t endpoint_info(
  const rmw_node_t * node, rcutils_allocator_t * allocator, const char * name, char kind,
  bool no_mangle, Array * out)
{
  if (!name || !out || !allocator || !rcutils_allocator_is_valid(allocator))
    return RMW_RET_INVALID_ARGUMENT;
  constexpr bool service = std::is_same_v<Array, rmw_service_endpoint_info_array_t>;
  if constexpr (service) {
    if (rmw_service_endpoint_info_array_check_zero(out) != RMW_RET_OK)
      return RMW_RET_INVALID_ARGUMENT;
  } else if (rmw_topic_endpoint_info_array_check_zero(out) != RMW_RET_OK)
    return RMW_RET_INVALID_ARGUMENT;
  return inspect(node, [&](const auto & rows) -> rmw_ret_t {
    size_t n = 0;
    for (auto & row : rows)
      if (
        row.meta.kind == kind && row.name == name &&
        row.meta.qos.avoid_ros_namespace_conventions == no_mangle)
        ++n;
    rmw_ret_t ret;
    if constexpr (service)
      ret = rmw_service_endpoint_info_array_init_with_size(out, n, allocator);
    else
      ret = rmw_topic_endpoint_info_array_init_with_size(out, n, allocator);
    if (ret != RMW_RET_OK) return ret;
    size_t i = 0;
    for (auto & row : rows) {
      if (
        row.meta.kind != kind || row.name != name ||
        row.meta.qos.avoid_ros_namespace_conventions != no_mangle)
        continue;
      auto & entry = out->info_array[i++];
      entry.node_name = rcutils_strdup(row.node.c_str(), *allocator);
      entry.node_namespace = rcutils_strdup(row.ns.c_str(), *allocator);
      if (!entry.node_name || !entry.node_namespace) {
        ret = RMW_RET_BAD_ALLOC;
        break;
      }
      if constexpr (service) {
        entry.service_type = rcutils_strdup(row.type.c_str(), *allocator);
        if (!entry.service_type) {
          ret = RMW_RET_BAD_ALLOC;
          break;
        }
        entry.service_type_hash = row.meta.hash;
        entry.endpoint_type = kind == 'V' ? RMW_ENDPOINT_SERVER : RMW_ENDPOINT_CLIENT;
        entry.endpoint_count = 1;
        ret = rmw_service_endpoint_info_set_gids(
          &entry, row.meta.gid, 1, sizeof(row.meta.gid), allocator);
        if (ret != RMW_RET_OK) break;
        ret = rmw_service_endpoint_info_set_qos_profiles(&entry, &row.meta.qos, 1, allocator);
        if (ret != RMW_RET_OK) break;
      } else {
        entry.topic_type = rcutils_strdup(row.type.c_str(), *allocator);
        if (!entry.topic_type) {
          ret = RMW_RET_BAD_ALLOC;
          break;
        }
        entry.topic_type_hash = row.meta.hash;
        entry.qos_profile = row.meta.qos;
        entry.endpoint_type = kind == 'P' ? RMW_ENDPOINT_PUBLISHER : RMW_ENDPOINT_SUBSCRIPTION;
        std::memcpy(entry.endpoint_gid, row.meta.gid, sizeof(entry.endpoint_gid));
      }
    }
    if (ret != RMW_RET_OK) {
      if constexpr (service)
        (void)rmw_service_endpoint_info_array_fini(out, allocator);
      else
        (void)rmw_topic_endpoint_info_array_fini(out, allocator);
    }
    return ret;
  });
}
}  // namespace
/// Retrieve endpoint information for each known client of a given service.
rmw_ret_t rmw_get_clients_info_by_service(
  const rmw_node_t * node, rcutils_allocator_t * allocator, const char * service_name,
  bool no_mangle, rmw_service_endpoint_info_array_t * clients_info)
{
  return endpoint_info(node, allocator, service_name, 'C', no_mangle, clients_info);
}
/// Collect endpoint information for servers advertising the service name.
rmw_ret_t rmw_get_servers_info_by_service(
  const rmw_node_t * node, rcutils_allocator_t * allocator, const char * service_name,
  bool no_mangle, rmw_service_endpoint_info_array_t * servers_info)
{
  return endpoint_info(node, allocator, service_name, 'V', no_mangle, servers_info);
}
/// Retrieve endpoint information for each known publisher of a given topic.
rmw_ret_t rmw_get_publishers_info_by_topic(
  const rmw_node_t * node, rcutils_allocator_t * allocator, const char * topic_name, bool no_mangle,
  rmw_topic_endpoint_info_array_t * publishers_info)
{
  return endpoint_info(node, allocator, topic_name, 'P', no_mangle, publishers_info);
}
/// Retrieve endpoint information for each known subscription of a given topic.
rmw_ret_t rmw_get_subscriptions_info_by_topic(
  const rmw_node_t * node, rcutils_allocator_t * allocator, const char * topic_name, bool no_mangle,
  rmw_topic_endpoint_info_array_t * subscriptions_info)
{
  return endpoint_info(node, allocator, topic_name, 'S', no_mangle, subscriptions_info);
}

rmw_ret_t rmw_agnocast::count_compatible(
  const rmw_node_t * node, const std::string & topic, const std::string & type,
  const rmw_qos_profile_t & qos, bool publisher, size_t * count)
{
  if (!node || !count) return RMW_RET_INVALID_ARGUMENT;
  if (node->implementation_identifier != id) return RMW_RET_INCORRECT_RMW_IMPLEMENTATION;
  return inspect(node, [&](const auto & rows) -> rmw_ret_t {
    *count = 0;
    for (const auto & row : rows) {
      if (
        row.name != topic || row.type != type || row.meta.kind != (publisher ? 'S' : 'P') ||
        row.meta.qos.avoid_ros_namespace_conventions != qos.avoid_ros_namespace_conventions)
        continue;
      rmw_qos_compatibility_type_t compatible;
      auto ret = rmw_qos_profile_check_compatible(
        publisher ? qos : row.meta.qos, publisher ? row.meta.qos : qos, &compatible, nullptr, 0);
      if (ret != RMW_RET_OK) return ret;
      if (compatible == RMW_QOS_COMPATIBILITY_OK) ++*count;
    }
    return RMW_RET_OK;
  });
}
