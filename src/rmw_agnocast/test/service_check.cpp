#include <rclcpp/rclcpp.hpp>

#include <std_srvs/srv/set_bool.hpp>

#include <filesystem>
#include <fstream>
#include <iostream>
using namespace std::chrono_literals;

/// Exercise both short replies and CDR payloads larger than a page.
std::string reply(bool value)
{
  return value ? std::string(8192, 'T') : "false client";
}

int main(int argc, char ** argv)
{
  if (argc != 3) return 2;
  rclcpp::init(argc, argv);
  std::string role = argv[1];
  auto node = std::make_shared<rclcpp::Node>("api_" + role);
  using Service = std_srvs::srv::SetBool;
  if (role == "late") {
    // Hold the first request across cancellation and client replacement.
    // Both clients start at sequence one. Only their identities differ.
    auto server = node->create_service<Service>(
      argv[2], [](std::shared_ptr<Service::Request>, std::shared_ptr<Service::Response>) {});
    auto client = node->create_client<Service>(argv[2]);
    auto send = [&](bool value) {
      auto req = std::make_shared<Service::Request>();
      req->data = value;
      return client->async_send_request(req);
    };
    auto take = [&](rmw_request_id_t & id, bool expected) {
      Service::Request request;
      auto until = std::chrono::steady_clock::now() + 5s;
      while (!server->take_request(request, id)) {
        if (std::chrono::steady_clock::now() >= until) return false;
        std::this_thread::sleep_for(1ms);
      }
      return request.data == expected;
    };
    rmw_request_id_t old{}, fresh{};
    auto pending = send(true);
    if (!take(old, true) || !client->remove_pending_request(pending)) return 7;
    client.reset();
    client = node->create_client<Service>(argv[2]);
    auto current = send(false);
    if (!take(fresh, false) || fresh.sequence_number != old.sequence_number) return 8;
    Service::Response response;
    response.success = true;
    response.message = reply(true);
    server->send_response(old, response);
    response.success = false;
    response.message = reply(false);
    server->send_response(fresh, response);
    if (rclcpp::spin_until_future_complete(node, current, 5s) != rclcpp::FutureReturnCode::SUCCESS)
      return 9;
    auto result = current.get();
    if (result->success || result->message != reply(false)) return 10;
  } else if (role == "server") {
    auto server = node->create_service<Service>(
      argv[2],
      [](std::shared_ptr<Service::Request> request, std::shared_ptr<Service::Response> response) {
        response->success = request->data;
        response->message = reply(request->data);
      });
    rclcpp::spin(node);
  } else {
    auto client = node->create_client<Service>(argv[2]);
    auto until = std::chrono::steady_clock::now() + 5s;
    auto ready = [&] {
      if (!client->service_is_ready() || node->count_services(argv[2]) != 1 ||
          node->count_clients(argv[2]) != 2 ||
          node->get_servers_info_by_service(argv[2]).size() != 1 ||
          node->get_clients_info_by_service(argv[2]).size() != 2)
        return false;
      const auto services = node->get_service_names_and_types_by_node("api_server", "/");
      auto service = services.find(argv[2]);
      return service != services.end() && service->second.size() == 1 &&
             service->second.front() == "std_srvs/srv/SetBool";
    };
    while (!ready()) {
      if (std::chrono::steady_clock::now() >= until) {
        std::cerr << role << " expected one server and two clients, saw "
                  << node->count_services(argv[2]) << " and " << node->count_clients(argv[2])
                  << std::endl;
        return 6;
      }
      std::this_thread::sleep_for(10ms);
    }
    // Neither client may finish before its peer has checked the same live graph.
    std::ofstream(role).put('1');
    while (!std::filesystem::exists(role == "first" ? "second" : "first")) {
      if (std::chrono::steady_clock::now() >= until) return 3;
      std::this_thread::sleep_for(1ms);
    }
    // Both clients reuse the same sequence numbers. Keep two requests in flight per client.
    const bool first = role == "first";
    auto send = [&](bool value) {
      auto req = std::make_shared<Service::Request>();
      req->data = value;
      return client->async_send_request(req);
    };
    auto a = send(first);
    auto b = send(!first);
    auto matches = [&](auto & future, bool expected) {
      if (rclcpp::spin_until_future_complete(node, future, 5s) != rclcpp::FutureReturnCode::SUCCESS)
        return false;
      auto res = future.get();
      return res->success == expected && res->message == reply(expected);
    };
    if (!matches(b, !first) || !matches(a, first)) return 5;
  }
  node.reset();
  rclcpp::shutdown();
  return 0;
}
