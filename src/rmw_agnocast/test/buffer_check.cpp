#include <agnocast_buffer/agnocast_buffer.hpp>
#include <agnocast_buffer/reserve.hpp>
#include <rclcpp/rclcpp.hpp>
#include <rmw/publisher_options.h>
#include <sensor_msgs/msg/image.hpp>
#include <sensor_msgs/msg/point_cloud2.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <string_view>
#include <thread>

using namespace std::chrono_literals;

// Exercise two independent generated layouts through the same serialized route.
template<typename Message>
bool roundtrip(rclcpp::Node & node, const std::string & topic, Message message)
{
  auto sub = node.create_subscription<Message>(topic, 1, [](const Message &) {});
  auto pub = node.create_publisher<Message>(topic, 1);
  if (!pub->can_loan_messages()) return false;
  message.header.frame_id = "sensor";
  message.height = 1;
  message.width = 4096;
  message.data.resize(message.width);
  message.data[0] = 81;
  message.data[4095] = 42;
  pub->publish(message);
  message.data[0] = 0;

  Message received;
  rclcpp::MessageInfo info;
  const auto deadline = std::chrono::steady_clock::now() + 3s;
  while (!sub->take(received, info)) {
    if (std::chrono::steady_clock::now() >= deadline) return false;
    std::this_thread::sleep_for(1ms);
  }
  if (received.data.get_backend_type() != "cpu") return false;
  message.data[0] = 81;
  if (received != message) return false;

  // A recorder must see ordinary CDR, and serialized publishers must still
  // reach the typed reader after its endpoint has prepared a metadata plan.
  pub->publish(message);
  rclcpp::SerializedMessage wire;
  while (!sub->take_serialized(wire, info)) {
    if (std::chrono::steady_clock::now() >= deadline) return false;
    std::this_thread::sleep_for(1ms);
  }
  Message decoded;
  rclcpp::Serialization<Message> codec;
  codec.deserialize_message(&wire, &decoded);
  if (decoded != message) return false;
  pub->publish(wire);
  received = Message{};
  while (!sub->take(received, info)) {
    if (std::chrono::steady_clock::now() >= deadline) return false;
    std::this_thread::sleep_for(1ms);
  }
  sub.reset();
  pub.reset();
  return received.data.get_backend_type() == "cpu" && received == message;
}

// Replacing a backend can call back into this same context, even on a batch take.
bool check_reuse(rclcpp::Node & node, const std::string & topic)
{
  using Cloud = sensor_msgs::msg::PointCloud2;
  using Bytes = std::vector<uint8_t>;
  auto sub = node.create_subscription<Cloud>(topic, 2, [](const Cloud &) {});
  auto pub = node.create_publisher<Cloud>(topic, 2);
  rclcpp::GuardCondition wake;
  size_t releases = 0;
  Cloud destination;
  auto release = [&](const Bytes * data) {
    delete data;
    wake.trigger();
    ++releases;
  };
  void * slot = &destination;
  rmw_message_info_t info{};
  auto allocator = rcutils_get_default_allocator();
  rmw_message_sequence_t messages{&slot, 0, 1, &allocator};
  rmw_message_info_sequence_t infos{&info, 0, 1, &allocator};
  auto handle = rcl_subscription_get_rmw_handle(sub->get_subscription_handle().get());
  for (size_t i = 1; i <= 2; ++i) {
    destination.data = rosidl::Buffer<uint8_t>(std::make_unique<agnocast_buffer::AgnocastBufferImpl>(
      std::shared_ptr<const Bytes>(new Bytes(128), release)));
    Cloud source;
    source.data.resize(128, i);
    if (i == 1) {
      source.fields.resize(3);
      source.fields[2].name.assign(80, 'x');
    }
    pub->publish(source);
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    size_t count = 0;
    while (!count) {
      if (std::chrono::steady_clock::now() >= deadline) return false;
      if (i == 1) {
        rclcpp::MessageInfo metadata;
        count = sub->take(destination, metadata);
      } else if (rmw_take_sequence(handle, 1, &messages, &infos, &count, nullptr) != RMW_RET_OK) {
        return false;
      }
      if (!count) std::this_thread::sleep_for(1ms);
    }
    if (destination.fields != source.fields) return false;
    if (releases != i || destination.data.size() != 128 || destination.data[0] != i) return false;
  }
  return true;
}

// A reader-side retained view exposes the actual wire allocation in this process.
bool check_buffer_loans(rclcpp::Node & node, const std::string & topic)
{
  using Cloud = sensor_msgs::msg::PointCloud2;
  rclcpp::SubscriptionOptions options;
  options.acceptable_buffer_backends = agnocast_buffer::backend;
  auto sub = node.create_subscription<Cloud>(topic, 4, [](const Cloud &) {}, options);
  auto pub = node.create_publisher<Cloud>(topic, 4);
  std::shared_ptr<const std::vector<uint8_t>> retained;
  size_t previous_size = 0;
  for (const size_t size : {64, 64, 32, 128, 128, 1, 0}) {
    auto loan = pub->borrow_loaned_message();
    auto & data = loan.get().data;
    if (data.capacity() < previous_size) return false;
    const bool transfer = size && size <= data.capacity() && data.capacity() <= 2 * size;
    previous_size = size;
    data.resize(size, 42);
    auto & fields = loan.get().fields;
    fields.resize(size % 5);
    for (auto & field : fields) field.name.assign(64, 'a');
    const auto expected_fields = fields;
    auto address = reinterpret_cast<uintptr_t>(data.data());
    // The extra loan goes out of scope on a different thread without publishing.
    auto unused = pub->borrow_loaned_message();
    std::thread worker([&, unused = std::move(unused)] { pub->publish(std::move(loan)); });
    worker.join();
    Cloud received;
    rclcpp::MessageInfo info;
    const auto until = std::chrono::steady_clock::now() + 3s;
    while (!sub->take(received, info)) {
      if (std::chrono::steady_clock::now() >= until) return false;
      std::this_thread::sleep_for(1ms);
    }
    if (received.fields != expected_fields) return false;
    auto view = agnocast_buffer::try_share(received.data);
    if (!view || view->size() != size || (size && view->back() != 42)) return false;
    if (size && (reinterpret_cast<uintptr_t>(view->data()) == address) != transfer) return false;
    if (transfer) retained = view;
  }
  if (!retained || retained->back() != 42) return false;

  // Replacing a CPU buffer with a retained backend must materialize new storage.
  auto loan = pub->borrow_loaned_message();
  loan.get().data = rosidl::Buffer<uint8_t>(
    std::make_unique<agnocast_buffer::AgnocastBufferImpl>(retained));
  pub->publish(std::move(loan));
  Cloud received;
  rclcpp::MessageInfo info;
  const auto until = std::chrono::steady_clock::now() + 3s;
  while (!sub->take(received, info)) {
    if (std::chrono::steady_clock::now() >= until) return false;
    std::this_thread::sleep_for(1ms);
  }
  auto copy = agnocast_buffer::try_share(received.data);
  if (!copy || copy->data() == retained->data() || *copy != *retained) return false;

  // Two 5 MiB reservations would exceed the writer's 8 MiB budget.
  constexpr size_t large = 5 * 1024 * 1024;
  auto prime = pub->borrow_loaned_message();
  prime.get().data.resize(large);
  pub->publish(std::move(prime));
  {
    auto held = pub->borrow_loaned_message();
    auto overflow = pub->borrow_loaned_message();
    if (held.get().data.capacity() < large || overflow.get().data.capacity() != 0) return false;
  }
  if (pub->borrow_loaned_message().get().data.capacity() < large) return false;

  // Swap two equal-capacity reservations. Neither loan can donate the other's bytes.
  auto pair = node.create_publisher<Cloud>(topic + "/swap", 4);
  auto swap_sub = node.create_subscription<Cloud>(
    topic + "/swap", 4, [](const Cloud &) {}, options);
  auto seed = pair->borrow_loaned_message();
  seed.get().data.resize(64);
  pair->publish(std::move(seed));
  auto a = pair->borrow_loaned_message();
  auto b = pair->borrow_loaned_message();
  a.get().data.resize(64, 1);
  b.get().data.resize(64, 2);
  std::swap(a.get().data, b.get().data);
  const auto addr_a = reinterpret_cast<uintptr_t>(a.get().data.data());
  const auto addr_b = reinterpret_cast<uintptr_t>(b.get().data.data());
  auto other = std::async(std::launch::async, [&] { pair->publish(std::move(a)); });
  pair->publish(std::move(b));
  other.get();
  unsigned seen = 0;
  for (int i = 0; i < 3; ++i) {
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (!swap_sub->take(received, info)) {
      if (std::chrono::steady_clock::now() >= deadline) return false;
      std::this_thread::sleep_for(1ms);
    }
    auto bytes = agnocast_buffer::try_share(received.data);
    if (!bytes || bytes->size() != 64 || bytes->front() > 2) return false;
    if (i && reinterpret_cast<uintptr_t>(bytes->data()) ==
        (bytes->front() == 2 ? addr_a : addr_b)) return false;
    seen |= 1u << bytes->front();
  }
  if (seen != 7) return false;

  // The second publication exceeds the durable writer's test history budget.
  auto limited = node.create_publisher<Cloud>(
    topic + "/bounded", rclcpp::QoS(rclcpp::KeepAll()).reliable().transient_local());
  auto first = limited->borrow_loaned_message();
  first.get().data.resize(large);
  limited->publish(std::move(first));
  auto rejected = limited->borrow_loaned_message();
  if (rejected.get().data.capacity() < large ||
    !agnocast_buffer::try_reserve(rejected.get().data, large)) return false;
  rejected.get().data.resize(16);
  try {
    limited->publish(std::move(rejected));
    return false;
  } catch (const rclcpp::exceptions::RCLError & error) {
    if (std::string(error.what()).find("exhausted") == std::string::npos) throw;
  }

  // A failed hinted publish must neither defer prediction nor keep the
  // reservation charged. Either mistake prevents a second 5 MiB prediction.
  if (limited->borrow_loaned_message().get().data.capacity() < large) return false;

  // Teardown must destroy a loan that was handed out but never returned.
  auto marker = std::make_shared<const std::vector<uint8_t>>(1, 1);
  std::weak_ptr<const std::vector<uint8_t>> witness = marker;
  {
    auto outstanding = pub->borrow_loaned_message();
    outstanding.get().data = rosidl::Buffer<uint8_t>(
      std::make_unique<agnocast_buffer::AgnocastBufferImpl>(std::move(marker)));
    (void)outstanding.release();
  }
  pub.reset();
  return witness.expired();
}

// A producer address in the test metadata lets a second process verify a warm
// transfer. Only compare addresses for memory mapped by both processes.
bool check_ipc(rclcpp::Node & node, const std::string & topic, const std::string & role)
{
  using Image = sensor_msgs::msg::Image;
  auto wait = [](auto ready) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!ready()) {
      if (std::chrono::steady_clock::now() >= deadline) return false;
      std::this_thread::sleep_for(1ms);
    }
    return true;
  };
  constexpr size_t size = 512 * 1024;
  if (role == "writer") {
    auto pub = node.create_publisher<Image>(topic, 2);
    if (!wait([] { return std::filesystem::exists("ready"); })) return false;
    const auto * setting = std::getenv("ROS_DISABLE_LOANED_MESSAGES");
    const bool enabled = setting && std::string(setting) == "0";
    if (pub->can_loan_messages() != enabled) return false;
    for (int i = 1; i <= 8; ++i) {
      auto loan = pub->borrow_loaned_message();
      auto & msg = loan.get();
      msg.data.resize(size, i);
      // Exercise both inline and allocated metadata across process boundaries.
      msg.header.stamp.sec = -i;
      msg.header.stamp.nanosec = 1000u * i;
      msg.encoding = i % 2 ? "mono8" : std::string(128, 'a' + i);
      msg.height = i;
      msg.is_bigendian = i % 2;
      msg.step = 100u + i;
      if (enabled && i > 1)
        msg.header.frame_id = std::to_string(reinterpret_cast<uintptr_t>(msg.data.data()));
      pub->publish(std::move(loan));
      if (!wait([&] { return std::filesystem::exists(std::to_string(i)); })) return false;
    }
    return true;
  }
  rclcpp::SubscriptionOptions options;
  options.acceptable_buffer_backends = agnocast_buffer::backend;
  auto sub = node.create_subscription<Image>(topic, 2, [](const Image &) {}, options);
  std::ofstream("ready").put('1');
  std::shared_ptr<const std::vector<uint8_t>> saved;
  for (int i = 1; i <= 8; ++i) {
    Image msg;
    rclcpp::MessageInfo info;
    if (!wait([&] { return sub->take(msg, info); })) return false;
    auto bytes = agnocast_buffer::try_share(msg.data);
    if (!bytes || bytes->size() != size || bytes->front() != i || bytes->back() != i) return false;
    if (msg.header.stamp.sec != -i || msg.header.stamp.nanosec != 1000u * i ||
        msg.encoding != (i % 2 ? "mono8" : std::string(128, 'a' + i)) ||
        msg.height != static_cast<uint32_t>(i) || msg.is_bigendian != i % 2 ||
        msg.step != 100u + i) return false;
    if ((role == "reader" && i > 1) != !msg.header.frame_id.empty()) return false;
    if (!msg.header.frame_id.empty() &&
        std::stoull(msg.header.frame_id) != reinterpret_cast<uintptr_t>(bytes->data())) return false;
    if (i == 2) saved = bytes;
    std::ofstream(std::to_string(i)).put('1');
  }
  sub.reset();
  return wait([] { return std::filesystem::exists("writer-exited"); }) &&
         saved && saved->front() == 2 && saved->back() == 2;
}

// A missing codec must leave the endpoint usable for a later retry. A
// successful lookup at construction should serve all subsequent publications.
bool check_codec_lookup(rclcpp::Node & node, const std::string & topic, bool available)
{
  using Image = sensor_msgs::msg::Image;
  struct Dispatch
  {
    const rosidl_message_type_support_t * original;
    mutable unsigned lookups{};
    bool available;
  };
  Dispatch dispatch{rosidl_typesupport_cpp::get_message_type_support_handle<Image>(), 0, available};
  auto handle = *dispatch.original;
  handle.data = &dispatch;
  handle.func = [](const rosidl_message_type_support_t * ts, const char * id)
    -> const rosidl_message_type_support_t * {
    const auto & state = *static_cast<const Dispatch *>(ts->data);
    if (std::string_view(id) == "rosidl_typesupport_fastrtps_cpp") {
      ++state.lookups;
      if (!state.available) return nullptr;
    }
    return get_message_typesupport_handle(state.original, id);
  };
  auto * owner = rcl_node_get_rmw_handle(node.get_node_base_interface()->get_rcl_node_handle());
  auto options = rmw_get_default_publisher_options();
  auto * pub = rmw_create_publisher(owner, &handle, topic.c_str(), &rmw_qos_profile_default, &options);
  if (!pub) return false;
  Image image;
  bool ok = dispatch.lookups == 1 && !rmw_error_is_set();
  if (!available) {
    ok &= rmw_publish(pub, &image, nullptr) == RMW_RET_UNSUPPORTED;
    rmw_reset_error();
    dispatch.available = true;
  }
  ok &= rmw_publish(pub, &image, nullptr) == RMW_RET_OK;
  ok &= rmw_publish(pub, &image, nullptr) == RMW_RET_OK;
  if (available) ok &= dispatch.lookups == 1;
  return rmw_destroy_publisher(owner, pub) == RMW_RET_OK && ok;
}

// Force a C++ take and publish between the Python C writer and its two readers.
bool relay_images(rclcpp::Node & node, const std::string & topic)
{
  using Image = sensor_msgs::msg::Image;
  auto pub = node.create_publisher<Image>(topic + "/out", 5);
  auto sub = node.create_subscription<Image>(
    topic, 5, [&](const Image & image) { pub->publish(image); });
  rclcpp::executors::SingleThreadedExecutor exec;
  exec.add_node(node.get_node_base_interface());
  const auto deadline = std::chrono::steady_clock::now() + 30s;
  while (!std::filesystem::exists("received")) {
    if (std::chrono::steady_clock::now() >= deadline) return false;
    exec.spin_once(50ms);
  }
  return true;
}

/// Explicit bounds survive filtering. Replacing the field still forces a copy.
bool check_explicit_reservation(rclcpp::Node & node, const std::string & topic)
{
  using Cloud = sensor_msgs::msg::PointCloud2;
  using agnocast_buffer::try_reserve;
  rclcpp::SubscriptionOptions options;
  options.acceptable_buffer_backends = agnocast_buffer::backend;
  auto sub = node.create_subscription<Cloud>(topic, 4, [](const Cloud &) {}, options);
  auto pub = node.create_publisher<Cloud>(topic, 4);
  constexpr size_t n = 65536;
  auto check = [&](size_t used, bool replace) {
    auto loan = pub->borrow_loaned_message();
    auto & data = loan.get().data;
    if (replace) data = rosidl::Buffer<uint8_t>{};
    if (!try_reserve(data, n) || data.capacity() < n || !data.empty()) return false;
    data.resize(used, 42);
    const auto address = reinterpret_cast<uintptr_t>(data.data());
    std::thread sender([&] { pub->publish(std::move(loan)); });
    sender.join();
    Cloud received;
    rclcpp::MessageInfo info;
    const auto until = std::chrono::steady_clock::now() + 3s;
    while (!sub->take(received, info)) {
      if (std::chrono::steady_clock::now() >= until) return false;
      std::this_thread::sleep_for(1ms);
    }
    auto view = agnocast_buffer::try_share(received.data);
    if (!view || view->size() != used || view->front() != 42 || view->back() != 42) return false;
    if ((reinterpret_cast<uintptr_t>(view->data()) == address) == replace) return false;
    return true;
  };
  return check(n, false) && check(n / 16, false) && check(n, true);
}

/// A detached field must decline before entering a live publisher callback.
bool check_detached_reservation(rclcpp::Node & node, const std::string & topic)
{
  using namespace agnocast_buffer;
  using Cloud = sensor_msgs::msg::PointCloud2;
  using Bytes = agnocast_buffer::detail::Bytes;
  size_t calls = 0;
  Bytes attached;
  auto request = agnocast_buffer::detail::bind_request(
    attached, [&](Bytes &, size_t) { ++calls; return false; });
  attached = Bytes(std::make_unique<agnocast_buffer::detail::LoanBuffer>(request));
  if (!try_reserve(attached, 32) || calls != 1) return false;
  auto copy = attached;
  auto detached = std::move(attached);
  if (!try_reserve(copy, 64) || !try_reserve(detached, 64) || calls != 1) return false;

  // Only the detached object is touched by the worker. The main thread
  // independently cancels the original loan and releases the publisher.
  auto pub = node.create_publisher<Cloud>(topic, 1);
  Bytes escaped;
  std::promise<void> started, retired;
  auto done = retired.get_future();
  std::future<bool> worker;
  {
    auto loan = pub->borrow_loaned_message();
    escaped = std::move(loan.get().data);
    worker = std::async(std::launch::async, [&] {
      bool ok = try_reserve(escaped, 128);
      started.set_value();
      while (done.wait_for(0ms) != std::future_status::ready) {
        ok &= try_reserve(escaped, 256);
        std::this_thread::yield();
      }
      return ok && try_reserve(escaped, 512) && escaped.capacity() >= 512;
    });
    started.get_future().wait();
  }
  pub.reset();
  retired.set_value();
  return worker.get();
}

int main(int argc, char ** argv)
{
  if (argc != 2 && argc != 3) return 1;
  rclcpp::init(argc, argv);
  auto node = std::make_shared<rclcpp::Node>("buffer_roundtrip");
  if (argc == 3) {
    bool ok = std::string(argv[2]) == "relay" ? relay_images(*node, argv[1]) :
                                               check_ipc(*node, argv[1], argv[2]);
    node.reset();
    rclcpp::shutdown();
    return ok ? 0 : 5;
  }
  if (!check_codec_lookup(*node, std::string(argv[1]) + "/cached", true) ||
      !check_codec_lookup(*node, std::string(argv[1]) + "/retry", false))
    return 6;
  sensor_msgs::msg::PointCloud2 cloud;
  cloud.fields.resize(1);
  cloud.fields.front().name.assign(64, 'x');
  cloud.fields.front().count = 1;
  cloud.fields.front().datatype = sensor_msgs::msg::PointField::UINT8;
  cloud.point_step = 1;
  cloud.row_step = 4096;
  sensor_msgs::msg::Image image;
  image.encoding = "mono8";
  image.step = 4096;
  if (!roundtrip(*node, std::string(argv[1]) + "/cloud", cloud)) return 2;
  if (!roundtrip(*node, std::string(argv[1]) + "/image", image)) return 3;
  if (!check_reuse(*node, std::string(argv[1]) + "/reuse")) return 7;
  if (!check_explicit_reservation(*node, std::string(argv[1]) + "/reserve")) return 8;
  if (!check_detached_reservation(*node, std::string(argv[1]) + "/detach")) return 9;
  if (!check_buffer_loans(*node, std::string(argv[1]) + "/loans")) return 4;
  node.reset();
  rclcpp::shutdown();
}
