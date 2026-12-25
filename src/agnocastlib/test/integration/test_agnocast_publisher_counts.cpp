#include "agnocast/agnocast.hpp"
#include "agnocast/node/agnocast_node.hpp"

#include "std_msgs/msg/string.hpp"

#include <gtest/gtest.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cerrno>

#include <memory>
#include <string>

using StringMsg = std_msgs::msg::String;

// Subscriber counts as seen by a publisher. Agnocast delivers to every same-process subscriber
// through shared memory, so such a subscriber is counted by both getters, and neither count
// depends on `use_intra_process_comms`.
class PublisherCountIntegrationTest : public ::testing::Test
{
protected:
  void SetUp() override { agnocast::init(0, nullptr); }

  void TearDown() override
  {
    if (agnocast::ok()) {
      agnocast::shutdown();
    }
  }

  static std::shared_ptr<agnocast::Node> make_node(
    const std::string & name, bool use_intra_process = false)
  {
    rclcpp::NodeOptions options;
    options.use_intra_process_comms(use_intra_process);
    return std::make_shared<agnocast::Node>(name, options);
  }
};

TEST_F(PublisherCountIntegrationTest, counts_are_zero_without_a_subscriber)
{
  auto node = make_node("test_pub_count_no_sub");
  auto pub = node->create_publisher<StringMsg>("/test_pub_count_no_sub", 1);

  EXPECT_EQ(pub->get_subscription_count(), 0u);
  EXPECT_EQ(pub->get_intra_process_subscription_count(), 0u);
}

TEST_F(PublisherCountIntegrationTest, same_process_subscriber_is_counted)
{
  auto node = make_node("test_pub_count_same_process");
  const std::string topic = "/test_pub_count_same_process";
  auto pub = node->create_publisher<StringMsg>(topic, 1);
  auto sub = node->create_subscription<StringMsg>(
    topic, 1, [](const agnocast::ipc_shared_ptr<StringMsg> &) {});

  EXPECT_EQ(pub->get_subscription_count(), 1u);
  EXPECT_EQ(pub->get_intra_process_subscription_count(), 1u);
}

TEST_F(PublisherCountIntegrationTest, counts_do_not_depend_on_use_intra_process_comms)
{
  for (const bool use_intra_process : {false, true}) {
    const std::string suffix = use_intra_process ? "_on" : "_off";
    auto node = make_node("test_pub_count_option" + suffix, use_intra_process);
    const std::string topic = "/test_pub_count_option" + suffix;
    auto pub = node->create_publisher<StringMsg>(topic, 1);
    auto sub = node->create_subscription<StringMsg>(
      topic, 1, [](const agnocast::ipc_shared_ptr<StringMsg> &) {});

    EXPECT_EQ(pub->get_subscription_count(), 1u) << "use_intra_process_comms=" << use_intra_process;
    EXPECT_EQ(pub->get_intra_process_subscription_count(), 1u)
      << "use_intra_process_comms=" << use_intra_process;
  }
}

TEST_F(PublisherCountIntegrationTest, counts_drop_when_the_subscriber_is_destroyed)
{
  auto node = make_node("test_pub_count_sub_destroyed");
  const std::string topic = "/test_pub_count_sub_destroyed";
  auto pub = node->create_publisher<StringMsg>(topic, 1);
  {
    auto sub = node->create_subscription<StringMsg>(
      topic, 1, [](const agnocast::ipc_shared_ptr<StringMsg> &) {});
    ASSERT_EQ(pub->get_subscription_count(), 1u);
    ASSERT_EQ(pub->get_intra_process_subscription_count(), 1u);
  }

  EXPECT_EQ(pub->get_subscription_count(), 0u);
  EXPECT_EQ(pub->get_intra_process_subscription_count(), 0u);
}

TEST_F(PublisherCountIntegrationTest, teardown_reclaims_history_across_multiple_batches)
{
  struct CountedMessage
  {
    int * destroyed = nullptr;
    ~CountedMessage() { ++*destroyed; }
  };

  auto node = make_node("test_history");
  constexpr int depth = 2 * MAX_RELEASE_NUM + 1;
  int destroyed = 0;
  int other_destroyed = 0;
  agnocast::Publisher<CountedMessage> other(
    node.get(), "/test_history", rclcpp::QoS(1), {}, agnocast::PublisherRole::AgnocastOnly);
  auto other_loan = other.borrow_loaned_message();
  other_loan->destroyed = &other_destroyed;
  other.publish(std::move(other_loan));

  for (int round = 0; round < 3; ++round) {
    {
      agnocast::Publisher<CountedMessage> publisher(
        node.get(), "/test_history", rclcpp::QoS(depth), {}, agnocast::PublisherRole::AgnocastOnly);
      for (int i = 0; i < depth + 1; ++i) {
        auto loan = publisher.borrow_loaned_message();
        loan->destroyed = &destroyed;
        publisher.publish(std::move(loan));
      }
      EXPECT_EQ(destroyed, round * (depth + 1) + 1);
    }
    EXPECT_EQ(destroyed, (round + 1) * (depth + 1));
    EXPECT_EQ(other_destroyed, 0);
  }
}

TEST_F(PublisherCountIntegrationTest, teardown_preserves_a_taken_message)
{
  auto node = make_node("test_held_history");
  const std::string topic = "/test_held_history";
  auto sub = node->create_take_subscription<StringMsg>(topic, 1);
  agnocast::TypeErasedPublisher publisher(
    node.get(), topic, "std_msgs/msg/String", rclcpp::QoS(2), {},
    agnocast::PublisherRole::AgnocastOnly);
  int destroyed = 0;
  auto release = [&](void * ptr) {
    ++destroyed;
    static_cast<StringMsg *>(ptr)->~StringMsg();
    ::operator delete(ptr);
  };
  for (int i = 0; i < 2; ++i) {
    auto loan = publisher.borrow_loaned_message(sizeof(StringMsg));
    auto * msg = new (loan.get()) StringMsg();
    msg->data.assign(128, 'a' + i);
    publisher.publish(std::move(loan), release);
  }
  auto held = sub->take();
  ASSERT_TRUE(held);
  EXPECT_TRUE(publisher.retire_and_release(release));
  EXPECT_EQ(destroyed, 1);
  EXPECT_EQ(held->data, std::string(128, 'b'));
  EXPECT_TRUE(publisher.retire_and_release(release));
  EXPECT_EQ(destroyed, 1);
  held.reset();
  EXPECT_FALSE(publisher.retire_and_release(release));
  EXPECT_EQ(destroyed, 2);
  EXPECT_FALSE(publisher.retire_and_release(release));
  EXPECT_EQ(destroyed, 2);
}

TEST_F(PublisherCountIntegrationTest, failed_result_copy_preserves_history_for_retry)
{
  using namespace agnocast;
  auto node = make_node("test_copy_failure");
  const std::string topic = "/test_copy_failure";
  constexpr int depth = MAX_RELEASE_NUM + 1;
  TypeErasedPublisher publisher(
    node.get(), topic, "std_msgs/msg/String", rclcpp::QoS(depth), {}, PublisherRole::AgnocastOnly);
  int destroyed = 0;
  auto release = [&](void * ptr) {
    ++destroyed;
    static_cast<StringMsg *>(ptr)->~StringMsg();
    ::operator delete(ptr);
  };
  for (int i = 0; i < depth; ++i) {
    auto loan = publisher.borrow_loaned_message(sizeof(StringMsg));
    new (loan.get()) StringMsg();
    publisher.publish(std::move(loan), release);
  }

  // Let the driver read the request but prevent it from returning the first batch.
  const auto length = sysconf(_SC_PAGESIZE);
  ASSERT_GT(length, 0);
  void * page = mmap(nullptr, length, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  ASSERT_NE(page, MAP_FAILED);
  auto * batch = new (page) ioctl_remove_publisher_and_release_args{};
  batch->publisher.topic_name = {topic.c_str(), topic.size()};
  batch->publisher.publisher_id = publisher.get_id();
  EXPECT_EQ(mprotect(page, length, PROT_READ), 0);
  const int result = ioctl(agnocast_fd, AGNOCAST_REMOVE_PUBLISHER_AND_RELEASE_CMD, batch);
  const int error = errno;
  EXPECT_EQ(munmap(page, length), 0);
  EXPECT_EQ(result, -1);
  EXPECT_EQ(error, EFAULT);

  publisher.remove_and_release(release);
  EXPECT_EQ(destroyed, depth);
}

TEST_F(PublisherCountIntegrationTest, retry_requires_the_last_reader_to_return_its_loan)
{
  auto node = make_node("test_pending_history");
  const std::string topic = "/pending_history";
  auto first = node->create_take_subscription<StringMsg>(topic, 1);
  auto second = node->create_take_subscription<StringMsg>(topic, 1);
  auto idle = node->create_take_subscription<StringMsg>(topic, 1);
  int destroyed = 0;
  auto release = [&](void * ptr) {
    ++destroyed;
    static_cast<StringMsg *>(ptr)->~StringMsg();
    ::operator delete(ptr);
  };

  for (int i = 0; i < 128; ++i) {
    agnocast::TypeErasedPublisher publisher(
      node.get(), topic, "std_msgs/msg/String", rclcpp::QoS(1), {},
      agnocast::PublisherRole::AgnocastOnly);
    auto loan = publisher.borrow_loaned_message(sizeof(StringMsg));
    auto * msg = new (loan.get()) StringMsg();
    msg->data.assign(512 * 1024, 'x');
    publisher.publish(std::move(loan), release);
    auto a = first->take();
    auto b = second->take();
    ASSERT_TRUE(a);
    ASSERT_TRUE(b);
    ASSERT_TRUE(publisher.retire_and_release(release));
    EXPECT_FALSE(idle->take());
    a.reset();
    ASSERT_TRUE(publisher.retire_and_release(release));
    ASSERT_EQ(destroyed, i);
    EXPECT_EQ(b->data.back(), 'x');
    b.reset();
    EXPECT_FALSE(publisher.retire_and_release(release));
    ASSERT_EQ(destroyed, i + 1);
  }
}

TEST_F(PublisherCountIntegrationTest, native_teardown_keeps_a_referenced_last_sample_deliverable)
{
  auto node = make_node("test_native_teardown");
  const std::string topic = "/native_teardown";
  auto first = node->create_take_subscription<StringMsg>(topic, 1);
  auto second = node->create_take_subscription<StringMsg>(topic, 1);
  auto publisher = node->create_publisher<StringMsg>(topic, 1);
  auto message = publisher->borrow_loaned_message();
  message->data = "last";
  publisher->publish(std::move(message));
  auto held = first->take();
  ASSERT_TRUE(held);
  publisher.reset();
  auto late = second->take();
  ASSERT_TRUE(late);
  EXPECT_EQ(late->data, "last");
  EXPECT_EQ(held->data, "last");
}

TEST_F(PublisherCountIntegrationTest, failed_retirement_leaves_delivery_open)
{
  using namespace agnocast;
  auto node = make_node("test_retirement_copy");
  const std::string topic = "/failed_retirement";
  auto reader = node->create_take_subscription<StringMsg>(topic, 1);
  TypeErasedPublisher publisher(
    node.get(), topic, "std_msgs/msg/String", rclcpp::QoS(1), {}, PublisherRole::AgnocastOnly);
  int destroyed = 0;
  auto release = [&](void * ptr) {
    ++destroyed;
    static_cast<StringMsg *>(ptr)->~StringMsg();
    ::operator delete(ptr);
  };
  auto loan = publisher.borrow_loaned_message(sizeof(StringMsg));
  auto * message = new (loan.get()) StringMsg();
  message->data = "retry";
  publisher.publish(std::move(loan), release);

  const auto length = sysconf(_SC_PAGESIZE);
  ASSERT_GT(length, 0);
  void * page = mmap(nullptr, length, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  ASSERT_NE(page, MAP_FAILED);
  auto * args = new (page) ioctl_retire_publisher_args{};
  args->batch.publisher.topic_name = {topic.c_str(), topic.size()};
  args->batch.publisher.publisher_id = publisher.get_id();
  ASSERT_EQ(mprotect(page, length, PROT_READ), 0);
  const int result = ioctl(agnocast_fd, AGNOCAST_RETIRE_PUBLISHER_CMD, args);
  const int error = errno;
  EXPECT_EQ(munmap(page, length), 0);
  ASSERT_EQ(result, -1);
  ASSERT_EQ(error, EFAULT);

  auto sample = reader->take();
  ASSERT_TRUE(sample);
  EXPECT_EQ(sample->data, "retry");
  sample.reset();
  EXPECT_FALSE(publisher.retire_and_release(release));
  EXPECT_EQ(destroyed, 1);
}

TEST_F(PublisherCountIntegrationTest, subscriber_churn_preserves_outstanding_samples)
{
  auto node = make_node("test_subscriber_churn");
  const std::string topic = "/test_subscriber_churn";
  auto pub = node->create_publisher<StringMsg>(topic, 1);
  auto anchor = node->create_take_subscription<StringMsg>(topic, 1);
  auto first = pub->borrow_loaned_message();
  first->data = "retained";
  pub->publish(std::move(first));
  auto retained = anchor->take();
  ASSERT_TRUE(retained);

  // Keep the topic alive while more subscribers come and go than fit in the bitmap.
  for (int i = 0; i < MAX_TOPIC_LOCAL_ID; ++i) {
    auto sub = node->create_take_subscription<StringMsg>(topic, 1);
    auto loan = pub->borrow_loaned_message();
    loan->data = std::to_string(i);
    pub->publish(std::move(loan));
    auto sample = sub->take();
    ASSERT_TRUE(sample);
    ASSERT_EQ(sample->data, std::to_string(i));
  }
  EXPECT_EQ(retained->data, "retained");
}
