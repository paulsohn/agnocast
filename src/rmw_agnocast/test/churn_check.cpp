#include <rclcpp/rclcpp.hpp>
#include <std_msgs/msg/string.hpp>

#include <atomic>
#include <chrono>
#include <thread>

using namespace std::chrono_literals;

/// Read snapshots concurrently with lease creation and removal. A snapshot
/// may describe either side of a transition, but never a partial endpoint.
int main(int argc, char ** argv)
{
  if (argc != 2) return 2;
  rclcpp::init(argc, argv);
  auto node = std::make_shared<rclcpp::Node>("churn_observer");
  std::atomic<bool> stop{false}, valid{true};
  std::atomic<int> observed{-1};
  std::thread observer([&] {
    while (!stop) {
      const auto info = node->get_publishers_info_by_topic(argv[1]);
      if (info.size() > 1 ||
          (!info.empty() && (info.front().node_name() != "churn_source" ||
                             info.front().topic_type() != "std_msgs/msg/String"))) {
        valid = false;
        break;
      }
      observed = static_cast<int>(info.size());
      std::this_thread::sleep_for(1ms);
    }
  });
  auto await_count = [&](int count) {
    const auto until = std::chrono::steady_clock::now() + 2s;
    while (valid && observed != count) {
      if (std::chrono::steady_clock::now() >= until) valid = false;
      std::this_thread::sleep_for(1ms);
    }
  };
  await_count(0);
  for (int i = 0; valid && i < 20; ++i) {
    {
      auto source = std::make_shared<rclcpp::Node>("churn_source");
      auto writer = source->create_publisher<std_msgs::msg::String>(argv[1], 1);
      await_count(1);
    }
    await_count(0);
  }
  stop = true;
  observer.join();
  node.reset();
  rclcpp::shutdown();
  return valid ? 0 : 1;
}
