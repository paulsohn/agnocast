#include "agnocast/ipc_publisher.hpp"
#include "agnocast/ipc_subscription.hpp"

#include <array>
#include <poll.h>
#include <rmw/qos_profiles.h>

#include <memory>
#include <stdexcept>
#include <thread>

namespace
{
bool routes_allocations()
{
  auto data = std::make_unique<char[]>(4096);
  return agnocast::is_in_local_mempool(data.get(), 4096);
}
}  // namespace

/// Exercise the actual heaphook and driver, without a node or executor.
int main()
{
  using namespace agnocast;
  if (agnocast_fd < 0) {
    std::fprintf(stderr, "Run with the matching Agnocast heaphook in LD_PRELOAD.\n");
    return 77;
  }
  // Returning a loan on a worker must update the origin's scope and leave
  // the worker's own allocator unchanged.
  {
    PublisherAllocationScope fixed(false);
    if (routes_allocations()) return 16;
    auto first = std::make_unique<PublisherAllocationScope>(true);
    auto second = std::make_unique<PublisherAllocationScope>(true);
    bool worker_shared = false;
    std::thread worker([&] {
      first.reset();
      worker_shared = routes_allocations();
    });
    worker.join();
    if (worker_shared || !routes_allocations()) return 17;
    second.reset();
    if (routes_allocations()) return 18;
  }
  const std::string topic = "/ipc_test_" + std::to_string(getpid());
  constexpr uint32_t count = MAX_RECEIVE_NUM + 3;
  auto qos = rmw_qos_profile_default;
  qos.depth = count;
  qos.durability = RMW_QOS_POLICY_DURABILITY_TRANSIENT_LOCAL;
  IpcPublisher writer("/writer", topic, qos);
  auto release = [](void * ptr) { ::operator delete(ptr); };
  auto cancelled = writer.borrow_loaned_message(sizeof(uint32_t));
  if (!is_in_local_mempool(cancelled.get(), sizeof(uint32_t)) ||
      is_in_local_mempool(&writer, 1) || is_in_local_mempool(cancelled.get(), SIZE_MAX) ||
      is_in_local_mempool(cancelled.get(), 0)) return 10;
  const auto range = local_pool_range();
  if (!range.contains(cancelled.get(), sizeof(uint32_t)) ||
      !range.contains(reinterpret_cast<const void *>(range.begin), range.bytes) ||
      !range.contains(reinterpret_cast<const void *>(range.begin + range.bytes - 1), 1) ||
      range.contains(reinterpret_cast<const void *>(range.begin - 1), 1) ||
      range.contains(reinterpret_cast<const void *>(range.begin + range.bytes - 1), 2) ||
      range.contains(nullptr, 1) || range.contains(cancelled.get(), SIZE_MAX) ||
      range.contains(cancelled.get(), 0) || PoolRange{}.contains(cancelled.get(), 1)) return 19;
  auto alias = cancelled;
  writer.cancel_message(std::move(cancelled), release);
  if (alias) return 1;

  // A late joiner must receive the entire history without another publication.
  for (uint32_t i = 0; i < count; ++i) {
    auto sample = writer.borrow_loaned_message(sizeof(uint32_t));
    new (sample.get()) uint32_t(i);
    alias = sample;
    writer.publish(std::move(sample), release);
    if (alias) return 2;
  }
  {
    IpcSubscription reader("/reader", topic, qos, false);
    if (reader.get_publisher_count() != 1 || writer.get_subscription_count() != 1) return 3;
    pollfd ready{reader.fd(), POLLIN, 0};
    uint32_t received = 0;
    IpcSubscription::Loan first;
    while (received < count) {
      if (poll(&ready, 1, 1000) != 1 || !(ready.revents & POLLIN)) return 4;
      reader.receive([&](IpcSubscription::Loan sample) {
        if (!received) first = sample;
        if (*static_cast<const uint32_t *>(sample.get()) != received++) {
          throw std::runtime_error("out-of-order retained sample");
        }
      });
    }
    if (*static_cast<const uint32_t *>(first.get()) != 0) return 5;
  }
  if (writer.get_subscription_count() != 0) return 6;

  // Admission can fail after the kernel has granted a full batch of loans.
  // The next batch must remain readable even without another publication.
  IpcSubscription reader("/throwing_reader", topic, qos, false);
  struct Rejected
  {
  };
  try {
    reader.receive([](IpcSubscription::Loan) { throw Rejected{}; });
    return 7;
  } catch (const Rejected &) {
  }
  IpcSubscription::Loan held;
  uint32_t next = MAX_RECEIVE_NUM;
  reader.receive([&](IpcSubscription::Loan sample) {
    if (*static_cast<const uint32_t *>(sample.get()) != next++) {
      throw std::runtime_error("incorrect batch continuation");
    }
    held = std::move(sample);
  });
  if (next != count) return 8;

  // Stock drivers only unregister in the destructor. With retirement support,
  // prove that repeated batches reclaim exactly the unreferenced entries.
  if (ioctl(agnocast_fd, AGNOCAST_HAS_DEFERRED_HISTORY_CMD, 0) == 0) {
    static_assert(count > MAX_RELEASE_NUM);
    std::array<bool, count> released{};
    auto reclaim = [&](void * ptr) {
      const auto index = *static_cast<const uint32_t *>(ptr);
      if (index >= count || released[index]) throw std::runtime_error("invalid history return");
      released[index] = true;
      release(ptr);
    };
    if (!writer.remove_and_release(reclaim) || released.back()) return 11;
    for (uint32_t i = 0; i < count - 1; ++i) {
      if (!released[i]) return 12;
    }
    if (*static_cast<const uint32_t *>(held.get()) != count - 1) return 13;
    held.reset();
    if (writer.remove_and_release(reclaim) || !released.back()) return 14;
    if (writer.remove_and_release(reclaim)) return 15;
    std::puts("Deferred history returned exactly once after the final loan");
  }
  return 0;
}
