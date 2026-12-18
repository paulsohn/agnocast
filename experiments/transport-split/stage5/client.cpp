#include "agnocast/agnocast.hpp"
#include "agnocast_sample_interfaces/srv/sum_int_array.hpp"
#include <rclcpp/rclcpp.hpp>
#include <chrono>
#include <iostream>
#include <thread>
using namespace std::chrono_literals;
using Sum = agnocast_sample_interfaces::srv::SumIntArray;
using Clock = std::chrono::steady_clock;

template<class Client, class Borrow>
void measure(Client client, Borrow borrow) {
  if (!client->wait_for_service(12s)) throw std::runtime_error("discovery");
  auto next = Clock::now() + 250ms;
  for (int i=0; i<220; ++i) {
    std::this_thread::sleep_until(next);
    next += 10ms;
    auto req=borrow();
    req->data.assign(100,i);
    auto start=Clock::now();
    auto future=client->async_send_request(std::move(req));
    if (future.wait_for(2s)!=std::future_status::ready) throw std::runtime_error("timeout");
    auto response=future.get();
    auto elapsed=Clock::now()-start;
    if(response->sum!=100*i) throw std::runtime_error("sum");
    std::cout << "rtt," << i << "," << std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count() << "\n";
  }
}
int main(int argc,char **argv) {
  rclcpp::init(argc,argv);
  auto node = rclcpp::Node::make_shared("rtt_client");
  if (std::getenv("BRIDGED")) {
    auto client=node->create_client<Sum>("sum_int_array");
    std::thread spin([&]{rclcpp::spin(node);});
    measure(client,[]{return std::make_shared<Sum::Request>();});
    rclcpp::shutdown();
    spin.join();
  } else {
    auto group=node->create_callback_group(rclcpp::CallbackGroupType::MutuallyExclusive);
    auto client=agnocast::create_client<Sum>(node.get(),"sum_int_array",rclcpp::ServicesQoS(),group);
    agnocast::CallbackIsolatedAgnocastExecutor exec;
    exec.add_node(node);
    std::thread spin([&]{exec.spin();});
    measure(client,[&]{return client->borrow_loaned_request();});
    rclcpp::shutdown();
    spin.join();
  }
}
