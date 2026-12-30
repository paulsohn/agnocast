#include <agnocast_buffer/agnocast_buffer.hpp>
#include <agnocast_buffer/reserve.hpp>
#include <callback_isolated_executor/callback_isolated_executor.hpp>
#include <rclcpp/rclcpp.hpp>

#include <nav_msgs/msg/path.hpp>
#include <sensor_msgs/msg/point_cloud2.hpp>
#include <std_msgs/msg/int64.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

namespace
{
using namespace std::chrono_literals;
using Scalar = std_msgs::msg::Int64;
using Path = nav_msgs::msg::Path;
using Cloud = sensor_msgs::msg::PointCloud2;
using Clock = std::chrono::steady_clock;
constexpr size_t bytes = 1024 * 1024;

void check(bool ok)
{
  if (!ok) throw std::runtime_error("publication check failed");
}
int64_t now()
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch())
    .count();
}
int64_t disk_reads()
{
  std::ifstream f("/proc/self/io");
  std::string key;
  int64_t n;
  while (f >> key >> n)
    if (key == "read_bytes:") return n;
  throw std::runtime_error("read_bytes unavailable");
}
int64_t cpu()
{
  timespec t{};
  check(clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t) == 0);
  return t.tv_sec * 1000000000LL + t.tv_nsec;
}

const void * fill(Scalar & m, int i)
{
  m.data = i;
  return &m;
}
const void * verify(const Scalar & m, int i)
{
  check(m.data == i);
  return &m;
}
const void * fill(Path & m, int i)
{
  m.header.stamp.sec = i;
  m.poses.resize(128);
  for (int j = 0; j < 128; ++j) {
    m.poses[j].header.frame_id.assign(80, 'A' + i % 26);
    m.poses[j].pose.position.x = i + j;
  }
  return m.poses.data();
}
const void * verify(const Path & m, int i)
{
  check(m.header.stamp.sec == i && m.poses.size() == 128);
  std::string label(80, 'A' + i % 26);
  for (int j = 0; j < 128; ++j)
    check(m.poses[j].header.frame_id == label && m.poses[j].pose.position.x == i + j);
  return m.poses.data();
}
const void * fill(Cloud & m, int i)
{
  m.header.stamp.sec = i;
  m.height = 1;
  m.width = bytes / 16;
  m.point_step = 16;
  m.row_step = bytes;
  m.fields.resize(4);
  for (int j = 0; j < 4; j++) {
    auto & f = m.fields[j];
    f.name = std::array{"x", "y", "z", "intensity"}[j];
    f.count = 1;
    f.datatype = sensor_msgs::msg::PointField::FLOAT32;
    f.offset = j * 4;
  }
  check(agnocast_buffer::try_reserve(m.data, bytes));
  m.data.resize(bytes, static_cast<uint8_t>(i));
  return m.data.data();
}
const void * verify(const Cloud & m, int i)
{
  auto view = agnocast_buffer::try_share(m.data);
  check(m.header.stamp.sec == i && m.fields.size() == 4 && view && view->size() == bytes);
  check(
    std::all_of(view->begin(), view->end(), [&](auto b) { return b == static_cast<uint8_t>(i); }));
  return view->data();
}
template <class F>
void wait(F f)
{
  auto deadline = Clock::now() + 8s;
  while (!f()) {
    check(Clock::now() < deadline);
    std::this_thread::sleep_for(2ms);
  }
}
struct Stamp
{
  int64_t begin{}, send{}, end{};
  const void * data{};
};

template <class T>
void run(
  std::shared_ptr<rclcpp::Node> node, int id, int readers, int depth, int period, int warm,
  int count, bool retained)
{
  auto qos = rclcpp::QoS(rclcpp::KeepLast(depth));
  if (!readers || retained) qos.transient_local();
  int total = warm + count;
  std::vector<Stamp> rows(total);
  int64_t used = 0, reads = 0;
  auto label = std::to_string(id);
  if (!id) {
    auto pub = node->create_publisher<T>("publication", qos);
    check(pub->can_loan_messages());
    wait([&] {
      if (pub->get_subscription_count() != size_t(readers)) return false;
      for (int r = 1; r <= readers; r++)
        if (!std::filesystem::exists("ready" + std::to_string(r))) return false;
      return true;
    });
    auto start = Clock::now() + 100ms;
    for (int i = 0; i < total; ++i) {
      if (period)
        std::this_thread::sleep_until(start + std::chrono::microseconds(int64_t(i) * period));
      if (i == warm / 2) reads = disk_reads();
      if (i == warm) used = cpu();
      auto & row = rows[i];
      row.begin = now();
      auto loan = pub->borrow_loaned_message();
      row.data = fill(loan.get(), i);
      row.send = now();
      pub->publish(std::move(loan));
      row.end = now();
    }
    used = cpu() - used;
    reads = disk_reads() - reads;
    for (int r = 1; r <= readers; r++)
      wait([&] { return std::filesystem::exists("done" + std::to_string(r)); });
  } else {
    CallbackIsolatedExecutor exec;
    int n = 0;
    rclcpp::SubscriptionOptions options;
    if constexpr (std::is_same_v<T, Cloud>)
      options.acceptable_buffer_backends = agnocast_buffer::backend;
    auto callback = [&](typename T::ConstSharedPtr msg) {
      auto entry = now();
      check(n < total);
      if (n == warm / 2) reads = disk_reads();
      if (n == warm) used = cpu();
      auto & row = rows[n];
      row.end = entry;
      row.data = verify(*msg, n);
      if (++n == total) {
        used = cpu() - used;
        reads = disk_reads() - reads;
        rclcpp::shutdown();
      }
    };
    auto sub = node->create_subscription<T>("publication", qos, callback, options);
    exec.add_node(node);
    std::ofstream("ready" + label).put('1');
    exec.spin();
    check(n == total);
  }
  std::ofstream out("stats" + label);
  out << used << ' ' << reads << '\n';
  for (auto & r : rows)
    out << r.begin << ' ' << r.send << ' ' << r.end << ' ' << reinterpret_cast<uintptr_t>(r.data)
        << '\n';
  out.close();
  check(out.good());
  std::ofstream("done" + label).put('1');
}
}  // namespace
int main(int argc, char ** argv)
{
  check(argc == 8);
  rclcpp::init(argc, argv);
  check(std::string(rmw_get_implementation_identifier()) == "rmw_agnocast");
  std::ifstream maps("/proc/self/maps");
  std::string contents((std::istreambuf_iterator<char>(maps)), {});
  check(
    (contents.find("memfd:agnocast-iox") != contents.npos) !=
    std::filesystem::exists("/dev/agnocast"));
  // Verify the selected overlay before timing, including the preload dependency.
  for (const auto * soname : {"librmw_agnocast.so", "libagnocast.so"}) {
    const auto * paths = std::getenv("LD_LIBRARY_PATH");
    check(paths);
    std::istringstream search(paths);
    std::string dir;
    bool found = false;
    while (std::getline(search, dir, ':')) {
      auto lib = std::filesystem::path(dir) / soname;
      if (!std::filesystem::exists(lib)) continue;
      found = contents.find(std::filesystem::canonical(lib).string()) != contents.npos;
      break;
    }
    check(found);
  }
  rclcpp::NodeOptions opt;
  opt.enable_rosout(false)
    .start_parameter_services(false)
    .start_parameter_event_publisher(false)
    .use_clock_thread(false)
    .parameter_overrides({rclcpp::Parameter("start_type_description_service", false)});
  auto node = std::make_shared<rclcpp::Node>("probe_" + std::string(argv[2]), opt);
  std::string type = argv[1];
  auto bench = type == "cloud" ? run<Cloud> : type == "path" ? run<Path> : run<Scalar>;
  bench(
    node, std::stoi(argv[2]), std::stoi(argv[3]), std::stoi(argv[4]), std::stoi(argv[5]),
    std::stoi(argv[6]), std::stoi(argv[7]), type == "retained");
  if (rclcpp::ok()) rclcpp::shutdown();
}
