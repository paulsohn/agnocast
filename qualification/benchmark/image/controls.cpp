#include <rclcpp/executors/events_cbg_executor/events_cbg_executor.hpp>
#include <sched.h>
#include <unistd.h>
#include <rclcpp/rclcpp.hpp>
#ifdef NATIVE
#include <agnocast/node/agnocast_node.hpp>
#include <agnocast/node/agnocast_only_callback_isolated_executor.hpp>
#else
#include <callback_isolated_executor/callback_isolated_executor.hpp>
#endif
#include <fstream>
#include <filesystem>
#include <thread>
#include <array>
#include <algorithm>
#include <iostream>
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
const int frames = std::getenv("SHORT") ? 12 : 60;
void require(bool ok) {
  if (!ok) throw std::runtime_error("payload, order or readiness check failed");
}
#ifdef TYPE_scalar
#include <std_msgs/msg/int64.hpp>
using T = std_msgs::msg::Int64;
void fill(T & m, int i, int) { m.data = i; }
void verify(const T & m, int i, int) { require(m.data == i); }
#elif defined(TYPE_twist)
#include <geometry_msgs/msg/twist.hpp>
using T = geometry_msgs::msg::Twist;
void fill(T & m, int i, int) { m.linear.x=i; m.angular.z=-i; }
void verify(const T & m, int i, int) { require(m.linear.x==i && m.angular.z==-i); }
#elif defined(TYPE_imu)
#include <sensor_msgs/msg/imu.hpp>
using T = sensor_msgs::msg::Imu;
void fill(T & m, int i, int) {
  m.header.stamp.sec=i; m.header.frame_id="base_link"; m.linear_acceleration.x=i;
}
void verify(const T & m, int i, int) {
  require(m.header.stamp.sec==i && m.header.frame_id=="base_link" && m.linear_acceleration.x==i);
}
#elif defined(TYPE_path)
#include <nav_msgs/msg/path.hpp>
using T = nav_msgs::msg::Path;
void fill(T & m, int i, int size) {
  m.header.stamp.sec=i;
  m.poses.resize(size);
  for (int k=0;k<size;++k) {
    m.poses[k].header.frame_id.assign(80,'A'+i%26);
    m.poses[k].pose.position.x=i*size+k;
  }
}
void verify(const T & m, int i, int size) {
  require(m.header.stamp.sec==i && int(m.poses.size())==size);
  std::string label(80,'A'+i%26);
  for (int k=0;k<size;++k)
    require(m.poses[k].pose.position.x==i*size+k && m.poses[k].header.frame_id==label);
}
#else
#include <sensor_msgs/msg/image.hpp>
#include <agnocast_buffer/agnocast_buffer.hpp>
#include <agnocast_buffer/reserve.hpp>
using T = sensor_msgs::msg::Image;
const bool hint=std::getenv("HINT");
const bool ordinary=std::getenv("ORDINARY");
void fill(T & m, int i, int size) {
  m.header.stamp.sec=i; m.width=m.step=std::min(size,4096); m.height=size/m.width;
  m.encoding="mono8"; if(hint) require(agnocast_buffer::try_reserve(m.data,size)); m.data.resize(size);
  std::fill(m.data.begin(),m.data.end(),i);
}
void verify(const T & m, int i, int size) {
  require(m.header.stamp.sec==i && m.step*m.height==size);
  if(std::getenv("PAYLOAD_VIEW")){
    auto bytes=agnocast_buffer::try_share(m.data);
    require(bytes && int(bytes->size())==size);
    require(std::all_of(bytes->begin(),bytes->end(),[i](auto x){return x==i;}));
    return;
  }
#ifdef NATIVE
  // A native IPC sample contains the publisher's Buffer implementation.
  // Use the known CPU storage, as in the native Universe edge adapter.
  const auto & bytes=static_cast<const std::vector<uint8_t> &>(m.data);
  require(int(bytes.size())==size);
  require(std::all_of(bytes.begin(),bytes.end(),[i](auto x){return x==i;}));
#else
  require(int(m.data.size())==size);
  require(std::all_of(m.data.begin(),m.data.end(),[i](auto x){return x==i;}));
#endif
}
#endif
uintptr_t storage(const T & m) {
#ifdef TYPE_image
#ifndef NATIVE
  if(auto bytes=agnocast_buffer::try_share(m.data))
    return reinterpret_cast<uintptr_t>(bytes->data());
#endif
  return reinterpret_cast<uintptr_t>(m.data.data());
#elif defined(TYPE_path)
  return reinterpret_cast<uintptr_t>(m.poses.data());
#else
  return reinterpret_cast<uintptr_t>(&m);
#endif
}
struct Sample {
  int64_t arrival{}, start{}, publish{};
  int tid{},cpu{};
  uintptr_t input{}, output{}, data_in{}, data_out{};
};
int64_t now() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
}
int main(int argc,char **argv) try {
  require(argc==6);
  int stage=std::stoi(argv[1]), hops=std::stoi(argv[2]), size=std::stoi(argv[3]), hz=std::stoi(argv[4]);
  auto name="bench_"+std::to_string(stage);
  auto topic=[](int j){return "/payload_"+std::to_string(j);};
  const auto qos=rclcpp::QoS(4);
#ifdef NATIVE
  agnocast::init(argc,argv);
  using Pub=agnocast::Publisher<T>;
  using Ptr=agnocast::ipc_shared_ptr<const T>;
  auto node=std::make_shared<agnocast::Node>(name);
  std::shared_ptr<Pub> pub;
  if(stage<hops) pub=std::make_shared<Pub>(node.get(),topic(stage),qos,agnocast::PublisherOptions{},agnocast::PublisherRole::AgnocastOnly);
#else
  rclcpp::init(argc,argv);
  require(std::string(rmw_get_implementation_identifier())==argv[5]);
  auto node=std::make_shared<rclcpp::Node>(name);
  using Ptr=T::ConstSharedPtr;
  std::shared_ptr<rclcpp::Publisher<T>> pub;
  if(stage<hops) {
    pub=node->create_publisher<T>(topic(stage),qos);
    require(pub->can_loan_messages()==(std::string(argv[5])=="rmw_agnocast"));
  }
#endif
  std::vector<Sample> results(frames);
  auto send=[&](int i,const T * incoming){
    auto & row=results[i];
    row.start=now();
    if(ordinary){ T value; fill(value,i,size); row.output=reinterpret_cast<uintptr_t>(&value); row.data_out=storage(value); row.publish=now(); pub->publish(value); return; }
    auto loan=pub->borrow_loaned_message();
#ifdef NATIVE
    auto & value=*loan.get();
#else
    auto & value=loan.get();
#endif
    if(incoming) value=*incoming;
    else fill(value,i,size);
    row.output=reinterpret_cast<uintptr_t>(&value);
    row.data_out=storage(value);
    row.publish=now();
    pub->publish(std::move(loan));
  };
  auto wait=[&](auto predicate){
    auto until=Clock::now()+12s;
    while(!predicate()) {
      require(Clock::now()<until);
      std::this_thread::sleep_for(10ms);
    }
  };
  if(pub) wait([&]{return pub->get_subscription_count()==1 && std::filesystem::exists("ready"+std::to_string(stage+1));});
  if(!stage) {
    auto start=Clock::now()+100ms;
    for(int i=0;i<frames;++i) {
      std::this_thread::sleep_until(start+i*(1000ms/hz));
      send(i,nullptr);
    }
  } else {
#ifdef NATIVE
    agnocast::AgnocastOnlyCallbackIsolatedExecutor exec;
#else
    std::unique_ptr<rclcpp::Executor> executor;
    if (std::getenv("EVENTS")) executor = std::make_unique<rclcpp::executors::EventsCBGExecutor>(rclcpp::ExecutorOptions{}, 1);
    else executor = std::make_unique<CallbackIsolatedExecutor>();
    auto & exec = *executor;
#endif
    int count=0;
    Ptr previous{};
    auto callback=[&](Ptr msg){
      auto entered=now();
      require(count<frames);
      auto & row=results[count];
      row.arrival=entered;
      row.tid=gettid(); row.cpu=sched_getcpu();
      row.input=reinterpret_cast<uintptr_t>(&*msg);
      row.data_in=storage(*msg);
      verify(*msg,count,size);
      if(pub) send(count,&*msg);
      if(count) verify(*previous,count-1,size);
      previous=std::move(msg);
      if(++count==frames) {
        if(pub) wait([&]{return std::filesystem::exists("released"+std::to_string(stage+1));});
#ifdef NATIVE
        exec.cancel();
#else
        rclcpp::shutdown();
#endif
      }
    };
#ifdef NATIVE
    auto sub=std::make_shared<agnocast::Subscription<T>>(node.get(),topic(stage-1),qos,callback,agnocast::SubscriptionOptions{},agnocast::SubscriptionRole::AgnocastOnly);
#else
    rclcpp::SubscriptionOptions options;
#ifdef TYPE_image
    if(std::getenv("PAYLOAD_VIEW")) options.acceptable_buffer_backends=agnocast_buffer::backend;
#endif
    auto sub=node->create_subscription<T>(topic(stage-1),qos,callback,options);
#endif
    exec.add_node(node);
    std::ofstream("ready"+std::to_string(stage)).close();
    exec.spin();
    require(count==frames);
    verify(*previous,frames-1,size);
    previous.reset();
  }
  std::ofstream out(name);
  for(auto & x:results) out<<x.arrival<<' '<<x.start<<' '<<x.publish<<' '<<x.input<<' '<<x.output<<' '<<x.data_in<<' '<<x.data_out<<' '<<x.tid<<' '<<x.cpu<<'\n';
  out.close();
  require(out.good());
  if(stage<hops) wait([&]{return std::filesystem::exists("released"+std::to_string(stage+1));});
  std::ofstream("released"+std::to_string(stage)).close();
#ifdef NATIVE
  agnocast::shutdown();
#else
  if(rclcpp::ok()) rclcpp::shutdown();
#endif
} catch(const std::exception & e) {
  std::cerr<<e.what()<<std::endl;
  return 1;
}
