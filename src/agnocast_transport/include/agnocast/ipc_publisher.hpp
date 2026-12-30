#pragma once

#include "agnocast/agnocast_smart_pointer.hpp"

#include <atomic>
#include <memory>

namespace agnocast
{
/// Enter shared allocation mode on this thread until the loan is resolved.
void increment_borrowed_publisher_num();

/// Route allocations on the borrowing thread until this loan closes on any thread.
/// Each outstanding loan owns a reference even if the borrowing thread exits.
class PublisherAllocationScope
{
  std::shared_ptr<std::atomic_uint> count_;

public:
  /// Inline messages have no nested allocations and leave routing disabled.
  explicit PublisherAllocationScope(bool enabled);
  ~PublisherAllocationScope();
  PublisherAllocationScope(const PublisherAllocationScope &) = delete;
  PublisherAllocationScope & operator=(const PublisherAllocationScope &) = delete;
};

/// The pilot driver rejected the payload before inserting its history entry.
struct PublishRejected : std::bad_alloc
{
  const char * what() const noexcept override { return "IPC publisher cannot allocate history"; }
};

/// Own one kernel publisher. The RMW supplies the destructor for each payload type.
class IpcPublisher final
{
public:
  /// Register a resolved topic and its owning ROS node.
  IpcPublisher(
    const std::string & node_name, const std::string & topic, const rmw_qos_profile_t & qos);
  ~IpcPublisher();
  IpcPublisher(IpcPublisher && other) noexcept
  : topic_name_(std::move(other.topic_name_)), id_(other.id_)
  {
    other.id_ = -1;
  }
  IpcPublisher(const IpcPublisher &) = delete;
  IpcPublisher & operator=(const IpcPublisher &) = delete;

  /// Count local kernel subscriptions to this route.
  uint32_t get_subscription_count() const;
#ifdef AGNOCAST_IOX_EXPERIMENT
  /// For RPC, allow an already announced reader to complete its handshake.
  bool wait_for_announced_reader() const;
#endif
  /// Allocate raw payload storage and keep nested allocations in the same pool.
  ipc_shared_ptr<void> borrow_loaned_message(size_t size);

  /// Invalidate all aliases before returning an unpublished loan.
  template <typename Deleter>
  void cancel_message(ipc_shared_ptr<void> && message, Deleter && deleter)
  {
    if (!message || !message.matches_topic(topic_name_)) {
      RCUTILS_LOG_ERROR_NAMED(ipc_logger, "Invalid message to cancel.");
      close(agnocast_fd);
      exit(EXIT_FAILURE);
    }

    void * delete_ptr = message.get();

    message.invalidate_all_references();

    decrement_borrowed_publisher_num();

    deleter(delete_ptr);

    message.reset();
  }

  /// Transfer the loan and reclaim any older payloads released by the kernel.
  template <typename Deleter>
  void publish(ipc_shared_ptr<void> && message, Deleter && deleter)
  {
    if (!message || !message.matches_topic(topic_name_)) {
      RCUTILS_LOG_ERROR_NAMED(ipc_logger, "Invalid message to publish.");
      close(agnocast_fd);
      exit(EXIT_FAILURE);
    }

    const uint64_t msg_virtual_address = reinterpret_cast<uint64_t>(message.get());

    message.invalidate_all_references();

    decrement_borrowed_publisher_num();

    ioctl_publish_msg_args publish_msg_args;
    try {
      publish_msg_args = publish_core(msg_virtual_address);
    } catch (const PublishRejected &) {
      deleter(reinterpret_cast<void *>(msg_virtual_address));
      throw;
    }

    for (uint32_t i = 0; i < publish_msg_args.ret_released_num; i++) {
      void * release_ptr = reinterpret_cast<void *>(publish_msg_args.ret_released_addrs[i]);
      deleter(release_ptr);
    }

    message.reset();
  }

  /// Drain unreferenced history. True means retry later with the same deleter
  /// because readers still hold loans. Destruction abandons any pending return.
  template <typename Deleter>
  bool remove_and_release(Deleter && deleter)
  {
    while (id_ >= 0) {
      ioctl_retire_publisher_args request{};
      if (!remove_publisher_batch(request)) return false;
      const auto & batch = request.batch;
      for (uint32_t i = 0; i < batch.ret_released_num; ++i) {
        deleter(reinterpret_cast<void *>(batch.ret_released_addrs[i]));
      }
      if (request.ret_pending) return true;
    }
    return false;
  }

private:
  bool remove_publisher_batch(ioctl_retire_publisher_args & request);
  /// Submit a shared address and return the kernel reclamation list.
  ioctl_publish_msg_args publish_core(uint64_t msg_virtual_address);
  std::string topic_name_;
  topic_local_id_t id_;
};
}  // namespace agnocast
