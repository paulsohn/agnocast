cmake_minimum_required(VERSION 3.16)
project(rmw_agnocast)
find_package(ament_cmake REQUIRED)
find_package(agnocast_buffer REQUIRED)
find_package(agnocast_transport REQUIRED)
find_package(ament_index_cpp REQUIRED)
find_package(fastcdr REQUIRED)
find_package(rcpputils REQUIRED)
find_package(rcutils REQUIRED)
find_package(rmw REQUIRED)
find_package(rosidl_runtime_c REQUIRED)
find_package(rosidl_storage_cpp REQUIRED)
find_package(rosidl_typesupport_fastrtps_cpp REQUIRED)
find_package(rosidl_typesupport_introspection_cpp REQUIRED)

add_library(${PROJECT_NAME} SHARED
  src/rmw.cpp
  src/message_codec.cpp
  src/publisher.cpp
  src/subscription_take.cpp
  src/endpoints.cpp
  src/reader.cpp
  src/sample_queue.cpp
  src/transport.cpp
  src/init_options.cpp
  src/context.cpp
  src/wait.cpp
  src/context_lifecycle.cpp
  src/gateway_start.cpp
  src/filter.cpp
  src/events.cpp
  src/graph.cpp
  src/graph_registry.cpp
  src/qos.cpp
  src/services.cpp
  src/serialization.cpp
  src/unsupported.cpp
)
target_compile_features(${PROJECT_NAME} PRIVATE cxx_std_17)
# Some ROS targets export every generated typesupport library. Only retain
# direct dependencies that resolve symbols in this shared object.
target_link_options(${PROJECT_NAME} PRIVATE "LINKER:--as-needed")
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # Resolve symbols at load time to avoid first-use stalls during message delivery.
  target_link_options(${PROJECT_NAME} PRIVATE "LINKER:-z,now")
endif()
target_link_libraries(${PROJECT_NAME} PRIVATE
  agnocast_buffer::agnocast_buffer
  agnocast_transport::agnocast_transport
  ament_index_cpp::ament_index_cpp
  fastcdr
  rcpputils::rcpputils
  rcutils::rcutils
  rmw::rmw
  rosidl_runtime_c::rosidl_runtime_c
  rosidl_storage_cpp::storage
  rosidl_typesupport_fastrtps_cpp::rosidl_typesupport_fastrtps_cpp
  rosidl_typesupport_introspection_cpp::rosidl_typesupport_introspection_cpp)
register_rmw_implementation("cpp:rosidl_typesupport_introspection_cpp")
install(TARGETS ${PROJECT_NAME} DESTINATION lib)
add_executable(check_runtime src/check_runtime.cpp)
target_compile_features(check_runtime PRIVATE cxx_std_17)
target_link_libraries(check_runtime PRIVATE agnocast_transport::agnocast_transport)
install(TARGETS check_runtime DESTINATION lib/${PROJECT_NAME})

if(BUILD_TESTING)
  enable_testing()
  add_subdirectory(test)
endif()
ament_package()
