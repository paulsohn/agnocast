#include <rclcpp/rclcpp.hpp>
#include <rclcpp/executors/events_cbg_executor/events_cbg_executor.hpp>

#include <std_msgs/msg/int32.hpp>
#include <std_srvs/srv/set_bool.hpp>

#include <atomic>
#include <filesystem>
#include <iostream>
#include <thread>

using namespace std::chrono_literals;
using Msg = std_msgs::msg::Int32;
using Service = std_srvs::srv::SetBool;

size_t eventfd_count()
{
  size_t count = 0;
  for (const auto & entry : std::filesystem::directory_iterator("/proc/self/fd")) {
    std::error_code ec;
    if (std::filesystem::read_symlink(entry.path(), ec) == "anon_inode:[eventfd]") ++count;
  }
  return count;
}

/// Exercise callback registration before and after the reader has queued data.
int check_events(const rclcpp::Node::SharedPtr & node, const char * topic)
{
  std::vector<int> received;
  auto sub = node->create_subscription<Msg>(
    topic, 10, [&](const Msg & msg) { received.push_back(msg.data); });
  auto pub = node->create_publisher<Msg>(topic, 10);
  Msg sample;
  sample.data = 1;
  pub->publish(sample);
  // Admit the first sample without taking it before handing off to the event executor.
  rclcpp::WaitSet wait;
  wait.add_subscription(sub);
  if (wait.wait(2s).kind() != rclcpp::WaitResultKind::Ready) return 24;
  wait.remove_subscription(sub);
  {
    rclcpp::executors::EventsCBGExecutor executor(rclcpp::ExecutorOptions(), 1);
    executor.add_node(node);
    sample.data = 2;
    pub->publish(sample);
    auto end = std::chrono::steady_clock::now() + 2s;
    while (received.size() < 2 && std::chrono::steady_clock::now() < end)
      executor.spin_once(50ms);
    executor.remove_node(node);
  }
  if (received != std::vector<int>{1, 2}) return 25;
  rclcpp::executors::SingleThreadedExecutor executor;
  executor.add_node(node);
  sample.data = 3;
  pub->publish(sample);
  auto end = std::chrono::steady_clock::now() + 2s;
  while (received.size() < 3 && std::chrono::steady_clock::now() < end)
    executor.spin_once(50ms);
  return received == std::vector<int>{1, 2, 3} ? 0 : 26;
}

// Two independent wait sets must both see one queued sample. A third
// waiter in the same context should remain blocked until its guard fires.
bool check_shared_reader(const rclcpp::Node::SharedPtr & node, rmw_context_t * ctx)
{
  auto sub = node->create_subscription<Msg>("shared_reader", 1, [](const Msg &) {});
  auto other = node->create_subscription<Msg>("other_reader", 1, [](const Msg &) {});
  auto pub = node->create_publisher<Msg>("shared_reader", 1);
  auto guard = rmw_create_guard_condition(ctx);
  if (!guard) return false;
  auto raw = rcl_subscription_get_rmw_handle(sub->get_subscription_handle().get());
  auto idle = rcl_subscription_get_rmw_handle(other->get_subscription_handle().get());
  std::atomic<int> started{}, ready{};
  auto wait = [&](bool interested) {
    auto set = rmw_create_wait_set(ctx, 2);
    if (!set) return;
    void * readers[] = {idle->data, raw->data};
    rmw_subscriptions_t subs{interested ? 2u : 1u, readers};
    void * trigger = guard->data;
    rmw_guard_conditions_t guards{1, &trigger};
    rmw_time_t timeout{2, 0};
    ++started;
    auto result = rmw_wait(
      &subs, interested ? nullptr : &guards, nullptr, nullptr, nullptr, set, &timeout);
    if (rmw_destroy_wait_set(set) == RMW_RET_OK && result == RMW_RET_OK && !readers[0] &&
        (interested ? readers[1] == raw->data : trigger == guard->data))
      ++ready;
  };
  std::thread first(wait, true), second(wait, true), unrelated(wait, false);
  const auto end = std::chrono::steady_clock::now() + 1s;
  while (started < 3 && std::chrono::steady_clock::now() < end) std::this_thread::yield();
  std::this_thread::sleep_for(20ms);
  pub->publish(Msg{});
  first.join();
  second.join();
  const bool both = ready == 2;
  auto result = rmw_trigger_guard_condition(guard);
  unrelated.join();
  return rmw_destroy_guard_condition(guard) == RMW_RET_OK && result == RMW_RET_OK &&
         both && ready == 3;
}

int main(int argc, char ** argv)
{
  const char * topic = std::getenv("AGNOCAST_RMW_POLL_TOPIC");
  if (!topic) return 1;
  rclcpp::init(argc, argv);
  auto node = std::make_shared<rclcpp::Node>("poll_check");
  if (argc == 2 && std::string_view(argv[1]) == "events") {
    int result = check_events(node, topic);
    rclcpp::shutdown();
    return result;
  }
  auto context = node->get_node_base_interface()->get_context()->get_rcl_context();
  auto ctx = rcl_context_get_rmw_context(context.get());
  if (!check_shared_reader(node, ctx)) return 27;
  auto sub = node->create_subscription<Msg>(topic, 64, [](const Msg &) {});
  auto pub = node->create_publisher<Msg>(topic, rclcpp::QoS(64).deadline(120ms));
  auto server = node->create_service<Service>(
    "poll_rpc", [](Service::Request::SharedPtr, Service::Response::SharedPtr) {});
  auto client = node->create_client<Service>("poll_rpc");
  auto raw = rcl_subscription_get_rmw_handle(sub->get_subscription_handle().get());
  auto srv = rcl_service_get_rmw_handle(server->get_service_handle().get());
  auto guard = rmw_create_guard_condition(ctx);
  auto set = rmw_create_wait_set(ctx, 3);
  if (!guard || !set || !client->wait_for_service(2s)) return 2;
  void *subscription, *trigger, *service;
  auto wait = [&](const rmw_time_t * timeout, bool include_service = false) {
    subscription = raw->data;
    trigger = guard->data;
    service = srv->data;
    rmw_subscriptions_t subs{1, &subscription};
    rmw_guard_conditions_t guards{1, &trigger};
    rmw_services_t services{1, &service};
    return rmw_wait(
      &subs, &guards, include_service ? &services : nullptr, nullptr, nullptr, set, timeout);
  };
  rmw_time_t short_timeout{0, 30000000};
  auto start = std::chrono::steady_clock::now();
  if (wait(&short_timeout) != RMW_RET_TIMEOUT || subscription || trigger) return 3;
  if (std::chrono::steady_clock::now() - start < 30ms) return 12;
  // Retained mixed wait sets each own one descriptor until destruction. Idle
  // notifications accumulate, so guard-only and mixed waits must recheck readiness.
  const auto baseline = eventfd_count();
  for (int i = 0; i < 16; ++i) {
    auto second = rmw_create_wait_set(ctx, 2);
    if (!second) return 20;
    rmw_time_t immediate{};
    for (int repeat = 0; repeat < 3; ++repeat) {
      void * reader = raw->data;
      rmw_subscriptions_t readers{1, &reader};
      if (
        rmw_wait(&readers, nullptr, nullptr, nullptr, nullptr, second, &immediate) !=
          RMW_RET_TIMEOUT ||
        reader || eventfd_count() != baseline + 1)
        return 21;
      if (
        rmw_trigger_guard_condition(guard) != RMW_RET_OK || wait(&immediate) != RMW_RET_OK ||
        !trigger || subscription)
        return 22;
    }
    if (rmw_destroy_wait_set(second) != RMW_RET_OK || eventfd_count() != baseline) return 23;
  }
  std::cout << "wait-set descriptor lifetime and stale wake checks passed" << '\n';
  auto later = [](auto wake) {
    return std::thread([wake] {
      std::this_thread::sleep_for(30ms);
      wake();
    });
  };
  auto wake = later([&] {
    if (rmw_trigger_guard_condition(guard) != RMW_RET_OK) std::abort();
  });
  auto result = wait(nullptr);
  wake.join();
  if (result != RMW_RET_OK || subscription || !trigger) return 4;
  Msg sample;
  sample.data = 42;
  pub->publish(sample);
  if (rmw_trigger_guard_condition(guard) != RMW_RET_OK) return 5;
  rmw_time_t zero{};
  if (wait(&zero) != RMW_RET_OK || !subscription || !trigger) return 6;
  Msg received;
  bool taken{};
  if (rmw_take(raw, &received, &taken, nullptr) != RMW_RET_OK || !taken || received != sample)
    return 7;
  pub->publish(sample);
  if (rmw_take(raw, &received, &taken, nullptr) != RMW_RET_OK || !taken || received != sample)
    return 8;
  // Exceed MAX_RECEIVE_NUM on each of two compatible native durability routes.
  auto durable = node->create_publisher<Msg>(topic, rclcpp::QoS(64).transient_local());
  for (int seq = 0; seq < 16; ++seq) {
    sample.data = seq;
    pub->publish(sample);
    sample.data = 100 + seq;
    durable->publish(sample);
  }
  int volatile_seq = 0, durable_seq = 0;
  for (int i = 0; i < 32; ++i) {
    if (
      wait(&short_timeout) != RMW_RET_OK || !subscription ||
      rmw_take(raw, &received, &taken, nullptr) != RMW_RET_OK || !taken)
      return 16;
    if (received.data >= 100) {
      if (received.data != 100 + durable_seq++) return 17;
    } else if (received.data != volatile_seq++)
      return 18;
  }
  if (volatile_seq != 16 || durable_seq != 16 || wait(&zero) != RMW_RET_TIMEOUT) return 19;
  wake = later([&] { client->async_send_request(std::make_shared<Service::Request>()); });
  result = wait(nullptr, true);
  wake.join();
  if (result != RMW_RET_OK || !service || subscription || trigger) return 9;
  rmw_event_t deadline = rmw_get_zero_initialized_event();
  auto writer = rcl_publisher_get_rmw_handle(pub->get_publisher_handle().get());
  if (rmw_publisher_event_init(&deadline, writer, RMW_EVENT_OFFERED_DEADLINE_MISSED) != RMW_RET_OK)
    return 13;
  void * event = &deadline;
  rmw_events_t events{1, &event};
  subscription = raw->data;
  rmw_subscriptions_t subs{1, &subscription};
  if (
    rmw_wait(&subs, nullptr, nullptr, nullptr, &events, set, nullptr) != RMW_RET_OK ||
    subscription || !event)
    return 14;
  if (rmw_event_fini(&deadline) != RMW_RET_OK) return 15;
  wake = later([&] { rclcpp::shutdown(); });
  result = wait(nullptr);
  wake.join();
  if (result != RMW_RET_OK || subscription || trigger) return 10;
  if (rmw_destroy_wait_set(set) != RMW_RET_OK || rmw_destroy_guard_condition(guard) != RMW_RET_OK)
    return 11;
  std::cout << "timeout, guard, simultaneous data and guard, independent take, two-route burst, RPC, deadline and "
               "shutdown passed\n";
}
