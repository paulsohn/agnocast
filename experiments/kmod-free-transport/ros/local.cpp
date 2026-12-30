#include <rclcpp/rclcpp.hpp>

#include <std_msgs/msg/string.hpp>

#include <thread>

using Msg = std_msgs::msg::String;
using namespace std::chrono_literals;
void require(bool ok)
{
  if (!ok) throw std::runtime_error("local history failed");
}
template <class F>
void wait(F predicate)
{
  auto end = std::chrono::steady_clock::now() + 5s;
  while (!predicate()) {
    require(std::chrono::steady_clock::now() < end);
    std::this_thread::sleep_for(1ms);
  }
}

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  {
    rclcpp::NodeOptions options;
    options.enable_rosout(false)
      .start_parameter_services(false)
      .start_parameter_event_publisher(false)
      .use_clock_thread(false)
      .parameter_overrides({rclcpp::Parameter("start_type_description_service", false)});
    rclcpp::Node node("local_history", options);
    auto sub = node.create_subscription<Msg>("local", 5, [](const Msg &) {});
    auto * raw = rcl_subscription_get_rmw_handle(sub->get_subscription_handle().get());
    std::atomic<size_t> admitted{0};
    sub->set_on_new_message_callback([&](size_t n) { admitted += n; });
    std::vector<void *> loans;
    auto take = [&]() {
      bool taken = false;
      void * loan = nullptr;
      require(rmw_take_loaned_message(raw, &loan, &taken, nullptr) == RMW_RET_OK);
      return taken ? loan : nullptr;
    };
    // Two live writers share one pool. Destroy and recreate both while
    // retaining an application loan from each preceding generation.
    for (int round = 0; round < 10; ++round) {
      auto a = node.create_publisher<Msg>("local", 12);
      auto b = node.create_publisher<Msg>("local", 12);
      wait([&] {
        return a->get_subscription_count() == 1 && b->get_subscription_count() == 1 &&
               sub->get_publisher_count() == 2;
      });
      for (int i = 0; i < 12; ++i) {
        auto & pub = i % 2 ? a : b;
        auto loan = pub->borrow_loaned_message();
        loan.get().data = std::to_string(round * 12 + i) + std::string(256, 'x');
        pub->publish(std::move(loan));
        wait([&] { return admitted == size_t(round * 12 + i + 1); });
      }
      for (int i = 7; i < 12; ++i) {
        void * loan = take();
        require(
          loan &&
          static_cast<Msg *>(loan)->data == std::to_string(round * 12 + i) + std::string(256, 'x'));
        if (i >= 10)
          loans.push_back(loan);
        else
          require(rmw_return_loaned_message_from_subscription(raw, loan) == RMW_RET_OK);
      }
      require(!take());
      a.reset();
      b.reset();
      wait([&] { return sub->get_publisher_count() == 0; });
    }
    for (size_t i = 0; i < loans.size(); ++i) {
      auto loan = loans[i];
      require(
        static_cast<Msg *>(loan)->data ==
        std::to_string(i / 2 * 12 + 10 + i % 2) + std::string(256, 'x'));
      require(rmw_return_loaned_message_from_subscription(raw, loan) == RMW_RET_OK);
    }
    sub->clear_on_new_message_callback();
    sub.reset();

    // Exhaust one connection's three credits at depth one. The other
    // writer must still progress, and returning a single loan must admit
    // the newest waiting sample without a subsequent publication.
    admitted = 0;
    sub = node.create_subscription<Msg>("credits", 1, [](const Msg &) {});
    raw = rcl_subscription_get_rmw_handle(sub->get_subscription_handle().get());
    sub->set_on_new_message_callback([&](size_t n) { admitted += n; });
    auto slow = node.create_publisher<Msg>("credits", 1);
    auto fast = node.create_publisher<Msg>("credits", 1);
    wait(
      [&] { return slow->get_subscription_count() == 1 && fast->get_subscription_count() == 1; });
    auto send = [](auto & writer, int i) {
      auto loan = writer->borrow_loaned_message();
      loan.get().data = std::to_string(i);
      writer->publish(std::move(loan));
    };
    auto expect = [&](size_t n, int i) {
      wait([&] { return admitted >= n; });
      auto loan = take();
      require(admitted == n && loan && static_cast<Msg *>(loan)->data == std::to_string(i));
      return loan;
    };
    auto give_back = [&](void * loan) {
      require(rmw_return_loaned_message_from_subscription(raw, loan) == RMW_RET_OK);
    };
    loans.clear();
    for (int i = 1; i <= 3; ++i) {
      send(slow, i);
      loans.push_back(expect(i, i));
    }
    for (int i = 4; i <= 10; ++i) send(slow, i);
    send(fast, 11);
    give_back(expect(4, 11));
    give_back(loans[1]);
    give_back(expect(5, 10));
    give_back(loans[0]);
    give_back(loans[2]);
    sub->clear_on_new_message_callback();
    sub.reset();
  }
  rclcpp::shutdown();
}
