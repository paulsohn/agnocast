#include "agnocast/agnocast_publisher.hpp"

#include <gtest/gtest.h>

#include <cerrno>
#include <memory>
#include <system_error>

extern thread_local int publish_error;

namespace agnocast
{
// Exercise the real publish path without registering a kernel publisher.
topic_local_id_t initialize_publisher(
  const std::string &, const std::string &, const rclcpp::QoS &, bool, const std::string &)
{
  return -1;
}
}  // namespace agnocast

namespace
{
class PublishFailure : public ::testing::Test
{
protected:
  void SetUp() override
  {
    rclcpp::init(0, nullptr);
    node = std::make_shared<rclcpp::Node>("publish_failure");
  }

  void TearDown() override
  {
    publish_error = 0;
    EXPECT_EQ(agnocast::agnocast_get_borrowed_publisher_num(), 0u);
    node.reset();
    rclcpp::shutdown();
  }

  std::shared_ptr<rclcpp::Node> node;
};

TEST_F(PublishFailure, typed_rejection)
{
  agnocast::Publisher<std::shared_ptr<int>> pub(
    node.get(), "/typed", rclcpp::QoS(1), {}, agnocast::PublisherRole::BridgeInternal);
  auto sample = pub.borrow_loaned_message();
  *sample = std::make_shared<int>(42);
  std::weak_ptr<int> token = *sample;
  auto alias = sample;
  publish_error = ENOMEM;
  EXPECT_THROW(pub.publish(std::move(sample)), std::bad_alloc);
  EXPECT_FALSE(alias);
  EXPECT_TRUE(token.expired());
}

TEST_F(PublishFailure, erased_rejection)
{
  agnocast::TypeErasedPublisher pub(
    node.get(), "/erased", "", rclcpp::QoS(1), {}, agnocast::PublisherRole::BridgeInternal);
  auto sample = pub.borrow_loaned_message(8);
  int releases = 0;
  auto release = [&](void * p) {
    ++releases;
    ::operator delete(p);
  };
  publish_error = ENOMEM;
  EXPECT_THROW(pub.publish(std::move(sample), release), std::bad_alloc);
  EXPECT_EQ(releases, 1);
}

TEST_F(PublishFailure, uncertain_delivery)
{
  agnocast::TypeErasedPublisher pub(
    node.get(), "/uncertain", "", rclcpp::QoS(1), {}, agnocast::PublisherRole::BridgeInternal);
  auto sample = pub.borrow_loaned_message(8);
  auto * ptr = sample.get();
  int releases = 0;
  publish_error = EFAULT;
  EXPECT_THROW(pub.publish(std::move(sample), [&](void *) { ++releases; }), std::system_error);
  EXPECT_EQ(releases, 0);
  // Only the fixture knows no reader actually received the address.
  ::operator delete(ptr);
}
}  // namespace
