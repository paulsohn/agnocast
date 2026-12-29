#include <agnocast_buffer/agnocast_buffer.hpp>
#include "autoware/pointcloud_preprocessor/concatenate_data/combine_cloud_handler.hpp"
#include <rclcpp/rclcpp.hpp>
#include <future>
#include <source_location>
#include <cmath>
#include <limits>
#include <iostream>
#include <cstring>
using namespace autoware::pointcloud_preprocessor;
using Cloud = sensor_msgs::msg::PointCloud2;
using Handler = CombineCloudHandler<Cloud>;
using Inputs = std::unordered_map<std::string, Cloud::ConstSharedPtr>;
const std::vector<std::string> names = {"/sync/left", "/sync/right", "/sync/top"};
void require(bool ok, std::source_location where = std::source_location::current()) {
  if (!ok) throw std::runtime_error("mismatch at line " + std::to_string(where.line()));
}
struct Point {
  float x, y, z;
  uint8_t intensity, type;
  uint16_t channel;
};
static_assert(sizeof(Point) == 16);
constexpr int points = 1024;
#include "cloud.inc"

auto run(Handler& handler, Inputs& inputs, bool motion, int mode) {
  if (motion && mode != 6) {
    auto t = std::make_shared<geometry_msgs::msg::TwistWithCovarianceStamped>();
    t->header.stamp = inputs.at(names[2])->header.stamp;
    t->twist.twist.linear.x = 7.0;
    t->twist.twist.angular.z = 0.6;
    handler.process_twist(t);
  }
  return handler.combine_pointclouds(inputs, nullptr);
}
void setup(Handler& handler) {
  geometry_msgs::msg::TransformStamped tf;
  tf.header.frame_id = "base_link";
  tf.child_frame_id = "sync_lidar";
  tf.transform.rotation.z = std::sin(0.25);
  tf.transform.rotation.w = std::cos(0.25);
  tf.transform.translation.x = .25;
  tf.transform.translation.y = -1.;
  require(handler.set_transform(tf));
}
void compare(auto& a, auto& b) {
  require(*a.concatenate_cloud_ptr == *b.concatenate_cloud_ptr);
  require(*a.concatenation_info_ptr == *b.concatenation_info_ptr);
  require(a.motion_compensation_status == b.motion_compensation_status);
  require(a.topic_to_original_stamp_map == b.topic_to_original_stamp_map);
  require(a.dropped_sources_missing_transform.size() == b.dropped_sources_missing_transform.size());
  for (size_t i = 0; i < a.dropped_sources_missing_transform.size(); ++i) {
    auto& x = a.dropped_sources_missing_transform[i];
    auto& y = b.dropped_sources_missing_transform[i];
    require(x.topic == y.topic && x.frame_id == y.frame_id);
  }
  require(bool(a.topic_to_transformed_cloud_map) == bool(b.topic_to_transformed_cloud_map));
  if (a.topic_to_transformed_cloud_map) {
    require(a.topic_to_transformed_cloud_map->size() == b.topic_to_transformed_cloud_map->size());
    for (auto& [topic, c] : *a.topic_to_transformed_cloud_map)
      require(*c == *b.topic_to_transformed_cloud_map->at(topic));
  }
}
void test(const char* mode, bool motion, bool publish, bool keep) {
  Handler control(names, "base_link", motion, publish, keep, MatchingStrategyType::naive);
  Handler candidate(names, "base_link", motion, publish, keep, MatchingStrategyType::naive);
  setup(control);
  setup(candidate);
  using Result = ConcatenatedCloudResult<Cloud>;
  std::optional<Result> prev, prev_control;
  for (int j = 0; j < 12; j++) {
    Inputs inputs;
    std::vector<Cloud> copies;
    for (int i = 0; i < 3; i++) {
      auto c = cloud(j, i);
      c.header.stamp =
          rclcpp::Time((10LL + j) * 1000000000LL + i * (j == 7 ? 150000000 : 10000000));
      if (j == 0 || (j == 1 && i == 2)) {
        c.width = c.row_step = 0;
        c.data.clear();
      }
      if (j == 2 && i == 1) c.header.frame_id = "absent";
      if (j == 3 && i == 0) {
        float nan = std::numeric_limits<float>::quiet_NaN();
        std::memcpy(c.data.data(), &nan, 4);
        c.is_dense = false;
      }
      if (j == 4 && i == 1) {
        float inf = INFINITY;
        std::memcpy(c.data.data() + 4, &inf, 4);
      }
      if (j == 5 && i == 0) {
        c.width = 300000;
        c.row_step = c.width * 16;
        c.data.resize(c.row_step);
      }
      if (*mode == 'C' && i == 0 && c.width) c.fields.resize(3);
      copies.push_back(c);
      if (*mode == 'B' || (*mode == 'C' && i == 0)) {
        auto bytes = std::make_shared<const std::vector<uint8_t>>(c.data.to_vector());
        c.data = rosidl::Buffer<uint8_t>(
          std::make_unique<agnocast_buffer::AgnocastBufferImpl>(std::move(bytes)));
      }
      inputs[names[i]] = std::make_shared<const Cloud>(std::move(c));
    }
    Inputs cpu_inputs;
    for (int i = 0; i < 3; ++i) cpu_inputs[names[i]] = std::make_shared<const Cloud>(copies[i]);
    if (j == 6) {
      Handler no1(names, "base_link", motion, publish, keep, MatchingStrategyType::naive);
      Handler no2(names, "base_link", motion, publish, keep, MatchingStrategyType::naive);
      setup(no1);
      setup(no2);
      setenv("APP_CASE", "O", 1);
      auto a = run(no1, cpu_inputs, motion, j);
      setenv("APP_CASE", mode, 1);
      auto b = run(no2, inputs, motion, j);
      compare(a, b);
      if (motion)
        require(b.motion_compensation_status == MotionCompensationStatus::kNoTwistAvailable);
      continue;
    }
    setenv("APP_CASE", "O", 1);
    auto a = run(control, cpu_inputs, motion, j);
    setenv("APP_CASE", mode, 1);
    auto b = run(candidate, inputs, motion, j);
    compare(a, b);
    if (prev) compare(*prev_control, *prev);
    for (int i = 0; i < 3; ++i) require(Cloud(*inputs[names[i]]) == copies[i]);
    prev.emplace(std::move(b));
    prev_control.emplace(std::move(a));
  }
}
// Concurrent components own separate handlers and read the same immutable clouds.
void parallel(const char* mode) {
  Inputs inputs;
  for (int i = 0; i < 3; i++) inputs[names[i]] = std::make_shared<const Cloud>(cloud(5, i));
  setenv("APP_CASE", "O", 1);
  Handler control(names, "base_link", false, false, false, MatchingStrategyType::naive);
  setup(control);
  auto expected = run(control, inputs, false, 0);
  setenv("APP_CASE", mode, 1);
  std::vector<std::future<void>> tasks;
  for (int i = 0; i < 4; ++i) {
    tasks.push_back(std::async(std::launch::async, [&, local = inputs]() mutable {
      Handler worker(names, "base_link", false, false, false, MatchingStrategyType::naive);
      setup(worker);
      for (int j = 0; j < 32; ++j) {
        auto actual = run(worker, local, false, 0);
        require(*actual.concatenate_cloud_ptr == *expected.concatenate_cloud_ptr);
        require(*actual.concatenation_info_ptr == *expected.concatenation_info_ptr);
      }
    }));
  }
  for (auto& job : tasks) job.get();
}
int main() {
  setenv("SYNC_STRIDED_INPUT", "1", 1);
  for (auto m : {"A", "B", "C"})
    for (bool motion : {false, true})
      for (bool pub : {false, true})
        for (bool keep : {false, true}) {
          std::cerr << m << " motion " << motion << " publish " << pub << " keep " << keep
                    << std::endl;
          test(m, motion, pub, keep);
        }
  for (auto m : {"A", "B", "C"}) parallel(m);
  std::cout << "288 sequential and 384 concurrent comparisons passed" << std::endl;
}
