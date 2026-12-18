#include <agnocast/agnocast.hpp>
#include <std_msgs/msg/u_int64_multi_array.hpp>
#include <rclcpp/rclcpp.hpp>
#include <chrono>
#include <fstream>
#include <filesystem>
#include <iostream>
#include <thread>
using namespace std::chrono_literals;
using Msg=std_msgs::msg::UInt64MultiArray;
using Clock=std::chrono::steady_clock;
auto now_ns(){return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();}
int main(int argc,char **argv){
  rclcpp::init(argc,argv);
  bool tx=std::getenv("SEND"), native=std::getenv("NATIVE");
  auto node=rclcpp::Node::make_shared(tx?"source":"destination");
  const size_t words=std::stoul(std::getenv("WORDS"));
  auto qos=rclcpp::QoS(10).reliable();
  if(tx){
    auto send=[&](auto pub,auto loan){
      auto next=Clock::now();
      for(uint64_t seq=0;seq<=120;){
        std::this_thread::sleep_until(next);
        next+=20ms;
        auto msg=loan();
        msg->data.assign(words,seq);
        msg->data[0]=now_ns();
        pub->publish(std::move(msg));
        if(seq || std::filesystem::exists("/tmp/rx-ready")) ++seq;
      }
      std::this_thread::sleep_for(200ms);
    };
    if(native){
      auto pub=agnocast::create_publisher<Msg>(node.get(),"/benchmark",qos);
      send(pub,[&]{return pub->borrow_loaned_message();});
    }else{
      send(node->create_publisher<Msg>("/benchmark",qos),[]{return std::make_unique<Msg>();});
    }
  }else{
    uint64_t count=0;
    auto check=[&](const Msg &msg){
      auto t=now_ns();
      if(msg.data.size()!=words)std::abort();
      auto seq=msg.data[1];
      if(!seq){std::ofstream("/tmp/rx-ready")<<"ready";return;}
      if(seq!=++count || !std::all_of(msg.data.begin()+1,msg.data.end(),[seq](auto x){return x==seq;}))std::abort();
      std::cout<<"delivery,"<<seq<<","<<t-msg.data[0]<<"\n";
      if(count==120)rclcpp::shutdown();
    };
    if(native){
      auto sub=agnocast::create_subscription<Msg>(node.get(),"/benchmark",qos,
        [&](const agnocast::ipc_shared_ptr<const Msg> &msg){check(*msg);});
      agnocast::CallbackIsolatedAgnocastExecutor executor;
      executor.add_node(node);
      executor.spin();
    }else{
      auto sub=node->create_subscription<Msg>("/benchmark",qos,[&](Msg::ConstSharedPtr msg){check(*msg);});
      rclcpp::spin(node);
    }
    if(count!=120)return 1;
  }
  if(rclcpp::ok())rclcpp::shutdown();
}
