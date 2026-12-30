#include "agnocast/ipc_endpoints.hpp"
#include "agnocast/ipc_publisher.hpp"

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

namespace
{
// The hook runs inside malloc. Its lookup must neither allocate nor initialize
// an object with a destructor. Only a borrow may create the owning counter.
__attribute__((tls_model("initial-exec"))) thread_local std::atomic_uint * active_loans;
thread_local bool origin_destroyed = false;

struct LoanOrigin
{
  std::shared_ptr<std::atomic_uint> count = std::make_shared<std::atomic_uint>(0);
  ~LoanOrigin()
  {
    active_loans = nullptr;
    origin_destroyed = true;
  }
};
}  // namespace

PublisherAllocationScope::PublisherAllocationScope(bool enabled)
{
  // A later TLS destructor can still borrow. Leave its allocations private
  // and let the writer validate the finished message as usual.
  if (!enabled || origin_destroyed) return;
  thread_local LoanOrigin origin;
  count_ = origin.count;
  active_loans = count_.get();
  count_->fetch_add(1, std::memory_order_release);
}

PublisherAllocationScope::~PublisherAllocationScope()
{
  if (count_) count_->fetch_sub(1, std::memory_order_release);
}

extern "C" uint32_t agnocast_get_borrowed_publisher_num()
{
  return borrowed_publisher_num +
         (active_loans ? active_loans->load(std::memory_order_acquire) : 0);
}

void increment_borrowed_publisher_num()
{
  borrowed_publisher_num++;
}

void decrement_borrowed_publisher_num()
{
  if (borrowed_publisher_num == 0) {
    RCUTILS_LOG_ERROR_NAMED(
      ipc_logger,
      "The number of publish() called exceeds the number of borrow_loaned_message() called.");
    close(agnocast_fd);
    exit(EXIT_FAILURE);
  }
  borrowed_publisher_num--;
}

#ifndef AGNOCAST_IOX_EXPERIMENT
IpcPublisher::IpcPublisher(
  const std::string & node_name, const std::string & topic, const rmw_qos_profile_t & qos)
: topic_name_(topic)
{
  ioctl_add_publisher_args args{};
  if (ipc::add_publisher(
        args, topic_name_, node_name, ipc_depth(qos),
        qos.durability == RMW_QOS_POLICY_DURABILITY_TRANSIENT_LOCAL, false) < 0) {
    throw std::system_error(errno, std::generic_category(), "register IPC publisher");
  }
  id_ = args.ret_id;
}

bool IpcPublisher::remove_publisher_batch(ioctl_retire_publisher_args & request)
{
  auto & batch = request.batch;
  batch.publisher.topic_name = {topic_name_.c_str(), topic_name_.size()};
  batch.publisher.publisher_id = id_;
  while (ioctl(agnocast_fd, AGNOCAST_RETIRE_PUBLISHER_CMD, &request) < 0) {
    if (errno == EINTR) continue;
    // Older drivers only support unregistering in the destructor.
    return false;
  }
  if (!batch.ret_more && !request.ret_pending) id_ = -1;
  return true;
}

IpcPublisher::~IpcPublisher()
{
  if (id_ < 0) return;
  ioctl_remove_publisher_args args{};
  args.topic_name = {topic_name_.c_str(), topic_name_.size()};
  args.publisher_id = id_;
  if (ioctl(agnocast_fd, AGNOCAST_REMOVE_PUBLISHER_CMD, &args) < 0) {
    RCUTILS_LOG_ERROR_NAMED(ipc_logger, "remove IPC publisher: %s", strerror(errno));
  }
}

ioctl_publish_msg_args IpcPublisher::publish_core(uint64_t msg_virtual_address)
{
  union ioctl_publish_msg_args publish_msg_args = {};
  if (ipc::publish(publish_msg_args, topic_name_, id_, msg_virtual_address) < 0) {
    const int error = errno;
    // Only ENOMEM is handled as a known rejection. The result copy can fail
    // after delivery, so other errors must not free or resubmit the payload.
    if (error == ENOMEM) throw PublishRejected{};
    throw std::system_error(error, std::generic_category(), "IPC publication outcome unknown");
  }

  tracepoint(agnocast, agnocast_publish, this, publish_msg_args.ret_entry_id);

  return publish_msg_args;
}

uint32_t IpcPublisher::get_subscription_count() const
{
  union ioctl_get_subscriber_num_args args = {};
  args.topic_name = {topic_name_.c_str(), topic_name_.size()};
  if (ioctl(agnocast_fd, AGNOCAST_GET_SUBSCRIBER_NUM_CMD, &args) < 0) {
    RCUTILS_LOG_ERROR_NAMED(ipc_logger, "AGNOCAST_GET_SUBSCRIBER_NUM_CMD failed: %s", strerror(errno));
    close(agnocast_fd);
    exit(EXIT_FAILURE);
  }

  return args.ret_other_process_subscriber_num + args.ret_same_process_subscriber_num;
}

#endif

ipc_shared_ptr<void> IpcPublisher::borrow_loaned_message(size_t size)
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
