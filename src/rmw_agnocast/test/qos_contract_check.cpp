#include <rclcpp/rclcpp.hpp>

#include <std_msgs/msg/string.hpp>
#include <std_srvs/srv/set_bool.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace std::chrono_literals;
using Msg = std_msgs::msg::String;
using Service = std_srvs::srv::SetBool;

static void require(bool ok, const char * message)
{
  if (!ok) throw std::runtime_error(message);
}

template <class Predicate>
static void wait_until(Predicate predicate, const char * message)
{
  auto end = std::chrono::steady_clock::now() + 5s;
  while (!predicate()) {
    require(std::chrono::steady_clock::now() < end, message);
    std::this_thread::sleep_for(1ms);
  }
}

// The history scenario sets a two-sample budget before starting this process.
// Ordering by connection, writer creation or round robin loses at least
// one of these six samples. Drop the first reader after a single take.
static void interleaved(rclcpp::Node & node)
{
  auto qos = rclcpp::QoS(rclcpp::KeepAll()).reliable().transient_local();
  auto a = node.create_publisher<Msg>("/interleaved", qos);
  auto b = node.create_publisher<Msg>("/interleaved", qos);
  auto c = node.create_publisher<Msg>("/interleaved", qos);
  Msg msg;
  int index = 0;
  for (const auto & writer : {b, a, a, c, b, c}) {
    msg.data = std::to_string(++index);
    writer->publish(msg);
  }
  for (int n : {1, 6, 6}) {
    auto sub = node.create_subscription<Msg>("/interleaved", qos, [](Msg::ConstSharedPtr) {});
    rclcpp::MessageInfo info;
    for (int i = 1; i <= n; ++i) {
      wait_until([&] { return sub->take(msg, info); }, "missing retained publication");
      require(msg.data == std::to_string(i), "interleaved replay order");
    }
  }
}

static void history(rclcpp::Node & node)
{
  auto qos = rclcpp::QoS(rclcpp::KeepAll()).reliable().transient_local();
  auto unsupported = [&](rclcpp::QoS profile) {
    try {
      node.create_publisher<Msg>("/unsupported_history", profile);
    } catch (const std::exception & e) {
      require(std::string(e.what()).find("KEEP_ALL publishers") != std::string::npos, e.what());
      return;
    }
    throw std::runtime_error("accepted unsupported history");
  };
  unsupported(rclcpp::QoS(qos).durability_volatile());
  unsupported(rclcpp::QoS(qos).best_effort());
  unsupported(rclcpp::QoS(qos).lifespan(1s));
  auto pub = node.create_publisher<Msg>("/durable", qos);
  require(pub->get_actual_qos().history() == rclcpp::HistoryPolicy::KeepAll, "writer history");
  auto writer = rcl_publisher_get_rmw_handle(pub->get_publisher_handle().get());
  Msg msg;
  msg.data = "first";
  pub->publish(msg);
  msg.data = "second";
  pub->publish(msg);

  auto full = [](rmw_ret_t ret) {
    const std::string error = rmw_get_error_string().str;
    rmw_reset_error();
    require(ret == RMW_RET_ERROR && error.find("TRANSIENT_HISTORY_LIMIT") != std::string::npos,
            "history overflow must fail explicitly");
  };
  msg.data = "overflow";
  full(rmw_publish(writer, &msg, nullptr));
  rclcpp::SerializedMessage bytes;
  rclcpp::Serialization<Msg> codec;
  codec.serialize_message(&msg, &bytes);
  full(rmw_publish_serialized_message(writer, &bytes.get_rcl_serialized_message(), nullptr));
  void * loan = nullptr;
  auto ts = rosidl_typesupport_cpp::get_message_type_support_handle<Msg>();
  require(rmw_borrow_loaned_message(writer, ts, &loan) == RMW_RET_OK, "borrow on full writer");
  static_cast<Msg *>(loan)->data = std::string(512, 'x');
  full(rmw_publish_loaned_message(writer, loan, nullptr));

  // Two writers fit individually. The late reader has only two slots in total.
  auto other = node.create_publisher<Msg>("/durable", qos);
  other->publish(msg);
  auto sub = node.create_subscription<Msg>("/durable", qos, [](Msg::ConstSharedPtr) {});
  auto reader = rcl_subscription_get_rmw_handle(sub->get_subscription_handle().get());
  auto event = rmw_get_zero_initialized_event();
  require(rmw_subscription_event_init(&event, reader, RMW_EVENT_MESSAGE_LOST) == RMW_RET_OK,
          "history loss event");
  rmw_message_lost_status_t status{};
  wait_until([&] {
    bool taken{};
    require(rmw_take_event(&event, &status, &taken) == RMW_RET_OK, "take history loss");
    return taken && status.total_count > 0;
  }, "excess multi-writer replay went unreported");
  require(status.total_count == 1, "history loss count");
  require(rmw_event_fini(&event) == RMW_RET_OK, "history event cleanup");
  rclcpp::MessageInfo info;
  for (auto expected : {"first", "second"}) {
    wait_until([&] { return sub->take(msg, info); }, "late replay");
    require(msg.data == expected, "overflow replaced retained history");
  }
  // A reader taking samples cannot free history owed to subsequent late joiners.
  full(rmw_publish(writer, &msg, nullptr));
}

static void topics(rclcpp::Node & node)
{
  const auto defaults = rclcpp::SystemDefaultsQoS();
  auto default_writer = node.create_publisher<Msg>("/defaults", defaults);
  auto default_reader = node.create_subscription<Msg>("/defaults", defaults, [](Msg::ConstSharedPtr) {});
  for (const auto & qos : {default_writer->get_actual_qos(), default_reader->get_actual_qos()}) {
    require(qos.history() == rclcpp::HistoryPolicy::KeepLast, "default history");
    require(qos.depth() == rmw_qos_profile_default.depth, "default depth");
  }

  auto regular = rclcpp::QoS(4);
  auto raw = regular;
  raw.avoid_ros_namespace_conventions(true);
  auto reader = node.create_subscription<Msg>("/alias", raw, [](Msg::ConstSharedPtr) {});
  auto wrong = node.create_publisher<Msg>("/alias", regular);
  auto writer = node.create_publisher<Msg>("/alias", raw);
  require(
    wrong->get_subscription_count() == 0 && writer->get_subscription_count() == 1 &&
      reader->get_publisher_count() == 1,
    "raw topic match isolation");
  require(
    node.get_publishers_info_by_topic("/alias").size() == 1 &&
      node.get_publishers_info_by_topic("/alias", true).size() == 1,
    "graph namespaces");
  Msg msg;
  msg.data = "ordinary";
  wrong->publish(msg);
  msg.data = "native";
  writer->publish(msg);
  rclcpp::MessageInfo info;
  wait_until([&] { return reader->take(msg, info); }, "raw topic delivery");
  require(msg.data == "native", "raw topic payload");

  auto p = rmw_qos_profile_default;
  auto s = p;
  auto expect = [&](rmw_qos_compatibility_type_t expected) {
    rmw_qos_compatibility_type_t result;
    require(
      rmw_qos_profile_check_compatible(p, s, &result, nullptr, 0) == RMW_RET_OK &&
        result == expected,
      "offered/requested lease comparison");
  };
  p.liveliness_lease_duration = s.liveliness_lease_duration = {1, 0};
  expect(RMW_QOS_COMPATIBILITY_OK);
  s.liveliness_lease_duration = {2, 0};
  expect(RMW_QOS_COMPATIBILITY_OK);
  std::swap(p, s);
  expect(RMW_QOS_COMPATIBILITY_ERROR);

  auto sub = node.create_subscription<Msg>(
    "/history", rclcpp::QoS(rclcpp::KeepAll()), [](Msg::ConstSharedPtr) {});
  require(sub->get_actual_qos().history() == rclcpp::HistoryPolicy::KeepAll, "history policy");
  auto pub = node.create_publisher<Msg>("/history", 4);
  auto handle = rcl_subscription_get_rmw_handle(sub->get_subscription_handle().get());
  rmw_event_t event = rmw_get_zero_initialized_event();
  require(
    rmw_subscription_event_init(&event, handle, RMW_EVENT_MESSAGE_LOST) == RMW_RET_OK,
    "loss event");
  std::atomic<size_t> admitted{}, rejected{};
  auto count = [](const void * ptr, size_t n) {
    static_cast<std::atomic<size_t> *>(const_cast<void *>(ptr))->fetch_add(n);
  };
  require(
    rmw_subscription_set_on_new_message_callback(handle, count, &admitted) == RMW_RET_OK,
    "arrival callback");
  require(rmw_event_set_callback(&event, count, &rejected) == RMW_RET_OK, "loss callback");
  auto payload = [](size_t i) { return std::to_string(i) + std::string(4096, 'x'); };
  // Pace the native link independently; the application takes nothing during the burst.
  for (size_t i = 0; i < 272; ++i) {
    msg.data = payload(i);
    pub->publish(msg);
    wait_until([&] { return admitted.load() + rejected.load() == i + 1; }, "burst delivery");
  }
  require(admitted == 256 && rejected == 16, "bounded reader admission");
  bool taken{};
  rmw_message_lost_status_t status{};
  require(
    rmw_take_event(&event, &status, &taken) == RMW_RET_OK && taken && status.total_count == 16 &&
      status.total_count_change == 16,
    "loss count");
  for (size_t i = 0; i < 256; ++i)
    require(sub->take(msg, info) && msg.data == payload(i), "oldest unread sample was lost");
  require(!sub->take(msg, info), "unexpected additional sample");
  msg.data = "after drain";
  pub->publish(msg);
  wait_until([&] { return sub->take(msg, info); }, "reader did not recover");
  require(msg.data == "after drain", "recovery payload");
  require(
    rmw_event_set_callback(&event, nullptr, nullptr) == RMW_RET_OK &&
      rmw_subscription_set_on_new_message_callback(handle, nullptr, nullptr) == RMW_RET_OK &&
      rmw_event_fini(&event) == RMW_RET_OK,
    "callback cleanup");
  std::cout << "raw topic isolated; QoS direction verified; 256 retained, 16 reported lost; reader "
               "recovered\n";
}

static void best_available_services(const std::shared_ptr<rclcpp::Node> & node)
{
  auto defaults = rclcpp::ServicesQoS();
  auto default_durations = [&](const rclcpp::QoS & qos) {
    return qos.deadline() == defaults.deadline() &&
           qos.liveliness_lease_duration() == defaults.liveliness_lease_duration();
  };
  bool passed = true;
  for (bool deadline : {true, false}) {
    auto best = defaults;
    if (deadline)
      best.deadline(rmw_time_t RMW_QOS_DEADLINE_BEST_AVAILABLE);
    else
      best.liveliness_lease_duration(rmw_time_t RMW_QOS_LIVELINESS_LEASE_DURATION_BEST_AVAILABLE);
    for (bool best_on_server : {true, false}) {
      std::string name = std::string("/best_") + (deadline ? "deadline_" : "lease_") +
                         (best_on_server ? "server" : "client");
      auto server = node->create_service<Service>(
        name,
        [](std::shared_ptr<Service::Request> req, std::shared_ptr<Service::Response> res) {
          res->success = req->data;
        },
        best_on_server ? best : defaults);
      auto client = node->create_client<Service>(name, best_on_server ? defaults : best);
      bool server_qos = default_durations(server->get_request_subscription_actual_qos()) &&
                        default_durations(server->get_response_publisher_actual_qos());
      bool client_qos = default_durations(client->get_request_publisher_actual_qos()) &&
                        default_durations(client->get_response_subscription_actual_qos());
      bool ready = client->wait_for_service(1s);
      bool reply = false;
      if (ready) {
        auto request = std::make_shared<Service::Request>();
        request->data = true;
        auto future = client->async_send_request(request);
        reply = rclcpp::spin_until_future_complete(node, future, 2s) ==
                  rclcpp::FutureReturnCode::SUCCESS &&
                future.get()->success;
      }
      std::cout << name << " ready=" << ready << " reply=" << reply << " server_qos=" << server_qos
                << " client_qos=" << client_qos << std::endl;
      passed &= ready && reply && server_qos && client_qos;
    }
  }
  require(passed, "BEST_AVAILABLE service durations must resolve to service defaults");
}

static void services(std::shared_ptr<rclcpp::Node> node, const std::string & role)
{
  auto qos = rclcpp::ServicesQoS()
               .deadline(2s)
               .lifespan(1s)
               .liveliness_lease_duration(300ms)
               .avoid_ros_namespace_conventions(true);
  if (role == "server") {
    auto respond = [](
                     std::shared_ptr<Service::Request> req,
                     std::shared_ptr<Service::Response> res) { res->success = req->data; };
    auto server = node->create_service<Service>("/lease", respond, qos);
    auto deadline =
      node->create_service<Service>("/only_deadline", respond, rclcpp::ServicesQoS().deadline(2s));
    auto lifespan =
      node->create_service<Service>("/only_lifespan", respond, rclcpp::ServicesQoS().lifespan(1s));
    auto lease = node->create_service<Service>(
      "/only_lease", respond, rclcpp::ServicesQoS().liveliness_lease_duration(300ms));
    rclcpp::spin(node);
    return;
  }
  auto client = node->create_client<Service>("/lease", qos);
  auto wrong = node->create_client<Service>("/lease", qos.avoid_ros_namespace_conventions(false));
  wait_until([&] { return client->service_is_ready(); }, "finite service missing");
  std::this_thread::sleep_for(950ms);
  require(
    client->service_is_ready() && !wrong->service_is_ready(), "idle lease or raw name isolation");
  auto call = [&](const auto & endpoint) {
    wait_until([&] { return endpoint->service_is_ready(); }, "service unavailable");
    auto req = std::make_shared<Service::Request>();
    req->data = true;
    auto response = endpoint->async_send_request(req);
    require(
      rclcpp::spin_until_future_complete(node, response, 2s) == rclcpp::FutureReturnCode::SUCCESS &&
        response.get()->success,
      "service round trip");
  };
  call(client);
  call(node->create_client<Service>("/only_deadline", rclcpp::ServicesQoS().deadline(2s)));
  call(node->create_client<Service>("/only_lifespan", rclcpp::ServicesQoS().lifespan(1s)));
  call(node->create_client<Service>(
    "/only_lease", rclcpp::ServicesQoS().liveliness_lease_duration(300ms)));
  std::ofstream("stop-ready").put('1');
  wait_until([&] { return !client->service_is_ready(); }, "stopped server retained finite lease");
  std::ofstream("expired").put('1');
  wait_until([&] { return client->service_is_ready(); }, "resumed server did not renew");
  call(client);
  std::ofstream("kill-ready").put('1');
  wait_until([&] { return !client->service_is_ready(); }, "dead server still available");
  std::cout << "raw RPC round trips; idle lease, stop/expiry, resume and process death verified\n";
}
int main(int argc, char ** argv)
{
  if (argc != 2) return 2;
  try {
    rclcpp::init(argc, argv);
    std::string role = argv[1];
    auto node = std::make_shared<rclcpp::Node>("qos_" + role);
    if (role == "topics")
      topics(*node);
    else if (role == "interleaved")
      interleaved(*node);
    else if (role == "history")
      history(*node);
    else if (role == "best_available")
      best_available_services(node);
    else
      services(node, role);
    rclcpp::shutdown();
  } catch (const std::exception & e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
