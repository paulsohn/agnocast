#include <agnocast_buffer/agnocast_buffer.hpp>
#include <rclcpp/rclcpp.hpp>

#include <visualization_msgs/msg/marker_array.hpp>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <thread>

namespace
{
using Batch = visualization_msgs::msg::MarkerArray;
using namespace std::chrono_literals;

void check(bool ok, const char * reason)
{
  if (!ok) throw std::runtime_error(reason);
}

template <class F>
void wait_for(F ready)
{
  auto end = std::chrono::steady_clock::now() + 10s;
  while (!ready()) {
    check(std::chrono::steady_clock::now() < end, "timed out");
    std::this_thread::sleep_for(5ms);
  }
}

Batch make_batch(int seq)
{
  Batch batch;
  batch.markers.resize(seq);
  auto & marker = batch.markers.back();
  marker.id = seq;
  marker.header.frame_id = "frame_with_non_inline_storage";
  marker.texture.data.resize(1024 * 1024);
  marker.texture.data.front() = seq;
  marker.texture.data.back() = 42;
  marker.mesh_file.data = {5, 6, 7};
  return batch;
}

void write(rclcpp::Node & node, const std::string & topic)
{
  auto pub = node.create_publisher<Batch>(topic, 4);
  auto echo = node.create_subscription<Batch>(topic + "/echo", 4, [](Batch::ConstSharedPtr) {});
  wait_for([&] { return std::filesystem::exists("ready"); });
  pub->publish(make_batch(1));
  pub->publish(make_batch(2));
  Batch forwarded;
  rclcpp::MessageInfo info;
  wait_for([&] { return echo->take(forwarded, info); });
  check(forwarded == make_batch(2), "forwarded view");
  rclcpp::SerializedMessage cdr;
  rclcpp::Serialization<Batch>().serialize_message(&forwarded, &cdr);
  pub->publish(cdr);
  wait_for([&] { return std::filesystem::exists("done"); });
}

void read(rclcpp::Node & node, const std::string & topic)
{
  auto subscribe = [&](const char * backend) {
    rclcpp::SubscriptionOptions options;
    if (backend) options.acceptable_buffer_backends = backend;
    return node.create_subscription<Batch>(topic, 4, [](Batch::ConstSharedPtr) {}, options);
  };
  auto forward = node.create_publisher<Batch>(topic + "/echo", 4);
  auto sub = subscribe("agnocast");
  auto any = subscribe("any");
  auto cpu = subscribe(nullptr);
  auto recorder = subscribe(nullptr);
  std::ofstream("ready").put('1');

  Batch received;
  std::shared_ptr<const std::vector<uint8_t>> saved;
  rclcpp::MessageInfo info;
  for (int seq : {1, 2}) {
    const auto expected = make_batch(seq);
    // Reuse the first destination while its previous view is still live.
    wait_for([&] { return sub->take(received, info); });
    Batch other;
    wait_for([&] { return any->take(other, info); });
    check(received.markers.size() == size_t(seq) && other.markers.size() == size_t(seq), "shape");
    auto bytes = agnocast_buffer::try_share(received.markers.back().texture.data);
    auto peer = agnocast_buffer::try_share(other.markers.back().texture.data);
    check(bytes && peer && bytes->data() == peer->data(), "readers did not share");
    check(bytes->size() == 1048576 && bytes->front() == seq && bytes->back() == 42, "bytes");
    if (seq == 1) saved = bytes;
    auto copy = received;
    check(
      copy == expected && !agnocast_buffer::try_share(copy.markers.back().texture.data), "clone");
    copy.markers.back().texture.data.front() = 9;
    check(bytes->front() == seq, "mutation escaped");
    Batch owned;
    wait_for([&] { return cpu->take(owned, info); });
    check(
      owned.markers.back().texture.data.get_backend_type() == "cpu" && owned == expected, "CPU");
    rclcpp::SerializedMessage cdr;
    wait_for([&] { return recorder->take_serialized(cdr, info); });
    Batch decoded;
    rclcpp::Serialization<Batch>().deserialize_message(&cdr, &decoded);
    check(decoded == expected, "serialized");
  }
  forward->publish(received);
  wait_for([&] { return sub->take(received, info); });
  check(
    received == make_batch(2) && received.markers.back().texture.data.get_backend_type() == "cpu",
    "serialized publisher");
  received = Batch{};
  sub.reset();
  any.reset();
  cpu.reset();
  recorder.reset();
  check(saved->front() == 1 && saved->back() == 42, "expired after subscription destruction");
  std::weak_ptr<const std::vector<uint8_t>> observer = saved;
  saved.reset();
  check(observer.expired(), "owner leaked");
  std::ofstream("done").put('1');
}
// Fail the second field after the first payload has entered the shared pool.
class FailingBuffer final : public rosidl::BufferImplBase<uint8_t>
{
public:
  std::string get_backend_type() const override { return "test_failure"; }
  size_t size() const override { return 1; }
  std::unique_ptr<BufferImplBase> clone() const override
  {
    return std::make_unique<FailingBuffer>();
  }
  std::unique_ptr<BufferImplBase> to_cpu() const override { throw std::bad_alloc(); }
};

constexpr int publications = 128;
extern "C" uint32_t agnocast_get_borrowed_publisher_num();

void pressure_writer(rclcpp::Node & node, const std::string & topic)
{
  auto pub = node.create_publisher<Batch>(topic, 4);
  wait_for([] { return std::filesystem::exists("ready"); });
  auto bad = make_batch(1);
  bad.markers[0].mesh_file.data = rosidl::Buffer<uint8_t>(std::make_unique<FailingBuffer>());
  auto good = make_batch(1);
  for (int seq = 1; seq <= publications; ++seq) {
    const auto ret =
      rmw_publish(rcl_publisher_get_rmw_handle(pub->get_publisher_handle().get()), &bad, nullptr);
    check(ret == RMW_RET_BAD_ALLOC, "missing injected failure");
    rmw_reset_error();
    check(agnocast_get_borrowed_publisher_num() == 0, "cancel left allocation scope active");
    good.markers[0].id = seq;
    good.markers[0].texture.data.front() = seq;
    pub->publish(good);
    // Pace the writer by admission, without making the consumer take the sample.
    wait_for([&] { return std::filesystem::exists(std::to_string(seq)); });
  }
  wait_for([] { return std::filesystem::exists("drained"); });
}

void pressure_reader(rclcpp::Node & node, const std::string & topic)
{
  rclcpp::SubscriptionOptions options;
  options.acceptable_buffer_backends = "cuda,agnocast";
  std::atomic<size_t> admitted{0};
  auto sub = node.create_subscription<Batch>(topic, 4, [](Batch::ConstSharedPtr) {}, options);
  sub->set_on_new_message_callback([&](size_t count) { admitted += count; });
  std::ofstream("ready").put('1');
  Batch msg;
  rclcpp::MessageInfo info;
  auto take = [&](int seq) {
    check(sub->take(msg, info), "missing admitted sample");
    check(msg.markers.size() == 1 && msg.markers[0].id == seq, "wrong retained sample");
    auto view = agnocast_buffer::try_share(msg.markers[0].texture.data);
    check(view && view->front() == seq && view->back() == 42, "bad shared bytes");
    return view;
  };
  std::shared_ptr<const std::vector<uint8_t>> saved;
  for (int seq = 1; seq <= publications; ++seq) {
    wait_for([&] { return admitted.load() >= size_t(seq); });
    if (seq == 1) saved = take(seq);
    std::ofstream(std::to_string(seq)).put('1');
  }
  // KeepLast(4) should evict everything except the last four unread messages.
  for (int i = publications - 3; i <= publications; ++i) take(i);
  check(!sub->take(msg, info) && admitted == publications, "unexpected delivery");
  msg = Batch{};
  sub.reset();
  std::ofstream("drained").put('1');
  wait_for([] { return std::filesystem::exists("writer-exited"); });
  check(
    saved->size() == 1048576 && saved->front() == 1 && saved->back() == 42,
    "retained sample invalid after publisher exit");
  std::weak_ptr<const std::vector<uint8_t>> owner = saved;
  std::thread release([view = std::move(saved)]() mutable { view.reset(); });
  release.join();
  check(owner.expired(), "loan owner survived final release");
}

}  // namespace

int main(int argc, char ** argv)
{
  if (argc != 3) return 1;
  rclcpp::init(argc, argv);
  auto node = std::make_shared<rclcpp::Node>(std::string("buffer_") + argv[1]);
  if (std::string(argv[1]) == "pressure_writer")
    pressure_writer(*node, argv[2]);
  else if (std::string(argv[1]) == "pressure_reader")
    pressure_reader(*node, argv[2]);
  else if (std::string(argv[1]) == "writer")
    write(*node, argv[2]);
  else
    read(*node, argv[2]);
  node.reset();
  rclcpp::shutdown();
}
