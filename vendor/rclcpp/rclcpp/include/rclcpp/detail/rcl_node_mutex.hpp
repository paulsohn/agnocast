// Copyright 2026 Sudarshan Sridhar
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#ifndef RCLCPP__DETAIL__RCL_NODE_MUTEX_HPP_
#define RCLCPP__DETAIL__RCL_NODE_MUTEX_HPP_

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>

#include "rcl/node.h"

#include "rclcpp/macros.hpp"
#include "rclcpp/visibility_control.hpp"

namespace rclcpp
{
namespace detail
{

/// Admit waiting lifecycle operations in order, even when a single thread
/// continuously reconfigures introspection on the same node.
class RclNodeMutex
{
public:
  void lock()
  {
    std::unique_lock<std::mutex> lock(guard_);
    const auto ticket = next_++;
    ready_.wait(lock, [this, ticket] {return serving_ == ticket;});
  }

  void unlock()
  {
    {
      std::lock_guard<std::mutex> lock(guard_);
      ++serving_;
    }
    ready_.notify_all();
  }

private:
  std::mutex guard_;
  std::condition_variable ready_;
  std::uint64_t next_{0};
  std::uint64_t serving_{0};
};

/// Return the mutex that serializes changes to the given rcl node's type cache.
/**
 * rcl_publisher_init(), rcl_subscription_init(), rcl_client_init(),
 * rcl_service_init() and the matching fini functions (also the rcl_action and
 * rcl_lifecycle ones built on them) update the node's type cache, which rcl
 * does not synchronize.
 * So do rcl_client_configure_service_introspection(),
 * rcl_service_configure_service_introspection() and the rcl_action versions,
 * because they create or destroy the service event publisher.
 * An executor thread may finalize an entity while another thread creates one
 * on the same node, so rclcpp makes those calls while holding this mutex,
 * usually through RclNodeLock.
 *
 * NodeBase registers the underlying node address for the lifetime of the
 * rcl node. Handles to the same node can have different control blocks.
 * Handles from outside NodeBase share one fallback mutex.
 *
 * \param[in] node_handle the shared rcl node handle
 * \return the mutex, never nullptr
 */
RCLCPP_PUBLIC
std::shared_ptr<RclNodeMutex>
get_rcl_node_mutex(const std::shared_ptr<const rcl_node_t> & node_handle);

/// Hold the mutex from get_rcl_node_mutex() for the lifetime of this object.
/**
 * Wrap each rcl call that touches the node's type cache in a scope:
 *
 * ```cpp
 * rcl_ret_t ret;
 * {
 *   rclcpp::detail::RclNodeLock lock(node_handle);
 *   ret = rcl_publisher_fini(publisher, node_handle.get());
 * }
 * ```
 *
 * Do not call back into rclcpp or user code while holding it.
 */
class RclNodeLock
{
public:
  explicit RclNodeLock(const std::shared_ptr<const rcl_node_t> & node_handle)
  : mutex_(get_rcl_node_mutex(node_handle)), lock_(*mutex_)
  {}

private:
  RCLCPP_DISABLE_COPY(RclNodeLock)

  std::shared_ptr<RclNodeMutex> mutex_;
  std::lock_guard<RclNodeMutex> lock_;
};

}  // namespace detail
}  // namespace rclcpp

#endif  // RCLCPP__DETAIL__RCL_NODE_MUTEX_HPP_
