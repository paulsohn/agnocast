#include "agnocast/agnocast.hpp"

#include "agnocast/agnocast_ioctl.hpp"
#include "agnocast/ipc_daemon.hpp"
#include "agnocast/bridge/agnocast_bridge_manager.hpp"

#include <ament_index_cpp/get_package_prefix.hpp>

#include <dlfcn.h>
#include <strings.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <span>
#include <string_view>

namespace agnocast
{
// Initializes the child allocator for bridge functionality.
// Note: This function must only be called in a forked child process before TLSF initialization.
// Calling it after initialization will result in double initialization.
void initialize_bridge_allocator(void * mempool_ptr, size_t mempool_size)
{
  void * handle = dlopen(nullptr, RTLD_NOW);
  if (handle == nullptr) {
    const char * err_msg = dlerror();
    throw std::runtime_error(
      std::string("dlopen failed: ") + (err_msg != nullptr ? err_msg : "Unknown"));
  }

  using InitFunc = bool (*)(void *, size_t);
  auto init_func = reinterpret_cast<InitFunc>(dlsym(handle, "init_child_allocator"));

  const char * dlsym_error = dlerror();
  if ((dlsym_error != nullptr) || (init_func == nullptr)) {
    dlclose(handle);
    throw std::runtime_error(
      std::string("dlsym 'init_child_allocator' failed: ") +
      (dlsym_error != nullptr ? dlsym_error : "Symbol is null"));
  }

  bool success = init_func(mempool_ptr, mempool_size);

  if (!success) {
    throw std::runtime_error("init_child_allocator returned false.");
  }
}

initialize_agnocast_result acquire_agnocast_resources_for_bridge()
{
  union ioctl_add_process_args add_process_args = {};
  add_process_args.role = PROCESS_ROLE_BRIDGE_MANAGER;
  add_process_args.domain_id = get_ros_domain_id();
  if (ioctl(agnocast_fd, AGNOCAST_ADD_PROCESS_CMD, &add_process_args) < 0) {
    throw std::runtime_error(std::string("AGNOCAST_ADD_PROCESS_CMD failed: ") + strerror(errno));
  }

  if (add_process_args.ret_bridge_daemon_exist) {
    close(agnocast_fd);
    exit(EXIT_SUCCESS);
  }

  void * mempool_ptr =
    map_writable_area(getpid(), add_process_args.ret_addr, add_process_args.ret_shm_size);

  if (mempool_ptr == nullptr) {
    throw std::runtime_error("map_writable_area failed.");
  }

  return {
    mempool_ptr,
    add_process_args.ret_shm_size,
  };
}

// Each A2R bridge opens an eventfd and an epoll fd, so subscribing to many topics at once (e.g.
// `ros2 bag record`) can exceed the default soft limit of 1024. Raising it to the hard limit needs
// no privilege. Fds above 1023 must not be passed to select(): CycloneDDS selects on its UDP
// sockets, but opens them with the bridge node before any bridge exists, unlike its TCP transport.
void raise_nofile_soft_limit_to_hard()
{
  struct rlimit rl = {};
  if (getrlimit(RLIMIT_NOFILE, &rl) != 0) {
    RCLCPP_WARN(logger, "getrlimit(RLIMIT_NOFILE) failed: %s", strerror(errno));
    return;
  }
  if (rl.rlim_cur >= rl.rlim_max) {
    return;
  }
  const rlim_t old_soft = rl.rlim_cur;
  rl.rlim_cur = rl.rlim_max;
  if (setrlimit(RLIMIT_NOFILE, &rl) != 0) {
    RCLCPP_WARN(logger, "setrlimit(RLIMIT_NOFILE) failed: %s", strerror(errno));
    return;
  }
  RCLCPP_INFO(
    logger, "Raised RLIMIT_NOFILE soft limit of the bridge manager from %llu to %llu",
    static_cast<unsigned long long>(old_soft), static_cast<unsigned long long>(rl.rlim_cur));
}

void poll_for_bridge_manager()
{
  try {
    const auto resources = acquire_agnocast_resources_for_bridge();
    raise_nofile_soft_limit_to_hard();
    initialize_bridge_allocator(resources.mempool_ptr, resources.mempool_size);
    BridgeManager manager;
    manager.run();
  } catch (const std::exception & e) {
    RCLCPP_ERROR(logger, "BridgeManager crashed: %s", e.what());
    exit(EXIT_FAILURE);
  }
  exit(0);
}

// For the forked child, which by convention here sticks to async-signal-safe calls: no
// RCLCPP_ERROR, no strerror().
void write_stderr_with_errno(const std::string_view msg, const int err)
{
  constexpr size_t buf_size = 256;
  std::array<char, buf_size> buf = {};
  const int len = snprintf(
    buf.data(), buf.size(), "%.*s (errno=%d)\n", static_cast<int>(msg.size()), msg.data(), err);
  if (len > 0) {
    const ssize_t written =
      write(STDERR_FILENO, buf.data(), std::min(static_cast<size_t>(len), buf.size() - 1));
    static_cast<void>(written);
  }
}

constexpr const char * DISCOVERY_AGENT_PACKAGE = "ros2agnocast_discovery_agent";
constexpr const char * DISCOVERY_AGENT_EXECUTABLE = "agnocast_discovery_agent";

std::string resolve_discovery_agent_path()
{
  std::string candidate;
  try {
    candidate = ament_index_cpp::get_package_prefix(DISCOVERY_AGENT_PACKAGE) + "/lib/" +
                DISCOVERY_AGENT_PACKAGE + "/" + DISCOVERY_AGENT_EXECUTABLE;
  } catch (const std::exception &) {
    // AMENT_PREFIX_PATH unset or empty, or the package is not indexed.
    return "";
  }
  // R_OK too: the agent is a shebang script, so the interpreter has to read it.
  return access(candidate.c_str(), R_OK | X_OK) == 0 ? candidate : "";
}

enum class claim_result { won, lost, failed };

claim_result claim_discovery_agent(const uint32_t domain_id)
{
  struct ioctl_add_discovery_agent_args args = {};
  args.domain_id = domain_id;
  if (ioctl(agnocast_fd, AGNOCAST_ADD_DISCOVERY_AGENT_CMD, &args) < 0) {
    write_stderr_with_errno(
      "[ERROR] [Agnocast] Failed to claim the discovery agent singleton", errno);
    return claim_result::failed;
  }
  return args.ret_owned_by_caller ? claim_result::won : claim_result::lost;
}

// Not `ros2 run`, which would Popen the agent as a grandchild under a different PID than the one
// that claimed the singleton. exec preserves the pid, so the agent's own claim hits the kmod's
// idempotent path and wins.
[[noreturn]] void exec_discovery_agent(const char * agent_path)
{
  // const_cast is safe: execv does not modify argv.
  // NOLINTBEGIN(cppcoreguidelines-pro-type-const-cast)
  std::array<char *, 3> argv = {
    const_cast<char *>(agent_path), const_cast<char *>("--exit-when-idle"), nullptr};
  // NOLINTEND(cppcoreguidelines-pro-type-const-cast)
  execv(agent_path, argv.data());
  // The kmod releases the claim on process exit, so the slot is not leaked.
  write_stderr_with_errno("[ERROR] [Agnocast] Failed to exec the discovery agent", errno);
  _exit(EXIT_FAILURE);
}

bool discovery_agent_auto_fork_disabled()
{
  const char * v = getenv("AGNOCAST_NO_DISCOVERY_AGENT");
  return v != nullptr &&
         (strcmp(v, "1") == 0 || strcasecmp(v, "true") == 0 || strcasecmp(v, "yes") == 0);
}

extern "C" void agnocast_start_client_daemons(
  uint32_t domain_id, const ioctl_add_process_args & add_process_args)
{
  bool should_spawn_bridge = false;
  auto bridge_mode = get_bridge_mode();
  if (bridge_mode == BridgeMode::On && !add_process_args.ret_bridge_daemon_exist) {
    should_spawn_bridge = true;
  }

  if (should_spawn_bridge) {
    spawn_daemon_process([]() {
      is_bridge_process = true;
      poll_for_bridge_manager();
    });
  }

  // The forked agent inherits this process's IPC namespace and ROS_DOMAIN_ID, and self-exits when
  // the scope empties. A missing agent is not fatal because the data plane does not depend on
  // the observer; a fork() failure still is, as for the other daemons spawned here.
  // ret_discovery_agent_exist is only an early-out hint.
  if (!add_process_args.ret_discovery_agent_exist && !discovery_agent_auto_fork_disabled()) {
    const std::string agent_path = resolve_discovery_agent_path();
    if (agent_path.empty()) {
      RCLCPP_WARN(
        logger,
        "The discovery agent executable was not found in AMENT_PREFIX_PATH, so it is not "
        "auto-started. Source the workspace that installs ros2agnocast_discovery_agent to enable "
        "Agnocast observability.");
    } else {
      spawn_daemon_process([domain_id, agent_path]() {
        // Claiming here rather than in the agent keeps the launch O(1): N processes starting at
        // once cost one fork each, not N Python interpreters.
        switch (claim_discovery_agent(domain_id)) {
          case claim_result::won:
            exec_discovery_agent(agent_path.c_str());
          case claim_result::lost:
            _exit(EXIT_SUCCESS);
          case claim_result::failed:
            _exit(EXIT_FAILURE);
        }
      });
    }
  }
}
}  // namespace agnocast
