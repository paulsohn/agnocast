// The direct C cache reader below only runs after all writers have joined.
#include <agnocast/vendor/rclcpp/generic_client.hpp>
#include <agnocast/vendor/rclcpp/generic_service.hpp>
#include <rcl/node_type_cache.h>
#include <rclcpp/detail/rcl_node_mutex.hpp>
#include <rclcpp/rclcpp.hpp>
#include <std_msgs/msg/string.hpp>
#include <type_description_interfaces/srv/get_type_description.hpp>

#include <barrier>
#include <future>
#include <iostream>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
using Message = std_msgs::msg::String;
using Query = type_description_interfaces::srv::GetTypeDescription;

void require(bool ok, const char * reason)
{
  if (!ok) {
    throw std::runtime_error(reason);
  }
}

auto make_node(const char * name)
{
  return std::make_shared<rclcpp::Node>(
    name, rclcpp::NodeOptions().enable_rosout(false).start_parameter_services(false)
    .start_parameter_event_publisher(false).use_clock_thread(false));
}

void check_registrations()
{
  auto node = make_node("shared_cache");
  const auto * ts = rosidl_typesupport_cpp::get_message_type_support_handle<Message>();
  auto registered = [&]() {
      rcl_type_info_t info{};
      auto ret = rcl_node_type_cache_get_type_info(
        node->get_node_base_interface()->get_rcl_node_handle(), ts->get_type_hash_func(ts), &info);
      if (ret == RCL_RET_ERROR) {
        rcl_reset_error();
        return false;
      }
      require(ret == RCL_RET_OK, "cache lookup failed");
      return true;
    };
  auto anchor = node->create_publisher<Message>("anchor", 1);
  std::barrier start(4);
  std::vector<std::future<void>> work;
  for (int i = 0; i < 4; ++i) {
    work.emplace_back(std::async(std::launch::async, [&, i]() {
      start.arrive_and_wait();
      for (int j = 0; j < 100; ++j) {
        auto pub = node->create_publisher<Message>("another", 1);
        if (i % 2 == 0) {
          auto client = agnocast::vendor_rclcpp::GenericClient::create_generic_client(
            node.get(), "bridge", "std_srvs/srv/Empty");
        } else {
          auto service = agnocast::vendor_rclcpp::GenericService::create_generic_service(
            node.get(), "bridge", "std_srvs/srv/Empty",
            [](std::shared_ptr<void>, std::shared_ptr<void>) {});
        }
      }
    }));
  }
  for (auto & thread : work) {
    thread.get();
  }
  require(registered(), "premature final removal");
  anchor.reset();
  require(!registered(), "type retained after last removal");
}

void check_copy()
{
  auto node = make_node("cache_service");
  auto requester = make_node("cache_requester");
  auto client = requester->create_client<Query>("/cache_service/get_type_description");
  require(client->wait_for_service(10s), "no type service");
  const auto * ts = rosidl_typesupport_cpp::get_message_type_support_handle<Message>();
  auto allocator = rcutils_get_default_allocator();
  char * hash = nullptr;
  require(rosidl_stringify_type_hash(ts->get_type_hash_func(ts), allocator, &hash) ==
    RCUTILS_RET_OK, "hash conversion");
  auto request = std::make_shared<Query::Request>();
  request->include_type_sources = true;
  request->type_hash = hash;
  allocator.deallocate(hash, allocator.state);
  rclcpp::executors::SingleThreadedExecutor executor;
  executor.add_node(node);
  executor.add_node(requester);
  auto query = [&]() {
      auto future = client->async_send_request(request);
      require(executor.spin_until_future_complete(future, 5s) ==
        rclcpp::FutureReturnCode::SUCCESS, "description timeout");
      return future.get();
    };
  auto anchor = node->create_publisher<Message>("temporary", 1);
  auto expected = query();
  require(expected->successful && !expected->type_sources.empty(), "missing type sources");
  anchor.reset();
  require(!query()->successful, "unregistration not visible");
  std::jthread writer([&](std::stop_token stop) {
    while (!stop.stop_requested()) {
      auto pub = node->create_publisher<Message>("temporary", 1);
      std::this_thread::sleep_for(100us);
      pub.reset();
      std::this_thread::sleep_for(100us);
    }
  });
  size_t hits = 0;
  for (int i = 0; i < 300; ++i) {
    auto reply = query();
    if (reply->successful) {
      require(reply->type_description == expected->type_description &&
        reply->type_sources == expected->type_sources, "incomplete response");
      ++hits;
    } else {
      require(reply->failure_reason == "Type not currently in use by this node",
        "unexpected lookup error");
    }
  }
  std::cout << "concurrent hits " << hits << "/300" << std::endl;
  require(hits && hits < 300, "did not observe both states");
}

// Test lock identity independently so a process-wide fallback cannot
// conceal a failure to return a retained subscription loan.
void check_identity()
{
  auto node = make_node("first");
  auto handle = node->get_node_base_interface()->get_shared_rcl_node_handle();
  auto mutex = rclcpp::detail::get_rcl_node_mutex(handle);
  auto other = make_node("another");
  require(mutex != rclcpp::detail::get_rcl_node_mutex(
    other->get_node_base_interface()->get_shared_rcl_node_handle()), "shared global lock");
}

void check_release(bool shutdown, bool observe)
{
  // A global context would hide premature destruction of the receiver context.
  auto context = std::make_shared<rclcpp::Context>();
  context->init(0, nullptr, rclcpp::InitOptions().auto_initialize_logging(false));
  std::weak_ptr<rclcpp::Context> weak_context = context;
  std::weak_ptr<rcl_subscription_t> observer;
  auto node = std::make_shared<rclcpp::Node>(
    "retained", rclcpp::NodeOptions().context(context).enable_rosout(false)
    .start_parameter_services(false).start_parameter_event_publisher(false).use_clock_thread(false));
  auto handle = node->get_node_base_interface()->get_shared_rcl_node_handle();
  auto mutex = rclcpp::detail::get_rcl_node_mutex(handle);
  std::weak_ptr<rcl_node_t> weak = handle;
  Message::ConstSharedPtr held;
  {
    auto sub = node->create_subscription<Message>(
      "sample", 1, [&](Message::ConstSharedPtr value) {held = std::move(value);});
    if (observe) {
      observer = sub->get_subscription_handle();
    }
    auto pub = node->create_publisher<Message>("sample", 1);
    require(sub->can_loan_messages() && pub->can_loan_messages(), "loans unavailable");
    auto loan = pub->borrow_loaned_message();
    loan.get().data.assign(32768, 's');
    const auto * original = &loan.get();
    pub->publish(std::move(loan));
    rclcpp::ExecutorOptions options;
    options.context = context;
    rclcpp::executors::SingleThreadedExecutor executor(options);
    executor.add_node(node);
    auto end = std::chrono::steady_clock::now() + 3s;
    while (!held && std::chrono::steady_clock::now() < end) {
      executor.spin_once(100ms);
    }
    require(held.get() == original, "subscription did not retain original loan");
  }
  node.reset();
  handle.reset();
  if (shutdown) {
    require(context->shutdown("before final release"), "shutdown failed");
  }
  context.reset();
  require(!weak_context.expired(), "lost the context before final release");
  require(!weak.expired() && held->data == std::string(32768, 's'), "early release");
  std::promise<void> releasing;
  std::unique_lock guard(*mutex);
  auto finalizer = std::async(std::launch::async, [&, value = std::move(held)]() mutable {
    releasing.set_value();
    value.reset();
  });
  releasing.get_future().wait();
  bool blocked = finalizer.wait_for(20ms) == std::future_status::timeout;
  guard.unlock();
  finalizer.get();
  require(blocked, "finalizer bypassed node lock");
  require(observer.expired(), "subscription handle still owned");
  require(weak.expired(), "node handle retained after subscription finalization");
  require(weak_context.expired(), "context retained after subscription finalization");
}

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  try {
    if (argc == 2) {
      const std::string mode = argv[1];
      if (mode == "identity") {
        check_identity();
      } else if (mode == "release") {
        check_release(false, false);
      } else if (mode == "shutdown") {
        check_release(true, false);
      } else if (mode == "observe") {
        check_release(false, true);
      } else {
        throw std::runtime_error("unknown test mode");
      }
    } else {
      check_registrations();
      check_copy();
      check_identity();
    }
    rclcpp::shutdown();
    std::cout << "PASS" << std::endl;
  } catch (const std::exception & e) {
    std::cerr << e.what() << std::endl;
    rclcpp::shutdown();
    return 1;
  }
}
