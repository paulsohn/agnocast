#include "rmw_agnocast.hpp"

#include <rclcpp/rclcpp.hpp>
#include <rclcpp/executors/events_cbg_executor/events_cbg_executor.hpp>
#include <std_msgs/msg/int32.hpp>

#include <chrono>
#include <future>
#include <iostream>
#include <thread>

namespace
{
using namespace std::chrono_literals;
using Msg = std_msgs::msg::Int32;

/// A blocked callback must not stop its reader. A second wait set watches
/// two ordinary subscriptions so the waiting thread cannot acquire a route.
bool exercise(rclcpp::Executor & executor)
{
  auto node = std::make_shared<rclcpp::Node>("admission_check");
  std::promise<void> entered, release, finished;
  auto gate = release.get_future().share();
  std::vector<int> seen;
  auto sub = node->create_subscription<Msg>("active", 8, [&](const Msg & msg) {
    seen.push_back(msg.data);
    if (msg.data == 1) {
      entered.set_value();
      gate.wait();
    }
    if (msg.data == 2) finished.set_value();
  });
  auto idle = node->create_subscription<Msg>("idle", 8, [](const Msg &) {});
  auto pub = node->create_publisher<Msg>("active", 8);
  auto context = node->get_node_base_interface()->get_context()->get_rcl_context();
  auto set = rmw_create_wait_set(rcl_context_get_rmw_context(context.get()), 2);
  if (!set) return false;
  auto raw = rcl_subscription_get_rmw_handle(sub->get_subscription_handle().get());
  void * readers[]{raw->data, rcl_subscription_get_rmw_handle(idle->get_subscription_handle().get())->data};
  rmw_subscriptions_t subs{2, readers};
  rmw_time_t timeout{3, 0};
  executor.add_node(node);
  std::thread spin([&] { executor.spin(); });
  Msg message;
  message.data = 1;
  pub->publish(message);
  bool ok = entered.get_future().wait_for(3s) == std::future_status::ready;
  if (ok) {
    message.data = 2;
    pub->publish(message);
    ok = rmw_wait(&subs, nullptr, nullptr, nullptr, nullptr, set, &timeout) == RMW_RET_OK &&
         readers[0] == raw->data && !readers[1];
  }
  release.set_value();
  ok = ok && finished.get_future().wait_for(3s) == std::future_status::ready;
  executor.cancel();
  spin.join();
  executor.remove_node(node);
  return rmw_destroy_wait_set(set) == RMW_RET_OK && ok && seen == std::vector<int>{1, 2};
}
/// Make a polling wait and a second wait observe the same publication before
/// either can take it. Alternate competing pollers with a queue-only observer.
bool paired_waits()
{
  auto node = std::make_shared<rclcpp::Node>("paired_waits");
  auto sub = node->create_subscription<Msg>("active", 8, [](const Msg &) {});
  auto idle = node->create_subscription<Msg>("idle", 8, [](const Msg &) {});
  auto pub = node->create_publisher<Msg>("active", 8);
  auto context = node->get_node_base_interface()->get_context()->get_rcl_context();
  auto * raw = rcl_context_get_rmw_context(context.get());
  auto & state = *reinterpret_cast<rmw_agnocast::Context *>(raw->impl);
  auto * active_data = rcl_subscription_get_rmw_handle(sub->get_subscription_handle().get())->data;
  auto * idle_data = rcl_subscription_get_rmw_handle(idle->get_subscription_handle().get())->data;
  auto * first = rmw_create_wait_set(raw, 2);
  auto * second = rmw_create_wait_set(raw, 2);
  if (!first || !second) return false;
  auto wait = [&](rmw_wait_set_t * set, bool multi) {
    void * inputs[]{active_data, idle_data};
    rmw_subscriptions_t subs{multi ? 2u : 1u, inputs};
    rmw_time_t timeout{2, 0};
    return rmw_wait(&subs, nullptr, nullptr, nullptr, nullptr, set, &timeout) == RMW_RET_OK &&
           inputs[0] == active_data && (!multi || !inputs[1]);
  };
  bool ok = true;
  for (int i = 0; i < 64 && ok; ++i) {
    auto a = std::async(std::launch::async, wait, first, false);
    auto b = std::async(std::launch::async, wait, second, i % 2 != 0);
    const auto deadline = std::chrono::steady_clock::now() + 1s;
    while (true) {
      {
        std::lock_guard lock(state.mutex);
        if (state.waits.registered() == 2) break;
      }
      if (std::chrono::steady_clock::now() >= deadline) {
        ok = false;
        break;
      }
      std::this_thread::yield();
    }
    // Space the last two arrivals so the first wait set observes recent traffic.
    if (i >= 62) std::this_thread::sleep_for(10ms);
    Msg msg;
    msg.data = i;
    const auto wake_deadline = std::chrono::steady_clock::now() + 1s;
    pub->publish(msg);
    const bool woke_a = a.get();
    const bool woke_b = b.get();
    rclcpp::MessageInfo info;
    Msg received;
    ok = ok && woke_a && woke_b && std::chrono::steady_clock::now() < wake_deadline &&
         sub->take(received, info) && received.data == i &&
         !sub->take(received, info);
  }
  // Short internal polls must neither report readiness nor end this wait early.
  if (ok) {
    void * inputs[]{active_data};
    rmw_subscriptions_t subs{1, inputs};
    rmw_time_t timeout{0, 20000000};
    const auto start = std::chrono::steady_clock::now();
    const auto result = rmw_wait(&subs, nullptr, nullptr, nullptr, nullptr, first, &timeout);
    ok = result == RMW_RET_TIMEOUT && !inputs[0] && std::chrono::steady_clock::now() - start >= 20ms;
  }
  const auto r1 = rmw_destroy_wait_set(first);
  const auto r2 = rmw_destroy_wait_set(second);
  return ok && r1 == RMW_RET_OK && r2 == RMW_RET_OK;
}
}  // namespace

int main(int argc, char ** argv)
{
  if (argc != 2) return 2;
  rclcpp::init(argc, argv);
  const std::string mode = argv[1];
  using namespace rclcpp::executors;
  std::unique_ptr<rclcpp::Executor> executor;
  if (mode == "admission_single") executor = std::make_unique<SingleThreadedExecutor>();
  if (mode == "admission_multi")
    executor = std::make_unique<MultiThreadedExecutor>(rclcpp::ExecutorOptions{}, 2);
  if (mode == "admission_events") executor = std::make_unique<EventsCBGExecutor>();
  bool ok = mode == "admission_pair" ? paired_waits() : executor && exercise(*executor);
  executor.reset();
  rclcpp::shutdown();
  return ok ? 0 : 1;
}
