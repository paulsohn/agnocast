// SPDX-License-Identifier: Apache-2.0
#include <agnocast/agnocast.hpp>
#include <rclcpp/rclcpp.hpp>

#include <autoware_perception_msgs/msg/detected_objects.hpp>
#include <nav_msgs/msg/path.hpp>
#include <std_msgs/msg/int32.hpp>
#include <std_msgs/msg/string.hpp>
#include <std_msgs/msg/u_int32_multi_array.hpp>

#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using Path = nav_msgs::msg::Path;
using namespace std::chrono_literals;
constexpr const char * topic = "/check_path_allocation";
constexpr int rounds = 20;

void check(bool condition, const char * reason)
{
  if (!condition) throw std::runtime_error(reason);
}

// Only inspect the mapping of the supplied message field. Never read a
// publisher-private payload in the receiver.
std::string storage(const void * pointer)
{
  const auto address = reinterpret_cast<uintptr_t>(pointer);
  std::ifstream maps("/proc/self/maps");
  check(maps.good(), "maps unavailable");
  std::string line;
  while (std::getline(maps, line)) {
    unsigned long begin, end;
    char perms[5]{};
    if (
      std::sscanf(line.c_str(), "%lx-%lx %4s", &begin, &end, perms) != 3 || address < begin ||
      address >= end)
      continue;
    if (perms[0] == 'r' && perms[3] == 's' && line.find("/dev/shm/agnocast@") != std::string::npos)
      return "shared";
    return perms[3] == 'p' ? "private" : "other";
  }
  check(maps.eof(), "maps read failed");
  return "unmapped";
}

void send(rclcpp::Node & node)
{
  auto pub = agnocast::create_publisher<Path>(&node, topic, 2);
  while (!pub->get_subscription_count()) std::this_thread::sleep_for(10ms);
  for (int i = 0; i < rounds * 3; ++i) {
    Path before;
    before.poses.resize(12);
    before.poses.front().pose.position.x = 42.0;
    const auto * original = before.poses.data();
    check(storage(original) == "private", "pre-loan allocation was shared");
    auto loan = pub->borrow_loaned_message();
    loan->header.stamp.sec = i;
    switch (i % 3) {
      case 0:
        loan->poses = std::move(before.poses);
        check(loan->poses.data() == original, "move did not transfer allocation");
        break;
      case 1:
        loan->poses = before.poses;
        break;
      case 2:
        loan->poses.resize(12);
        loan->poses.front().pose.position.x = 42.0;
        break;
    }
    check(storage(loan->poses.data()) == (i % 3 ? "shared" : "private"), "storage");
    if (i % 3 == 0 && std::getenv("EXPECT_REJECTION")) {
      try {
        pub->publish(std::move(loan));
        throw std::runtime_error("failed to reject moved vector");
      } catch (const std::invalid_argument & error) {
        check(std::string(error.what()).find("Path.poses") != std::string::npos, "wrong field");
      }
      check(loan && loan->poses.data() == original, "loan was consumed");
      // Replace the allocation. Assigning in place could reuse its private capacity.
      decltype(loan->poses) shared(loan->poses);
      loan->poses.swap(shared);
      check(storage(loan->poses.data()) == "shared", "repair failed");
    }
    pub->publish(std::move(loan));
    char ack;
    check(read(STDIN_FILENO, &ack, 1) == 1 && ack == '+', "reader stopped");
  }
}

void receive(rclcpp::Node & node, int fd)
{
  auto sub = agnocast::create_take_subscription<Path>(&node, topic, 2);
  for (int i = 0; i < rounds * 3;) {
    auto msg = sub->take();
    if (!msg) {
      std::this_thread::sleep_for(1ms);
      continue;
    }
    check(msg->header.stamp.sec == i, "out of order");
    const auto where = storage(msg->poses.data());
    const char * mode[] = {"move", "copy", "direct"};
    std::cerr << mode[i % 3] << " " << where << std::endl;
    if (where == "shared") {
      check(msg->poses.size() == 12 && msg->poses.front().pose.position.x == 42.0, "value");
    }
    check(write(fd, "+", 1) == 1, "ack failed");
    ++i;
  }
}

using Objects = autoware_perception_msgs::msg::DetectedObjects;

void reject_mixed(rclcpp::Node & node)
{
  auto objects = agnocast::create_publisher<Objects>(&node, "/mixed", 2);
  auto reader = agnocast::create_take_subscription<Objects>(&node, "/mixed", 2);
  for (int i = 0; i < 100; ++i) {
    Objects before;
    before.objects.resize(1);
    auto & points = before.objects.front().shape.footprint.points;
    points.resize(4);
    const auto * original = points.data();
    auto loan = objects->borrow_loaned_message();
    loan->objects.resize(3);
    auto & last = loan->objects.back();
    last.classification.resize(1);
    last.shape.footprint.points = std::move(points);
    check(last.shape.footprint.points.data() == original, "lost private storage");
    auto alias = loan;
    try {
      objects->publish(std::move(loan));
      throw std::runtime_error("accepted private footprint");
    } catch (const std::invalid_argument & error) {
      const std::string text(error.what());
      check(
        text.find("/mixed") != std::string::npos &&
          text.find("objects[].shape.footprint.points") != std::string::npos,
        "diagnostic");
      if (!i) std::cerr << text << '\n';
    }
    check(loan && alias && !reader->take(), "unexpected ownership or delivery");
    loan.reset();
    check(agnocast::agnocast_get_borrowed_publisher_num() == 1, "lost alias");
    alias.reset();
    check(!agnocast::agnocast_get_borrowed_publisher_num(), "leaked loan");
  }
  auto paths = agnocast::create_publisher<Path>(&node, "/strings", 2);
  for (int i = 0; i < 100; ++i) {
    std::string before(80, 'p');
    auto loan = paths->borrow_loaned_message();
    loan->poses.resize(10);
    loan->poses.back().header.frame_id = std::move(before);
    try {
      paths->publish(std::move(loan));
      throw std::runtime_error("accepted private string");
    } catch (const std::invalid_argument & error) {
      check(
        std::string(error.what()).find("poses[].header.frame_id") != std::string::npos,
        "wrong string field");
      if (!i) std::cerr << error.what() << '\n';
    }
    loan.reset();
    check(!agnocast::agnocast_get_borrowed_publisher_num(), "leaked string loan");
  }
  std::cerr << "200 nested rejections passed\n";
}

// Use pipes only to order the two processes. Transfers use the native subscription.
// Both the signal and the acknowledgment are outside the publisher timers.
struct Peer
{
  int signal_fd = -1;
  int ack_fd = -1;
  bool receiver = false;
};
using Clock = std::chrono::steady_clock;
template <class T, class Fill>
void measure(Peer peer, rclcpp::Node & node, const std::string & name, Fill fill)
{
  const auto channel = "/measure_" + name;
  constexpr int warm = 150, samples = 1500;
  if (peer.receiver) {
    auto remote = agnocast::create_take_subscription<T>(&node, channel, 2);
    for (int i = -warm; i < samples; ++i) {
      char ready;
      check(read(peer.signal_fd, &ready, 1) == 1, "publisher disconnected");
      auto received = remote->take();
      check(received.get() != nullptr, "missing remote message");
      auto address = reinterpret_cast<uintptr_t>(received.get());
      received.reset();
      check(write(peer.ack_fd, &address, sizeof(address)) == sizeof(address), "ack failed");
    }
    return;
  }
  auto pub = agnocast::create_publisher<T>(&node, channel, 2);
  auto sub = peer.ack_fd < 0 ? agnocast::create_take_subscription<T>(&node, channel, 2) : nullptr;
  while (!pub->get_subscription_count()) std::this_thread::sleep_for(1ms);
  std::vector<int64_t> publish(samples), total(samples);
  for (int i = -warm; i < samples; ++i) {
    const auto start = Clock::now();
    auto loan = pub->borrow_loaned_message();
    fill(*loan);
    const auto * expected = loan.get();
    const auto ready = Clock::now();
    pub->publish(std::move(loan));
    const auto end = Clock::now();
    if (sub) {
      auto received = sub->take();
      check(received && received.get() == expected, "missing or wrong delivery");
    } else {
      uintptr_t address;
      check(write(peer.signal_fd, "+", 1) == 1, "reader disconnected");
      check(
        read(peer.ack_fd, &address, sizeof(address)) == sizeof(address), "missing acknowledgment");
      check(address == reinterpret_cast<uintptr_t>(expected), "wrong remote delivery");
    }
    if (i >= 0) {
      publish[i] = std::chrono::duration_cast<std::chrono::nanoseconds>(end - ready).count();
      total[i] = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
    }
  }
  std::sort(publish.begin(), publish.end());
  std::sort(total.begin(), total.end());
  std::cout << "result," << name << "," << publish[samples / 2] << ","
            << publish[samples * 95 / 100] << "," << total[samples / 2] << ","
            << total[samples * 95 / 100] << std::endl;
}

void benchmark(rclcpp::Node & node, Peer peer = {})
{
  measure<std_msgs::msg::Int32>(peer, node, "fixed", [](auto & m) { m.data = 7; });
  measure<std_msgs::msg::String>(peer, node, "string80", [](auto & m) { m.data.assign(80, 'a'); });
  measure<std_msgs::msg::UInt32MultiArray>(
    peer, node, "flat64k", [](auto & m) { m.data.resize(16384); });
  for (auto n : {0, 10, 128, 512}) {
    measure<Path>(peer, node, "path" + std::to_string(n), [n](auto & m) {
      m.header.frame_id = "map";
      m.poses.resize(n);
      for (auto & p : m.poses) p.header.frame_id = "map";
    });
  }
  measure<Path>(peer, node, "path128long", [](auto & m) {
    m.poses.resize(128);
    for (auto & p : m.poses) p.header.frame_id.assign(80, 'x');
  });
  for (auto n : {10, 100}) {
    for (auto points : {0, 4}) {
      measure<Objects>(
        peer, node, "detected" + std::to_string(n) + "p" + std::to_string(points),
        [n, points](auto & m) {
          m.objects.resize(n);
          for (auto & o : m.objects) {
            o.classification.resize(2);
            o.shape.footprint.points.resize(points);
          }
        });
    }
  }
}

int main(int argc, char ** argv)
{
  check(argc >= 2, "specify writer or reader");
  const std::string role = argv[1];
  rclcpp::init(argc, argv);
  {
    rclcpp::Node node("loan_check_" + role);
    if (role == "writer")
      send(node);
    else if (role == "mixed")
      reject_mixed(node);
    else if (role == "bench")
      benchmark(node);
    else if ((role == "source" || role == "sink") && argc == 4)
      benchmark(node, {std::stoi(argv[2]), std::stoi(argv[3]), role == "sink"});
    else if (role == "reader" && argc == 3)
      receive(node, std::stoi(argv[2]));
    else
      throw std::runtime_error("invalid role");
  }
  rclcpp::shutdown();
}
