#include <geometry_msgs/msg/point.h>
#include <rclcpp/rclcpp.hpp>
#include <sensor_msgs/msg/image.h>

#include <dlfcn.h>

#include <future>
#include <iostream>
#include <vector>

namespace
{
bool resident(const char * name)
{
  auto * handle = dlopen(name, RTLD_NOW | RTLD_NOLOAD);
  if (!handle) return false;
  dlclose(handle);
  return true;
}

bool churn(rmw_node_t * node, const rosidl_message_type_support_t * type, const char * topic)
{
  const auto options = rmw_get_default_publisher_options();
  for (int i = 0; i < 50; ++i) {
    auto * pub = rmw_create_publisher(node, type, topic, &rmw_qos_profile_default, &options);
    if (!pub || rmw_destroy_publisher(node, pub) != RMW_RET_OK) return false;
  }
  return true;
}

bool check()
{
  // Avoid linking the generated C++ dispatchers into this process. Only
  // the C endpoint path should load them and keep them between contexts.
  const auto * point = ROSIDL_GET_MSG_TYPE_SUPPORT(geometry_msgs, msg, Point);
  const auto * image = ROSIDL_GET_MSG_TYPE_SUPPORT(sensor_msgs, msg, Image);
  std::promise<void> start;
  auto ready = start.get_future().share();
  std::vector<std::future<bool>> results;
  for (int i = 0; i < 4; ++i) {
    auto node = std::make_shared<rclcpp::Node>("dispatcher_" + std::to_string(i));
    results.push_back(std::async(std::launch::async, [node, ready, point, image] {
      auto * handle = rcl_node_get_rmw_handle(node->get_node_base_interface()->get_rcl_node_handle());
      ready.wait();
      return churn(handle, point, "/dispatcher_point") && churn(handle, image, "/dispatcher_image");
    }));
  }
  start.set_value();
  for (auto & result : results) {
    if (!result.get()) return false;
  }
  return true;
}
}  // namespace

int main(int argc, char ** argv)
{
  for (int i = 0; i < 2; ++i) {
    rclcpp::init(argc, argv);
    if (!check()) return 1;
    rclcpp::shutdown();
    for (auto name : {"libgeometry_msgs__rosidl_typesupport_cpp.so",
                      "libsensor_msgs__rosidl_typesupport_cpp.so"}) {
      if (!resident(name)) {
        std::cerr << "Lost generated dispatcher after teardown: " << name << std::endl;
        return 1;
      }
    }
  }
  return 0;
}
