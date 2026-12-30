#pragma once

#include "filter.hpp"
#include "graph.hpp"
#include "reservation_policy.hpp"
#include "sample_queue.hpp"

#include <agnocast/ipc_publisher.hpp>
#include <agnocast_buffer/reserve.hpp>
#include <rosidl_buffer/buffer.hpp>
#include <rcpputils/shared_library.hpp>

#include <atomic>
#include <chrono>
#include <exception>
#include <list>
#include <map>
#include <optional>

namespace rmw_agnocast
{
namespace endpoints __attribute__((visibility("hidden")))
{
using rosidl_typesupport_introspection_cpp::MessageMembers;

/// A prepared frame stores primitive spans followed by counted strings and message sequences.
/// Other writers keep the original CDR representation. Only the sender owns the vectors.
struct BufferFrame
{
  std::vector<uint8_t> metadata;
  std::vector<std::vector<uint8_t>> payloads;
  bool prepared{};
};

/// Private service loan layout is RpcFrame, SampleHeader, then inline CDR bytes.
struct RpcFrame
{
  rmw_request_id_t request;
  size_t size;
};

struct BufferPlan;
/// Prepare metadata access once. Runtime-dependent Buffer locations use generic conversion.
std::shared_ptr<const BufferPlan> make_buffer_plan(const MessageMembers & members);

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
  std::shared_ptr<const BufferPlan> buffer_plan;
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
  /// The attached field holds only a weak reference to this capability.
  std::shared_ptr<agnocast_buffer::detail::Request> request;
  bool hinted{};
  /// Try a bounded shared allocation without changing the generated field length.
  void reserve(rosidl::Buffer<uint8_t> & buffer, size_t requested, size_t available);
  /// Both explicit reuse and final transfer require the same allocation.
  bool owns_storage(const std::vector<uint8_t> & storage) const;
  /// Check that the original pool allocation survived resizing or backend replacement.
  bool can_transfer(rosidl::Buffer<uint8_t> & buffer) const;
  uintptr_t address{};
  size_t capacity{};
};

struct RetiredWriter;
struct SharedLayout;

struct Writer : Endpoint
{
  // Reserve one queue node while creation can still fail cleanly.
  std::list<RetiredWriter> retirement;
  agnocast::IpcPublisher publisher;
  rmw_gid_t gid{};
  std::mutex send_mutex;
  uint64_t sequence{};
  rmw_publisher_t handle{};

  /// Hand out a staged or shared message after registering its owner.
  rmw_ret_t borrow_for_application(void ** message);
  /// Consume a registered application loan once, on any completing thread.
  rmw_ret_t finish_application_loan(void * message, bool publish);

private:
  std::mutex loan_mutex;
  bool fixed_loan{};
  std::unique_ptr<SharedLayout> layout;
  struct SharedLoan
  {
    // Acquire the scope before moving the message. If allocation fails, the
    // caller still owns the original loan and can cancel it.
    agnocast::PublisherAllocationScope scope;
    agnocast::ipc_shared_ptr<void> message;
    SharedLoan(agnocast::ipc_shared_ptr<void> && loan, bool route)
    : scope(route), message(std::move(loan)) {}
  };
  std::map<void *, SharedLoan> borrowed;

  std::optional<size_t> buffer_offset;
  ReservationPolicy reservations;
  bool request_reservation(void * message, rosidl::Buffer<uint8_t> & field, size_t bytes);
  size_t remaining_budget() const { return ReservationPolicy::budget - reserved_bytes; }
  size_t reserved_bytes{};  // Includes extracted loans until publish or cancellation completes.
  std::map<void *, std::unique_ptr<LocalPublisherLoan>> local_loans;
  /// Locate the direct byte field selected by C++ introspection.
  rosidl::Buffer<uint8_t> & loan_buffer(void * msg) const
  {
    return *reinterpret_cast<rosidl::Buffer<uint8_t> *>(
      static_cast<char *>(msg) + *buffer_offset);
  }

  /// Process a detached local loan without holding the map lock across backend code.
  rmw_ret_t finish_local(std::unique_ptr<LocalPublisherLoan> loan, bool publish);

public:
  /// Allocate and initialize a native loan suitable for the writer's message representation.
  agnocast::ipc_shared_ptr<void> borrow();
  /// Publish serialized message bytes in a native shared-memory loan.
  void publish_bytes(
    const rmw_serialized_message_t & bytes,
    const std::vector<const rosidl::Buffer<uint8_t> *> & fields = {},
    rosidl::Buffer<uint8_t> * transferable = nullptr, const void * source = nullptr);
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
  // Native subscriptions must still exist when queued and held loans release their references.
  TransportReader transport;
  // Protected by context->mutex, like the queue. A failed receiver must wake waiters.
  std::exception_ptr failure;
  bool failure_reported{};
  // Route acquisition runs outside the context lock, including in already armed waits.
  std::atomic<bool> terminal{};
  SampleQueue samples;
  std::shared_ptr<Event> admission_loss;
  Filter filter;
  std::recursive_mutex callback_mutex;
  rmw_event_callback_t callback{};
  const void * callback_data{};
  size_t unreported{};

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
  rmw_ret_t report_failure();
  /// A direct reader has no background spin thread. Acquire native samples if its queue is empty.
  void before_take();
  /// Stop native acquisition and join the worker before releasing queued samples.
  ~Reader();
};
}  // namespace endpoints
}  // namespace rmw_agnocast
