#pragma once

#include "agnocast/agnocast_smart_pointer.hpp"

#include <functional>

namespace agnocast
{
/// A kernel subscription stays registered until the last retained loan is returned.
class IpcSubscription final
{
public:
  using Loan = ipc_shared_ptr<const void>;

  /// Attach one event descriptor to a resolved topic.
  IpcSubscription(
    const std::string & node_name, const std::string & topic, const rmw_qos_profile_t & qos,
    bool ignore_local);
  ~IpcSubscription();
  IpcSubscription(const IpcSubscription &) = delete;
  IpcSubscription & operator=(const IpcSubscription &) = delete;

  /// Poll this descriptor for new or retained samples.
  int fd() const noexcept { return notify_eventfd_; }
  /// Count publishers registered on this route.
  uint32_t get_publisher_count() const;
  /// Admit one batch and rearm the descriptor if more samples remain.
  void receive(const std::function<void(Loan)> & admit);

private:
  /// Schedule another receive without waiting for a new publication.
  void notify();
  std::string topic_name_;
  topic_local_id_t id_;
  int notify_eventfd_;
};
}  // namespace agnocast
