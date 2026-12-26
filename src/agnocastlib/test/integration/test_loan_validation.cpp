#include "agnocast/agnocast.hpp"
#include "agnocast/node/agnocast_node.hpp"

#include <std_msgs/msg/u_int32_multi_array.hpp>

#include <gtest/gtest.h>

#include <stdexcept>
#include <string>
#include <utility>

namespace
{
using Message = std_msgs::msg::UInt32MultiArray;

class LoanValidationTest : public ::testing::Test
{
protected:
  void SetUp() override { agnocast::init(0, nullptr); }
  void TearDown() override { agnocast::shutdown(); }
};

TEST_F(LoanValidationTest, rejects_moved_storage_before_handoff_and_allows_retry)
{
  agnocast::Node node("loan_retry");
  const std::string topic = "/loan_retry";
  auto pub = node.create_publisher<Message>(topic, 1);
  auto sub = node.create_take_subscription<Message>(topic, 1);

  // Moving a vector can transfer an allocation made before borrowing.
  Message before;
  before.data = {1, 2, 3};
  const auto * original = before.data.data();
  auto loan = pub->borrow_loaned_message();
  loan->data = std::move(before.data);
  ASSERT_EQ(loan->data.data(), original);

  EXPECT_THROW(pub->publish(std::move(loan)), std::invalid_argument);
  ASSERT_TRUE(loan);
  EXPECT_FALSE(sub->take());
  EXPECT_EQ(agnocast::agnocast_get_borrowed_publisher_num(), 1U);

  // Construct a new vector. Assignment alone could reuse the private storage.
  decltype(loan->data) shared(loan->data);
  loan->data.swap(shared);
  pub->publish(std::move(loan));
  EXPECT_FALSE(loan);
  EXPECT_EQ(agnocast::agnocast_get_borrowed_publisher_num(), 0U);
  auto received = sub->take();
  ASSERT_TRUE(received);
  ASSERT_EQ(received->data.size(), 3U);
  EXPECT_EQ(received->data.back(), 3U);
}

TEST_F(LoanValidationTest, identifies_a_private_string_inside_a_shared_sequence)
{
  agnocast::Node node("loan_nested");
  const std::string topic = "/loan_nested";
  auto pub = node.create_publisher<Message>(topic, 1);
  std::string label(128, 'x');
  auto loan = pub->borrow_loaned_message();
  loan->layout.dim.resize(2);
  loan->layout.dim.back().label = std::move(label);
  auto alias = loan;

  try {
    pub->publish(std::move(loan));
    FAIL() << "Accepted a private nested allocation";
  } catch (const std::invalid_argument & error) {
    const std::string reason(error.what());
    EXPECT_NE(reason.find(topic), std::string::npos);
    EXPECT_NE(reason.find("layout.dim[].label"), std::string::npos);
  }
  loan.reset();
  ASSERT_TRUE(alias);
  EXPECT_EQ(agnocast::agnocast_get_borrowed_publisher_num(), 1U);
  alias.reset();
  EXPECT_EQ(agnocast::agnocast_get_borrowed_publisher_num(), 0U);
}

TEST_F(LoanValidationTest, accepts_empty_sequences_and_strings_built_during_the_loan)
{
  agnocast::Node node("loan_shared");
  const std::string topic = "/loan_shared";
  auto pub = node.create_publisher<Message>(topic, 1);
  auto sub = node.create_take_subscription<Message>(topic, 1);
  auto loan = pub->borrow_loaned_message();
  loan->layout.dim.resize(2);
  loan->layout.dim.front().label = "x";
  loan->layout.dim.back().label.assign(128, 'y');
  pub->publish(std::move(loan));
  auto received = sub->take();
  ASSERT_TRUE(received);
  EXPECT_TRUE(received->data.empty());
  ASSERT_EQ(received->layout.dim.size(), 2U);
  EXPECT_EQ(received->layout.dim.front().label, "x");
  EXPECT_EQ(received->layout.dim.back().label, std::string(128, 'y'));
}
}  // namespace
