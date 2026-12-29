#include <rclcpp/rclcpp.hpp>
#include <std_msgs/msg/string.hpp>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <thread>

using Message = std_msgs::msg::String;
using namespace std::chrono_literals;

static void require(bool ok, const char * why)
{
  if (!ok) throw std::runtime_error(why);
}

static void wait(const char * marker)
{
  const auto deadline = std::chrono::steady_clock::now() + 15s;
  while (!std::filesystem::exists(marker)) {
    require(std::chrono::steady_clock::now() < deadline, marker);
    std::this_thread::sleep_for(2ms);
  }
}

static size_t shared_kib()
{
  std::ifstream status("/proc/self/status");
  for (std::string line; std::getline(status, line);) {
    if (line.rfind("RssShmem:", 0) == 0) return std::stoul(line.substr(9));
  }
  throw std::runtime_error("missing RssShmem");
}

static void run(const std::string & mode)
{
  auto options = rclcpp::NodeOptions().enable_rosout(false).start_parameter_services(false)
    .start_parameter_event_publisher(false).use_clock_thread(false);
  rclcpp::Node node("lifetime_" + mode, options);
  constexpr auto topic = "/reliability";
  constexpr size_t bytes = 256 * 1024;
  const bool local = mode == "local";
  if (mode == "writer") {
    auto pub = node.create_publisher<Message>(topic, 1);
    std::ofstream("writer").put('1');
    wait("send");
    Message message;
    message.data.assign(bytes, 'a');
    pub->publish(message);
    std::ofstream("published").put('1');
    wait("finish");
    pub.reset();
    return;
  }
  auto sub = node.create_subscription<Message>(topic, 1, [](const Message &) {});
  auto raw = rcl_subscription_get_rmw_handle(sub->get_subscription_handle().get());
  std::ofstream("reader").put('1');
  std::set<const void *> addresses;
  size_t warm = 0;
  for (size_t i = 0; i < (local ? 2048u : 1u); ++i) {
    const char value = 'a' + i % 26;
    rclcpp::Publisher<Message>::SharedPtr pub;
    if (local) {
      pub = node.create_publisher<Message>(topic, 1);
      Message message;
      message.data.assign(bytes, value);
      pub->publish(message);
    }
    void * loan = nullptr;
    bool taken = false;
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while (!taken) {
      const auto rc = rmw_take_loaned_message(raw, &loan, &taken, nullptr);
      if (mode == "missing" && rc == RMW_RET_ERROR && !taken && !loan) {
        std::cout << "Mapping failure rejected: " << rmw_get_error_string().str << std::endl;
        rmw_reset_error();
        return;
      }
      require(rc == RMW_RET_OK, "take failed");
      require(std::chrono::steady_clock::now() < deadline, "take timed out");
      if (!taken) std::this_thread::sleep_for(200us);
    }
    require(loan && mode != "missing", "unexpected successful take");
    pub.reset();
    if (!local) {
      std::ofstream("held").put('1');
      wait("finish");
    }
    const auto & data = static_cast<Message *>(loan)->data;
    require(data.size() == bytes && data.front() == value && data.back() == value, "loan changed");
    addresses.insert(data.data());
    require(rmw_return_loaned_message_from_subscription(raw, loan) == RMW_RET_OK, "return failed");
    if (local && (i + 1) % 256 == 0) {
      std::this_thread::sleep_for(50ms);
      auto rss = shared_kib();
      if (!warm) warm = rss;
      std::cout << "writers=" << i + 1 << " unique=" << addresses.size()
                << " shared_kib=" << rss << std::endl;
      require(rss <= warm + 16384, "history growth above 16 MiB");
    }
  }
}

int main(int argc, char ** argv)
{
  if (argc != 2) return 2;
  rclcpp::init(argc, argv);
  try {
    run(argv[1]);
    rclcpp::shutdown();
  } catch (const std::exception & error) {
    std::cerr << error.what() << std::endl;
    return 1;
  }
}
