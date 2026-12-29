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
using Clock = std::chrono::system_clock;
const int frames = std::getenv("SHORT") ? 12 : 60;
void require(bool ok) {
  if (!ok) throw std::runtime_error("payload, order or readiness check failed");
}
#ifdef TYPE_path
#include <nav_msgs/msg/path.hpp>
using T = nav_msgs::msg::Path;
const int label_bytes = std::getenv("EMPTY_LABELS") ? 0 : (std::getenv("SHORT_LABELS") ? 9 : 80);
void fill(T & m, int i, int size) {
  m.header.stamp.sec=i;
  m.poses.resize(size);
  for (int k=0;k<size;++k) {
    m.poses[k].header.frame_id.assign(label_bytes,'A'+i%26);
    m.poses[k].pose.position.x=i*size+k;
  }
}
void verify(const T & m, int i, int size) {
  if(std::getenv("ADVERSARIAL")){
    if(i%8==3 || i%8==6){require(m.header.stamp.sec==i && m.poses.empty());return;}
    if(i%8==7){
      require(m.poses.size()==1 && m.header.stamp.sec==i &&
        m.poses.front().pose.position.x==i*size &&
        m.poses.front().header.frame_id==std::string(label_bytes,'A'+i%26));
      return;
    }
  }
  require(m.header.stamp.sec==i && int(m.poses.size())==size);
  std::string label(label_bytes,'A'+i%26);
  for (int k=0;k<size;++k)
    require(m.poses[k].pose.position.x==i*size+k && m.poses[k].header.frame_id==label);
}

uintptr_t storage(const T & m){return reinterpret_cast<uintptr_t>(m.poses.data());}
#else
#ifdef TYPE_lane
#include <autoware_internal_planning_msgs/msg/path_with_lane_id.hpp>
using T=autoware_internal_planning_msgs::msg::PathWithLaneId;
#else
#include <autoware_planning_msgs/msg/trajectory.hpp>
using T=autoware_planning_msgs::msg::Trajectory;
#endif

void fill(T & m,int i,int n){
  m.header.stamp.sec=i;
  m.header.frame_id="map";
  m.points.resize(n);
#ifdef TYPE_lane
  m.left_bound.resize(n);
  m.right_bound.resize(n);
#endif
  for(int k=0;k<n;++k){
#ifdef TYPE_lane
    auto & pt=m.points[k].point;
    auto & ids=m.points[k].lane_ids;
    ids.push_back(i+k);
    if(k%5==0) ids.push_back(i+k+1);
    m.left_bound[k].y=i+k;
    m.right_bound[k].y=-i-k;
#else
    auto & pt=m.points[k];
#endif
    pt.pose.position.x=i*n+k;
    pt.longitudinal_velocity_mps=k;
  }
}
void verify(const T & m,int i,int n){
  require(m.header.frame_id=="map" && m.header.stamp.sec==i && int(m.points.size())==n);
#ifdef TYPE_lane
  require(int(m.left_bound.size())==n && int(m.right_bound.size())==n);
#endif
  for(int k=0;k<n;++k){
#ifdef TYPE_lane
    auto & pt=m.points[k].point;
    auto & ids=m.points[k].lane_ids;
    require(ids.size()==1+(k%5==0) && ids[0]==i+k && ids.back()==i+k+(k%5==0));
    require(m.left_bound[k].y==i+k && m.right_bound[k].y==-i-k);
#else
    auto & pt=m.points[k];
#endif
    require(pt.pose.position.x==i*n+k && pt.longitudinal_velocity_mps==k);
  }
}
uintptr_t storage(const T & m){return reinterpret_cast<uintptr_t>(m.points.data());}

#endif
#ifndef NATIVE
#include <agnocast/ipc_utils.hpp>
#endif
#include <future>
const bool audit=std::getenv("AUDIT")!=nullptr;
const bool fault=std::getenv("ADVERSARIAL")!=nullptr;
using Addresses=std::vector<uintptr_t>;
void snapshot(const T & m, Addresses & row) {
  auto add=[&](const void * p){row.push_back(reinterpret_cast<uintptr_t>(p));};
  add(&m);
  add(m.header.frame_id.data());
#ifdef TYPE_path
  add(m.poses.data());
  for (auto & pose : m.poses) add(pose.header.frame_id.data());
#else
  add(m.points.data());
#ifdef TYPE_lane
  add(m.left_bound.data());
  add(m.right_bound.data());
  for (auto & point : m.points) add(point.lane_ids.data());
#endif
#endif
}
struct Sample {
  int64_t sent{}, admitted{}, arrival{}, start{}, publish{};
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
  std::vector<Addresses> addresses(frames);
  if (audit) for (auto & a:addresses) a.reserve(size+8);
#ifndef NATIVE
  auto unrelated=[]{
    auto s=std::make_unique<char[]>(32768);
    return agnocast::is_in_local_mempool(s.get(),32768);
  };
  if(pub && fault) {
    require(!unrelated());
    try { auto abandoned=pub->borrow_loaned_message(); throw 1; } catch(int) {}
    require(!unrelated());
    {
      auto first=pub->borrow_loaned_message();
      auto second=pub->borrow_loaned_message();
      bool before=unrelated();
      std::thread cancel([loan=std::move(first),&unrelated]() mutable {
        require(!unrelated());
        {auto other=std::move(loan);}
        require(!unrelated());
      });
      cancel.join();
      require(before==unrelated());
      std::cerr<<"unrelated_shared="<<before<<"\n";
    }
    require(!unrelated());
    // Transfer a borrowed root after its origin thread has terminated.
    {
      auto future=std::async(std::launch::async,[&]{return pub->borrow_loaned_message();});
      auto loan=future.get();
      require(!unrelated());
    }
    require(!unrelated());
  }
#endif
  auto send=[&](int i,const T * incoming){
    auto & row=results[i];
    row.start=now();
#if defined(TYPE_path) && !defined(NATIVE)
    const int which=fault ? i%8 : 0;
    T external;
    if (which==1 || which==2) fill(external,i,size);
    if (which==3) external.poses.reserve(size);
#endif
    auto loan=pub->borrow_loaned_message();
#ifdef NATIVE
    auto & value=*loan.get();
#else
    auto & value=loan.get();
#endif
#if defined(TYPE_path) && !defined(NATIVE)
    if (which==1) value=std::move(external);
    else if (which==2) {
      fill(value,i,size);
      value.poses.back().header.frame_id=std::move(external.poses.back().header.frame_id);
    } else if (which==3) {
      value.header.stamp.sec=i;
      value.poses=std::move(external.poses);
      require(value.poses.capacity()>=size);
    } else if (which==4) {
      std::thread worker([&]{fill(value,i,size);});
      worker.join();
    } else if (which==6) {
      fill(value,i,size);
      value.poses.clear();
    } else if (which==7) {
      fill(value,i,size);
      value.poses.resize(1);
    } else
#endif
    if(incoming) value=*incoming;
    else fill(value,i,size);
    if(audit) snapshot(value,addresses[i]);
    row.output=reinterpret_cast<uintptr_t>(&value);
    row.data_out=storage(value);
    row.publish=now();
#if defined(TYPE_path) && !defined(NATIVE)
    if(which==5) {
      std::thread worker([&]{pub->publish(std::move(loan));});
      worker.join();
    } else
#endif
    pub->publish(std::move(loan));
#ifndef NATIVE
    if (fault) require(!unrelated());
#endif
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
#ifdef NATIVE
    auto callback=[&](Ptr msg){
#else
    auto callback=[&](Ptr msg, const rclcpp::MessageInfo & info){
#endif
      auto entered=now();
      require(count<frames);
      auto & row=results[count];
      row.arrival=entered;
#ifndef NATIVE
      row.sent=info.get_rmw_message_info().source_timestamp;
      row.admitted=info.get_rmw_message_info().received_timestamp;
#endif
      row.tid=gettid(); row.cpu=sched_getcpu();
      row.input=reinterpret_cast<uintptr_t>(&*msg);
      row.data_in=storage(*msg);
      if(audit) snapshot(*msg,addresses[count]);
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
  if(audit){
    std::ofstream ids(name+".ids");
    for (const auto & a:addresses) {
      for(auto address:a) ids<<address<<" ";
      ids<<"\n";
    }
  }
  std::ofstream out(name);
  for(auto & x:results) out<<x.arrival<<' '<<x.start<<' '<<x.publish<<' '<<x.input<<' '<<x.output<<' '<<x.data_in<<' '<<x.data_out<<' '<<x.tid<<' '<<x.cpu<<' '<<x.sent<<' '<<x.admitted<<'\n';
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
