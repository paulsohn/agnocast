// A static owner can create the first node and retain an entity past main.
// Its destructor runs after any function-local statics created by the entity.
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string_view>

#include <rclcpp/detail/rcl_node_mutex.hpp>
#include <rclcpp/rclcpp.hpp>
#include <std_msgs/msg/string.hpp>

struct Owner
{
  rclcpp::Node::SharedPtr node;
  rclcpp::SubscriptionBase::SharedPtr subscription;
  std::weak_ptr<void> lock;
  std::weak_ptr<void> fallback;

  ~Owner()
  {
    if (!subscription) {
      return;
    }
    if (lock.expired()) {
      // Entity finalization calls get_rcl_node_mutex again. Avoid accessing
      // an already destroyed static while still making the defect observable.
      std::fprintf(stderr, "FAIL cache mutex expired before subscription\n");
      std::_Exit(10);
    }
    if (fallback.expired()) {
      std::fprintf(stderr, "FAIL fallback mutex expired before subscription\n");
      std::_Exit(12);
    }
    subscription.reset();
    node.reset();
    if (!lock.expired()) {
      std::fprintf(stderr, "FAIL node mutex still registered after final release\n");
      std::_Exit(11);
    }
    std::fprintf(stderr, "PASS late subscription release\n");
  }
};

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  // Some backends require all resources to be released before main returns.
  static Owner persistent;
  Owner scoped;
  auto & owner = argc == 2 && std::string_view(argv[1]) == "scoped" ? scoped : persistent;
  owner.node = std::make_shared<rclcpp::Node>(
    "late_release", rclcpp::NodeOptions().enable_rosout(false)
    .start_parameter_services(false).start_parameter_event_publisher(false));
  owner.subscription = owner.node->create_subscription<std_msgs::msg::String>(
    "late", 1, [](std_msgs::msg::String::ConstSharedPtr) {});
  owner.lock = rclcpp::detail::get_rcl_node_mutex(
    owner.node->get_node_base_interface()->get_shared_rcl_node_handle());
  // A foreign handle has no entry and uses the registry's fallback.
  owner.fallback = rclcpp::detail::get_rcl_node_mutex(std::make_shared<rcl_node_t>());
  rclcpp::shutdown();
  std::fprintf(stderr, "main finished\n");
}
