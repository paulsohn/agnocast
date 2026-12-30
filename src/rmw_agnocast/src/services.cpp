#include "endpoints.hpp"
#include "graph.hpp"
#include "serialized_message.hpp"

#include <rmw/qos_profiles.h>
#include <rosidl_runtime_c/type_description/type_description__struct.h>
#include <sys/stat.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <map>
#include <thread>

namespace
{
using namespace rmw_agnocast;
using endpoints::RpcFrame;
constexpr size_t payload_offset = sizeof(RpcFrame) + sizeof(endpoints::SampleHeader);

/// Private RPC routes use the same retirement protocol as public endpoints.
struct RetireRoute
{
  const rmw_node_t * node{};
  void operator()(rmw_publisher_t * publisher) const noexcept
  {
    (void)rmw_destroy_publisher(const_cast<rmw_node_t *>(node), publisher);
  }
  void operator()(rmw_subscription_t * subscription) const noexcept
  {
    (void)rmw_destroy_subscription(const_cast<rmw_node_t *>(node), subscription);
  }
};
using RouteReader = std::unique_ptr<rmw_subscription_t, RetireRoute>;
using RouteWriter = std::unique_ptr<rmw_publisher_t, RetireRoute>;

/// Create a private writer without advertising a ROS topic.
RouteWriter rpc_writer(
  const rmw_node_t * node, const char * name, const rmw_qos_profile_t & qos)
{
  auto * writer = new endpoints::Writer(
    node, nullptr, name, qos, rmw_get_default_publisher_options(), true);
  return {&writer->handle, RetireRoute{node}};
}

/// Create a private reader for the corresponding request or reply route.
RouteReader rpc_reader(
  const rmw_node_t * node, const char * name, const rmw_qos_profile_t & qos)
{
  auto * reader = new endpoints::Reader(
    node, nullptr, name, qos, rmw_get_default_subscription_options(), true);
  return {&reader->handle, RetireRoute{node}};
}


/// Encode identifier bytes as hexadecimal text for use in a route name.
std::string hex(const uint8_t * bytes, size_t size)
{
  constexpr char digits[] = "0123456789abcdef";
  std::string str;
  for (size_t i = 0; i < size; ++i) {
    str += digits[bytes[i] >> 4];
    str += digits[bytes[i] & 15];
  }
  return str;
}
/// A finite automatic service lease advances even while the application executor is idle.
/// Store a monotonic timestamp on the existing process-owned graph record.
bool renew_service_lease(int fd)
{
  timespec times[2]{{0, UTIME_OMIT}, {}};
  return clock_gettime(CLOCK_MONOTONIC, &times[1]) == 0 && futimens(fd, times) == 0;
}

struct ServiceHeartbeat
{
  std::mutex mutex;
  std::condition_variable_any wake;
  std::jthread worker;

  /// Periodically refresh the service lease for the configured liveliness interval.
  ServiceHeartbeat(int fd, std::chrono::nanoseconds duration)
  {
    if (!renew_service_lease(fd)) throw std::runtime_error("cannot initialize service liveliness");
    worker = std::jthread([this, fd, duration](std::stop_token stop) {
      std::unique_lock lock(mutex);
      while (!stop.stop_requested()) {
        wake.wait_for(lock, stop, duration / 3, [] { return false; });
        if (!stop.stop_requested() && !renew_service_lease(fd)) return;
      }
    });
  }
};
struct Rpc
{
  const rmw_node_t * node;
  std::string name, path;
  Lease lease;
  const rosidl_service_type_support_t * ts;
  rmw_qos_profile_t qos;
  rmw_gid_t gid{};
  std::atomic<int64_t> next{1};
  std::mutex mutex;
  // Destruction stops renewal, retires incoming callbacks, then drops writers
  // before the lease disappears. Partial construction follows the same order.
  std::map<std::string, RouteWriter> replies;
  RouteWriter writer;
  RouteReader reader;
  std::unique_ptr<ServiceHeartbeat> heartbeat;

  /// Set up native request and response routing for a client or service.
  Rpc(
    const rmw_node_t * n, const char * service, const rosidl_service_type_support_t * support,
    const rmw_qos_profile_t & q)
  : node(n), name(service), ts(support), qos(q)
  {
    if (
      !ts->request_typesupport || !ts->response_typesupport || !ts->get_type_hash_func ||
      !ts->get_type_description_func)
      throw std::runtime_error("service needs request/response typesupport and a type hash");
    auto hash = ts->get_type_hash_func(ts);
    if (!hash || !hash->version) throw std::runtime_error("service type has no hash");
    if (name.empty()) throw std::invalid_argument("empty service name");
    resolve_defaults(qos);
    if (rmw_time_equal(qos.deadline, RMW_QOS_DEADLINE_BEST_AVAILABLE))
      qos.deadline = rmw_qos_profile_services_default.deadline;
    if (
      rmw_time_equal(
        qos.liveliness_lease_duration, RMW_QOS_LIVELINESS_LEASE_DURATION_BEST_AVAILABLE))
      qos.liveliness_lease_duration = rmw_qos_profile_services_default.liveliness_lease_duration;
    path = name + "/h" + hex(hash->value, sizeof(hash->value));
    // Request and response reverse the offer and request, so both directions require equal periods.
    if (deadline_ns(qos.deadline) != INT64_MAX)
      path += "/deadline" + std::to_string(deadline_ns(qos.deadline));
    auto lease_ns = deadline_ns(qos.liveliness_lease_duration);
    if (lease_ns != INT64_MAX) {
      if (lease_ns < 1000000) throw std::invalid_argument("service lease must be at least 1 ms");
      path += "/lease" + std::to_string(lease_ns) + "/r" + std::to_string(qos.reliability) + "/d" +
              std::to_string(qos.durability);
    }
  }
  /// Called under mutex through send. A new client is an opportunity to
  /// drop routes with no reader. A failed insertion retires the new writer.
  rmw_publisher_t * reply_writer(const rmw_request_id_t & request)
  {
    auto key = hex(request.writer_guid, sizeof(request.writer_guid));
    auto found = replies.find(key);
    if (found != replies.end()) return found->second.get();
    for (auto it = replies.begin(); it != replies.end();) {
      size_t matched;
      if (rmw_publisher_count_matched_subscriptions(it->second.get(), &matched) == RMW_RET_OK &&
          !matched)
        it = replies.erase(it);
      else
        ++it;
    }
    auto route = rpc_writer(node, (path + "/c" + key).c_str(), qos);
    return replies.emplace(std::move(key), std::move(route)).first->second.get();
  }
};
/// Create an RPC endpoint pair and its public client or service handle.
template <class Handle>
Handle * create(
  const rmw_node_t * n, const rosidl_service_type_support_t * ts, const char * name,
  const rmw_qos_profile_t * qos)
{
  if (!n || n->implementation_identifier != id || !ts || !name || !qos) return nullptr;
  if (!qos->avoid_ros_namespace_conventions && !valid_ros_topic(name)) return nullptr;
  if (!get_service_typesupport_handle(ts, "rosidl_typesupport_introspection_cpp")) {
    rmw_reset_error();
    if (!get_service_typesupport_handle(ts, "rosidl_typesupport_introspection_c")) {
      RMW_SET_ERROR_MSG("missing generated service type support");
      return nullptr;
    }
  }
  try {
    auto ep = std::make_unique<Rpc>(n, name, ts, *qos);
    if constexpr (std::is_same_v<Handle, rmw_client_t>) {
      ep->writer = rpc_writer(n, (ep->path + "/request").c_str(), ep->qos);
      if (rmw_get_gid_for_publisher(ep->writer.get(), &ep->gid) != RMW_RET_OK) return nullptr;
      ep->reader =
        rpc_reader(n, (ep->path + "/c" + hex(ep->gid.data, sizeof(ep->gid.data))).c_str(), ep->qos);
    } else
      ep->reader = rpc_reader(n, (ep->path + "/request").c_str(), ep->qos);
    const auto * desc = ts->get_type_description_func(ts);
    rmw_qos_profile_t actual{};
    if (!desc || rmw_subscription_get_actual_qos(ep->reader.get(), &actual) != RMW_RET_OK)
      return nullptr;
    ep->qos = actual;  // Also used to construct each per-client response writer.
    ep->lease.announce(
      n, std::is_same_v<Handle, rmw_client_t> ? 'C' : 'V', name,
      desc->type_description.type_name.data, ts->get_type_hash_func(ts), &actual,
      ep->writer ? &ep->gid : nullptr);
    if constexpr (std::is_same_v<Handle, rmw_service_t>) {
      auto ns = deadline_ns(actual.liveliness_lease_duration);
      if (ns != INT64_MAX)
        ep->heartbeat =
          std::make_unique<ServiceHeartbeat>(ep->lease.descriptor(), std::chrono::nanoseconds(ns));
    }
    auto handle = new Handle{id, ep.get(), ep->name.c_str()};
    ep.release();
    return handle;
  } catch (const std::exception & e) {
    RMW_SET_ERROR_MSG(e.what());
    return nullptr;
  }
}
/// Validate ownership and release the service or client handle.
template <class H>
rmw_ret_t destroy(rmw_node_t * n, H * h)
{
  if (!n || !h) {
    RMW_SET_ERROR_MSG("RPC endpoint destruction requires a node and an endpoint");
    return RMW_RET_INVALID_ARGUMENT;
  }
  if (n->implementation_identifier != id || h->implementation_identifier != id) {
    RMW_SET_ERROR_MSG("RPC endpoint or node belongs to a different middleware implementation");
    return RMW_RET_INCORRECT_RMW_IMPLEMENTATION;
  }
  auto * ep = static_cast<Rpc *>(h->data);
  if (!ep || ep->node != n) {
    RMW_SET_ERROR_MSG("node does not own this RPC endpoint");
    return RMW_RET_INVALID_ARGUMENT;
  }
  delete ep;
  delete h;
  return RMW_RET_OK;
}
/// Serialize the RPC payload and send it with its request identity.
rmw_ret_t send(
  rmw_publisher_t * pub, const rosidl_message_type_support_t * ts, const rmw_request_id_t & id,
  const void * msg)
{
  try {
    SerializedMessage bytes;
    auto & data = bytes.data;
    auto ret = rmw_serialize(msg, ts, &data);
    if (ret != RMW_RET_OK) return ret;
    if (data.buffer_length > SIZE_MAX - payload_offset) {
      RMW_SET_ERROR_MSG("service payload too large");
      return RMW_RET_ERROR;
    }
    auto & writer = *static_cast<endpoints::Writer *>(pub->data);
#ifdef AGNOCAST_IOX_EXPERIMENT
    // Reply writers are created on demand. An existing client can still
    // be connecting when the server sends its first volatile response.
    if (!writer.publisher.wait_for_announced_reader()) {
      RMW_SET_ERROR_MSG("RPC reader handshake timed out");
      return RMW_RET_ERROR;
    }
#endif
    auto loan = writer.publisher.borrow_loaned_message(payload_offset + data.buffer_length);
    new (loan.get()) RpcFrame{id, data.buffer_length};
    std::memcpy(static_cast<uint8_t *>(loan.get()) + payload_offset, data.buffer, data.buffer_length);
    writer.send(std::move(loan));
    return RMW_RET_OK;
  } catch (const std::exception & e) {
    RMW_SET_ERROR_MSG(e.what());
    return RMW_RET_ERROR;
  }
}
/// Take a native RPC envelope and deserialize its payload for the caller.
rmw_ret_t receive(
  Rpc * ep, const rosidl_message_type_support_t * ts, rmw_service_info_t * info, void * msg,
  bool * taken)
{
  if (!ep || !info || !msg || !taken) return RMW_RET_INVALID_ARGUMENT;
  *taken = false;
  auto & reader = *static_cast<endpoints::Reader *>(ep->reader->data);
  reader.before_take();
  // Hold the loan through deserialization without blocking other readers in this context.
  endpoints::Loan loan;
  {
    std::lock_guard lock(reader.context->mutex);
    if (reader.failure) return reader.report_failure();
    const auto * sample = reader.samples.front();
    if (!sample) return RMW_RET_OK;
    info->source_timestamp = sample->header.stamp;
    info->received_timestamp = sample->received;
    loan = reader.samples.extract();
  }
  const auto & frame = *static_cast<const RpcFrame *>(loan.get());
  rmw_serialized_message_t bytes{};
  // The RMW byte descriptor has a mutable pointer even for read-only input.
  bytes.buffer = const_cast<uint8_t *>(static_cast<const uint8_t *>(loan.get()) + payload_offset);
  bytes.buffer_length = bytes.buffer_capacity = frame.size;
  auto ret = rmw_deserialize(&bytes, ts, msg);
  if (ret == RMW_RET_OK) {
    info->request_id = frame.request;
    *taken = true;
  }
  return ret;
}
}  // namespace
bool rmw_agnocast::rpc_ready(void * ep)
{
  return ready(static_cast<Rpc *>(ep)->reader->data);
}
/// Create a service server that can receive requests from and send replies to a service client.
rmw_service_t * rmw_create_service(
  const rmw_node_t * n, const rosidl_service_type_support_t * t, const char * s,
  const rmw_qos_profile_t * q)
{
  return create<rmw_service_t>(n, t, s, q);
}
/// Create a service client that can send requests to and receive replies from a service server.
rmw_client_t * rmw_create_client(
  const rmw_node_t * n, const rosidl_service_type_support_t * t, const char * s,
  const rmw_qos_profile_t * q)
{
  return create<rmw_client_t>(n, t, s, q);
}
/// Destroy and unregister a service server from its node.
rmw_ret_t rmw_destroy_service(rmw_node_t * n, rmw_service_t * h)
{
  return destroy(n, h);
}
/// Destroy and unregister a service client from its node.
rmw_ret_t rmw_destroy_client(rmw_node_t * n, rmw_client_t * h)
{
  return destroy(n, h);
}
/// Take an incoming ROS service request.
rmw_ret_t rmw_take_request(
  const rmw_service_t * h, rmw_service_info_t * info, void * msg, bool * taken)
{
  if (auto ret = check_initialized_handle(h); ret != RMW_RET_OK) return ret;
  auto ep = static_cast<Rpc *>(h->data);
  return ep ? receive(ep, ep->ts->request_typesupport, info, msg, taken) : RMW_RET_INVALID_ARGUMENT;
}
/// Take an incoming ROS service response.
rmw_ret_t rmw_take_response(
  const rmw_client_t * h, rmw_service_info_t * info, void * msg, bool * taken)
{
  if (auto ret = check_initialized_handle(h); ret != RMW_RET_OK) return ret;
  auto ep = static_cast<Rpc *>(h->data);
  return ep ? receive(ep, ep->ts->response_typesupport, info, msg, taken)
            : RMW_RET_INVALID_ARGUMENT;
}
/// Send a ROS service request.
rmw_ret_t rmw_send_request(const rmw_client_t * h, const void * msg, int64_t * seq)
{
  if (auto ret = check_initialized_handle(h); ret != RMW_RET_OK) return ret;
  auto ep = static_cast<Rpc *>(h->data);
  if (!ep || !msg || !seq) return RMW_RET_INVALID_ARGUMENT;
  rmw_request_id_t id{};
  std::memcpy(id.writer_guid, ep->gid.data, sizeof(id.writer_guid));
  id.sequence_number = ep->next++;
  auto ret = send(ep->writer.get(), ep->ts->request_typesupport, id, msg);
  if (ret == RMW_RET_OK) *seq = id.sequence_number;
  return ret;
}
/// Send a ROS service response.
rmw_ret_t rmw_send_response(const rmw_service_t * h, rmw_request_id_t * id, void * msg)
{
  if (auto ret = check_initialized_handle(h); ret != RMW_RET_OK) return ret;
  auto ep = static_cast<Rpc *>(h->data);
  if (!ep || !msg || !id) return RMW_RET_INVALID_ARGUMENT;
  try {
    std::lock_guard lock(ep->mutex);
    return send(ep->reply_writer(*id), ep->ts->response_typesupport, *id, msg);
  } catch (const std::exception & e) {
    RMW_SET_ERROR_MSG(e.what());
    return RMW_RET_ERROR;
  }
}
/// Check if a service server is available for the given service client.
rmw_ret_t rmw_service_server_is_available(
  const rmw_node_t * n, const rmw_client_t * h, bool * available)
{
  if (auto ret = check_initialized_handle(h); ret != RMW_RET_OK) return ret;
  auto ep = static_cast<Rpc *>(h->data);
  if (auto ret = check_initialized_handle(n); ret != RMW_RET_OK) return ret;
  if (!ep || ep->node != n || !available) return RMW_RET_INVALID_ARGUMENT;
  size_t matched;
  auto ret = rmw_publisher_count_matched_subscriptions(ep->writer.get(), &matched);
  if (ret != RMW_RET_OK) return ret;
  *available = matched > 0;
  if (*available && deadline_ns(ep->qos.liveliness_lease_duration) != INT64_MAX)
    return live_service_lease(n, ep->name, ep->ts->get_type_hash_func(ep->ts), ep->qos, available);
  return RMW_RET_OK;
}
/// Get the globally unique identifier (GID) of a service client.
rmw_ret_t rmw_get_gid_for_client(const rmw_client_t * h, rmw_gid_t * gid)
{
  if (auto ret = check_initialized_handle(h); ret != RMW_RET_OK) return ret;
  auto ep = static_cast<Rpc *>(h->data);
  if (!ep || !gid) return RMW_RET_INVALID_ARGUMENT;
  *gid = ep->gid;
  return RMW_RET_OK;
}
/// Retrieve the actual qos settings of the client's request publisher.
rmw_ret_t rmw_client_request_publisher_get_actual_qos(const rmw_client_t * h, rmw_qos_profile_t * q)
{
  if (auto ret = check_initialized_handle(h); ret != RMW_RET_OK) return ret;
  auto ep = static_cast<Rpc *>(h->data);
  return ep ? rmw_publisher_get_actual_qos(ep->writer.get(), q) : RMW_RET_INVALID_ARGUMENT;
}
/// Retrieve the actual qos settings of the client's response subscription.
rmw_ret_t rmw_client_response_subscription_get_actual_qos(
  const rmw_client_t * h, rmw_qos_profile_t * q)
{
  if (auto ret = check_initialized_handle(h); ret != RMW_RET_OK) return ret;
  auto ep = static_cast<Rpc *>(h->data);
  return ep ? rmw_subscription_get_actual_qos(ep->reader.get(), q) : RMW_RET_INVALID_ARGUMENT;
}
/// Retrieve the actual qos settings of the service's request subscription.
rmw_ret_t rmw_service_request_subscription_get_actual_qos(
  const rmw_service_t * h, rmw_qos_profile_t * q)
{
  if (auto ret = check_initialized_handle(h); ret != RMW_RET_OK) return ret;
  auto ep = static_cast<Rpc *>(h->data);
  return ep ? rmw_subscription_get_actual_qos(ep->reader.get(), q) : RMW_RET_INVALID_ARGUMENT;
}
/// Retrieve the actual qos settings of the service's response publisher.
rmw_ret_t rmw_service_response_publisher_get_actual_qos(
  const rmw_service_t * h, rmw_qos_profile_t * q)
{
  if (auto ret = check_initialized_handle(h); ret != RMW_RET_OK) return ret;
  auto ep = static_cast<Rpc *>(h->data);
  if (!ep || !q) return RMW_RET_INVALID_ARGUMENT;
  *q = ep->qos;
  return RMW_RET_OK;
}
/// Set the on new response callback function for the client.
rmw_ret_t rmw_client_set_on_new_response_callback(
  rmw_client_t * h, rmw_event_callback_t callback, const void * data)
{
  if (auto ret = check_initialized_handle(h); ret != RMW_RET_OK) return ret;
  auto ep = static_cast<Rpc *>(h->data);
  return ep ? rmw_subscription_set_on_new_message_callback(ep->reader.get(), callback, data)
            : RMW_RET_INVALID_ARGUMENT;
}
/// Set the on new request callback function for the service.
rmw_ret_t rmw_service_set_on_new_request_callback(
  rmw_service_t * h, rmw_event_callback_t callback, const void * data)
{
  if (auto ret = check_initialized_handle(h); ret != RMW_RET_OK) return ret;
  auto ep = static_cast<Rpc *>(h->data);
  return ep ? rmw_subscription_set_on_new_message_callback(ep->reader.get(), callback, data)
            : RMW_RET_INVALID_ARGUMENT;
}
