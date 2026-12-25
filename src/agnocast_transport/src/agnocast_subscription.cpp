#include "agnocast/ipc_endpoints.hpp"
#include "agnocast/ipc_subscription.hpp"

#include <sys/eventfd.h>

#include <array>
#include <system_error>
#include <vector>

namespace agnocast
{
IpcSubscription::IpcSubscription(
  const std::string & node_name, const std::string & topic, const rmw_qos_profile_t & qos,
  bool ignore_local)
: topic_name_(topic)
{
  ioctl_add_subscriber_args args{};
  ipc_depth(qos);
  // A late joiner must probe retained history even if the publisher stays idle.
  notify_eventfd_ = eventfd(qos.durability == RMW_QOS_POLICY_DURABILITY_TRANSIENT_LOCAL ? 1 : 0, EFD_CLOEXEC | EFD_NONBLOCK);
  if (notify_eventfd_ < 0) {
    throw std::system_error(errno, std::generic_category(), "create IPC event descriptor");
  }
  if (ipc::add_subscriber(
        args, topic_name_, node_name, qos, notify_eventfd_, ignore_local, false) < 0) {
    const int error = errno;
    close(notify_eventfd_);
    throw std::system_error(error, std::generic_category(), "register IPC subscription");
  }
  id_ = args.ret_id;
}

IpcSubscription::~IpcSubscription()
{
  ioctl_remove_subscriber_args args{};
  args.topic_name = {topic_name_.c_str(), topic_name_.size()};
  args.subscriber_id = id_;
  if (ioctl(agnocast_fd, AGNOCAST_REMOVE_SUBSCRIBER_CMD, &args) < 0) {
    RCUTILS_LOG_ERROR_NAMED(ipc_logger, "remove IPC subscription: %s", strerror(errno));
  }
  close(notify_eventfd_);
}

uint32_t IpcSubscription::get_publisher_count() const
{
  ioctl_get_publisher_num_args args{};
  args.topic_name = {topic_name_.c_str(), topic_name_.size()};
  if (ioctl(agnocast_fd, AGNOCAST_GET_PUBLISHER_NUM_CMD, &args) < 0) {
    RCUTILS_LOG_ERROR_NAMED(ipc_logger, "AGNOCAST_GET_PUBLISHER_NUM_CMD failed: %s", strerror(errno));
    close(agnocast_fd);
    exit(EXIT_FAILURE);
  }
  return args.ret_publisher_num;
}

void IpcSubscription::notify()
{
  while (eventfd_write(fd(), 1) < 0) {
    if (errno == EINTR) continue;
    if (errno == EAGAIN) return;  // The counter is already readable.
    throw std::system_error(errno, std::generic_category(), "signal IPC subscription");
  }
}

namespace
{
// Protected by mmap_mtx. The driver sends a mapping record only once per
// process, even when another subscription receives the next sample.
struct FailedPool
{
  publisher_shm_info pool;
  int error;
};

// A take and a batch share one mapping table and one cursor lock.
bool incomplete = false;
std::vector<FailedPool> unavailable;

template<typename Args>
void read_and_map(Args & batch, uint16_t & granted)
{
  std::array<publisher_shm_info, MAX_PUBLISHER_NUM> publishers;
  batch.pub_shm_info_addr = reinterpret_cast<uint64_t>(publishers.data());
  batch.pub_shm_info_size = publishers.size();

  std::lock_guard lock(mmap_mtx);
  constexpr bool take = std::is_same_v<Args, ioctl_take_msg_args>;
  if (incomplete) {
    throw std::system_error(EIO, std::generic_category(), "restart after incomplete mapping");
  }

  // If the ioctl result or our record of a failed range is lost, no reader
  // can establish whether a future sample is mapped. Stop new receives.
  incomplete = true;
  if (ioctl(agnocast_fd, take ? AGNOCAST_TAKE_MSG_CMD : AGNOCAST_RECEIVE_MSG_CMD, &batch) < 0) {
    const int error = errno;
    // Both 3.0.0 handlers return ENOMEM only for scratch allocation,
    // before moving the cursor or reporting a mapping. Other failures may
    // lose a mapping record and must still stop process-wide reception.
    if (error == ENOMEM) incomplete = false;
    throw std::system_error(error, std::generic_category(), "receive IPC batch");
  }
  if constexpr (take) {
    granted = batch.ret_addr != 0;
  } else {
    granted = batch.ret_entry_num;
  }
  for (uint32_t i = 0; i < batch.ret_pub_shm_num; ++i) {
    const auto & pub = publishers[i];
    try {
      map_read_only_area(pub.pid, pub.shm_addr, pub.shm_size);
    } catch (const std::system_error & e) {
      unavailable.push_back({pub, e.code().value()});
    }
  }
  incomplete = false;

  // The driver pins the address range for this process. A failed first
  // mapping has consumed its mapping record and must never expose a raw address.
  if (unavailable.empty()) return;
  for (uint16_t i = 0; i < granted; ++i) {
    uint64_t address;
    if constexpr (take) {
      address = batch.ret_addr;
    } else {
      address = batch.ret_entry_addrs[i];
    }
    for (const auto & failed : unavailable) {
      const auto & pool = failed.pool;
      if (address >= pool.shm_addr && address - pool.shm_addr < pool.shm_size) {
        throw std::system_error(
          failed.error, std::generic_category(), "publisher pool unavailable");
      }
    }
  }
}
}  // namespace

void receive_and_map(ioctl_receive_msg_args & batch, uint16_t & granted)
{
  read_and_map(batch, granted);
}

void take_and_map(ioctl_take_msg_args & sample)
{
  uint16_t granted = 0;
  read_and_map(sample, granted);
}

void IpcSubscription::receive(const std::function<void(Loan)> & admit)
{
  eventfd_t counter;
  while (eventfd_read(fd(), &counter) < 0) {
    if (errno == EINTR) continue;
    if (errno == EAGAIN) return;  // Another waiter already drained this event.
    throw std::system_error(errno, std::generic_category(), "read IPC subscription");
  }

  ioctl_receive_msg_args batch{};
  batch.topic_name = {topic_name_.c_str(), topic_name_.size()};
  batch.subscriber_id = id_;

  // A successful receive grants the entire batch before mapping. On failure
  // release all unclaimed entries after dropping the process mapping lock.
  uint16_t granted = 0;
  uint16_t next = 0;
  try {
    receive_and_map(batch, granted);
    if (batch.ret_call_again) notify();
    while (next < granted) {
      Loan sample(
        reinterpret_cast<const void *>(batch.ret_entry_addrs[next]), topic_name_, id_,
        batch.ret_entry_ids[next]);
      ++next;
      admit(std::move(sample));
    }
  } catch (...) {
    for (; next < granted; ++next)
      release_subscriber_reference(topic_name_, id_, batch.ret_entry_ids[next]);
    throw;
  }
}

}  // namespace agnocast
