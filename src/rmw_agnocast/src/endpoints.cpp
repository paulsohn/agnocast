#include "endpoints.hpp"

#include <agnocast/agnocast_ioctl.hpp>
#include <ament_index_cpp/get_package_prefix.hpp>
#include <rcpputils/find_library.hpp>
#include <rosidl_typesupport_introspection_cpp/field_types.hpp>

#include <rcutils/sha256.h>
#include <rosidl_runtime_c/type_description/type_description__struct.h>
#include <dlfcn.h>
#include <link.h>
#include <pthread.h>
#include <sys/random.h>

#include <condition_variable>
#include <system_error>

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <string_view>
#include <filesystem>
#include <mutex>
#include <unordered_map>

namespace rmw_agnocast::endpoints
{
namespace
{
using namespace rosidl_typesupport_introspection_cpp;

std::string sha256_hex(const std::string & name)
{
  rcutils_sha256_ctx_t sha;
  uint8_t digest[RCUTILS_SHA256_BLOCK_SIZE];
  rcutils_sha256_init(&sha);
  rcutils_sha256_update(&sha, reinterpret_cast<const uint8_t *>(name.data()), name.size());
  rcutils_sha256_final(&sha, digest);
  constexpr char digits[] = "0123456789abcdef";
  std::string result;
  result.reserve(sizeof(digest) * 2);
  for (uint8_t byte : digest) {
    result += digits[byte >> 4];
    result += digits[byte & 15];
  }
  return result;
}

/// Read the per-endpoint sample budget once. Zero would disable native reception.
uint32_t transient_history_limit()
{
  const char * value = std::getenv("RMW_AGNOCAST_TRANSIENT_HISTORY_LIMIT");
  if (!value) return 5000;
  const auto end = value + std::string_view(value).size();
  uint32_t limit{};
  const auto result = std::from_chars(value, end, limit);
  if (result.ec != std::errc{} || result.ptr != end || !limit)
    throw std::invalid_argument("RMW_AGNOCAST_TRANSIENT_HISTORY_LIMIT must be a positive uint32");
  return limit;
}

/// Keep one generated dispatcher per library path until the RMW unloads.
/// Dropping the last endpoint would otherwise discard the dispatch table
/// and cause subsequent lookups to allocate backend handles again.
std::shared_ptr<rcpputils::SharedLibrary> cpp_dispatcher(const std::string & path)
{
  static std::mutex mutex;
  static std::unordered_map<std::string, std::shared_ptr<rcpputils::SharedLibrary>> libraries;
  {
    std::lock_guard lock(mutex);
    auto it = libraries.find(path);
    if (it != libraries.end()) return it->second;
  }

  // Constructors and destructors can reenter the loader. If two callers
  // race, drop the extra reference only after releasing the cache lock.
  auto candidate = std::make_shared<rcpputils::SharedLibrary>(path);
  std::lock_guard lock(mutex);
  return libraries.try_emplace(path, candidate).first->second;
}

/// Resolve the generated C++ layout for C clients. The endpoint must keep the library
/// loaded while it uses the returned handle and its introspection callbacks.
const rosidl_message_type_support_t * load_cpp_support(
  const std::string & type, std::shared_ptr<rcpputils::SharedLibrary> & library)
{
  const auto first = type.find('/');
  const auto last = type.rfind('/');
  if (!first || first == last || last == first + 1 || last + 1 == type.size() ||
      type.find('/', first + 1) != last)
    throw std::invalid_argument("expected a generated package/module/type name");

  const auto package = type.substr(0, first);
  std::filesystem::path prefix;
  ament_index_cpp::get_package_prefix(package, prefix);
  const auto path = rcpputils::path_for_library(
    (prefix / "lib").string(), package + "__rosidl_typesupport_cpp");
  if (path.empty()) throw std::runtime_error("missing C++ type support for " + type);
  library = cpp_dispatcher(path);

  // ROSIDL joins the package, module and type with double underscores in the C symbol.
  const auto symbol = "rosidl_typesupport_cpp__get_message_type_support_handle__" + package +
    "__" + type.substr(first + 1, last - first - 1) + "__" + type.substr(last + 1);
  using GetHandle = const rosidl_message_type_support_t * (*)();
  auto get_handle = reinterpret_cast<GetHandle>(library->get_symbol(symbol));
  const auto * handle = get_handle();
  if (!handle) throw std::runtime_error("missing C++ type support handle for " + type);
  return handle;
}

/// Inspect message fields recursively for a ROS buffer.
bool has_buffer(const MessageMembers & m)
{
  for (size_t i = 0; i < m.member_count_; ++i) {
    auto & f = m.members_[i];
    if (
      f.is_rosidl_buffer_ || (f.type_id_ == ROS_TYPE_MESSAGE &&
                              has_buffer(*static_cast<const MessageMembers *>(f.members_->data))))
      return true;
  }
  return false;
}

/// Only inline fields can be filled without the borrowing thread's pool allocator.
bool has_inline_storage(const MessageMembers & members)
{
  for (size_t i = 0; i < members.member_count_; ++i) {
    const auto & f = members.members_[i];
    if (f.is_rosidl_buffer_ || (f.is_array_ && (!f.array_size_ || f.is_upper_bound_)) ||
        f.type_id_ == ROS_TYPE_STRING || f.type_id_ == ROS_TYPE_WSTRING)
      return false;
    if (f.type_id_ == ROS_TYPE_MESSAGE &&
        !has_inline_storage(*static_cast<const MessageMembers *>(f.members_->data)))
      return false;
  }
  return true;
}

}  // namespace

void resolve_defaults(rmw_qos_profile_t & qos)
{
  if (qos.history == RMW_QOS_POLICY_HISTORY_SYSTEM_DEFAULT) {
    qos.history = RMW_QOS_POLICY_HISTORY_KEEP_LAST;
    if (!qos.depth) qos.depth = 10;
  }
  if (qos.reliability == RMW_QOS_POLICY_RELIABILITY_SYSTEM_DEFAULT)
    qos.reliability = RMW_QOS_POLICY_RELIABILITY_RELIABLE;
  if (qos.durability == RMW_QOS_POLICY_DURABILITY_SYSTEM_DEFAULT)
    qos.durability = RMW_QOS_POLICY_DURABILITY_VOLATILE;
  if (qos.liveliness == RMW_QOS_POLICY_LIVELINESS_SYSTEM_DEFAULT)
    qos.liveliness = RMW_QOS_POLICY_LIVELINESS_AUTOMATIC;
}
/// Reject QoS policies the native endpoint cannot honor.
static const char * validate_endpoint_qos(const rmw_qos_profile_t & qos, bool rpc)
{
  if (
    (qos.reliability != RMW_QOS_POLICY_RELIABILITY_RELIABLE &&
     qos.reliability != RMW_QOS_POLICY_RELIABILITY_BEST_EFFORT) ||
    (!rpc && !rmw_time_equal(qos.liveliness_lease_duration, RMW_DURATION_UNSPECIFIED) &&
     !rmw_time_equal(qos.liveliness_lease_duration, RMW_DURATION_INFINITE)) ||
    qos.liveliness != RMW_QOS_POLICY_LIVELINESS_AUTOMATIC)
    return "unsupported native endpoint QoS";
  if (
    ((qos.history != RMW_QOS_POLICY_HISTORY_KEEP_LAST || !qos.depth) &&
     (rpc || qos.history != RMW_QOS_POLICY_HISTORY_KEEP_ALL)) ||
    (qos.durability != RMW_QOS_POLICY_DURABILITY_VOLATILE &&
     qos.durability != RMW_QOS_POLICY_DURABILITY_TRANSIENT_LOCAL))
    return "rmw_agnocast endpoint requires supported durability and KeepLast with positive depth";
  return nullptr;
}

void Endpoint::configure_deadline(bool publisher)
{
  if (deadline_period == INT64_MAX) return;
  if (internal) return;  // RPC has no public deadline event; its frames carry the offered deadline.
  if (members->has_any_key_member_)
    throw std::invalid_argument("finite deadlines require unkeyed topic endpoints");
  auto kind = publisher ? RMW_EVENT_OFFERED_DEADLINE_MISSED : RMW_EVENT_REQUESTED_DEADLINE_MISSED;
  auto event = std::shared_ptr<Event>(
    new Event{state(owner_node->context), topic, type, publisher, qos, kind});
  events.emplace(kind, event);
  deadline = std::make_shared<Deadline>(event);
  if (!publisher) {
    event->requested_timer = deadline;
    observe_event(owner_node, event);
  }
}

Endpoint::Endpoint(
  const rmw_node_t * owner, const rosidl_message_type_support_t * ts, const char * name,
  const rmw_qos_profile_t & requested, bool rpc)
: topic(name),
  application_ts(ts),
  owner_node(owner),
  internal(rpc),
  native_ts(ts),
  qos(requested),
  deadline_period(deadline_ns(requested.deadline))
{
  if (rpc) {
    // The service path already includes the type hash. Version every route, including raw and timed.
    type = "rpc_v4";
  } else {
    auto intro = get_message_typesupport_handle(ts, "rosidl_typesupport_introspection_cpp");
    if (!intro) {
      rmw_reset_error();
      auto c = get_message_typesupport_handle(ts, "rosidl_typesupport_introspection_c");
      if (!c || !ts->get_type_description_func)
        throw std::runtime_error("missing generated type support");
      const auto * desc = ts->get_type_description_func(ts);
      if (!desc || !desc->type_description.type_name.data)
        throw std::runtime_error("no message description");
      native_ts = load_cpp_support(desc->type_description.type_name.data, library);
      intro = get_message_typesupport_handle(native_ts, "rosidl_typesupport_introspection_cpp");
      if (!intro) throw std::runtime_error("canonical C++ introspection unavailable");
    }
    members = static_cast<const MessageMembers *>(intro->data);
    cdr_wire = has_buffer(*members);
    // A C publisher converts to the native C++ layout during a shared loan.
    // Resolve both codecs here so their process-lifetime allocations stay private.
    if (library && !cdr_wire) {
      application_ts = resolve_codec_support(ts);
      native_ts = resolve_codec_support(native_ts);
    } else if (cdr_wire && native_ts == ts) {
      application_ts = resolve_codec_support(ts);
      native_ts = application_ts;
    }
    type = std::string(members->message_namespace_) + "/" + members->message_name_;
    for (auto pos = type.find("::"); pos != std::string::npos; pos = type.find("::"))
      type.replace(pos, 2, "/");
  }
  resolve_defaults(qos);
  if (const char * error = validate_endpoint_qos(qos, rpc)) throw std::runtime_error(error);
  if (qos.history == RMW_QOS_POLICY_HISTORY_KEEP_ALL)
    history_limit = qos.durability == RMW_QOS_POLICY_DURABILITY_TRANSIENT_LOCAL ?
      transient_history_limit() : 256;
  const bool timed_rpc = rpc && (deadline_ns(qos.deadline) != INT64_MAX ||
                                 deadline_ns(qos.liveliness_lease_duration) != INT64_MAX);
  if (qos.avoid_ros_namespace_conventions || timed_rpc) {
    if (topic.empty()) throw std::invalid_argument("empty native endpoint name");
    // Use a fixed-size component: RPC reply names can already approach the native name limit.
    const char * prefix = !qos.avoid_ros_namespace_conventions ? "/_rmw_agnocast/timed_rpc/d"
                          : rpc                                ? "/_rmw_agnocast/raw_rpc/d"
                                                               : "/_rmw_agnocast/raw/d";
    route = std::string(prefix) + std::to_string(owner->context->actual_domain_id) + "/n";
    route += sha256_hex(topic);
    route += "/" + type;
  } else
    route = std::string(rpc ? "/_rmw_agnocast/rpc4/d" : "/_rmw_agnocast/v4/d") +
            std::to_string(owner->context->actual_domain_id) + topic + "/" + type;
  if (cdr_wire) route += "/buffer_v1";
  // Reserve room for the reliability/durability suffix and the terminating NUL.
  if (route.size() + sizeof("/r/t") > TOPIC_NAME_BUFFER_SIZE)
    route = "/_rmw_agnocast/long/" + sha256_hex(route);
}

Endpoint::~Endpoint()
{
  deadline.reset();
  for (auto & entry : events) {
    auto & event = *entry.second;
    std::lock_guard lock(event.callback_mutex);
    event.callback = nullptr;
  }
}

rmw_qos_profile_t Endpoint::transport_qos(bool reader) const
{
  auto native = qos;
  if (qos.history == RMW_QOS_POLICY_HISTORY_KEEP_ALL) {
    const bool durable = qos.durability == RMW_QOS_POLICY_DURABILITY_TRANSIENT_LOCAL;
    if (!reader && (!durable || qos.reliability != RMW_QOS_POLICY_RELIABILITY_RELIABLE ||
                    deadline_ns(qos.lifespan) != INT64_MAX))
      throw std::invalid_argument(
        "KEEP_ALL publishers require reliable transient-local QoS with no expiry");
    native.history = RMW_QOS_POLICY_HISTORY_KEEP_LAST;
    // The driver selects the newest entries across writers. Let Reader::admit see
    // every retained sample so it can keep the oldest and report excess replay.
    native.depth = reader && durable ? UINT32_MAX : history_limit;
  }
  native.avoid_ros_namespace_conventions = false;  // Already applied to the route.
  native.liveliness_lease_duration = {};  // Native automatic liveliness has no lease timer.
  native.deadline = {};
  native.lifespan = {};  // The RMW enforces publisher lifespan at receive and take.
  return native;
}

agnocast::ipc_shared_ptr<void> Writer::borrow()
{
  auto loan =
    publisher.borrow_loaned_message(
      members->size_of_ + sizeof(SampleHeader));
  try {
    members->init_function(loan.get(), rosidl_runtime_cpp::MessageInitialization::ALL);
  } catch (...) {
    publisher.cancel_message(std::move(loan), [](void * p) { ::operator delete(p); });
    throw;
  }
  return loan;
}

void LocalPublisherLoan::reserve(rosidl::Buffer<uint8_t> & buffer, size_t requested, size_t available)
{
  if (!requested || requested > available || !buffer.empty() || buffer.capacity()) return;
  // Only the vector allocation enters the shared pool. The application may
  // fill the message or return it on an entirely different thread.
  struct PoolScope
  {
    PoolScope() { agnocast::increment_borrowed_publisher_num(); }
    ~PoolScope() { agnocast::decrement_borrowed_publisher_num(); }
  };
  try {
    PoolScope scope;
    buffer.reserve(requested);
  } catch (const std::bad_alloc &) {
    return;  // Speculative reservation failed. Ordinary copying is still valid.
  }
  if (buffer.capacity() > available ||
      !agnocast::is_in_local_mempool(buffer.data(), buffer.capacity())) {
    std::vector<uint8_t>().swap(static_cast<std::vector<uint8_t> &>(buffer));
    return;
  }
  address = reinterpret_cast<uintptr_t>(buffer.data());
  capacity = buffer.capacity();
}

bool LocalPublisherLoan::can_transfer(rosidl::Buffer<uint8_t> & buffer) const
{
  // A retained frame owns the vector capacity for its whole lifetime. Copy
  // after a steep size drop to keep that capacity within twice the payload.
  auto * cpu = dynamic_cast<rosidl::CpuBufferImpl<uint8_t> *>(buffer.get_impl());
  return address && cpu && cpu->get_storage().size() >= (capacity + 1) / 2 &&
    cpu->get_storage().capacity() == capacity &&
    reinterpret_cast<uintptr_t>(cpu->get_storage().data()) == address;
}

void Writer::publish_bytes(
  const rmw_serialized_message_t & bytes,
  const std::vector<const rosidl::Buffer<uint8_t> *> & fields,
  rosidl::Buffer<uint8_t> * transferable)
{
  auto loan = publisher.borrow_loaned_message(wire_size() + sizeof(SampleHeader));
  auto * frame = new (loan.get()) BufferFrame;
  try {
    frame->cdr.assign(bytes.buffer, bytes.buffer + bytes.buffer_length);
    // Allocate every payload inside the active publisher pool.
    frame->payloads.reserve(fields.size());
    for (const auto * field : fields) {
      if (field == transferable) {
        auto & storage = static_cast<std::vector<uint8_t> &>(*transferable);
        frame->payloads.push_back(std::move(storage));
      } else {
        frame->payloads.push_back(field->to_vector());
      }
    }
  } catch (...) {
    publisher.cancel_message(std::move(loan), [this](void * p) { destroy(p); });
    throw;
  }
  send(std::move(loan));
}

void Writer::destroy(void * p)
{
  if (internal)
    std::destroy_at(static_cast<RpcFrame *>(p));
  else if (cdr_wire)
    std::destroy_at(static_cast<BufferFrame *>(p));
  else
    members->fini_function(p);
  ::operator delete(p);
}

void Writer::cancel(agnocast::ipc_shared_ptr<void> && loan)
{
  publisher.cancel_message(std::move(loan), [this](void * p) { destroy(p); });
}

void Writer::send(agnocast::ipc_shared_ptr<void> && loan)
{
  std::lock_guard lock(send_mutex);
  // Under the same lock as sequence assignment, refuse the next write before
  // native KEEP_LAST can evict a sample still owed to a future late joiner.
  if (history_limit && sequence >= history_limit) {
    cancel(std::move(loan));
    throw std::runtime_error("KEEP_ALL publisher exhausted RMW_AGNOCAST_TRANSIENT_HISTORY_LIMIT");
  }
  SampleHeader header{};
  std::memcpy(header.gid, gid.data, sizeof(header.gid));
  header.offered_deadline = deadline_period;
  header.sequence = ++sequence;
  header.stamp = system_ns();
  auto duration = rmw_time_total_nsec(qos.lifespan);
  if (duration) {
    auto now = monotonic_ns();
    if (duration < INT64_MAX - now) header.expiry = now + duration;
  }
  std::memcpy(static_cast<char *>(loan.get()) + wire_size(), &header, sizeof(header));
  try {
    publisher.publish(std::move(loan), [this](void * p) { destroy(p); });
  } catch (const agnocast::PublishRejected &) {
    // The send lock still protects both numbering and KEEP_ALL accounting.
    --sequence;
    throw;
  }
  if (deadline) deadline->sample();
}

// An endpoint can disappear before a remote reader returns a sample. Retain
// only the transport registration and the code needed to destroy its payload.
struct RetiredWriter
{
  using Finalizer = void (*)(void *);
  struct CloseModule
  {
    void operator()(void * handle) const { dlclose(handle); }
  };
  std::unique_ptr<void, CloseModule> module;
  Finalizer finalize;
  std::optional<agnocast::TypeErasedPublisher> publisher;

  explicit RetiredWriter(const Writer & writer)
  {
    if (writer.internal) {
      finalize = [](void * p) { std::destroy_at(static_cast<RpcFrame *>(p)); };
    } else if (writer.cdr_wire) {
      finalize = [](void * p) { std::destroy_at(static_cast<BufferFrame *>(p)); };
    } else {
      // The application can unload its type support as soon as the writer closes.
      finalize = writer.members->fini_function;
      Dl_info info{};
      void * map = nullptr;
      if (!dladdr1(reinterpret_cast<void *>(finalize), &info, &map, RTLD_DL_LINKMAP))
        throw std::runtime_error("cannot locate message finalizer");
      // The main executable has an empty link-map name and cannot be unloaded.
      // A failed lookup for a shared object must never be treated as equivalent.
      if (static_cast<const link_map *>(map)->l_name[0] == '\0') return;
      auto * handle = dlopen(info.dli_fname, RTLD_LAZY | RTLD_NOLOAD);
      if (!handle) throw std::runtime_error("cannot retain message finalizer");
      module.reset(handle);
    }
  }

  bool pending()
  {
    return publisher->remove_and_release([this](void * p) {
      finalize(p);
      ::operator delete(p);
    });
  }
};

namespace
{
// Reserve one sleeping worker before the first writer can hand out a loan.
// Resource exhaustion can then fail creation instead of stranding a finalizer.
// Never hold the queue mutex across an ioctl or a user message destructor.
class HistoryReturns
{
  std::mutex mutex_;
  std::condition_variable changed_;
  std::list<RetiredWriter> incoming_;
  bool stopping_{};
  pthread_t worker_{};
  std::once_flag pin_;
  inline static const char anchor_{};

  void run()
  {
    std::list<RetiredWriter> pending;
    std::unique_lock lock(mutex_);
    while (!stopping_) {
      if (pending.empty()) {
        changed_.wait(lock, [this] { return stopping_ || !incoming_.empty(); });
      } else {
        changed_.wait_for(lock, std::chrono::milliseconds(5), [this] { return stopping_; });
      }
      pending.splice(pending.end(), incoming_);
      lock.unlock();
      pending.remove_if([](RetiredWriter & item) { return !item.pending(); });
      lock.lock();
    }
  }

  static void pin_library()
  {
    // A remote reader can outlive the last local context. Once cleanup is
    // asynchronous, keep this worker's code resident until process exit.
    // Joining it from dlclose can deadlock when it releases a type library.
    Dl_info info{};
    if (!dladdr(&anchor_, &info))
      throw std::runtime_error("cannot locate history cleanup library");
    auto * handle = dlopen(info.dli_fname, RTLD_LAZY | RTLD_NOLOAD | RTLD_NODELETE);
    if (!handle) throw std::runtime_error("cannot retain history cleanup library");
    dlclose(handle);
  }

  HistoryReturns()
  {
    const int rc = pthread_create(&worker_, nullptr, [](void * self) -> void * {
      static_cast<HistoryReturns *>(self)->run();
      return nullptr;
    }, this);
    if (rc) throw std::system_error(rc, std::generic_category(), "start publisher history worker");
  }

public:
  static HistoryReturns & instance()
  {
    static HistoryReturns returns;
    return returns;
  }

  void add(Writer & writer)
  {
    // Ordinary writers still allow the RMW to unload once they close.
    std::call_once(pin_, pin_library);
    {
      std::lock_guard lock(mutex_);
      writer.retirement.front().publisher.emplace(std::move(writer.publisher));
      incoming_.splice(incoming_.end(), writer.retirement);
    }
    changed_.notify_one();
  }

  ~HistoryReturns()
  {
    {
      std::lock_guard lock(mutex_);
      stopping_ = true;
    }
    changed_.notify_one();
    pthread_join(worker_, nullptr);
  }
};
}  // namespace

Writer::~Writer()
{
  for (auto & entry : borrowed) {
    agnocast::increment_borrowed_publisher_num();
    cancel(std::move(entry.second));
  }
  if (!retirement.empty() && publisher.remove_and_release([this](void * p) { destroy(p); })) {
    try {
      HistoryReturns::instance().add(*this);
    } catch (const std::exception & error) {
      RCUTILS_LOG_ERROR_NAMED("rmw_agnocast", "Cannot defer payload cleanup: %s", error.what());
    }
  }
}

Writer::Writer(
  const rmw_node_t * owner, const rosidl_message_type_support_t * ts, const char * name,
  const rmw_qos_profile_t & q, const rmw_publisher_options_t & options, bool rpc)
: Endpoint(owner, ts, name, q, rpc),
  publisher(
    node_name(*owner),
    route + (qos.reliability == RMW_QOS_POLICY_RELIABILITY_RELIABLE ? "/r" : "/b") +
      (qos.durability == RMW_QOS_POLICY_DURABILITY_TRANSIENT_LOCAL ? "/t" : "/v"),
    transport_qos())
{
  if (state(owner->context)->deferred_history) {
    HistoryReturns::instance();
    retirement.emplace_back(*this);
  }
  configure_deadline(true);
  if (getrandom(gid.data, sizeof(gid.data), 0) != sizeof(gid.data))
    throw std::runtime_error("native publisher ID unavailable");
  gid.implementation_identifier = id;
  if (!rpc) lease.announce(owner, 'P', topic, type, ts->get_type_hash_func(ts), &qos, &gid);
  if (!internal && cdr_wire && !library) {
    for (size_t i = 0; i < members->member_count_; ++i) {
      const auto & field = members->members_[i];
      if (field.is_rosidl_buffer_ &&
          field.type_id_ == rosidl_typesupport_introspection_cpp::ROS_TYPE_UINT8) {
        buffer_offset = field.offset_;
        break;
      }
    }
  }
  fixed_loan = !library && typed_wire() && has_inline_storage(*members);
  handle = {id, this, topic.c_str(), options, !library && (typed_wire() || buffer_offset)};
}

}  // namespace rmw_agnocast::endpoints
