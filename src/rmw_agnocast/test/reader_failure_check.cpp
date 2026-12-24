#include "endpoints.hpp"

#include <rclcpp/rclcpp.hpp>
#include <std_msgs/msg/string.hpp>

#include <chrono>
#include <iostream>
#include <thread>

int main(int argc, char ** argv)
{
  using Msg = std_msgs::msg::String;
  rclcpp::init(argc, argv);
  auto node = std::make_shared<rclcpp::Node>("reader_failure");
  const bool direct = std::getenv("AGNOCAST_RMW_POLL_TOPIC");
  const bool alloc = std::getenv("FAIL_ALLOC");
  const auto expected = alloc ? RMW_RET_BAD_ALLOC : RMW_RET_ERROR;
  auto sub = node->create_subscription<Msg>("/failure", 4, [](const Msg &) {});
  auto pub = node->create_publisher<Msg>("/failure", 4);
  auto raw = rcl_subscription_get_rmw_handle(sub->get_subscription_handle().get());
  auto & reader = *static_cast<rmw_agnocast::endpoints::Reader *>(raw->data);
  if (reader.direct != direct) return 1;
  auto context = node->get_node_base_interface()->get_context()->get_rcl_context();
  auto set = rmw_create_wait_set(rcl_context_get_rmw_context(context.get()), 1);
  if (!set) return 2;
  auto other = rmw_create_wait_set(rcl_context_get_rmw_context(context.get()), 1);
  if (!other) return 13;
  auto wait_for = [&](rmw_wait_set_t * target, rmw_time_t timeout, bool expect_ready) {
    void * slot = raw->data;
    rmw_subscriptions_t subs{1, &slot};
    auto result = rmw_wait(&subs, nullptr, nullptr, nullptr, nullptr, target, &timeout);
    return expect_ready ? result == RMW_RET_OK && slot == raw->data
                        : result == RMW_RET_TIMEOUT && !slot;
  };
  Msg msg;
  bool taken = true;
  rmw_time_t limit{2, 0};
  rmw_time_t immediate{};
  void * held = nullptr;
  if (!direct) {
    // Keep one loan in the application and a second sample queued across failure.
    pub->publish(msg);
    if (!wait_for(set, limit, true) ||
        rmw_take_loaned_message(raw, &held, &taken, nullptr) != RMW_RET_OK || !taken)
      return 16;
    pub->publish(msg);
    if (!wait_for(set, limit, true)) return 17;
  }
  {
    // Fail admission before the sample enters the queue. No production test hook.
    std::lock_guard lock(reader.context->mutex);
    reader.filter.matches = [alloc](const void *) -> bool {
      if (alloc) throw std::bad_alloc();
      throw std::runtime_error("admission failure");
    };
  }
  pub->publish(msg);
  if (!direct) {
    // Readiness alone cannot distinguish the queued sample from the terminal error.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    for (;;) {
      {
        std::lock_guard lock(reader.context->mutex);
        if (reader.failure) {
          if (reader.samples.front()) return 18;
          break;
        }
      }
      if (std::chrono::steady_clock::now() >= deadline) return 19;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }
  if (!direct || std::getenv("CHECK_WAIT_FIRST")) {
    // Observing readiness does not consume the error. Only the first take does.
    if (!wait_for(set, limit, true) || !wait_for(other, immediate, true)) return 4;
  }
  taken = true;
  if (rmw_take(raw, &msg, &taken, nullptr) != expected || taken) return 5;
  std::cout << "typed " << rmw_get_error_string().str << std::endl;
  rmw_reset_error();
  if (!wait_for(set, immediate, false) || !wait_for(other, immediate, false)) return 12;
  // A later publication may leave the old native descriptor readable.
  pub->publish(msg);
  if (!wait_for(set, {0, 20000000}, false) || !wait_for(other, immediate, false)) return 14;
  if (rmw_destroy_wait_set(other) != RMW_RET_OK) return 15;
  // Explicit takes keep returning the original failure after acknowledgement.
  auto bytes = rmw_get_zero_initialized_serialized_message();
  taken = true;
  if (rmw_take_serialized_message(raw, &bytes, &taken, nullptr) != expected || taken) return 6;
  rmw_reset_error();
  void * dest = &msg;
  auto alloc_fn = rcutils_get_default_allocator();
  rmw_message_info_t info{};
  rmw_message_sequence_t messages{&dest, 0, 1, &alloc_fn};
  rmw_message_info_sequence_t infos{&info, 0, 1, &alloc_fn};
  size_t count = 1;
  if (rmw_take_sequence(raw, 1, &messages, &infos, &count, nullptr) != expected || count) return 7;
  rmw_reset_error();
  if (held && rmw_return_loaned_message_from_subscription(raw, held) != RMW_RET_OK)
    return 20;
  // Reuse the publisher and wait set. The failed subscription must leave
  // neither a pending wake nor an error on the replacement subscription.
  sub.reset();
  sub = node->create_subscription<Msg>("/failure", 4, [](const Msg &) {});
  raw = rcl_subscription_get_rmw_handle(sub->get_subscription_handle().get());
  if (!wait_for(set, immediate, false)) return 8;
  msg.data = "recovered";
  pub->publish(msg);
  if (!wait_for(set, limit, true)) return 9;
  Msg received;
  if (rmw_take(raw, &received, &taken, nullptr) != RMW_RET_OK || !taken || received.data != msg.data)
    return 10;
  if (rmw_destroy_wait_set(set) != RMW_RET_OK) return 11;
  rclcpp::shutdown();
  std::cout << "passed direct=" << direct << " alloc=" << alloc << std::endl;
}
