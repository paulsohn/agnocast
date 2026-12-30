// SPDX-License-Identifier: Apache-2.0
#include <agnocast/ipc_utils.hpp>
#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>

namespace
{
/// Only expose version tokens from sysfs and the kernel ABI, including in JSON.
std::string token(std::string value)
{
  if (value.empty() || value.find_first_not_of(
      "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.+-_") != std::string::npos) {
    return "unknown";
  }
  return value;
}

std::string module_field(const char * field)
{
  std::ifstream file(std::string("/sys/module/agnocast/") + field);
  std::string value;
  file >> value;
  return token(value);
}

int query(int fd, unsigned long command, void * result)
{
  int rc;
  do {
    rc = ioctl(fd, command, result);
  } while (rc < 0 && errno == EINTR);
  return rc;
}
}  // namespace

/// Inspect the current process without creating a ROS context or any endpoints.
int main(int argc, char ** argv)
{
  bool json = false;
  bool strict = false;
  for (int i = 1; i < argc; ++i) {
    const std::string arg(argv[i]);
    if (arg == "--json") {
      json = true;
    } else if (arg == "--require-deferred-history") {
      strict = true;
    } else {
      std::cerr << "Usage: check_runtime [--json] [--require-deferred-history]\n";
      return arg == "--help" ? 0 : 2;
    }
  }

  const char * rmw = std::getenv("RMW_IMPLEMENTATION");
  const bool selected = rmw && std::string(rmw) == "rmw_agnocast";
  const bool registered = agnocast::agnocast_fd >= 0 &&
    agnocast::get_registered_domain_id() != UINT32_MAX;
#ifdef AGNOCAST_IOX_EXPERIMENT
  const int fd = -1;
  const int error = 0;
  const bool deferred = true;
  const std::string release = "none", source = "none", protocol = "iceoryx2-experiment";
#else
  // Without the hook we can still diagnose device access and driver support.
  const int fd = registered ? agnocast::agnocast_fd : open("/dev/agnocast", O_RDWR | O_CLOEXEC);
  int error = fd < 0 ? errno : 0;
  using agnocast::ioctl_get_version_args;
  ioctl_get_version_args version{};
  bool deferred = false;
  if (fd >= 0) {
    if (query(fd, AGNOCAST_GET_VERSION_CMD, &version) < 0) {
      error = errno;
    } else if (query(fd, AGNOCAST_HAS_DEFERRED_HISTORY_CMD, nullptr) == 0) {
      deferred = true;
    } else if (errno != EINVAL && errno != ENOTTY) {
      error = errno;
    }
  }
  const auto release = module_field("version");
  const auto source = module_field("srcversion");
  if (!registered && fd >= 0) {
    close(fd);
  }
  version.ret_version[sizeof(version.ret_version) - 1] = 0;
  const auto protocol = token(version.ret_version);
#endif
  const bool valid = !error && selected && registered;
  const char * status = !valid ? "error" : deferred ? "ready" : "compatibility";
  std::cout << std::boolalpha;
  if (json) {
    std::cout << "{\"driver\":\"" << release << "\",\"srcversion\":\"" << source
              << "\",\"protocol\":\"" << protocol << "\",\"device\":" << (fd >= 0)
              << ",\"hook_registered\":" << registered << ",\"rmw_selected\":" << selected
              << ",\"deferred_history\":" << (error ? "null" : deferred ? "true" : "false")
              << ",\"errno\":" << error << ",\"status\":\"" << status << "\"}\n";
  } else {
    std::cout << "Driver " << release << " (srcversion " << source << ")\n"
              << "Protocol " << protocol << "\nDeferred history "
              << (error ? "unknown" : deferred ? "supported" : "unsupported") << "\n";
    if (error) {
      std::cout << "Check /dev/agnocast and the loaded driver (errno " << error << ").\n";
    }
    if (!registered) {
      std::cout << "Heap hook inactive. Set LD_PRELOAD to libagnocast_heaphook.so.\n";
    }
    if (!selected) {
      std::cout << "Set RMW_IMPLEMENTATION=rmw_agnocast.\n";
    }
    if (!error && !deferred) {
      std::cout << "Repeated publisher teardown can exhaust shared memory on this driver.\n";
    }
    std::cout << "Result: " << status << '\n';
  }
  return valid && (!strict || deferred) ? 0 : 1;
}
