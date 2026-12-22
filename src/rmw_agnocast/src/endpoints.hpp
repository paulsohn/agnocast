#pragma once

#include "filter.hpp"
#include "graph.hpp"
#include "transport.hpp"

#include <agnocast/ipc_publisher.hpp>
#include <rosidl_buffer/buffer.hpp>
#include <rcpputils/shared_library.hpp>

#include <atomic>
#include <chrono>
#include <deque>
#include <exception>
#include <list>
#include <map>
#include <optional>

namespace rmw_agnocast
{
namespace endpoints __attribute__((visibility("hidden")))
{
using rosidl_typesupport_introspection_cpp::MessageMembers;

/// Read the monotonic clock in nanoseconds for local expiry checks.
inline int64_t monotonic_ns()
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
           std::chrono::steady_clock::now().time_since_epoch())
    .count();
}
/// Read the system clock in nanoseconds for ROS message timestamps.
inline int64_t system_ns()
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
           std::chrono::system_clock::now().time_since_epoch())
    .count();
}

/// Replace default QoS policy values with the native endpoint settings.
void resolve_defaults(rmw_qos_profile_t & qos);

/// Cross-process data contains only vectors. Never send a Buffer vtable or shared_ptr.
struct BufferFrame
{
  // Full CDR for C/serialized writers, otherwise CDR with empty payload slots.
  std::vector<uint8_t> cdr;
  std::vector<std::vector<uint8_t>> payloads;
};

/// Private service loan layout is RpcFrame, SampleHeader, then inline CDR bytes.
struct RpcFrame
{
  rmw_request_id_t request;
  size_t size;
};

struct Endpoint
{
  std::string topic, type, route;
  const rosidl_message_type_support_t * application_ts;
  const rmw_node_t * owner_node;
  std::map<rmw_event_type_t, std::shared_ptr<Event>> events;
  std::mutex events_mutex;
  Lease lease;
  std::shared_ptr<Deadline> deadline;
  bool internal;
  bool cdr_wire{};
  /// Return whether the wire object uses the native ROS C++ message layout.
  bool typed_wire() const { return !internal && !cdr_wire; }
  /// Return the size of the wire object itself, excluding separately allocated payloads.
  size_t wire_size() const
  {
    if (internal) return sizeof(RpcFrame);
    return cdr_wire ? sizeof(BufferFrame) : members->size_of_;
  }
  /// Set up deadline tracking for this endpoint's requested or offered interval.
  void configure_deadline(bool publisher);
  std::shared_ptr<rcpputils::SharedLibrary> library;
  const rosidl_message_type_support_t * native_ts;
  const MessageMembers * members{};
  rmw_qos_profile_t qos;
  // KEEP_ALL counts successful writes for a durable publisher, unread loans across routes for a reader.
  uint32_t history_limit{};
  const int64_t deadline_period;
  /// Resolve the native representation and type support for the requested ROS endpoint.
  Endpoint(
    const rmw_node_t * owner, const rosidl_message_type_support_t * ts, const char * name,
    const rmw_qos_profile_t & requested, bool rpc);
  /// Stop deadline tracking and detach callbacks before releasing endpoint state.
  ~Endpoint();
  /// Translate the endpoint QoS into the history settings used by the native route.
  rmw_qos_profile_t transport_qos(bool reader = false) const;
};
struct SampleHeader
{
  uint8_t gid[RMW_GID_STORAGE_SIZE];
  int64_t offered_deadline;
  int64_t expiry;
  int64_t stamp;
  uint64_t sequence;
};
struct QueuedSample
{
  Loan loan;
  SampleHeader header;
  int64_t received;
  uint64_t sequence;
  /// Build RMW message metadata from the queued sample's publication and reception records.
  rmw_message_info_t info() const
  {
    rmw_message_info_t out{};
    out.source_timestamp = header.stamp;
    out.received_timestamp = received;
    out.publication_sequence_number = header.sequence;
    out.reception_sequence_number = sequence;
    out.publisher_gid.implementation_identifier = id;
    std::memcpy(out.publisher_gid.data, header.gid, sizeof(header.gid));
    return out;
  }
};
/// Temporary generated C++ object for the metadata codec and C/serialized readers.
class LocalMessage
{
  const MessageMembers & members_;
  std::unique_ptr<unsigned char[]> bytes_;

public:
  explicit LocalMessage(const MessageMembers & members)
  : members_(members), bytes_(new unsigned char[members.size_of_])
  {
    members_.init_function(bytes_.get(), rosidl_runtime_cpp::MessageInitialization::ALL);
  }
  ~LocalMessage() { members_.fini_function(bytes_.get()); }
  void * get() const { return bytes_.get(); }
};

struct LocalPublisherLoan
{
  explicit LocalPublisherLoan(const MessageMembers & members) : message(members) {}
  LocalMessage message;
  /// Try a bounded shared allocation without changing the generated field length.
  void reserve(rosidl::Buffer<uint8_t> & buffer, size_t requested, size_t available);
  /// Check that the original pool allocation survived resizing or backend replacement.
  bool can_transfer(rosidl::Buffer<uint8_t> & buffer) const;
  uintptr_t address{};
  size_t capacity{};
};

struct RetiredWriter;

struct Writer : Endpoint
{
  // Reserve one queue node while creation can still fail cleanly.
  std::list<RetiredWriter> retirement;
  agnocast::IpcPublisher publisher;
  rmw_gid_t gid{};
  std::mutex send_mutex;
  uint64_t sequence{};
  rmw_publisher_t handle{};
  std::mutex mutex;
  // Only fixed layouts can live in the pool while application code runs on arbitrary threads.
  bool fixed_loan{};
  std::map<void *, agnocast::ipc_shared_ptr<void>> borrowed;

  // Bound speculative pool reservations across outstanding application loans.
  static constexpr size_t reservation_budget = 8 * 1024 * 1024;
  std::optional<size_t> buffer_offset;
  size_t next_capacity{};
  size_t reserved_bytes{};  // Includes extracted loans until publish or cancellation completes.
  std::map<void *, std::unique_ptr<LocalPublisherLoan>> local_loans;
  /// Locate the direct byte field selected by C++ introspection.
  rosidl::Buffer<uint8_t> & loan_buffer(void * msg) const
  {
    return *reinterpret_cast<rosidl::Buffer<uint8_t> *>(
      static_cast<char *>(msg) + *buffer_offset);
  }

  /// Allocate and initialize a native loan suitable for the writer's message representation.
  agnocast::ipc_shared_ptr<void> borrow();
  /// Publish serialized message bytes in a native shared-memory loan.
  void publish_bytes(
    const rmw_serialized_message_t & bytes,
    const std::vector<const rosidl::Buffer<uint8_t> *> & fields = {},
    rosidl::Buffer<uint8_t> * transferable = nullptr);
  /// Destroy the message according to its wire representation and release its storage.
  void destroy(void * p);
  /// Return an unpublished loan and destroy its application-side contents.
  void cancel(agnocast::ipc_shared_ptr<void> && loan);
  /// Set publication metadata and transfer the loan to the native publisher.
  void send(agnocast::ipc_shared_ptr<void> && loan);
  /// Cancel any loans the application still holds when the publisher is destroyed.
  ~Writer();
  /// Create the native publisher and expose its supported loan mode through the RMW handle.
  Writer(
    const rmw_node_t * owner, const rosidl_message_type_support_t * ts, const char * name,
    const rmw_qos_profile_t & q, const rmw_publisher_options_t & options, bool rpc = false);
};
struct Reader : Endpoint
{
  Context * context;
  rmw_subscription_t handle{};
  bool borrow_buffers{};
  uint64_t sequence{};
  // Native subscriptions must still exist when queued and held loans release their references.
  TransportReader transport;
  // Protected by context->mutex, like the queue. A failed receiver must wake waiters.
  std::exception_ptr failure;
  std::deque<QueuedSample> pending;
  // A take may leave this earlier than the actual minimum, never later.
  int64_t earliest_expiry{};
  /// Reclaim expired slots before rejecting or displacing a live sample.
  void reclaim_expired();
  std::shared_ptr<Event> admission_loss;
  Filter filter;
  std::recursive_mutex callback_mutex;
  rmw_event_callback_t callback{};
  const void * callback_data{};
  size_t unreported{};

  // A successful loaned take moves ownership here until the subscriber returns the pointer.
  std::map<const void *, Loan> held;
  // Callback registration can start a worker while an existing wait still polls the routes.
  std::atomic<bool> direct{};
  // Once a callback is installed, keep admission off waiting executor threads.
  std::atomic<bool> worker_only{};
  /// Register native routes for the requested QoS and configure how samples enter the reader queue.
  Reader(
    const rmw_node_t * owner, const rosidl_message_type_support_t * ts, const char * name,
    const rmw_qos_profile_t & q, const rmw_subscription_options_t & options, bool rpc = false);
  /// Apply RMW admission policy and notify waiters for one native loan.
  void admit(Loan sample);
  /// Store the first receive error and wake wait sets even if no sample arrived.
  void fail(std::exception_ptr error);
  /// Report the stored failure on the calling ROS thread with context->mutex held.
  rmw_ret_t report_failure() const;
  /// A direct reader has no background spin thread. Acquire native samples if its queue is empty.
  void before_take();
  /// Caller holds context->mutex. Checking readiness also discards expired samples at the front.
  bool ready();
  /// Stop native acquisition and join the worker before releasing queued samples.
  ~Reader();
};
}  // namespace endpoints
}  // namespace rmw_agnocast
