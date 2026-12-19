#include "agnocast/ipc_utils.hpp"
#include "agnocast_version.hpp"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <system_error>

extern "C" {
const char * agnocast_get_version()
{
  return agnocast_transport::VERSION;
}
}

namespace agnocast
{

static uint32_t registered_domain_id = AGNOCAST_DOMAIN_ID_NONE;

uint32_t get_registered_domain_id() noexcept
{
  return registered_domain_id;
}

int agnocast_fd = -1;
// The kernel reports a pool only on its first receive in the process.
// Serialize receive through mmap so another reader cannot see an unmapped
// address or advance the same subscriber cursor concurrently.
std::mutex mmap_mtx;

void * map_area(
  const uint64_t pool_id, const uint64_t shm_addr, const uint64_t shm_size, const bool writable)
{
  const std::string shm_name = create_shm_name(pool_id);

  int oflag = writable ? O_CREAT | O_EXCL | O_RDWR : O_RDONLY;
  const int shm_mode = 0666;
  int shm_fd = shm_open(shm_name.c_str(), oflag, shm_mode);
  if (shm_fd == -1) {
    const int open_errno = errno;
    RCUTILS_LOG_ERROR_NAMED(
      ipc_logger, "shm_open failed: %s (pool=%s operation=%s caller_pid=%d)", strerror(open_errno),
      shm_name.c_str(), writable ? "create" : "open", static_cast<int>(getpid()));
    errno = open_errno;
    return nullptr;
  }

  auto cleanup_shm_fd = [&](int error) {
    close(shm_fd);
    if (writable) {
      shm_unlink(shm_name.c_str());
    }
    errno = error;
  };

  if (writable) {
    if (ftruncate(shm_fd, static_cast<off_t>(shm_size)) == -1) {
      const int error = errno;
      RCUTILS_LOG_ERROR_NAMED(ipc_logger, "ftruncate failed: %s", strerror(error));
      cleanup_shm_fd(error);
      return nullptr;
    }

    const int new_shm_mode = 0444;
    if (fchmod(shm_fd, new_shm_mode) == -1) {
      const int error = errno;
      RCUTILS_LOG_ERROR_NAMED(ipc_logger, "fchmod failed: %s", strerror(error));
      cleanup_shm_fd(error);
      return nullptr;
    }
  }

  int prot = writable ? PROT_READ | PROT_WRITE : PROT_READ;
  void * ret = mmap(
    reinterpret_cast<void *>(shm_addr), shm_size, prot, MAP_SHARED | MAP_FIXED_NOREPLACE, shm_fd,
    0);

  if (ret == MAP_FAILED) {
    const int error = errno;
    RCUTILS_LOG_ERROR_NAMED(ipc_logger, "mmap failed: %s", strerror(error));
    cleanup_shm_fd(error);
    return nullptr;
  }

  // The mapping holds its own file reference until it is unmapped.
  close(shm_fd);
  return ret;
}

// Set during process initialization, before worker threads start. A forked
// child inherits the mapping but must register its own pool before using it.
static pid_t local_pool_pid = -1;
static uintptr_t local_pool_begin = 0;
static uint64_t local_pool_size = 0;

bool is_in_local_mempool(const void * data, std::size_t bytes) noexcept
{
  const auto address = reinterpret_cast<uintptr_t>(data);
  // Subtract only after the lower-bound checks so neither endpoint can wrap.
  return data != nullptr && bytes != 0 && bytes <= local_pool_size && address >= local_pool_begin &&
         address - local_pool_begin <= local_pool_size - bytes && getpid() == local_pool_pid;
}

void * map_writable_area(const uint64_t pool_id, const uint64_t shm_addr, const uint64_t shm_size)
{
  void * const pool = map_area(pool_id, shm_addr, shm_size, true);
  if (pool != nullptr) {
    local_pool_pid = getpid();
    local_pool_begin = reinterpret_cast<uintptr_t>(pool);
    local_pool_size = shm_size;
  }
  return pool;
}

void map_read_only_area(const uint64_t pool_id, const uint64_t shm_addr, const uint64_t shm_size)
{
  if (map_area(pool_id, shm_addr, shm_size, false) == nullptr) {
    throw std::system_error(errno, std::generic_category(), "map publisher pool");
  }
}

/// Remove pools owned by exited processes in this IPC namespace.
[[noreturn]] static void poll_for_unlink()
{
  // Register so the kernel module can tell a live daemon from a dead one. No domain_id: the
  // kernel module records this daemon as belonging to none.
  union ioctl_add_process_args add_process_args = {};
  add_process_args.role = PROCESS_ROLE_UNLINK_DAEMON;
  if (ioctl(agnocast_fd, AGNOCAST_ADD_PROCESS_CMD, &add_process_args) < 0) {
    RCUTILS_LOG_ERROR_NAMED(ipc_logger, "AGNOCAST_ADD_PROCESS_CMD failed: %s", strerror(errno));
    close(agnocast_fd);
    exit(EXIT_FAILURE);
  }

  // Another daemon won the race and registered first; this one has nothing to do.
  if (add_process_args.ret_unlink_daemon_exist) {
    close(agnocast_fd);
    exit(EXIT_SUCCESS);
  }

  while (true) {
    sleep(1);

    struct ioctl_get_exit_process_args get_exit_process_args = {};
    do {
      if (ioctl(agnocast_fd, AGNOCAST_GET_EXIT_PROCESS_CMD, &get_exit_process_args) < 0) {
        RCUTILS_LOG_ERROR_NAMED(ipc_logger, "AGNOCAST_GET_EXIT_PROCESS_CMD failed: %s", strerror(errno));
        close(agnocast_fd);
        exit(EXIT_FAILURE);
      }

      const auto pool_id = get_exit_process_args.ret_pool_id;
      if (pool_id == 0) break;
      const std::string shm_name = create_shm_name(pool_id);
      // A previous daemon may have unlinked this generation just before it died.
      if (shm_unlink(shm_name.c_str()) < 0 && errno != ENOENT) {
        RCUTILS_LOG_ERROR_NAMED(ipc_logger, "Cannot unlink %s: %s", shm_name.c_str(), strerror(errno));
        break;
      }
      get_exit_process_args.ack_pool_id = pool_id;
    } while (true);

    if (get_exit_process_args.ret_daemon_should_exit) {
      break;
    }
  }

  exit(0);
}

struct semver
{
  int major;
  int minor;
  int patch;
};

bool parse_semver(const char * version, struct semver * out_ver)
{
  if (version == nullptr || out_ver == nullptr) {
    return false;
  }

  out_ver->major = 0;
  out_ver->minor = 0;
  out_ver->patch = 0;

  std::string version_str(version);
  std::stringstream ss(version_str);

  int64_t major = 0;
  int64_t minor = 0;
  int64_t patch = 0;

  if (!(ss >> major) || ss.get() != '.') {
    return false;
  }

  if (!(ss >> minor) || ss.get() != '.') {
    return false;
  }

  if (!(ss >> patch)) {
    return false;
  }

  if (!ss.eof()) {
    char remaining = '\0';
    if (ss >> remaining) {
      return false;
    }
  }

  if (major < 0 || minor < 0 || patch < 0) {
    return false;
  }

  out_ver->major = static_cast<int>(major);
  out_ver->minor = static_cast<int>(minor);
  out_ver->patch = static_cast<int>(patch);

  return true;
}

bool compare_to_minor_version(const struct semver * v1, const struct semver * v2)
{
  if (v1 == nullptr || v2 == nullptr) {
    return false;
  }

  return (v1->major == v2->major && v1->minor == v2->minor);
}

bool compare_to_patch_version(const struct semver * v1, const struct semver * v2)
{
  if (v1 == nullptr || v2 == nullptr) {
    return false;
  }

  return (v1->major == v2->major && v1->minor == v2->minor && v1->patch == v2->patch);
}

bool is_version_consistent(
  const unsigned char * heaphook_version_ptr, const size_t heaphook_version_str_len,
  struct ioctl_get_version_args kmod_version)
{
  std::array<char, VERSION_BUFFER_LEN> heaphook_version_arr{};
  struct semver lib_ver{};
  struct semver heaphook_ver{};
  struct semver kmod_ver{};

  size_t copy_len = heaphook_version_str_len < (VERSION_BUFFER_LEN - 1) ? heaphook_version_str_len
                                                                        : (VERSION_BUFFER_LEN - 1);
  std::memcpy(heaphook_version_arr.data(), heaphook_version_ptr, copy_len);
  heaphook_version_arr[copy_len] = '\0';

  bool parse_lib_result = parse_semver(agnocast_transport::VERSION, &lib_ver);
  bool parse_heaphook_result = parse_semver(heaphook_version_arr.data(), &heaphook_ver);
  bool parse_kmod_result =
    parse_semver(static_cast<const char *>(&kmod_version.ret_version[0]), &kmod_ver);

  if (!parse_lib_result || !parse_heaphook_result || !parse_kmod_result) {
    RCUTILS_LOG_ERROR_NAMED(ipc_logger, "Failed to parse one or more version strings");
    return false;
  }

  if (!compare_to_patch_version(&lib_ver, &heaphook_ver)) {
    RCUTILS_LOG_ERROR_NAMED(
      ipc_logger,
      "Agnocast Heaphook and Agnocastlib versions must match exactly: Major, Minor, and Patch "
      "versions must all be identical. (agnocast-heaphook(%d.%d.%d), agnocast(%d.%d.%d))",
      heaphook_ver.major, heaphook_ver.minor, heaphook_ver.patch, lib_ver.major, lib_ver.minor,
      lib_ver.patch);
    return false;
  }

  if (!compare_to_minor_version(&lib_ver, &kmod_ver)) {
    RCUTILS_LOG_ERROR_NAMED(
      ipc_logger,
      "Agnocast Kernel Module and Agnocastlib must be compatible: Major and Minor versions must "
      "match. (agnocast-kmod(%d.%d.%d), agnocast(%d.%d.%d))",
      kmod_ver.major, kmod_ver.minor, kmod_ver.patch, lib_ver.major, lib_ver.minor, lib_ver.patch);
    return false;
  }

  return true;
}

/// Fork the pool cleanup daemon before the application starts its workers.
static void spawn_unlink_daemon()
{
  auto fail = [](const char * err_fmt) {
    RCUTILS_LOG_ERROR_NAMED(ipc_logger, err_fmt, strerror(errno));
    close(agnocast_fd);
    exit(EXIT_FAILURE);
  };

  pid_t pid = fork();
  if (pid < 0) {
    fail("fork failed: %s");
  }
  if (pid == 0) {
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

    poll_for_unlink();
  }
}

// The preloaded allocator consumes this pair by value through the C ABI.
struct initialize_agnocast_result
{
  void * mempool_ptr;
  uint64_t mempool_size;
};

/// Register the process and return its writable pool to the heaphook.
// Optional process-start hook for clients that must fork before heap setup.
// No client or ROS node library is required to use the transport.
extern "C" void agnocast_start_client_daemons(
  uint32_t domain_id, const ioctl_add_process_args & args) __attribute__((weak));

extern "C" initialize_agnocast_result initialize_agnocast(
  const unsigned char * heaphook_version_ptr, const size_t heaphook_version_str_len)
{
  if (agnocast_fd >= 0) {
    RCUTILS_LOG_ERROR_NAMED(ipc_logger, "Agnocast is already open");
    exit(EXIT_FAILURE);
  }

  agnocast_fd = open("/dev/agnocast", O_RDWR);
  if (agnocast_fd < 0) {
    if (errno == ENOENT) {
      RCUTILS_LOG_ERROR_NAMED(ipc_logger, "%s", AGNOCAST_DEVICE_NOT_FOUND_MSG);
    } else {
      RCUTILS_LOG_ERROR_NAMED(ipc_logger, "Failed to open /dev/agnocast: %s", strerror(errno));
    }
    exit(EXIT_FAILURE);
  }

  struct ioctl_get_version_args get_version_args = {};
  if (ioctl(agnocast_fd, AGNOCAST_GET_VERSION_CMD, &get_version_args) < 0) {
    RCUTILS_LOG_ERROR_NAMED(ipc_logger, "AGNOCAST_GET_VERSION_CMD failed: %s", strerror(errno));
    close(agnocast_fd);
    exit(EXIT_FAILURE);
  }

  if (!is_version_consistent(heaphook_version_ptr, heaphook_version_str_len, get_version_args)) {
    close(agnocast_fd);
    exit(EXIT_FAILURE);
  }

  // add_process_args is a union, so ADD_PROCESS overwrites domain_id with its ret_* fields.
  const uint32_t domain_id = get_ros_domain_id();
  if (domain_id == AGNOCAST_DOMAIN_ID_NONE) {
    RCUTILS_LOG_ERROR_NAMED(ipc_logger, "ROS_DOMAIN_ID=%u is reserved by Agnocast", domain_id);
    close(agnocast_fd);
    exit(EXIT_FAILURE);
  }

  union ioctl_add_process_args add_process_args = {};
  add_process_args.role = PROCESS_ROLE_APPLICATION;
  add_process_args.domain_id = domain_id;
  if (ioctl(agnocast_fd, AGNOCAST_ADD_PROCESS_CMD, &add_process_args) < 0) {
    RCUTILS_LOG_ERROR_NAMED(ipc_logger, "AGNOCAST_ADD_PROCESS_CMD failed: %s", strerror(errno));
    close(agnocast_fd);
    exit(EXIT_FAILURE);
  }

  registered_domain_id = domain_id;

  // Create a shm_unlink daemon process if it doesn't exist in its ipc namespace.
  // ret_unlink_daemon_exist is only an early-out hint: poll_for_unlink() makes the singleton
  // decision when it registers.
  if (!add_process_args.ret_unlink_daemon_exist) {
    spawn_unlink_daemon();
  }
  if (agnocast_start_client_daemons) {
    agnocast_start_client_daemons(domain_id, add_process_args);
  }
  void * mempool_ptr =
    map_writable_area(add_process_args.ret_pool_id, add_process_args.ret_addr, add_process_args.ret_shm_size);
  if (mempool_ptr == nullptr) {
    close(agnocast_fd);
    exit(EXIT_FAILURE);
  }

  struct initialize_agnocast_result result = {};
  result.mempool_ptr = mempool_ptr;
  result.mempool_size = add_process_args.ret_shm_size;
  return result;
}

}  // namespace agnocast
