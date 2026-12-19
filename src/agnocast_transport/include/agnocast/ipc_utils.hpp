#pragma once

#include "agnocast/agnocast_ioctl.hpp"
#include <rcutils/logging_macros.h>
#include <rmw/types.h>

#include <mutex>
#include <cstddef>
#include <string>

namespace agnocast
{
inline constexpr char ipc_logger[] = "Agnocast";

/// Reject depths that would be truncated by the kernel ABI.
uint32_t ipc_depth(const rmw_qos_profile_t & qos);

extern int agnocast_fd;
extern std::mutex mmap_mtx;

/// Receive a batch. On mapping failure the caller still owns the granted entries.
void receive_and_map(ioctl_receive_msg_args & batch, uint16_t & granted);
/// Poll a native take subscription. A mapping failure is fatal to the native client.
void take_and_map(ioctl_take_msg_args & sample);

/// Read the domain before the heaphook registers this process.
uint32_t get_ros_domain_id();
/// Return the domain actually registered, even if the environment has since changed.
uint32_t get_registered_domain_id() noexcept;
/// @brief Check whether a nonempty byte range lies entirely in this process's writable pool.
/// @param data First byte of the range. The memory is never dereferenced.
/// @param bytes Number of bytes to check.
/// @return False for null, empty or inherited ranges and before local registration.
/// @note This only checks the mapping. It cannot establish allocation lifetime or ownership.
bool is_in_local_mempool(const void * data, std::size_t bytes) noexcept;

/// Identify the pool created by the given publisher process.
std::string create_shm_name(uint64_t pool_id);
/// Map a newly discovered pool while holding mmap_mtx across receive and mapping.
void * map_writable_area(uint64_t pool_id, uint64_t shm_addr, uint64_t shm_size);
void map_read_only_area(uint64_t pool_id, uint64_t shm_addr, uint64_t shm_size);
}  // namespace agnocast
