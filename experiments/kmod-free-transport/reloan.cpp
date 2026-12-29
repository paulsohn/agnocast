#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <iox2/iceoryx2.hpp>
#include <utility>

int main()
{
  namespace ix = iox2;
  auto node = ix::NodeBuilder().create<ix::ServiceType::Ipc>().value();
  auto service = node.service_builder(ix::ServiceName::create("experiment/reloan").value())
                     .publish_subscribe<uint64_t>()
                     .max_publishers(1)
                     .max_subscribers(1)
                     .history_size(0)
                     .subscriber_max_borrowed_samples(2)
                     .subscriber_max_buffer_size(1)
                     .create()
                     .value();
  auto reader = service.subscriber_builder().create().value();
  auto writer = service.publisher_builder().max_loaned_samples(1).create().value();
  auto publish = [&](uint64_t value) {
    auto loan = writer.loan().value();
    loan.payload_mut() = value;
    auto address = reinterpret_cast<uintptr_t>(&loan.payload_mut());
    if (ix::send(std::move(loan)).value() != 1)
      std::abort();
    return address;
  };
  auto first = publish(1);
  auto held = reader.receive().value();
  if (!held.has_value())
    return 1;
  for (int i = 0; i < 64; ++i) {
    if (publish(2) == first || held->payload() != 1)
      return 2;
    auto next = reader.receive().value();
    if (!next.has_value() || next->payload() != 2)
      return 3;
  }
  // Release two different slots before the next loan. A reuse-based
  // collector must eventually see both to retire both external objects.
  auto second = publish(4);
  auto also_held = reader.receive().value();
  if (second == first || !also_held.has_value())
    return 5;
  held.reset();
  also_held.reset();
  writer.update_connections().value();
  unsigned reused = 0, other = 0;
  for (int i = 0; i < 64; ++i) {
    auto address = publish(3);
    if (address == first)
      ++reused;
    if (address == second)
      ++other;
    auto next = reader.receive().value();
    if (!next.has_value() || next->payload() != 3)
      return 4;
  }
  std::cout << "address reuse while held 0/64, after release first " << reused << "/64 second "
            << other << "/64\n";
}
