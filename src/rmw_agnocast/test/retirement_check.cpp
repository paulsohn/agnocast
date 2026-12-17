#include "rmw_agnocast.hpp"

#include <rclcpp/rclcpp.hpp>
#include <std_msgs/msg/u_int64.hpp>

#include <chrono>
#include <future>
#include <iostream>
#include <thread>

namespace
{
using namespace std::chrono_literals;
using Message = std_msgs::msg::UInt64;

void require(bool ok, const char * message)
{
  if (!ok) {
    std::cerr << message << std::endl;
    std::_Exit(1);
  }
}

// Keep the sender independent so its context cannot mask a leaked receiver.
void check_retirement(rclcpp::Publisher<Message> & sender, const char * topic, bool inline_fini)
{
  auto context = std::make_shared<rclcpp::Context>();
  context->init(0, nullptr);
  auto node = std::make_shared<rclcpp::Node>("receiver", rclcpp::NodeOptions().context(context));
  auto sub = node->create_subscription<Message>(topic, 1, [](const Message &) {});
  auto * rmw = rcl_context_get_rmw_context(context->get_rcl_context().get());
  std::weak_ptr<rmw_agnocast::GraphCache> cache =
    reinterpret_cast<rmw_agnocast::Context *>(rmw->impl)->graph_cache;
  require(!cache.expired(), "missing receiver graph cache");

  std::promise<void> released;
  auto done = released.get_future();
  // Resetting the subscription destroys its stored callback. Keep the captures
  // in this scope so the rest of the notification can still use them.
  auto release = [&] {
    sub.reset();
    node.reset();
    require(context->shutdown("reader retired"), "shutdown failed");
    if (inline_fini) context.reset();
    released.set_value();
  };
  sub->set_on_new_message_callback([&release](size_t) { release(); });
  sender.publish(Message{});
  require(done.wait_for(3s) == std::future_status::ready, "reader did not retire");
  if (!inline_fini) context.reset();
  const auto deadline = std::chrono::steady_clock::now() + 3s;
  while (!cache.expired() || sender.get_subscription_count()) {
    require(std::chrono::steady_clock::now() < deadline, "receiver resources retained");
    std::this_thread::sleep_for(1ms);
  }
}
}  // namespace

int main(int argc, char ** argv)
{
  if (argc != 2) return 1;
  rclcpp::init(argc, argv);
  auto node = std::make_shared<rclcpp::Node>("sender");
  auto sender = node->create_publisher<Message>(argv[1], 1);
  check_retirement(*sender, argv[1], false);
  // A second inline release also exercises joining the previous worker.
  check_retirement(*sender, argv[1], true);
  check_retirement(*sender, argv[1], true);
  rclcpp::shutdown();
}
