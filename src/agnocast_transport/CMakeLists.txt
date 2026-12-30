cmake_minimum_required(VERSION 3.18)
project(agnocast_transport)

find_package(ament_cmake REQUIRED)
find_package(agnocast_ioctl_wrapper REQUIRED)
find_package(rcutils REQUIRED)
find_package(rmw REQUIRED)
find_library(LTTNG_UST lttng-ust REQUIRED)
ament_package_xml()
set(PACKAGE_VERSION "${agnocast_transport_VERSION}")
configure_file(include/agnocast/agnocast_version.hpp.in agnocast_version.hpp)

add_library(agnocast_transport SHARED
  src/agnocast.cpp
  src/agnocast_publisher.cpp
  src/agnocast_utils.cpp)
if(AGNOCAST_IOX_ARCHIVE)
  set(adapter "${CMAKE_CURRENT_SOURCE_DIR}/../../experiments/kmod-free-transport")
  target_sources(agnocast_transport PRIVATE "${adapter}/transport.cpp")
  target_compile_definitions(agnocast_transport PUBLIC AGNOCAST_IOX_EXPERIMENT)
  target_compile_features(agnocast_transport PRIVATE cxx_std_20)
  target_link_libraries(agnocast_transport PRIVATE "${AGNOCAST_IOX_ARCHIVE}" dl pthread)
else()
  target_sources(agnocast_transport PRIVATE
    src/agnocast_smart_pointer.cpp
    src/agnocast_subscription.cpp)
endif()
# The released heap hook has a DT_NEEDED entry for libagnocast.so.
set_target_properties(agnocast_transport PROPERTIES OUTPUT_NAME agnocast)
target_compile_features(agnocast_transport PUBLIC cxx_std_17)
target_include_directories(agnocast_transport
  PRIVATE "${CMAKE_CURRENT_BINARY_DIR}"
  PUBLIC ${agnocast_ioctl_wrapper_INCLUDE_DIRS}
  PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>" "$<INSTALL_INTERFACE:include>")
target_link_libraries(agnocast_transport PUBLIC rcutils::rcutils rmw::rmw PRIVATE ${LTTNG_UST})

if(BUILD_TESTING)
  enable_testing()
  add_executable(test_ipc test/ipc.cpp)
  target_link_libraries(test_ipc PRIVATE agnocast_transport)
  add_test(NAME ipc COMMAND test_ipc)
  set_tests_properties(ipc PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 15)
endif()

install(TARGETS agnocast_transport EXPORT export_agnocast_transport LIBRARY DESTINATION lib)
install(DIRECTORY include/ DESTINATION include FILES_MATCHING PATTERN "*.hpp" PATTERN "*.h")
ament_export_dependencies(agnocast_ioctl_wrapper rcutils rmw)
ament_export_targets(export_agnocast_transport HAS_LIBRARY_TARGET)
ament_package()
