#include <agnocast/ipc_publisher.hpp>
#include <agnocast/ipc_subscription.hpp>
#include <rmw/qos_profiles.h>
#include <cstdio>
#include <system_error>

static void transfer(const char * topic)
{
  const auto qos = rmw_qos_profile_default;
  agnocast::IpcSubscription reader("/reader", topic, qos, false);
  agnocast::IpcPublisher writer("/writer", topic, qos);
  auto sample = writer.borrow_loaned_message(sizeof(int));
  new (sample.get()) int(42);
  writer.publish(std::move(sample), [](void * p) { ::operator delete(p); });
  bool received = false;
  reader.receive([&](auto loan) { received = *static_cast<const int *>(loan.get()) == 42; });
  if (!received) throw std::runtime_error("missing sample");
}

int main()
{
  try {
    transfer("/active/fault");
    return 1;
  } catch (const std::system_error & error) {
    std::printf("Injected failure: %s\n", error.what());
    if (error.code().value() != ENOMEM) return 2;
  }
  try {
    transfer("/unrelated");
  } catch (const std::exception & error) {
    std::printf("Unrelated transfer failed: %s\n", error.what());
    return 3;
  }
  std::puts("Unrelated transfer succeeded");
}
