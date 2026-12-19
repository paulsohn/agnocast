#include "agnocast/ipc_utils.hpp"

#include <cerrno>
#include <cstdlib>
#include <limits>
#include <stdexcept>

namespace agnocast
{
uint32_t ipc_depth(const rmw_qos_profile_t & qos)
{
  if (!qos.depth || qos.depth > std::numeric_limits<uint32_t>::max()) {
    throw std::invalid_argument("IPC history depth out of range");
  }
  return static_cast<uint32_t>(qos.depth);
}

uint32_t get_ros_domain_id()
{
  const char * domain_id_env = getenv("ROS_DOMAIN_ID");
  if (domain_id_env == nullptr || *domain_id_env == '\0') {
    return 0;
  }
  char * end = nullptr;
  errno = 0;
  const uint64_t value = std::strtoul(domain_id_env, &end, 10);
  // Out-of-range values would silently wrap into an unintended domain (e.g. 0),
  // breaking isolation, so reject them rather than truncate.
  if (*end != '\0' || errno != 0 || value > std::numeric_limits<uint32_t>::max()) {
    return 0;
  }
  return static_cast<uint32_t>(value);
}

std::string create_shm_name(const uint64_t pool_id)
{
  return "/agnocast@g" + std::to_string(pool_id);
}

}  // namespace agnocast
