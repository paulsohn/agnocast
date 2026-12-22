#include "endpoints.hpp"

#include <rclcpp/rclcpp.hpp>
#include <std_msgs/msg/string.hpp>

#include <chrono>
#include <stdexcept>
#include <thread>

namespace
{
using namespace std::chrono_literals;
using Message = std_msgs::msg::String;

void require(bool ok, const char * message)
{
  if (!ok) throw std::runtime_error(message);
}

/// Advance by observed admissions, independent of worker scheduling.
void wait_for_sequence(rmw_agnocast::endpoints::Reader & reader, uint64_t sequence)
{
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  while (std::chrono::steady_clock::now() < deadline) {
    {
      std::lock_guard lock(reader.context->mutex);
      require(!reader.admission_loss->total, "unexpected loss at queue bound");
      if (reader.sequence == sequence) return;
    }
    std::this_thread::sleep_for(1ms);
  }
  throw std::runtime_error("missing admission");
}

/// With two slots, an expired front must give way before reporting overflow.
void check_queue(rclcpp::Node & node)
{
  auto qos = rclcpp::QoS(rclcpp::KeepAll()).reliable().transient_local();
  auto sub = node.create_subscription<Message>("/queue", qos, [](const Message &) {});
  auto pub = node.create_publisher<Message>("/queue", rclcpp::QoS(4).transient_local());
  auto raw = rcl_subscription_get_rmw_handle(sub->get_subscription_handle().get());
  auto & reader = *static_cast<rmw_agnocast::endpoints::Reader *>(raw->data);
  require(reader.history_limit == 2 && reader.admission_loss, "expected two slots");
  for (int i = 1; i <= 3; ++i) {
    Message message;
    message.data = std::to_string(i);
    pub->publish(message);
    wait_for_sequence(reader, i);
    if (i == 2) {
      // Only the local queue metadata changes. Never mutate a shared message.
      std::lock_guard lock(reader.context->mutex);
      require(reader.pending.size() == 2, "queue should be full");
      reader.pending.front().header.expiry = 1;
    }
  }
  Message message;
  bool taken = false;
  for (int i = 2; i <= 3; ++i) {
    require(rmw_take(raw, &message, &taken, nullptr) == RMW_RET_OK && taken &&
            message.data == std::to_string(i), "surviving samples out of order");
  }
  require(rmw_take(raw, &message, &taken, nullptr) == RMW_RET_OK && !taken, "queue not empty");
}
}  // namespace

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  {
    rclcpp::Node node("queue_expiry");
    check_queue(node);
  }
  rclcpp::shutdown();
}
