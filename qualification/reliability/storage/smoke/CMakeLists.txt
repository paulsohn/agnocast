cmake_minimum_required(VERSION 3.20)
project(storage_test_msgs)
find_package(ament_cmake REQUIRED)
find_package(rosidl_default_generators REQUIRED)
rosidl_generate_interfaces(${PROJECT_NAME}
  "msg/Mixed.msg" "msg/Static.msg" "msg/Bytes.msg" "msg/Flags.msg" "msg/Bounded.msg")
ament_package()
