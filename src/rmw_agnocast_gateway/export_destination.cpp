/// Publish framed serialized messages using the network RMW selected by the supervisor.
#include <rclcpp/rclcpp.hpp>

#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <thread>

using namespace std::chrono_literals;

/// Return false only for an orderly close between complete frames.
bool read_exact(void * output, size_t remaining, bool allow_boundary_eof = false)
{
  auto * bytes = static_cast<uint8_t *>(output);
  while (remaining) {
    const auto n = recv(STDIN_FILENO, bytes, remaining, 0);
    if (n < 0 && errno == EINTR) continue;
    if (n == 0 && bytes == output && allow_boundary_eof) return false;
    if (n <= 0) throw std::runtime_error("source disconnected during frame read");
    bytes += n;
    remaining -= n;
  }
  return true;
}

/// Run one network publisher and report changes in subscriber demand to the source.
int run(int argc, char ** argv)
{
  if (argc != 6) return 2;
  const std::string type = argv[1], topic = argv[2];
  const bool lazy = std::string(argv[5]) == "lazy";
  rclcpp::init(0, nullptr);
  auto node =
    std::make_shared<rclcpp::Node>("rmw_agnocast_gateway_destination_" + std::to_string(getpid()));
  rclcpp::QoS qos(std::stoul(argv[3]));
  if (std::string(argv[4]) == "best_effort") qos.best_effort();
  auto pub = node->create_generic_publisher(topic, type, qos);
  std::optional<bool> matched;
  std::chrono::steady_clock::time_point last_demand;
  rclcpp::executors::SingleThreadedExecutor executor;
  std::atomic<bool> finished{false};
  auto demand = [&]() {
    // EOF can race with the supervisor's SIGINT. Only the executor handles shutdown.
    if (finished.load()) {
      executor.cancel();
      return;
    }
    if (!lazy) return;
    const auto now = std::chrono::steady_clock::now();
    const bool active = pub->get_subscription_count() > 0;
    if (active)
      last_demand = now;
    else if (matched.value_or(false) && now - last_demand < 250ms)
      return;
    if (matched == active) return;
    const char value = active ? '1' : '0';
    if (send(0, &value, 1, MSG_NOSIGNAL) != 1) {
      executor.cancel();
      return;
    }
    matched = active;
    std::cout << "destination demand=" << value << " topic=" << topic << std::endl;
  };
  auto timer = node->create_wall_timer(50ms, demand);
  executor.add_node(node);
  const char * fd = std::getenv("RMW_AGNOCAST_ENDPOINT_READY_FD");
  if (!fd) throw std::runtime_error("missing gateway readiness descriptor");
  int ready = std::stoi(fd);
  if (write(ready, "+", 1) != 1) return 2;
  close(ready);
  std::cout << "ready role=destination rmw=" << rmw_get_implementation_identifier()
            << " type=" << type << " pid=" << getpid() << std::endl;
  const auto started = std::clock();
  size_t count = 0, bytes_sent = 0;
  bool failed = false;
  std::thread receiver([&]() {
    try {
      rclcpp::SerializedMessage data;
      while (rclcpp::ok()) {
        uint32_t header;
        if (!read_exact(&header, sizeof(header), true)) break;
        const size_t size = ntohl(header);
        if (!size || size > 64U * 1024 * 1024)
          throw std::runtime_error("invalid gateway frame length");
        if (data.capacity() < size) data.reserve(size);
        auto & bytes = data.get_rcl_serialized_message();
        read_exact(bytes.buffer, size);
        bytes.buffer_length = size;
        pub->publish(data);
        ++count;
        bytes_sent += size;
      }
    } catch (const std::exception & e) {
      if (rclcpp::ok()) {
        std::cerr << e.what() << std::endl;
        failed = true;
      }
    }
    finished.store(true);
  });
  try {
    executor.spin();
  } catch (...) {
    shutdown(STDIN_FILENO, SHUT_RDWR);
    receiver.join();
    throw;
  }
  shutdown(STDIN_FILENO, SHUT_RDWR);
  receiver.join();
  std::cout << "stats role=destination samples=" << count << " bytes=" << bytes_sent
            << " cpu_s=" << double(std::clock() - started) / CLOCKS_PER_SEC << std::endl;
  return failed ? 1 : 0;
}

int main(int argc, char ** argv)
{
  try {
    return run(argc, argv);
  } catch (const std::exception & error) {
    std::cerr << error.what() << std::endl;
    return 1;
  }
}
