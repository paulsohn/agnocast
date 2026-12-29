#include <rclcpp/rclcpp.hpp>
#include <rclcpp_components/register_node_macro.hpp>
#include <rosbag2_cpp/writer.hpp>

#include <sensor_msgs/msg/point_cloud2.hpp>
#ifdef NATIVE
#include <agnocast/agnocast.hpp>
#else
#include <agnocast_buffer/agnocast_buffer.hpp>
#endif

#include <unistd.h>

#include <chrono>
#include <fstream>
#include <optional>

using Cloud = sensor_msgs::msg::PointCloud2;
using namespace std::chrono_literals;

namespace
{
constexpr size_t bytes = 1024 * 1024;
constexpr char topic[] = "/composition/cloud";

int64_t ns()
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
           std::chrono::steady_clock::now().time_since_epoch())
    .count();
}

std::ofstream trace(const rclcpp::Node & node)
{
  std::ofstream file(std::string(std::getenv("OUTPUT")) + "/" + node.get_name() + ".csv");
  file.exceptions(std::ios::badbit | std::ios::failbit);
  file << "seq,pid,object,payload,backend,begin_ns,ready_ns,copy_ns,ipc,from_ipc" << std::endl;
  return file;
}
}  // namespace

class Source : public rclcpp::Node
{
public:
  explicit Source(const rclcpp::NodeOptions & options) : Node("source", options), log_(trace(*this))
  {
#ifdef NATIVE
    pub_ = agnocast::create_publisher<Cloud>(this, topic, 8);
#else
    pub_ = create_publisher<Cloud>(topic, 8);
#endif
    timer_ = create_wall_timer(std::chrono::milliseconds(std::stoi(std::getenv("PERIOD"))), [this] { send(); });
  }

private:
  void send()
  {
    if (pub_->get_subscription_count() < readers_) return;
    const auto begin = ns();
#ifdef NATIVE
    auto loan = pub_->borrow_loaned_message();
    auto * msg = loan.get();
    const int ipc = -1;
#else
    std::unique_ptr<Cloud> owned;
    std::optional<rclcpp::LoanedMessage<Cloud> > loan;
    if (std::getenv("LOAN")) {
      if (!pub_->can_loan_messages()) throw std::runtime_error("publisher cannot loan");
      loan.emplace(pub_->borrow_loaned_message());
    } else {
      owned = std::make_unique<Cloud>();
    }
    auto * msg = loan ? &loan->get() : owned.get();
    const auto ipc = pub_->get_intra_process_subscription_count();
#endif
    msg->header.frame_id = "lidar";
    msg->header.stamp.sec = ++seq_;
    msg->height = 1;
    msg->width = bytes / 16;
    msg->point_step = 16;
    sensor_msgs::msg::PointField field;
    field.name = "bytes";
    field.datatype = sensor_msgs::msg::PointField::UINT8;
    field.count = 16;
    msg->fields = {field};
    msg->row_step = bytes;
    msg->data.resize(bytes);
    auto * storage = msg->data.data();
    for (size_t i = 0; i < bytes; ++i) storage[i] = static_cast<uint8_t>(seq_ + i);
    const auto object = reinterpret_cast<uintptr_t>(msg);
    const auto payload = reinterpret_cast<uintptr_t>(storage);
    const auto ready = ns();
#ifdef NATIVE
    pub_->publish(std::move(loan));
#else
    if (loan) {
      pub_->publish(std::move(*loan));
    } else {
      pub_->publish(std::move(owned));
    }
#endif
    log_ << seq_ << ',' << getpid() << ',' << object << ',' << payload << ",cpu," << begin << ','
         << ready << ",," << ipc << ",-1" << std::endl;
    if (seq_ == count_) timer_->cancel();
  }

  int seq_ = 0;
  const size_t readers_ = std::stoul(std::getenv("READERS"));
  const int count_ = std::stoi(std::getenv("FRAMES"));
  std::ofstream log_;
#ifdef NATIVE
  agnocast::Publisher<Cloud>::SharedPtr pub_;
#else
  rclcpp::Publisher<Cloud>::SharedPtr pub_;
#endif
  rclcpp::TimerBase::SharedPtr timer_;
};

class Reader : public rclcpp::Node
{
public:
  explicit Reader(const rclcpp::NodeOptions & options) : Node("reader", options), log_(trace(*this))
  {
    if (std::string(get_name()) == "recorder") {
      writer_ = std::make_unique<rosbag2_cpp::Writer>();
      writer_->open(std::string(std::getenv("OUTPUT")) + "/bag");
    }
    group_ = create_callback_group(rclcpp::CallbackGroupType::MutuallyExclusive);
#ifdef NATIVE
    agnocast::SubscriptionOptions opts;
    opts.callback_group = group_;
    sub_ = agnocast::create_subscription<Cloud>(
      this, topic, 8, [this](const agnocast::ipc_shared_ptr<Cloud> & msg) { receive(*msg, -1); },
      opts);
#else
    rclcpp::SubscriptionOptions opts;
    opts.callback_group = group_;
    if (std::getenv("VIEW") && !writer_) opts.acceptable_buffer_backends = "agnocast";
    sub_ = create_subscription<Cloud>(
      topic, 8,
      [this](Cloud::ConstSharedPtr msg, const rclcpp::MessageInfo & info) {
        receive(*msg, info.get_rmw_message_info().from_intra_process);
      },
      opts);
#endif
  }

private:
  void receive(const Cloud & msg, int from_ipc)
  {
    const auto begin = ns();
    const auto seq = msg.header.stamp.sec;
    // A foreign Buffer vtable belongs to the writer's address space. The native
    // fixture exclusively publishes CPU storage, so use its nonvirtual accessor.
#ifdef NATIVE
    const auto backend = "native_cpu";
    const std::vector<uint8_t> & storage = msg.data;
    const auto * data = storage.data();
    const auto size = storage.size();
#else
    const auto backend = msg.data.get_backend_type();
    auto owner = agnocast_buffer::try_share(msg.data);
    const auto * data = owner ? owner->data() : msg.data.data();
    const auto size = msg.data.size();
#endif
    if (size != bytes) throw std::runtime_error("incorrect payload size");
    const auto ready = ns();
    std::vector<uint8_t> copy(data, data + size);
    const auto copied = ns();
    if (copy.size() != bytes || msg.header.frame_id != "lidar" || msg.row_step != bytes)
      throw std::runtime_error("invalid cloud");
    for (size_t i = 0; i < bytes; ++i)
      if (copy[i] != static_cast<uint8_t>(seq + i)) throw std::runtime_error("invalid byte");
    if (writer_) {
      // Serialize only local objects. Reuse the verified private copy on every stack.
      Cloud local;
      local.header = msg.header;
      local.height = msg.height;
      local.width = msg.width;
      local.fields = msg.fields;
      local.is_bigendian = msg.is_bigendian;
      local.point_step = msg.point_step;
      local.row_step = msg.row_step;
      local.is_dense = msg.is_dense;
      local.data = std::move(copy);
      writer_->write(local, topic, now());
    }
    log_ << seq << ',' << getpid() << ',' << reinterpret_cast<uintptr_t>(&msg) << ','
         << reinterpret_cast<uintptr_t>(data) << ',' << backend << ',' << begin << ',' << ready
         << ',' << copied << ',' << get_node_options().use_intra_process_comms() << ',' << from_ipc
         << std::endl;
  }

  std::ofstream log_;
  rclcpp::CallbackGroup::SharedPtr group_;
  std::unique_ptr<rosbag2_cpp::Writer> writer_;
#ifdef NATIVE
  agnocast::Subscription<Cloud>::SharedPtr sub_;
#else
  rclcpp::Subscription<Cloud>::SharedPtr sub_;
#endif
};

RCLCPP_COMPONENTS_REGISTER_NODE(Source)
RCLCPP_COMPONENTS_REGISTER_NODE(Reader)
