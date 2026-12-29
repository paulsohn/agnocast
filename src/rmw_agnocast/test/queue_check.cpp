#include <rclcpp/rclcpp.hpp>
#include <std_msgs/msg/string.hpp>

#include <atomic>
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
void wait_for_sequence(const std::atomic<size_t> & count, size_t expected)
{
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  while (count.load() < expected) {
    require(std::chrono::steady_clock::now() < deadline, "missing admission");
    std::this_thread::sleep_for(1ms);
  }
}

/// Exercise the two-slot bound with the short-lived publisher first or last.
void check_queue(rclcpp::Node & node, bool keep_all, bool expire_front)
{
  std::atomic<size_t> count{};
  auto qos = keep_all ? rclcpp::QoS(rclcpp::KeepAll()) : rclcpp::QoS(2);
  auto sub = node.create_subscription<Message>("/queue", qos.transient_local(), [](const Message &) {});
  sub->set_on_new_message_callback([&count](size_t n) { count += n; });
  auto live = node.create_publisher<Message>("/queue", rclcpp::QoS(4).transient_local());
  auto brief = node.create_publisher<Message>(
    "/queue", rclcpp::QoS(4).transient_local().lifespan(500ms));
  auto raw = rcl_subscription_get_rmw_handle(sub->get_subscription_handle().get());
  auto publish = [&](bool expires, size_t sequence) {
    Message message;
    message.data = expires ? "expired" : std::to_string(sequence);
    (expires ? brief : live)->publish(message);
    wait_for_sequence(count, sequence);
  };
  publish(expire_front, 1);
  publish(!expire_front, 2);
  // Both admissions are confirmed. A full lifespan after that point
  // guarantees the brief sample has expired even if callbacks ran late.
  std::this_thread::sleep_for(500ms);
  publish(false, 3);
  Message message;
  bool taken = false;
  for (int expected : {expire_front ? 2 : 1, 3}) {
    require(rmw_take(raw, &message, &taken, nullptr) == RMW_RET_OK && taken &&
            message.data == std::to_string(expected), "expired sample displaced a live sample");
  }
  require(rmw_take(raw, &message, &taken, nullptr) == RMW_RET_OK && !taken, "queue not empty");
}

/// An outstanding loan belongs to its original subscription across later takes.
void check_return(rclcpp::Node & node)
{
  std::atomic<size_t> count{};
  auto sub = node.create_subscription<Message>("/loans", 2, [](const Message &) {});
  auto other = node.create_subscription<Message>("/other", 2, [](const Message &) {});
  auto pub = node.create_publisher<Message>("/loans", 2);
  auto raw = rcl_subscription_get_rmw_handle(sub->get_subscription_handle().get());
  auto foreign = rcl_subscription_get_rmw_handle(other->get_subscription_handle().get());
  sub->set_on_new_message_callback([&count](size_t n) { count += n; });
  void * samples[2]{};
  for (int i = 0; i < 2; ++i) {
    Message message;
    message.data = std::to_string(i);
    pub->publish(message);
    wait_for_sequence(count, i + 1);
    bool taken = false;
    rmw_message_info_t info{};
    require(rmw_take_loaned_message_with_info(raw, &samples[i], &taken, &info, nullptr) ==
            RMW_RET_OK && taken && samples[i] && info.reception_sequence_number == i + 1,
            "loan take or metadata");
  }
  require(rmw_return_loaned_message_from_subscription(foreign, samples[0]) ==
          RMW_RET_INVALID_ARGUMENT, "wrong owner accepted a loan");
  rmw_reset_error();
  require(rmw_return_loaned_message_from_subscription(raw, samples[1]) == RMW_RET_OK,
          "return second");
  require(static_cast<Message *>(samples[0])->data == "0", "first loan changed");
  require(rmw_return_loaned_message_from_subscription(raw, samples[0]) == RMW_RET_OK,
          "return first");
}
}  // namespace

int main(int argc, char ** argv)
{
  if (argc != 2) return 2;
  rclcpp::init(argc, argv);
  {
    rclcpp::Node node("queue_expiry");
    const std::string mode = argv[1];
    if (mode == "queue_loans") check_return(node);
    else check_queue(node, mode != "queue_last", mode == "queue_expiry");
  }
  rclcpp::shutdown();
}
