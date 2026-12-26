#include <rcl_interfaces/msg/parameter_descriptor.hpp>
#include <rclcpp/rclcpp.hpp>
#include <sensor_msgs/msg/joint_state.hpp>
#include <sensor_msgs/msg/point_cloud.hpp>
#include <std_msgs/msg/multi_array_layout.hpp>

#include <chrono>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

using namespace std::chrono_literals;

// Compare addresses in a single process, with ROS intra-process delivery off.
// The fallback builds a new object before it releases the publisher loan.
template<class Message, class Fill, class Change>
void exercise(rclcpp::Node & node, const char * topic, int cases, Fill fill, Change change)
{
  auto sub = node.create_subscription<Message>(topic, 1, [](const Message &) {});
  auto pub = node.create_publisher<Message>(topic, 1);
  if (!pub->can_loan_messages() || !sub->can_loan_messages()) {
    throw std::runtime_error("missing loan support");
  }
  auto handle = sub->get_subscription_handle();
  for (int i = 0; i <= 2 * cases; ++i) {
    // Allocate outside the loan scope. Move private storage into every other
    // loan and require immediate recovery on the next fully shared sample.
    Message expected;
    fill(expected);
    Message outside = expected;
    auto loan = pub->borrow_loaned_message();
    auto & msg = loan.get();
    fill(msg);
    if (i % 2) change(msg, outside, expected, i / 2);
    const auto address = reinterpret_cast<uintptr_t>(&msg);
    pub->publish(std::move(loan));

    void * received = nullptr;
    rmw_message_info_t info{};
    const auto until = std::chrono::steady_clock::now() + 3s;
    while (true) {
      const auto rc = rcl_take_loaned_message(handle.get(), &received, &info, nullptr);
      if (rc == RCL_RET_OK) break;
      if (rc != RCL_RET_SUBSCRIPTION_TAKE_FAILED || std::chrono::steady_clock::now() >= until) {
        throw std::runtime_error("loan take failed");
      }
      std::this_thread::sleep_for(1ms);
    }
    const bool shared = reinterpret_cast<uintptr_t>(received) == address;
    const bool equal = *static_cast<const Message *>(received) == expected;
    const auto rc = rcl_return_loaned_message_from_subscription(handle.get(), received);
    if (!equal || shared != (i % 2 == 0) || rc != RCL_RET_OK) {
      throw std::runtime_error(std::string(topic) + " failed at sample " + std::to_string(i));
    }
  }
}

void run(rclcpp::Node & node)
{
  exercise<std_msgs::msg::MultiArrayLayout>(
    node, "labels", 4,
    [](auto & m) {
      m.dim.resize(3);
      for (auto & d : m.dim) d.label.assign(80, 'a');
    },
    [](auto & m, auto & other, auto & expected, int i) {
      if (i < 3) {
        m.dim[i].label.swap(other.dim[i].label);
      } else {
        // An empty string can still have private capacity.
        other.dim[1].label.clear();
        m.dim[1].label.swap(other.dim[1].label);
        expected.dim[1].label.clear();
      }
    });
  exercise<sensor_msgs::msg::JointState>(
    node, "names", 3,
    [](auto & m) {
      m.header.frame_id.assign(80, 'b');
      m.name.resize(3, std::string(80, 'c'));
      m.position.resize(3);
      m.velocity.resize(3);
      m.effort.resize(3);
    },
    [](auto & m, auto & other, auto &, int i) {
      if (i == 0) m.header.frame_id.swap(other.header.frame_id);
      if (i == 1) m.name[1].swap(other.name[1]);
      if (i == 2) m.name.swap(other.name);
    });
  exercise<sensor_msgs::msg::PointCloud>(
    node, "channels", 3,
    [](auto & m) {
      m.points.resize(2);
      m.channels.resize(2);
      for (auto & c : m.channels) {
        c.name.assign(80, 'd');
        c.values.resize(2, 1.0f);
      }
    },
    [](auto & m, auto & other, auto & expected, int i) {
      if (i == 0) m.channels[1].name.swap(other.channels[1].name);
      if (i == 1) m.channels[1].values.swap(other.channels[1].values);
      if (i == 2) {
        other.channels[1].values.clear();
        m.channels[1].values.swap(other.channels[1].values);
        expected.channels[1].values.clear();
      }
    });
  exercise<rcl_interfaces::msg::ParameterDescriptor>(
    node, "ranges", 2,
    [](auto & m) {
      m.name.assign(80, 'e');
      m.description.assign(80, 'f');
      m.floating_point_range.resize(1);
      m.integer_range.resize(1);
    },
    [](auto & m, auto & other, auto &, int i) {
      if (i == 0) m.description.swap(other.description);
      if (i == 1) m.integer_range = std::move(other.integer_range);
    });
}

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  int result = 0;
  try {
    rclcpp::Node node("layout_check");
    run(node);
  } catch (const std::exception & error) {
    std::cerr << error.what() << std::endl;
    result = 1;
  }
  rclcpp::shutdown();
  return result;
}
