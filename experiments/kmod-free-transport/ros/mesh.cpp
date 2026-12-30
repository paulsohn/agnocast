#include <rclcpp/rclcpp.hpp>

#include <std_msgs/msg/string.hpp>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

namespace
{
using namespace std::chrono_literals;
using Msg = std_msgs::msg::String;
void require(bool ok, const char * why)
{
  if (!ok) throw std::runtime_error(why);
}
template <class F>
void wait(F f, const char * why)
{
  auto deadline = std::chrono::steady_clock::now() + 10s;
  while (!f()) {
    require(std::chrono::steady_clock::now() < deadline, why);
    std::this_thread::sleep_for(1ms);
  }
}
void mark(const std::string & s)
{
  std::ofstream(s).put('1');
}
void gate(const std::string & s)
{
  wait([&] { return std::filesystem::exists(s); }, s.c_str());
}
std::string value(int writer, int n)
{
  return std::to_string(writer) + "/" + std::to_string(n) + "/" + std::string(256, 'a' + writer);
}

void run(
  rclcpp::Node & node, char role, int id, int peers, int depth, int count, bool replay,
  int expected)
{
  auto qos = rclcpp::QoS(rclcpp::KeepLast(depth));
  if (replay) qos.transient_local();
  std::string key = role + std::to_string(id);
  if (role == 'w') {
    auto pub = node.create_publisher<Msg>("mesh", qos);
    mark("bound" + key);
    require(pub->can_loan_messages(), "no loans");
    if (!replay)
      wait([&] { return pub->get_subscription_count() == size_t(peers); }, "writer match");
    mark(key);
    gate("start");
    for (int n = 1; n <= count; ++n) {
      auto x = pub->borrow_loaned_message();
      x.get().data = value(id, n);
      pub->publish(std::move(x));
    }
    mark("done" + key);
    if (std::filesystem::exists("crash")) {
      wait([&] { return pub->get_subscription_count() == size_t(peers - 1); }, "reader exit");
      mark("reaped" + key);
    }
    if (std::filesystem::exists("return_pressure")) {
      wait([&] { return pub->get_subscription_count() == 0; }, "disconnect after returns");
      mark("drained" + key);
    }
    gate("exit");
    return;
  }
  std::atomic<size_t> admitted{0};
  auto sub = node.create_subscription<Msg>("mesh", qos, [](const Msg &) {});
  sub->set_on_new_message_callback([&](size_t n) { admitted += n; });
  mark("bound" + key);
  wait([&] { return sub->get_publisher_count() == size_t(peers); }, "reader match");
  mark(key);
  gate("take" + key);
  // The delayed reader waits for all expected admissions without spinning
  // an executor. In the overflow case it was stopped before publication.
  wait([&] { return admitted >= size_t(expected * peers); }, "admission");
  require(admitted == size_t(expected * peers), "unexpected admissions");
  auto * raw = rcl_subscription_get_rmw_handle(sub->get_subscription_handle().get());
  std::vector<void *> loans;
  std::vector<int> last(peers, count - expected);
  for (int j = 0; j < expected * peers; ++j) {
    bool taken = false;
    void * loan = nullptr;
    require(
      rmw_take_loaned_message(raw, &loan, &taken, nullptr) == RMW_RET_OK && taken, "missing loan");
    auto & data = static_cast<Msg *>(loan)->data;
    int writer = std::stoi(data);
    require(
      writer >= 0 && writer < peers && data == value(writer, ++last.at(writer)),
      "order or contents");
    loans.push_back(loan);
  }
  for (auto n : last) require(n == count, "incomplete writer");
  bool taken = true;
  void * extra = nullptr;
  require(
    rmw_take_loaned_message(raw, &extra, &taken, nullptr) == RMW_RET_OK && !taken, "extra sample");
  mark("held" + key);
  if (std::filesystem::exists("crash")) {
    wait([&] { return sub->get_publisher_count() == size_t(peers - 1); }, "writer exit");
    mark("reaped" + key);
  }
  gate("release");
  // The application may outlive every writer and return in reverse order.
  for (auto it = loans.rbegin(); it != loans.rend(); ++it) {
    auto & data = static_cast<Msg *>(*it)->data;
    int writer = std::stoi(data);
    require(data == value(writer, last.at(writer)--), "held contents");
    require(rmw_return_loaned_message_from_subscription(raw, *it) == RMW_RET_OK, "loan return");
  }
  if (std::filesystem::exists("return_pressure")) {
    mark("returned" + key);
    gate("disconnect");
  }
  sub->clear_on_new_message_callback();
}
}  // namespace
int main(int argc, char ** argv)
{
  require(argc == 8, "role id peers depth count replay expected");
  rclcpp::init(argc, argv);
  rclcpp::NodeOptions options;
  options.enable_rosout(false)
    .start_parameter_services(false)
    .start_parameter_event_publisher(false)
    .use_clock_thread(false)
    .parameter_overrides({rclcpp::Parameter("start_type_description_service", false)});
  {
    rclcpp::Node node(std::string(argv[1]) + argv[2], options);
    run(
      node, *argv[1], std::stoi(argv[2]), std::stoi(argv[3]), std::stoi(argv[4]),
      std::stoi(argv[5]), std::stoi(argv[6]), std::stoi(argv[7]));
  }
  rclcpp::shutdown();
}
