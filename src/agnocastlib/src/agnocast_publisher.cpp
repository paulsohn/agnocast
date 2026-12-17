#include "agnocast/agnocast_publisher.hpp"

#define TRACEPOINT_CREATE_PROBES
#define TRACEPOINT_DEFINE
#include "agnocast/agnocast_tracepoint_call.h"

#include <cerrno>
#include <system_error>

namespace agnocast
{

// Keep the initial-exec TLS model here: it avoids the following infinite recursion that causes a
// SIGSEGV:
// 1. heaphook malloc() is called.
// 2. agnocast_get_borrowed_publisher_num() is called and accesses a thread_local variable.
// 3. __tls_get_addr() is called to resolve the address.
// 4. _dl_resize_dtv() is called to resize the DTV region. This occurs when new .so libraries are
//    loaded via dlopen() and the number of managed TLS variables increases.
// 5. _dl_resize_dtv() calls malloc(), which loops back to step 1.
__attribute__((tls_model("initial-exec"))) thread_local uint32_t borrowed_publisher_num = 0;

extern "C" uint32_t agnocast_get_borrowed_publisher_num()
{
  return borrowed_publisher_num;
}

void increment_borrowed_publisher_num()
{
  borrowed_publisher_num++;
}

void decrement_borrowed_publisher_num()
{
  if (borrowed_publisher_num == 0) {
    RCUTILS_LOG_ERROR_NAMED(
      logger,
      "The number of publish() called exceeds the number of borrow_loaned_message() called.");
    close(agnocast_fd);
    exit(EXIT_FAILURE);
  }
  borrowed_publisher_num--;
}

TypeErasedPublisher::TypeErasedPublisher(
  const std::string & node_name, const std::string & topic, const rmw_qos_profile_t & qos)
: topic_name_(topic)
{
  ioctl_add_publisher_args args{};
  args.topic_name = {topic_name_.c_str(), topic_name_.size()};
  args.node_name = {node_name.c_str(), node_name.size()};
  args.qos_depth = ipc_depth(qos);
  args.qos_is_transient_local = qos.durability == RMW_QOS_POLICY_DURABILITY_TRANSIENT_LOCAL;
  if (ioctl(agnocast_fd, AGNOCAST_ADD_PUBLISHER_CMD, &args) < 0) {
    throw std::system_error(errno, std::generic_category(), "register IPC publisher");
  }
  id_ = args.ret_id;
}

bool TypeErasedPublisher::remove_publisher_batch(ioctl_remove_publisher_and_release_args & batch)
{
  batch.publisher.topic_name = {topic_name_.c_str(), topic_name_.size()};
  batch.publisher.publisher_id = id_;
  while (ioctl(agnocast_fd, AGNOCAST_REMOVE_PUBLISHER_AND_RELEASE_CMD, &batch) < 0) {
    if (errno == EINTR) continue;
    // Older drivers only support unregistering in the destructor.
    return false;
  }
  if (!batch.ret_more && !batch.ret_pending) id_ = -1;
  return true;
}

TypeErasedPublisher::~TypeErasedPublisher()
{
  if (id_ < 0) return;
  ioctl_remove_publisher_args args{};
  args.topic_name = {topic_name_.c_str(), topic_name_.size()};
  args.publisher_id = id_;
  if (ioctl(agnocast_fd, AGNOCAST_REMOVE_PUBLISHER_CMD, &args) < 0) {
    RCUTILS_LOG_ERROR_NAMED(logger, "remove IPC publisher: %s", strerror(errno));
  }
}

ioctl_publish_msg_args TypeErasedPublisher::publish_core(uint64_t msg_virtual_address)
{
  union ioctl_publish_msg_args publish_msg_args = {};
  publish_msg_args.topic_name = {topic_name_.c_str(), topic_name_.size()};
  publish_msg_args.publisher_id = id_;
  publish_msg_args.msg_virtual_address = msg_virtual_address;

  if (ioctl(agnocast_fd, AGNOCAST_PUBLISH_MSG_CMD, &publish_msg_args) < 0) {
    const int error = errno;
    // Only ENOMEM is handled as a known rejection. The result copy can fail
    // after delivery, so other errors must not free or resubmit the payload.
    if (error == ENOMEM) throw PublishRejected{};
    throw std::system_error(error, std::generic_category(), "IPC publication outcome unknown");
  }

  tracepoint(agnocast, agnocast_publish, this, publish_msg_args.ret_entry_id);

  return publish_msg_args;
}

uint32_t TypeErasedPublisher::get_subscription_count() const
{
  union ioctl_get_subscriber_num_args args = {};
  args.topic_name = {topic_name_.c_str(), topic_name_.size()};
  if (ioctl(agnocast_fd, AGNOCAST_GET_SUBSCRIBER_NUM_CMD, &args) < 0) {
    RCUTILS_LOG_ERROR_NAMED(logger, "AGNOCAST_GET_SUBSCRIBER_NUM_CMD failed: %s", strerror(errno));
    close(agnocast_fd);
    exit(EXIT_FAILURE);
  }

  return args.ret_other_process_subscriber_num + args.ret_same_process_subscriber_num;
}

ipc_shared_ptr<void> TypeErasedPublisher::borrow_loaned_message(size_t size)
{
  increment_borrowed_publisher_num();
  // A failed allocation must not leave the calling thread in shared-memory mode.
  // The loan's control block can also throw after storage has been allocated.
  void * ptr = nullptr;
  try {
    ptr = ::operator new(size);
    return ipc_shared_ptr<void>(ptr, topic_name_, id_);
  } catch (...) {
    decrement_borrowed_publisher_num();
    ::operator delete(ptr);
    throw;
  }
}

}  // namespace agnocast
