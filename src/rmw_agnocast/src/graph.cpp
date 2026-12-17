#include "graph.hpp"

#include <fcntl.h>
#include <poll.h>
#include <rcutils/logging_macros.h>
#include <rcutils/strdup.h>
#include <rmw/get_node_info_and_types.h>
#include <rmw/get_service_endpoint_info.h>
#include <rmw/get_service_names_and_types.h>
#include <rmw/get_topic_endpoint_info.h>
#include <rmw/get_topic_names_and_types.h>
#include <rmw/validate_full_topic_name.h>
#include <rmw/validate_namespace.h>
#include <rmw/validate_node_name.h>
#include <sys/eventfd.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstring>
#include <filesystem>
#include <iomanip>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <vector>

namespace rmw_agnocast
{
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
struct GraphCache
{
  std::mutex mutex;
  int events = -1;
  bool initialized = false;
  std::map<std::string, GraphRecord> records;
  std::shared_ptr<const std::vector<GraphRecord>> view;
  std::map<std::string, std::set<std::string>> endpoints;
  ~GraphCache();
};

std::shared_ptr<GraphCache> make_graph_cache()
{
  return std::make_shared<GraphCache>();
}
}  // namespace rmw_agnocast

namespace
{
using namespace rmw_agnocast;
namespace fs = std::filesystem;
/// Locate the native graph directory for the node's domain.
std::string directory(const rmw_node_t * node)
{
  struct stat ns{};
  if (stat("/proc/self/ns/ipc", &ns)) throw std::runtime_error("cannot identify IPC namespace");
  return "/dev/shm/rmw_agnocast_graph_v1_" + std::to_string(geteuid()) + "_" +
         std::to_string(ns.st_ino) + "_" + std::to_string(node->context->actual_domain_id);
}
/// A lease is visible only while its owner holds the file lock.
std::optional<GraphRecord> read_record(const fs::path & path)
{
  int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
  if (fd < 0) {
    if (errno == ENOENT) return std::nullopt;
    throw std::system_error(errno, std::generic_category(), "cannot open native graph record");
  }
  struct stat st{};
  if (
    fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < static_cast<off_t>(sizeof(Metadata)) ||
    st.st_size > 65536) {
    close(fd);
    return std::nullopt;
  }
  if (!flock(fd, LOCK_EX | LOCK_NB)) {
    unlink(path.c_str());
    close(fd);
    return std::nullopt;
  }
  if (errno != EWOULDBLOCK) {
    close(fd);
    throw std::runtime_error("cannot inspect graph lease");
  }
  std::string bytes;
  try {
    bytes.resize(st.st_size);
  } catch (...) {
    close(fd);
    throw;
  }
  auto n = pread(fd, bytes.data(), bytes.size(), 0);
  close(fd);
  if (n != st.st_size) return std::nullopt;
  GraphRecord r;
  r.modified = st.st_mtim;
  std::memcpy(&r.meta, bytes.data(), sizeof(Metadata));
  std::istringstream fields(bytes.substr(sizeof(Metadata)));
  if (
    fields >> std::quoted(r.node) >> std::quoted(r.ns) >> std::quoted(r.enclave) >>
    std::quoted(r.name) >> std::quoted(r.type))
    return r;
  return std::nullopt;
}

void refresh_record(GraphCache & graph, const fs::path & dir, const std::string & filename)
{
  auto old = graph.records.find(filename);
  if (old != graph.records.end()) {
    auto topic = graph.endpoints.find(old->second.name);
    if (topic != graph.endpoints.end()) {
      topic->second.erase(filename);
      if (topic->second.empty()) graph.endpoints.erase(topic);
    }
    graph.records.erase(old);
  }
  if (auto record = read_record(dir / filename)) {
    if (record->meta.kind == 'P' || record->meta.kind == 'S')
      graph.endpoints[record->name].insert(filename);
    graph.records.emplace(filename, std::move(*record));
  }
}

/// Consume the context's own notification queue under the cache lock. Register
/// before scanning so changes concurrent with the initial scan remain queued.
void refresh(GraphCache & graph, const rmw_node_t * node)
{
  const auto dir = directory(node);
  if (graph.events < 0) {
    graph.events = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (
      graph.events >= 0 &&
      inotify_add_watch(
        graph.events, dir.c_str(),
        IN_MOVED_TO | IN_DELETE | IN_CLOSE_WRITE | IN_MOVE_SELF | IN_DELETE_SELF) < 0) {
      close(graph.events);
      graph.events = -1;
    }
    graph.initialized = false;
  }
  // A dead owner closes its writable lease even when the named file survives.
  // Recheck that file's lock, coalescing multiple notices for the same name.
  std::set<std::string> changed;
  alignas(inotify_event) char buffer[8192];
  while (graph.events >= 0) {
    auto n = read(graph.events, buffer, sizeof(buffer));
    if (n < 0 && errno == EINTR) continue;
    if (n < 0 && errno == EAGAIN) break;
    bool lost = n <= 0;
    for (ssize_t i = 0; i < n;) {
      const auto * e = reinterpret_cast<const inotify_event *>(buffer + i);
      if (e->mask & IN_Q_OVERFLOW) graph.initialized = false;
      lost |= (e->mask & (IN_IGNORED | IN_DELETE_SELF | IN_MOVE_SELF)) != 0;
      if (graph.initialized && e->len && fs::path(e->name).extension() == ".live")
        changed.emplace(e->name);
      i += sizeof(*e) + e->len;
    }
    if (lost) {
      close(graph.events);
      graph.events = -1;
      graph.initialized = false;
    }
  }
  if (!graph.initialized || !changed.empty()) graph.view.reset();
  if (graph.initialized) {
    for (const auto & name : changed) refresh_record(graph, dir, name);
  } else {
    graph.records.clear();
    graph.endpoints.clear();
    for (const auto & file : fs::directory_iterator(dir)) {
      if (file.path().extension() == ".live")
        refresh_record(graph, dir, file.path().filename().string());
    }
    graph.initialized = graph.events >= 0;
  }
}

std::unique_lock<std::mutex> lock_inventory(GraphCache & cache, const rmw_node_t * node)
{
  std::unique_lock lock(cache.mutex);
  try {
    refresh(cache, node);
  } catch (...) {
    cache.initialized = false;
    throw;
  }
  return lock;
}

/// Run a graph query against the node's inventory and translate failures into RMW errors.
template <class F>
rmw_ret_t inspect(const rmw_node_t * node, F f)
{
  if (!node) return RMW_RET_INVALID_ARGUMENT;
  if (node->implementation_identifier != id) return RMW_RET_INCORRECT_RMW_IMPLEMENTATION;
  try {
    auto & cache = *state(node->context)->graph_cache;
    auto lock = lock_inventory(cache, node);
    if (!cache.view) {
      auto view = std::make_shared<std::vector<GraphRecord>>();
      view->reserve(cache.records.size());
      for (const auto & [filename, record] : cache.records) view->push_back(record);
      cache.view = std::move(view);
    }
    auto view = cache.view;
    // Caller-supplied RMW allocators run outside the inventory lock.
    lock.unlock();
    return f(*view);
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
void rmw_agnocast::Lease::announce(
  const rmw_node_t * node, char kind, const std::string & name, const std::string & type,
  const rosidl_type_hash_t * hash, const rmw_qos_profile_t * qos, const rmw_gid_t * gid)
{
  auto dir = directory(node);
  if (mkdir(dir.c_str(), 0700) && errno != EEXIST)
    throw std::runtime_error("cannot create graph directory");
  struct stat st{};
  if (
    lstat(dir.c_str(), &st) || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() ||
    (st.st_mode & 0077))
    throw std::runtime_error("unsafe graph directory permissions");
  Metadata m{};
  m.kind = kind;
  if (hash) m.hash = *hash;
  if (qos) m.qos = *qos;
  if (gid)
    std::memcpy(m.gid, gid->data, sizeof(m.gid));
  else if (getrandom(m.gid, sizeof(m.gid), 0) != sizeof(m.gid))
    throw std::runtime_error("cannot generate endpoint id");
  std::ostringstream fields;
  fields << std::quoted(node->name) << ' ' << std::quoted(node->namespace_) << ' '
         << std::quoted(node->context->options.enclave) << ' ' << std::quoted(name) << ' '
         << std::quoted(type);
  auto bytes = std::string(reinterpret_cast<char *>(&m), sizeof(m)) + fields.str();
  path = dir + "/entity-XXXXXX";
  fd = mkostemp(path.data(), O_CLOEXEC);
  if (fd < 0) {
    path.clear();
    throw std::runtime_error("cannot create graph lease");
  }
  if (
    flock(fd, LOCK_EX) ||
    write(fd, bytes.data(), bytes.size()) != static_cast<ssize_t>(bytes.size()))
    throw std::runtime_error("cannot write graph lease");
  auto dest = path + ".live";
  if (rename(path.c_str(), dest.c_str())) throw std::runtime_error("cannot publish graph record");
  path.swap(dest);
}
rmw_agnocast::Lease::~Lease()
{
  if (fd >= 0) {
    unlink(path.c_str());
    close(fd);
  }
}
void rmw_agnocast::GraphWatch::start(const rmw_node_t * node, rmw_guard_condition_t * guard)
{
  events = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
  stop = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  if (
    events < 0 || stop < 0 ||
    inotify_add_watch(events, directory(node).c_str(), IN_MOVED_TO | IN_DELETE | IN_CLOSE_WRITE) <
      0)
    throw std::runtime_error("cannot watch local graph");
  worker = std::thread([this, guard, node] {
    pollfd fds[] = {{events, POLLIN, 0}, {stop, POLLIN, 0}};
    char buf[4096];
    int retry_ms = -1;
    while (true) {
      int ret = poll(fds, 2, retry_ms);
      if (ret < 0 && errno == EINTR) continue;
      if (ret < 0 || stopping) return;
      if (fds[1].revents) {
        eventfd_t value;
        eventfd_read(stop, &value);
      }
      // Leave changes that arrive during the snapshot queued for the next iteration.
      const bool graph_changed = read(events, buf, sizeof(buf)) > 0;
      const int previous_retry = retry_ms;
      retry_ms = -1;
      try {
        std::vector<std::shared_ptr<Event>> live;
        {
          std::lock_guard lock(mutex);
          for (auto it = listeners.begin(); it != listeners.end();) {
            if (auto e = it->lock()) {
              live.push_back(std::move(e));
              ++it;
            } else
              it = listeners.erase(it);
          }
        }
        if (!live.empty()) {
          auto snapshot_start = std::chrono::steady_clock::now();
          std::map<std::string, std::vector<Peer>> peers;
          {
            auto & cache = *state(node->context)->graph_cache;
            std::unique_lock<std::mutex> lock;
            try {
              lock = lock_inventory(cache, node);
            } catch (const std::system_error & e) {
              // The watch event was consumed. Recheck the inventory even
              // if the graph stays idle after descriptor capacity returns.
              if (e.code() != std::errc::too_many_files_open &&
                  e.code() != std::errc::too_many_files_open_in_system)
                throw;
              retry_ms = previous_retry < 0 ? 50 : std::min(1000, previous_retry * 2);
              if (previous_retry < 0) throw;
              if (graph_changed) (void)rmw_trigger_guard_condition(guard);
              continue;
            }
            for (const auto & e : live) {
              auto [topic, inserted] = peers.try_emplace(e->name);
              if (!inserted) continue;
              auto ids = cache.endpoints.find(e->name);
              if (ids == cache.endpoints.end()) continue;
              for (const auto & filename : ids->second) {
                const auto & r = cache.records.at(filename);
                topic->second.push_back(
                  {r.name, r.type,
                   std::string(reinterpret_cast<const char *>(r.meta.gid), sizeof(r.meta.gid)),
                   r.meta.kind, r.meta.qos});
              }
            }
          }
          for (auto & e : live) e->update(peers.at(e->name), snapshot_start);
        }
      } catch (const std::exception & e) {
        RCUTILS_LOG_ERROR_NAMED("Agnocast", "graph update failed: %s", e.what());
      }
      if (graph_changed) (void)rmw_trigger_guard_condition(guard);
    }
  });
}
rmw_agnocast::GraphWatch::~GraphWatch()
{
  if (worker.joinable()) {
    stopping = true;
    eventfd_write(stop, 1);
    worker.join();
  }
  if (events >= 0) close(events);
  if (stop >= 0) close(stop);
}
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

rmw_agnocast::GraphCache::~GraphCache()
{
  if (events >= 0) close(events);
}

rmw_ret_t rmw_agnocast::live_service_lease(
  const rmw_node_t * node, const std::string & name, const rosidl_type_hash_t * hash,
  const rmw_qos_profile_t & qos, bool * available)
{
  *available = false;
  try {
    auto & cache = *state(node->context)->graph_cache;
    auto lock = lock_inventory(cache, node);
    for (const auto & [filename, row] : cache.records) {
      if (
        row.meta.kind != 'V' || row.name != name || row.meta.hash.version != hash->version ||
        std::memcmp(row.meta.hash.value, hash->value, sizeof(hash->value)) ||
        row.meta.qos.avoid_ros_namespace_conventions != qos.avoid_ros_namespace_conventions ||
        row.meta.qos.reliability != qos.reliability || row.meta.qos.durability != qos.durability ||
        deadline_ns(row.meta.qos.deadline) != deadline_ns(qos.deadline) ||
        deadline_ns(row.meta.qos.liveliness_lease_duration) !=
          deadline_ns(qos.liveliness_lease_duration))
        continue;
      // A service renews its lease with futimens without replacing the record.
      auto current = read_record(fs::path(directory(node)) / filename);
      if (!current) continue;
      // A heartbeat can advance the timestamp during the read.
      timespec now;
      if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return RMW_RET_ERROR;
      auto age = std::chrono::seconds(now.tv_sec - current->modified.tv_sec) +
                 std::chrono::nanoseconds(now.tv_nsec - current->modified.tv_nsec);
      if (age.count() >= 0 && age.count() <= deadline_ns(qos.liveliness_lease_duration)) {
        *available = true;
        break;
      }
    }
    return RMW_RET_OK;
  } catch (const std::exception & e) {
    RMW_SET_ERROR_MSG(e.what());
    return RMW_RET_ERROR;
  }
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
