// Shared replay and ROS handoff for the two Agnocast LiDAR implementations.
#include <rclcpp/rclcpp.hpp>
#include <sensor_msgs/msg/point_cloud2.hpp>
#ifdef SYNC_NATIVE
#include "native_cloud.hpp"
#include "native_executor.hpp"
#else
#include <rclcpp/executors/events_cbg_executor/events_cbg_executor.hpp>
#include <callback_isolated_executor/callback_isolated_executor.hpp>
#include <agnocast_buffer/agnocast_buffer.hpp>
#include <agnocast_buffer/reserve.hpp>
#endif
#include <filesystem>
#include <fstream>
#include <thread>

using Cloud = sensor_msgs::msg::PointCloud2;
using Clock = std::chrono::system_clock;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

int64_t now_ns()
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
}

// Prepare all three clouds before the first publish, including when using loans.
void replay(rclcpp::Node::SharedPtr node, const fs::path & dir)
{
  auto qos = rclcpp::SensorDataQoS().keep_last(5);
#ifdef SYNC_NATIVE
  std::vector<agnocast::Publisher<Cloud>::SharedPtr> pubs;
#else
  std::vector<rclcpp::Publisher<Cloud>::SharedPtr> pubs;
#endif
  for (auto topic : {"/raw/left", "/raw/right", "/raw/top"}) {
#ifdef SYNC_NATIVE
    pubs.push_back(agnocast::create_publisher<Cloud>(node.get(), topic, qos));
#else
    pubs.push_back(node->create_publisher<Cloud>(topic, qos));
#endif
  }
  for (auto & p : pubs) {
    while (rclcpp::ok() && !p->get_subscription_count()) std::this_thread::sleep_for(10ms);
  }
  bool direct = std::getenv("SOURCE_LOAN") != nullptr;
#ifndef SYNC_NATIVE
  for (const auto & pub : pubs) direct = direct && pub->can_loan_messages();
#endif
  std::fprintf(stderr, "source_direct=%d\n", int(direct));
  std::ofstream(dir / "edge-ready") << 1;
  int64_t shift = 0;
  while (rclcpp::ok() && !(std::ifstream(dir / "shift") >> shift)) std::this_thread::sleep_for(1ms);
  std::ifstream plan(dir / "plan"), file("build/road/clouds.bin", std::ios::binary);
  file.exceptions(std::ios::failbit | std::ios::badbit);
  std::ofstream log(dir / "edge-sent.csv");
  int64_t stamp;
  while (rclcpp::ok() && plan >> stamp) {
    stamp += shift;
    std::this_thread::sleep_until(Clock::time_point(std::chrono::nanoseconds(stamp)));
    auto start = now_ns();
    auto fill = [&](Cloud & msg) {
      size_t offset, size;
      if (!(plan >> offset >> size)) throw std::runtime_error("invalid replay plan");
      msg.header.stamp = rclcpp::Time(stamp);
      msg.header.frame_id = "base_link";
      msg.height = 1;
      msg.width = size / 16;
      msg.row_step = size;
      msg.point_step = 16;
      msg.is_dense = true;
      using F = sensor_msgs::msg::PointField;
      for (auto [name, pos, type] : {std::tuple{"x", 0, F::FLOAT32}, {"y", 4, F::FLOAT32},
          {"z", 8, F::FLOAT32}, {"intensity", 12, F::UINT8}, {"return_type", 13, F::UINT8},
          {"channel", 14, F::UINT16}}) {
        F field;
        field.name = name;
        field.offset = pos;
        field.datatype = type;
        field.count = 1;
        msg.fields.push_back(field);
      }
#ifndef SYNC_NATIVE
      if (direct && !agnocast_buffer::try_reserve(msg.data, size)) throw std::bad_alloc();
#endif
      msg.data.resize(size);
      file.seekg(offset);
      file.read(reinterpret_cast<char *>(msg.data.data()), size);
    };
    int64_t before;
    if (direct) {
      std::array loans{pubs[0]->borrow_loaned_message(), pubs[1]->borrow_loaned_message(),
                       pubs[2]->borrow_loaned_message()};
      for (auto & loan : loans) {
#ifdef SYNC_NATIVE
        fill(*loan);
#else
        fill(loan.get());
#endif
      }
      before = now_ns();
      for (size_t i = 0; i < loans.size(); ++i) pubs[i]->publish(std::move(loans[i]));
    } else {
      std::array<Cloud, 3> inputs;
      for (auto & msg : inputs) fill(msg);
      before = now_ns();
      for (size_t i = 0; i < inputs.size(); ++i) {
#ifdef SYNC_NATIVE
        native_sync::publish(*pubs[i], inputs[i]);
#else
        pubs[i]->publish(inputs[i]);
#endif
      }
    }
    log << stamp << ',' << start << ',' << before << ',' << now_ns() << std::endl;
  }
  while (rclcpp::ok()) std::this_thread::sleep_for(20ms);
}

void handoff(rclcpp::Node::SharedPtr node, const fs::path & dir)
{
  auto qos = rclcpp::SensorDataQoS().keep_last(5);
  auto out = node->create_publisher<Cloud>("/perception/cloud", qos);
  std::ofstream log(dir / "edge-received.csv");
  auto receive = [&](const Cloud & msg, const std::vector<uint8_t> & bytes) {
    auto readable = now_ns();
    Cloud copy;
    copy.header = msg.header;
    copy.fields = msg.fields;
    copy.height = msg.height;
    copy.width = msg.width;
    copy.row_step = msg.row_step;
    copy.point_step = msg.point_step;
    copy.is_bigendian = msg.is_bigendian;
    copy.is_dense = msg.is_dense;
    copy.data = bytes;
    auto complete = now_ns();
    const auto & local = static_cast<const std::vector<uint8_t> &>(copy.data);
    if (local.data() == bytes.data() || local.size() != bytes.size())
      throw std::runtime_error("expected private cloud");
    out->publish(copy);
    log << rclcpp::Time(msg.header.stamp).nanoseconds() << ',' << readable << ','
        << complete << ',' << now_ns() << std::endl;
  };
#ifdef SYNC_NATIVE
  auto sub = agnocast::create_subscription<Cloud>(node.get(), "/output", qos,
    [&](native_sync::Loan loan) {
      receive(*loan, static_cast<const std::vector<uint8_t> &>(loan->data));
    });
  native_sync::Executor executor;
#else
  rclcpp::SubscriptionOptions options;
  const bool host_view = std::getenv("AGNOCAST_RMW_HOST_VIEW") != nullptr;
  if (host_view) options.acceptable_buffer_backends = agnocast_buffer::backend;
  auto sub = node->create_subscription<Cloud>("/output", qos, [&](Cloud::ConstSharedPtr msg) {
    if (!host_view) {
      // The RMW has already materialized a CPU cloud at callback entry.
      if (msg->data.get_backend_type() != "cpu") throw std::runtime_error("expected CPU cloud");
      receive(*msg, static_cast<const std::vector<uint8_t> &>(msg->data));
      return;
    }
    auto view = agnocast_buffer::try_share(msg->data);
    if (!view) throw std::runtime_error("expected shared cloud");
    receive(*msg, *view);
  }, options);
  if (std::getenv("P6_EVENTS")) {
    rclcpp::executors::EventsCBGExecutor events(rclcpp::ExecutorOptions{}, 1);
    events.add_node(node);
    while (rclcpp::ok() && !sub->get_publisher_count()) std::this_thread::sleep_for(10ms);
    std::ofstream(dir / "handoff-ready") << 1;
    events.spin();
    return;
  }
  CallbackIsolatedExecutor executor;
#endif
  executor.add_node(node);
  while (rclcpp::ok() && !sub->get_publisher_count()) std::this_thread::sleep_for(10ms);
  std::ofstream(dir / "handoff-ready") << 1;
  executor.spin();
}

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  auto node = std::make_shared<rclcpp::Node>(argv[1]);
  if (std::string(argv[1]) == "road_lidar") replay(node, argv[2]);
  else handoff(node, argv[2]);
  rclcpp::shutdown();
}
