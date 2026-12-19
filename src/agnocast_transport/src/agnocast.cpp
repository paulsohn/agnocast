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
  // No persistent directory entry. The driver drops its file reference at
  // process exit and outstanding reader mappings retain the underlying pages.
  int shm_fd = ioctl(agnocast_fd, AGNOCAST_OPEN_POOL_CMD, &pool_id);
  if (shm_fd < 0) {
    const int error = errno;
    RCUTILS_LOG_ERROR_NAMED(ipc_logger, "Open pool failed: %s", strerror(error));
    errno = error;
    return nullptr;
  }

  auto cleanup_shm_fd = [&](int error) {
    close(shm_fd);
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
  if (ioctl(agnocast_fd, AGNOCAST_ADD_UNNAMED_PROCESS_CMD, &add_process_args) < 0) {
    RCUTILS_LOG_ERROR_NAMED(ipc_logger, "AGNOCAST_ADD_UNNAMED_PROCESS_CMD failed: %s", strerror(errno));
    close(agnocast_fd);
    exit(EXIT_FAILURE);
  }

  registered_domain_id = domain_id;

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
