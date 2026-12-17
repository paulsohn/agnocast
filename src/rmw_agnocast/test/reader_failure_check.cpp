#include "endpoints.hpp"

#include <rclcpp/rclcpp.hpp>
#include <std_msgs/msg/string.hpp>

#include <iostream>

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
  {
    // Fail admission before the sample enters the queue. No production test hook.
    std::lock_guard lock(reader.context->mutex);
    reader.filter.matches = [alloc](const void *) -> bool {
      if (alloc) throw std::bad_alloc();
      throw std::runtime_error("admission failure");
    };
  }
  auto context = node->get_node_base_interface()->get_context()->get_rcl_context();
  auto set = rmw_create_wait_set(rcl_context_get_rmw_context(context.get()), 1);
  if (!set) return 2;
  Msg msg;
  bool taken = true;
  pub->publish(msg);
  if (direct && !std::getenv("CHECK_WAIT_FIRST")) {
    if (rmw_take(raw, &msg, &taken, nullptr) != expected || taken) return 3;
    rmw_reset_error();
  }
  void * slot = raw->data;
  rmw_subscriptions_t subs{1, &slot};
  rmw_time_t limit{2, 0};
  if (rmw_wait(&subs, nullptr, nullptr, nullptr, nullptr, set, &limit) != RMW_RET_OK || !slot)
    return 4;
  // A failed reader stays ready without another publication.
  rmw_time_t immediate{};
  slot = raw->data;
  if (rmw_wait(&subs, nullptr, nullptr, nullptr, nullptr, set, &immediate) != RMW_RET_OK || !slot)
    return 12;
  taken = true;
  if (rmw_take(raw, &msg, &taken, nullptr) != expected || taken) return 5;
  std::cout << "typed " << rmw_get_error_string().str << std::endl;
  rmw_reset_error();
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
  // Reuse the publisher and wait set. The failed subscription must leave
  // neither a pending wake nor an error on the replacement subscription.
  sub.reset();
  sub = node->create_subscription<Msg>("/failure", 4, [](const Msg &) {});
  raw = rcl_subscription_get_rmw_handle(sub->get_subscription_handle().get());
  slot = raw->data;
  if (rmw_wait(&subs, nullptr, nullptr, nullptr, nullptr, set, &immediate) != RMW_RET_TIMEOUT)
    return 8;
  slot = raw->data;
  msg.data = "recovered";
  pub->publish(msg);
  if (rmw_wait(&subs, nullptr, nullptr, nullptr, nullptr, set, &limit) != RMW_RET_OK || !slot)
    return 9;
  Msg received;
  if (rmw_take(raw, &received, &taken, nullptr) != RMW_RET_OK || !taken || received.data != msg.data)
    return 10;
  if (rmw_destroy_wait_set(set) != RMW_RET_OK) return 11;
  rclcpp::shutdown();
  std::cout << "passed direct=" << direct << " alloc=" << alloc << std::endl;
}
