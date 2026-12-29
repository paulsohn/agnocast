"""Patch the prepared Universe fixture only, after its ROS or native wiring."""
from pathlib import Path
import sys
root=Path(sys.argv[1])
inc=root/'autoware/pointcloud_preprocessor/concatenate_data'
native=sys.argv[2]=='ON'
p=root/'combine_cloud_handler.cpp'
s=p.read_text()
def edit(a,b):
    global s
    assert s.count(a)==1,a
    s=s.replace(a,b)
def header(name):
    return inc/name

# Scratch ownership is exclusive. Swap an empty vector under a short lock;
# concurrent calls get independent storage and the cache keeps only one.
h=header('combine_cloud_handler.hpp')
t=h.read_text().replace('  void correct_pointcloud_motion(','''  std::mutex scratch_mutex_;
  std::vector<uint8_t> scratch_;
  Eigen::Matrix4f motion_matrix(''')
h.write_text('#include <mutex>\n'+t)
edit('>::correct_pointcloud_motion(', '>::motion_matrix(')
edit('void CombineCloudHandler<sensor_msgs::msg::PointCloud2>::motion_matrix(', 'Eigen::Matrix4f CombineCloudHandler<sensor_msgs::msg::PointCloud2>::motion_matrix(')
edit('  transform_pointcloud(adjust_to_old_data_transform, cloud);','  return adjust_to_old_data_transform;')
if native:
    edit('result.concatenate_cloud_ptr->data.reserve(total_data_size);','result.concatenate_cloud_ptr->data.reserve(total_data_size);')
out='result.concatenate_cloud_ptr' if native else 'result.output()'

edit('  // convert to XYZIRC pointcloud if pointcloud is not empty', '''  const char mode = std::getenv("APP_CASE")[0];
  const bool direct = !publish_synchronized_pointcloud_ && (mode == 'B' || mode == 'C');
  const bool reuse = !publish_synchronized_pointcloud_ && mode == 'A';
  auto & output = *'''+out+''';
  const size_t offset = output.data.size();
  // Keep source metadata independent even when the payload goes directly to output.''')
edit('  convert_to_xyzirc_cloud(cloud, xyzirc_cloud);','''  if (reuse) {
    std::lock_guard lock(scratch_mutex_);
    scratch_.swap(static_cast<std::vector<uint8_t> &>(xyzirc_cloud->data));
  }
  if (direct) {
    xyzirc_cloud->header = cloud->header;
  } else {
    convert_to_xyzirc_cloud(cloud, xyzirc_cloud);
  }
  if (motion_fixture()) {
    xyzirc_cloud->header.frame_id = "test_lidar";
    xyzirc_cloud->header.stamp = test_stamp(topic, cloud->header.stamp);
  }''')
edit('  transform_pointcloud(*sensor_to_output, *xyzirc_cloud);','''  if (direct) {
    host_view_input::convert_xyzirc(*cloud, *xyzirc_cloud, &output);
  }
  auto transform = [&](const Eigen::Matrix4f & matrix) {
    if (!direct) {
      transform_pointcloud(matrix, *xyzirc_cloud);
      return;
    }
    if (mode == 'C' && matrix == Eigen::Matrix4f::Identity()) return;
    // Only touch the newly appended range, after all capacity changes.
    auto * bytes = output.data.data();
    for (size_t i = offset; i < output.data.size(); i += sizeof(PointXYZIRC)) {
      float xyz[3];
      std::memcpy(xyz, bytes + i, sizeof(xyz));
      if (!std::isfinite(xyz[0]) || !std::isfinite(xyz[1]) || !std::isfinite(xyz[2])) continue;
      const Eigen::Vector4f value = matrix * Eigen::Vector4f(xyz[0], xyz[1], xyz[2], 1.0f);
      std::memcpy(bytes + i, value.data(), sizeof(xyz));
    }
  };
  transform(*sensor_to_output);''')
edit('    correct_pointcloud_motion(\n      *xyzirc_cloud, pc_stamps, transform_memo, &result.motion_compensation_status);','''    transform(motion_matrix(
      *xyzirc_cloud, pc_stamps, transform_memo, &result.motion_compensation_status));''')
edit('    append_pointcloud(*xyzirc_cloud,','    if (!direct) append_pointcloud(*xyzirc_cloud,')
edit('  if (publish_synchronized_pointcloud_) {','''  if (reuse && xyzirc_cloud->data.capacity() <= 4u * 1024 * 1024) {
    xyzirc_cloud->data.clear();
    std::lock_guard lock(scratch_mutex_);
    if (xyzirc_cloud->data.capacity() > scratch_.capacity())
      scratch_.swap(static_cast<std::vector<uint8_t> &>(xyzirc_cloud->data));
  }
  if (publish_synchronized_pointcloud_) {''')
# Replay-only test injection after matching. Keep the real transform and twist routines.
edit('    pc_stamps.emplace_back(cloud->header.stamp);','''    pc_stamps.emplace_back(test_stamp(topic,cloud->header.stamp));''')
edit('  initialize_concatenated_cloud(topic_to_cloud_map, concatenate_cloud_result);','''  if (motion_fixture()) {
    is_motion_compensated_ = true;
    geometry_msgs::msg::TransformStamped tf;
    tf.header.frame_id = output_frame_;
    tf.child_frame_id = "test_lidar";
    tf.transform.rotation.w = 1.0;
    tf.transform.translation.x = 0.25;
    tf.transform.translation.y = -0.5;
    if (!set_transform(tf)) throw std::runtime_error("fixture TF");
    auto twist = std::make_shared<geometry_msgs::msg::TwistWithCovarianceStamped>();
    twist->header.stamp = pc_stamps.front();
    twist->twist.twist.linear.x = 12.5;
    twist_queue_.clear();
    process_twist(twist);
  }
  initialize_concatenated_cloud(topic_to_cloud_map, concatenate_cloud_result);''')
edit('namespace autoware::pointcloud_preprocessor\n{','''namespace autoware::pointcloud_preprocessor
{
static bool motion_fixture() { return std::getenv("APP_MOTION") != nullptr; }
static builtin_interfaces::msg::Time test_stamp(
  const std::string & topic, builtin_interfaces::msg::Time stamp)
{
  if (!motion_fixture()) return stamp;
  const auto delay = topic.ends_with("left") ? 0 : topic.ends_with("right") ? 1 : 2;
  return rclcpp::Time(rclcpp::Time(stamp).nanoseconds() + delay * 10000000LL);
}''')
if native:
    s='#include <rclcpp/time.hpp>\n#include "stage_trace.hpp"\n'+s
    f=root/'concatenate_and_time_sync_node.cpp'
    f.write_text('#include <rclcpp/time.hpp>\n#include "stage_trace.hpp"\n'+f.read_text().replace('this->cloud_callback(native_sync::collector_view','this->cloud_callback(native_sync::collector_view'))
    f=header('concatenate_and_time_sync_node.ipp')
    f.write_text('#include <rclcpp/time.hpp>\n#include "stage_trace.hpp"\n'+f.read_text().replace('    native_sync::publish(*concatenated_cloud_publisher_', '    native_sync::publish(*concatenated_cloud_publisher_'))
p.write_text(s)
