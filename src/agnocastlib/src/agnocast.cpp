#include "agnocast/agnocast.hpp"

#include "agnocast/agnocast_ioctl.hpp"
#include "agnocast/ipc_utils.hpp"
#include "agnocast/bridge/agnocast_bridge_manager.hpp"

#include <ament_index_cpp/get_package_prefix.hpp>

#include <dlfcn.h>
#include <strings.h>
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
#include <vector>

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
  if (ioctl(agnocast_fd, AGNOCAST_ADD_UNNAMED_PROCESS_CMD, &add_process_args) < 0) {
    throw std::runtime_error(std::string("AGNOCAST_ADD_UNNAMED_PROCESS_CMD failed: ") + strerror(errno));
  }

  if (add_process_args.ret_bridge_daemon_exist) {
    close(agnocast_fd);
    exit(EXIT_SUCCESS);
  }

  void * mempool_ptr =
    map_writable_area(add_process_args.ret_pool_id, add_process_args.ret_addr, add_process_args.ret_shm_size);

  if (mempool_ptr == nullptr) {
    throw std::runtime_error("map_writable_area failed.");
  }

  return {
    mempool_ptr,
    add_process_args.ret_shm_size,
  };
}

void poll_for_bridge_manager()
{
  try {
    const auto resources = acquire_agnocast_resources_for_bridge();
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

// Opt-out for deployments that manage the discovery agent themselves. getenv()
// does not allocate, so this is safe before agnocast's allocator is ready.
bool discovery_agent_auto_fork_disabled()
{
  const char * v = getenv("AGNOCAST_NO_DISCOVERY_AGENT");
  return v != nullptr &&
         (strcmp(v, "1") == 0 || strcasecmp(v, "true") == 0 || strcasecmp(v, "yes") == 0);
}

template <typename Func>
pid_t spawn_daemon_process(Func && func)
{
  auto fail = [](const char * err_fmt) {
    RCLCPP_ERROR(logger, err_fmt, strerror(errno));
    close(agnocast_fd);
    exit(EXIT_FAILURE);
  };

  pid_t pid = fork();
  if (pid < 0) {
    fail("fork failed: %s");
  }
  if (pid == 0) {
    agnocast::is_bridge_process = true;
    unsetenv("LD_PRELOAD");

    // Redirect stdio to /dev/null when stdout or stderr is an inherited pipe or socket. In that
    // case, a process may be reading from the pipe and waiting on it to close, which can cause
    // the process to hang because the daemon never closes it. Redirecting to /dev/null works around
    // this issue.
    struct stat st_out = {};
    struct stat st_err = {};
    if (fstat(STDOUT_FILENO, &st_out) < 0) {
      fail("fstat for stdout failed: %s");
    }
    if (fstat(STDERR_FILENO, &st_err) < 0) {
      fail("fstat for stderr failed: %s");
    }

    if (
      S_ISFIFO(st_out.st_mode) || S_ISFIFO(st_err.st_mode) || S_ISSOCK(st_out.st_mode) ||
      S_ISSOCK(st_err.st_mode)) {
      int devnull = open("/dev/null", O_RDWR);
      if (devnull < 0) {
        fail("Failed to open /dev/null: %s");
      }

      // Send the output to the terminal rather than discarding it. Must be opened before setsid(),
      // which drops the controlling terminal /dev/tty resolves against. stdin stays on /dev/null
      // because this is write-only, so reads see EOF rather than EBADF.
      const int tty = open("/dev/tty", O_WRONLY);
      const int out_fd = (tty >= 0) ? tty : devnull;

      if (dup2(devnull, STDIN_FILENO) < 0) {
        fail("dup2 for stdin failed: %s");
      }
      if (dup2(out_fd, STDOUT_FILENO) < 0) {
        fail("dup2 for stdout failed: %s");
      }
      if (dup2(out_fd, STDERR_FILENO) < 0) {
        fail("dup2 for stderr failed: %s");
      }
      if (out_fd != devnull) {
        close(out_fd);
      }
      close(devnull);
    }

    if (setsid() == -1) {
      fail("setsid failed: %s");
    }

    func();
    exit(0);
  }

  return pid;
}

// Called before the heap hook initializes TLSF. Fork the native daemons only
// when this client is linked. The transport already owns the unlink daemon.
extern "C" void agnocast_start_client_daemons(
  uint32_t domain_id, const ioctl_add_process_args & add_process_args)
{
  const auto bridge_mode = get_bridge_mode();
  if (bridge_mode == BridgeMode::On && !add_process_args.ret_bridge_daemon_exist) {
    spawn_daemon_process([]() { poll_for_bridge_manager(); });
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
