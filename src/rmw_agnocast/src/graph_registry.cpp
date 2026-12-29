#include "graph_registry.hpp"

#include <fcntl.h>
#include <poll.h>
#include <rcutils/logging_macros.h>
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

}  // namespace

std::shared_ptr<const std::vector<GraphRecord>> rmw_agnocast::graph_snapshot(const rmw_node_t * node)
{
  auto & cache = *state(node->context)->graph_cache;
  auto lock = lock_inventory(cache, node);
  if (!cache.view) {
    auto view = std::make_shared<std::vector<GraphRecord>>();
    view->reserve(cache.records.size());
    for (const auto & [filename, record] : cache.records) view->push_back(record);
    cache.view = std::move(view);
  }
  return cache.view;
}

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
