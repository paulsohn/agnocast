#include <agnocast_buffer/agnocast_buffer.hpp>
#include <agnocast_buffer/reserve.hpp>
#include <rclcpp/rclcpp.hpp>

#include <nav_msgs/msg/path.hpp>
#include <sensor_msgs/msg/point_cloud2.hpp>

#include <algorithm>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>

namespace
{
using namespace std::chrono_literals;
using Cloud = sensor_msgs::msg::PointCloud2;
using Path = nav_msgs::msg::Path;
constexpr int rounds = 12;
constexpr unsigned bytes = 512 * 1024;
void require(bool ok, const char * what)
{
  if (!ok) throw std::runtime_error(what);
}
template <class Predicate>
void wait(Predicate predicate)
{
  auto end = std::chrono::steady_clock::now() + 6s;
  while (!predicate()) {
    require(std::chrono::steady_clock::now() < end, "timeout");
    std::this_thread::sleep_for(1ms);
  }
}

void fill(Path & path, int n)
{
  path.poses.resize(32);
  for (unsigned j = 0; j < path.poses.size(); ++j) {
    path.poses[j].header.frame_id.assign(96, 'a' + n);
    path.poses[j].pose.position.x = n * 1000 + j;
  }
}
void fill(Cloud & cloud, int n)
{
  cloud.height = 1;
  cloud.width = bytes / 16;
  cloud.point_step = 16;
  cloud.row_step = bytes;
  cloud.header.frame_id = std::string(48, 'L');
  cloud.fields.resize(4);
  for (unsigned j = 0; j < 4; ++j) {
    cloud.fields[j].name = std::string(40, 'a' + j);
    cloud.fields[j].datatype = sensor_msgs::msg::PointField::FLOAT32;
    cloud.fields[j].offset = j * 4;
    cloud.fields[j].count = 1;
  }
  require(agnocast_buffer::try_reserve(cloud.data, bytes), "reserve");
  cloud.data.resize(bytes, n);
}

template <class T>
void send(rclcpp::Node & node, int readers)
{
  auto pub = node.create_publisher<T>("sample", 1);
  require(pub->can_loan_messages(), "publisher loans disabled");
  const int start = std::getenv("SECOND_WRITER") ? rounds : 0;
  std::ofstream(start ? "replacement-ready" : "writer-ready").put('1');
  wait([&] { return pub->get_subscription_count() == size_t(readers); });
  for (int n = start + 1; n <= start + rounds; ++n) {
    auto loan = pub->borrow_loaned_message();
    auto & msg = loan.get();
    fill(msg, n);
    std::ofstream out("address");
    if constexpr (std::is_same_v<T, Path>)
      out << uintptr_t(&msg) << ' ' << uintptr_t(msg.poses.data()) << ' '
          << uintptr_t(msg.poses[0].header.frame_id.data());
    else
      out << uintptr_t(msg.data.data());
    out.close();
    pub->publish(std::move(loan));
    for (int r = 1; r <= readers; ++r) {
      if (std::getenv("CRASH_READER") && r == 1 && n > 1) continue;
      auto name = std::to_string(r) + "-" + std::to_string(n);
      wait([&] { return std::filesystem::exists(name); });
    }
  }
  if (std::getenv("CRASH_READER")) wait([&] { return pub->get_subscription_count() == 1; });
  if (std::getenv("CRASH_AFTER_ACK")) std::raise(SIGKILL);
}
void ack(int reader, int n)
{
  std::ofstream(std::to_string(reader) + "-" + std::to_string(n)).put('1');
}
void after_exit()
{
  wait([] { return std::filesystem::exists("exited"); });
}
void receive_path(rclcpp::Node & node, int reader)
{
  auto sub = node.create_subscription<Path>("sample", 1, [](const Path &) {});
  std::ofstream("reader-" + std::to_string(reader)).put('1');
  auto * raw = rcl_subscription_get_rmw_handle(sub->get_subscription_handle().get());
  const int count = std::getenv("RECONNECT") ? 2 * rounds : rounds;
  for (int n = 1; n <= count; ++n) {
    void * loan = nullptr;
    wait([&] {
      bool taken = false;
      require(rmw_take_loaned_message(raw, &loan, &taken, nullptr) == RMW_RET_OK, "take");
      return taken;
    });
    auto & msg = *static_cast<const Path *>(loan);
    uintptr_t outer, poses, frame;
    require(bool(std::ifstream("address") >> outer >> poses >> frame), "missing addresses");
    require(
      uintptr_t(loan) == outer && msg.poses.size() == 32 && uintptr_t(msg.poses.data()) == poses &&
        uintptr_t(msg.poses[0].header.frame_id.data()) == frame,
      "nested allocation copied");
    if (n % rounds == 0) {
      ack(reader, n);
      wait([&] { return std::filesystem::exists(n == rounds ? "exited" : "second-exit"); });
    }
    for (unsigned j = 0; j < 32; ++j)
      require(
        msg.poses[j].header.frame_id == std::string(96, 'a' + n) &&
          msg.poses[j].pose.position.x == n * 1000 + j,
        "nested contents");
    require(rmw_return_loaned_message_from_subscription(raw, loan) == RMW_RET_OK, "return");
    if (n % rounds != 0) ack(reader, n);
  }
}
void receive_cloud(rclcpp::Node & node, int reader, bool view)
{
  rclcpp::SubscriptionOptions options;
  if (view) options.acceptable_buffer_backends = agnocast_buffer::backend;
  auto sub = node.create_subscription<Cloud>("sample", 1, [](const Cloud &) {}, options);
  std::ofstream("reader-" + std::to_string(reader)).put('1');
  std::shared_ptr<const std::vector<uint8_t>> saved;
  for (int n = 1; n <= rounds; ++n) {
    Cloud msg;
    rclcpp::MessageInfo info;
    wait([&] { return sub->take(msg, info); });
    require(
      msg.header.frame_id == std::string(48, 'L') && msg.row_step == bytes &&
        msg.width * msg.point_step == bytes && msg.fields.size() == 4,
      "metadata");
    for (unsigned j = 0; j < 4; ++j)
      require(
        msg.fields[j].offset == j * 4 && msg.fields[j].name == std::string(40, 'a' + j),
        "point fields");
    uintptr_t address;
    require(bool(std::ifstream("address") >> address), "missing address");
    auto shared = agnocast_buffer::try_share(msg.data);
    require(bool(shared) == view, "wrong backend");
    auto * data = view ? shared->data() : msg.data.data();
    require((uintptr_t(data) == address) == view, "unexpected payload copy policy");
    require(
      msg.data.size() == bytes &&
        std::all_of(data, data + bytes, [n](uint8_t v) { return v == n; }),
      "payload");
    if (view && n == 1) saved = shared;
    ack(reader, n);
    if (reader == 1 && std::getenv("CRASH_READER")) std::raise(SIGKILL);
  }
  // Keep the survivor matched until the writer observes exactly one remaining reader.
  if (std::getenv("CRASH_READER")) after_exit();
  sub.reset();
  after_exit();
  if (view)
    require(
      saved && saved->size() == bytes &&
        std::all_of(saved->begin(), saved->end(), [](uint8_t v) { return v == 1; }),
      "retained view after writer exit");
}
}  // namespace

int main(int argc, char ** argv)
{
  require(argc == 4 && !std::filesystem::exists("/dev/agnocast"), "requires device-free container");
  rclcpp::init(argc, argv);
  require(std::string(rmw_get_implementation_identifier()) == "rmw_agnocast", "wrong RMW");
  std::ifstream maps("/proc/self/maps");
  std::string line;
  while (std::getline(maps, line) && line.find("memfd:agnocast-iox") == std::string::npos) {
  }
  require(bool(maps), "userspace transport pool missing");
  rclcpp::NodeOptions options;
  options.enable_rosout(false)
    .start_parameter_services(false)
    .start_parameter_event_publisher(false)
    .use_clock_thread(false)
    .parameter_overrides({rclcpp::Parameter("start_type_description_service", false)});
  {
    rclcpp::Node node(argv[1], options);
    std::string type = argv[2];
    int index = std::stoi(argv[3]);
    if (std::string(argv[1]) == "writer") {
      if (type == "path")
        send<Path>(node, index);
      else
        send<Cloud>(node, index);
    } else if (type == "path")
      receive_path(node, index);
    else
      receive_cloud(node, index, type == "view");
  }
  rclcpp::shutdown();
}
