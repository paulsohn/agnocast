// Opt-in, bounded userspace implementation of the transport's C++ IPC
// endpoints. Run in an isolated network and IPC namespace with cooperating
// processes.
#include "link.hpp"

#include <agnocast/ipc_publisher.hpp>
#include <agnocast/ipc_subscription.hpp>
#include <agnocast/ipc_utils.hpp>

#include <sys/epoll.h>
#include <sys/random.h>
#include <sys/un.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace agnocast
{
namespace
{
int lease = -1;
// Bound per-connection metadata before allocating it. Payloads still use the
// shared pool.
constexpr unsigned max_depth = 65536;
unsigned history_depth(const rmw_qos_profile_t & qos)
{
  auto depth = ipc_depth(qos);
  if (depth > max_depth) throw std::invalid_argument("iceoryx2 KEEP_LAST depth exceeds 65536");
  return depth;
}

sockaddr_un address(uint32_t domain, uint64_t key, char kind)
{
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  auto p = addr.sun_path + 1;
  *p++ = kind;
  memcpy(p, &domain, sizeof(domain));
  memcpy(p + sizeof(domain), &key, sizeof(key));
  return addr;
}

// The kernel removes abstract listener names on exit. Enumerate them only
// in the private network namespace, then verify the full route on connect.
std::string prefix(const std::string & name)
{
  // Durable connections require a replay acknowledgement on this protocol.
  return "agnocast6.replay." + std::to_string(get_registered_domain_id()) + "." +
         std::to_string(std::hash<std::string>{}(name)) + ".";
}

sockaddr_un route(const std::string & name)
{
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  CHECK(name.size() < sizeof(addr.sun_path));
  memcpy(addr.sun_path + 1, name.data(), name.size());
  return addr;
}

socklen_t length(const std::string & name)
{
  return offsetof(sockaddr_un, sun_path) + 1 + name.size();
}

uint64_t identity()
{
  uint64_t id;
  CHECK(getrandom(&id, sizeof(id), 0) == sizeof(id));
  return id;
}

struct File
{
  int fd;
  File() : fd(-1) {}
  explicit File(int value) : fd(value) { CHECK(fd >= 0); }
  void reset()
  {
    if (fd >= 0) close(std::exchange(fd, -1));
  }
  ~File() { reset(); }
  File(const File &) = delete;
  operator int() const { return fd; }
};
// Bind the reader's notification socket before its first snapshot. A writer
// starts listening before announcing. If the datagram queue is full, a
// pending notification already guarantees another snapshot.
template <class Visit>
void enumerate_routes(const std::string & key, Visit visit)
{
  std::ifstream names("/proc/net/unix");
  CHECK(names);
  std::string line;
  const auto marker = "@" + key;
  while (std::getline(names, line)) {
    auto pos = line.find(marker);
    if (pos == std::string::npos) continue;
    auto path = line.substr(pos + 1);
    auto suffix = std::string_view(path).substr(key.size());
    if (
      suffix.empty() || suffix.size() > 20 || suffix.find_first_not_of("0123456789") != suffix.npos)
      continue;
    visit(path);
  }
}

void announce(const std::string & key)
{
  File fd(socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
  enumerate_routes(key + "reader.", [&](auto & path) {
    auto addr = route(path);
    ssize_t rc;
    do {
      rc = sendto(fd, "+", 1, MSG_NOSIGNAL, reinterpret_cast<sockaddr *>(&addr), length(path));
    } while (rc < 0 && errno == EINTR);
    CHECK(rc == 1 || errno == EAGAIN || errno == ECONNREFUSED || errno == ENOENT);
  });
}

}  // namespace

// An abstract socket leases the address for as long as any recipient
// retains its copy. No allocation is allowed before the hook is ready.
void * open_iox_pool(int & backing, size_t bytes)
{
  backing = memfd_create("agnocast-iox", MFD_CLOEXEC);
  if (backing < 0 || ftruncate(backing, bytes)) return nullptr;
  for (unsigned i = 0; i < 64; ++i) {
    uintptr_t base = 0x121000000000ULL + i * bytes;
    lease = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (lease < 0) return nullptr;
    auto addr = address(0, base, 'L');
    if (bind(lease, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0) {
      auto p = mmap(
        reinterpret_cast<void *>(base), bytes, PROT_READ | PROT_WRITE,
        MAP_SHARED | MAP_FIXED_NOREPLACE, backing, 0);
      if (p != MAP_FAILED) return p;
    }
    close(lease);
  }
  return nullptr;
}

namespace
{
// A local peer can publish as soon as endpoint construction returns.
// Register before announcing or discovering. Only the later constructor
// waits, and only for already registered peers in this process. Neither
// constructor holds a port lock while the control threads connect.
class LocalJoin
{
  struct Registry
  {
    std::mutex mutex;
    std::condition_variable changed;
    std::map<uint64_t, LocalJoin *> endpoints;
  };
  static Registry & registry()
  {
    static auto * all = new Registry;
    return *all;
  }
  const std::string topic;
  const bool writer;
  std::set<uint64_t> pending;

public:
  const uint64_t id = identity();

  LocalJoin(const std::string & name, bool sending, bool ignore = false)
  : topic(name), writer(sending)
  {
    if (ignore) return;
    auto & all = registry();
    std::lock_guard lock(all.mutex);
    for (const auto & [key, endpoint] : all.endpoints)
      if (writer != endpoint->writer && topic == endpoint->topic) pending.insert(key);
    CHECK(all.endpoints.emplace(id, this).second);
  }
  LocalJoin(const LocalJoin &) = delete;
  void wait()
  {
    auto & all = registry();
    std::unique_lock lock(all.mutex);
    if (!all.changed.wait_for(lock, std::chrono::seconds(2), [&] { return pending.empty(); }))
      throw std::runtime_error("local iceoryx2 handshake timed out");
  }
  void connected(uint64_t reader)
  {
    auto & all = registry();
    std::lock_guard lock(all.mutex);
    auto it = all.endpoints.find(reader);
    if (it == all.endpoints.end()) return;
    pending.erase(reader);
    it->second->pending.erase(id);
    all.changed.notify_all();
  }
  void leave()
  {
    auto & all = registry();
    std::lock_guard lock(all.mutex);
    if (!all.endpoints.erase(id)) return;
    for (auto & [key, endpoint] : all.endpoints) endpoint->pending.erase(id);
    all.changed.notify_all();
  }
  ~LocalJoin() { leave(); }
};

// Keep endpoint lifetimes independent of handle moves and ROS shutdown.
// The subscription registration outlives its last reader-local loan.
template <class T>
struct Registry
{
  std::mutex mutex;
  int next = 0;
  std::map<int, std::unique_ptr<T>> ports;
  static Registry & instance()
  {
    static auto * registry = new Registry;
    return *registry;
  }
  int add(std::unique_ptr<T> port)
  {
    port->local.wait();
    std::lock_guard guard(mutex);
    ports.emplace(++next, std::move(port));
    return next;
  }
  T & get(int id)
  {
    std::lock_guard guard(mutex);
    return *ports.at(id);
  }
  void erase(int id)
  {
    std::unique_ptr<T> port;
    {
      std::lock_guard guard(mutex);
      port = std::move(ports.at(id));
      ports.erase(id);
    }
  }
};

// Each connection has a descriptor table sized for the requested unread
// history, the RMW queue plus two retained loans, and the next submission.
// The mapping grows physically on first touch. Offsets never migrate.
struct DeliverySlot
{
  uint64_t published_ns;
  uint64_t offset;
};

struct Layout
{
  size_t depth;
  size_t credits() const { return depth + 2; }
  // Keep this bounded by the CAL completion capacity (see give_back).
  size_t count() const { return depth + credits() + 1; }
  size_t bytes() const { return count() * sizeof(DeliverySlot); }
  Handle * open(uint64_t id, bool writer) const
  {
    auto * p = stream_open(id, writer, count(), depth, credits());
    CHECK(p);
    return p;
  }
};

struct Table
{
  Layout layout;
  DeliverySlot * entries;
  Table(Layout l, int fd, bool writer) : layout(l)
  {
    if (writer) CHECK(ftruncate(fd, l.bytes()) == 0);
    auto p =
      mmap(nullptr, l.bytes(), writer ? PROT_WRITE | PROT_READ : PROT_READ, MAP_SHARED, fd, 0);
    CHECK(p != MAP_FAILED);
    entries = static_cast<DeliverySlot *>(p);
  }
  ~Table() { munmap(entries, layout.bytes()); }
  Table(const Table &) = delete;
};

struct Request
{
  uint64_t reader;
  uint32_t depth;
  bool replay;
  char topic[TOPIC_NAME_BUFFER_SIZE];
};

// The writer mutex serializes publication, eviction, peer death and returns.
// The initial claim keeps a message alive until fan-out is complete, even
// when a publication has neither readers nor transient-local history.
struct Payload
{
  uint64_t ptr, published_ns;
  size_t owners;
  Payload * next;
};

class Ledger
{
  // End insertion preserves references. Recycle metadata only after the
  // RMW has been given the old address for typed destruction.
  std::deque<Payload> storage;
  Payload * unused = nullptr;
  Payload * first = nullptr;
  Payload * last = nullptr;
  size_t live = 0;

public:
  Payload & acquire(uint64_t ptr, uint64_t published_ns)
  {
    Payload * p = unused;
    if (p)
      unused = p->next;
    else
      p = &storage.emplace_back();
    ++live;
    *p = {ptr, published_ns, 1, nullptr};
    return *p;
  }
  void release(Payload & p)
  {
    CHECK(p.owners);
    if (--p.owners) return;
    --live;
    if (last)
      last->next = &p;
    else
      first = &p;
    last = &p;
  }
  template <class Batch>
  void collect(Batch & batch)
  {
    while (first && batch.ret_released_num < MAX_RELEASE_NUM) {
      auto * p = first;
      first = p->next;
      if (!first) last = nullptr;
      batch.ret_released_addrs[batch.ret_released_num++] = p->ptr;
      p->next = unused;
      unused = p;
    }
  }
  bool more_after_disconnect() const
  {
    CHECK(!live);
    return first != nullptr;
  }
};

// Each endpoint has one blocking event loop. A registration
// carries a monotonically increasing session key, never a recycled fd.
// Notifications for sessions removed earlier in the batch are harmless.
enum Event : uint64_t { Stop, Discover, Socket, Death, Wake, Data, Listen };
constexpr unsigned event_bits = 4;

void watch(int loop, int fd, uint64_t id, Event kind)
{
  epoll_event e{};
  e.events = EPOLLIN;
  e.data.u64 = (id << event_bits) | kind;
  CHECK(epoll_ctl(loop, EPOLL_CTL_ADD, fd, &e) == 0);
}

template <class Visit>
void dispatch_ready(int loop, Visit visit)
{
  epoll_event events[64];
  int n;
  do {
    n = epoll_wait(loop, events, std::size(events), -1);
  } while (n < 0 && errno == EINTR);
  CHECK(n > 0);
  for (int i = 0; i < n; ++i) {
    uint64_t code = events[i].data.u64;
    visit(static_cast<Event>(code & ((1 << event_bits) - 1)), code >> event_bits);
  }
}

// Unlike a level-triggered stop signal, an already readable counter
// cannot substitute for another edge. A failed write must not go unnoticed.
void broadcast(int fd)
{
  while (eventfd_write(fd, 1) < 0) CHECK(errno == EINTR);
}

struct Outgoing
{
  Ledger & ledger;
  File sock, death;
  const int data;  // Borrowed from Writer for this connection and its replay.
  State state = State::Opening;
  uint64_t reader = 0;
  bool replay = false, stop = false;
  std::unique_ptr<Table> table;
  Handle * tx = nullptr;
  std::vector<Payload *> slots;
  std::vector<size_t> free_slots;

  Outgoing(int fd, Ledger & owner, int signal)
  : ledger(owner), sock(fd), death(peer_pidfd(fd)), data(signal)
  {
  }
  bool setup(const std::string & topic)
  {
    Request request{};
    if (
      recv(sock, &request, sizeof request, MSG_TRUNC) != sizeof request || request.depth == 0 ||
      request.depth > max_depth || strnlen(request.topic, sizeof request.topic) != topic.size() ||
      topic != request.topic)
      return false;
    reader = request.reader;
    replay = request.replay;
    Layout l{request.depth};
    File file(memfd_create("agnocast-iox-offsets", MFD_CLOEXEC));
    table = std::make_unique<Table>(l, file, true);
    slots.resize(l.count());
    free_slots.reserve(l.count());
    for (size_t n = l.count(); n; n--) free_slots.push_back(n - 1);
    Offer offer{local_pool_range().begin, identity()};
    tx = l.open(offer.generation, true);
    int fds[] = {agnocast_fd, lease, data, file};
    if (!transfer(sock, offer, fds, true)) {
      probe_close(tx);
      tx = nullptr;
      return false;
    }
    return true;
  }
  void release(size_t i)
  {
    auto & p = slots.at(i);
    CHECK(p);
    ledger.release(*p);
    p = nullptr;
    free_slots.push_back(i);
  }
  void collect(bool dead = false)
  {
    int n = dead ? stream_reap(tx) : stream_collect(tx);
    CHECK(n >= 0);
    while (n--) release(stream_pop(tx));
  }
  void submit(Payload & p, uintptr_t pool_begin)
  {
    CHECK(!free_slots.empty());
    auto i = free_slots.back();
    free_slots.pop_back();
    slots[i] = &p;
    ++p.owners;
    table->entries[i] = {p.published_ns, p.ptr - pool_begin};
    auto old = stream_send(tx, i);
    CHECK(old >= 0);
    if (old) release(old - 1);
  }
  void request_stop()
  {
    if (state == State::Active && !stop) {
      stop = true;
      if (!control(sock, 'E')) {
        state = State::AwaitExit;
        sock.reset();
      }
    }
  }
  bool retire(bool dead)
  {
    if (tx) {
      collect(dead);
      CHECK(free_slots.size() == slots.size());
      probe_close(tx);
      tx = nullptr;
      if (!dead) control(sock, 'D');
    }
    return false;
  }
  bool dispatch(Event event, const std::string & topic, const std::deque<Payload *> & history)
  {
    if (event == Death) return retire(true);
    if (sock < 0) return true;
    if (!tx) return setup(topic);
    switch (command(sock)) {
      case 'R':
        CHECK(state == State::Opening);
        state = State::Active;
        if (replay) {
          auto n = std::min(history.size(), table->layout.depth);
          const auto pool = local_pool_range();
          CHECK(pool.begin);
          for (auto i = history.size() - n; i < history.size(); ++i)
            submit(*history[i], pool.begin);
          if (n) broadcast(data);
          // The reader may now compare heads across its initial writers.
          if (!control(sock, 'H')) state = State::AwaitExit;
        }
        break;
      case 'S':
        CHECK(state == State::Active);
        state = control(sock, 'F') ? State::Draining : State::AwaitExit;
        break;
      case 'C':
        CHECK(state == State::Draining);
        return retire(false);
      case 0:
        state = State::AwaitExit;
        break;
      default:
        std::abort();
    }
    if (state == State::AwaitExit) sock.reset();
    return true;
  }
};

struct Writer
{
  LocalJoin local;
  // One nonzero eventfd per writer. Each reader has its own edge-triggered
  // epoll registration. No reader consumes the shared counter.
  File signal{eventfd(1, EFD_NONBLOCK | EFD_CLOEXEC)};
  File listener{socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0)};
  File wake{eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)};
  std::mutex mutex;
  std::string topic;
  size_t depth;
  File loop{epoll_create1(EPOLL_CLOEXEC)};
  uint64_t next = 0;
  std::condition_variable connected;
  std::map<uint64_t, Outgoing> peers;
  Ledger ledger;
  std::deque<Payload *> history;

  bool retiring = false, done = false;
  std::thread worker;
  Writer(const std::string & name, const rmw_qos_profile_t & qos)
  : local(name, true),
    topic(name),
    depth(qos.durability == RMW_QOS_POLICY_DURABILITY_TRANSIENT_LOCAL ? history_depth(qos) : 0)
  {
    auto path = prefix(name) + std::to_string(identity());
    auto addr = route(path);
    if (
      bind(listener, reinterpret_cast<sockaddr *>(&addr), length(path)) ||
      listen(listener, SOMAXCONN))
      throw std::system_error(errno, std::generic_category(), "bind iceoryx2 writer");
    watch(loop, listener, 0, Listen);
    watch(loop, wake, 0, Stop);
    announce(prefix(name));
    worker = std::thread([this] { run(); });
  }
  ~Writer()
  {
    {
      std::lock_guard guard(mutex);
      done = true;
    }
    notify(wake);
    worker.join();
  }
  void run()
  {
    for (;;) {
      dispatch_ready(loop, [&](Event kind, uint64_t id) {
        std::lock_guard guard(mutex);
        if (kind == Stop) {
          clear(wake);
          listener.reset();
          for (auto & [key, peer] : peers) peer.request_stop();
        } else if (kind == Listen) {
          if (retiring || done) return;
          int fd = accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
          if (fd < 0) return;
          auto & peer = peers.try_emplace(++next, fd, ledger, signal).first->second;
          watch(loop, peer.death, next, Death);
          watch(loop, peer.sock, next, Socket);
        } else {
          auto it = peers.find(id);
          if (it == peers.end()) return;
          auto & peer = it->second;
          const bool opening = peer.state == State::Opening;
          if (!peer.dispatch(kind, topic, history)) {
            peers.erase(it);
          } else if (retiring) {
            peer.request_stop();
          } else if (opening && peer.state == State::Active) {
            local.connected(peer.reader);
            connected.notify_all();
          }
        }
      });
      std::lock_guard guard(mutex);
      if (done) return;
    }
  }
  ioctl_publish_msg_args publish(uint64_t ptr)
  {
    std::lock_guard guard(mutex);
    // Validate the current process once per publication, never across calls.
    const auto pool = local_pool_range();
    CHECK(!retiring && pool.contains(reinterpret_cast<void *>(ptr), 1));
    ioctl_publish_msg_args batch{};
    // Complete all potentially allocating work before the first submission
    // and before removing any address from the reclamation queue.
    Payload * claim;
    bool reserved = false;
    try {
      if (depth) {
        history.push_back(nullptr);
        reserved = true;
      }
      // Durable queues need a common ordering key across processes.
      auto stamp = depth ? std::chrono::duration_cast<std::chrono::nanoseconds>(
                             std::chrono::steady_clock::now().time_since_epoch())
                             .count()
                         : 0;
      claim = &ledger.acquire(ptr, stamp);
    } catch (const std::bad_alloc &) {
      if (reserved) history.pop_back();
      throw PublishRejected{};
    }
    if (depth) history.back() = claim;
    auto & p = *claim;
    // Drain before handing addresses to the RMW, so the caller can destroy
    // returned payloads in this batch. A quiet writer needs no wakeup.
    for (auto & [key, peer] : peers)
      if (peer.state == State::Active) peer.collect();
    ledger.collect(batch);
    if (depth) {
      ++p.owners;
      if (history.size() > depth) {
        ledger.release(*history.front());
        history.pop_front();
      }
    }
    bool submitted = false;
    for (auto & [key, peer] : peers) {
      if (peer.state != State::Active) continue;
      peer.submit(p, pool.begin);
      submitted = true;
    }
    if (submitted) broadcast(signal);
    ledger.release(p);
    return batch;
  }
};
using Writers = Registry<Writer>;
}  // namespace

IpcPublisher::IpcPublisher(
  const std::string &, const std::string & topic, const rmw_qos_profile_t & qos)
: topic_name_(topic), id_(Writers::instance().add(std::make_unique<Writer>(topic, qos)))
{
}

IpcPublisher::~IpcPublisher()
{
  if (id_ >= 0) Writers::instance().erase(id_);
}

bool IpcPublisher::wait_for_announced_reader() const
{
  auto & w = Writers::instance().get(id_);
  std::unique_lock lock(w.mutex);
  auto connected = [&] {
    return std::any_of(w.peers.begin(), w.peers.end(), [](const auto & entry) {
      return entry.second.state == State::Active;
    });
  };
  if (connected()) return true;
  // A server may be absent, or a client may have dropped its request.
  // Only wait for a reader already registered on this route.
  bool announced = false;
  enumerate_routes(prefix(w.topic) + "reader.", [&](const auto &) { announced = true; });
  return !announced || w.connected.wait_for(lock, std::chrono::seconds(1), connected);
}

uint32_t IpcPublisher::get_subscription_count() const
{
  auto & w = Writers::instance().get(id_);
  std::lock_guard guard(w.mutex);
  return std::count_if(std::begin(w.peers), std::end(w.peers), [](auto & l) {
    return l.second.state == State::Active;
  });
}

ioctl_publish_msg_args IpcPublisher::publish_core(uint64_t ptr)
{
  return Writers::instance().get(id_).publish(ptr);
}

bool IpcPublisher::remove_publisher_batch(ioctl_retire_publisher_args & request)
{
  auto & w = Writers::instance().get(id_);
  {
    std::lock_guard guard(w.mutex);
    if (!w.retiring) {
      w.local.leave();
      w.retiring = true;
      for (auto * p : w.history) w.ledger.release(*p);
      w.history.clear();
      notify(w.wake);
    }
    for (auto & [key, peer] : w.peers)
      if (peer.tx) peer.collect();
    w.ledger.collect(request.batch);
    if (!w.peers.empty())
      request.ret_pending = 1;
    else if (w.ledger.more_after_disconnect())
      request.batch.ret_more = 1;
    if (request.ret_pending || request.batch.ret_more) return true;
  }
  Writers::instance().erase(id_);
  id_ = -1;
  return true;
}

namespace
{
struct Mapping
{
  void * base;
  size_t size;
  File lease;
  bool local;
  Mapping(uintptr_t address, int backing, int lock)
  : base(reinterpret_cast<void *>(address)),
    size(local_pool_range().bytes),
    lease(dup(lock)),
    local(address == local_pool_range().begin)
  {
    if (!local)
      CHECK(mmap(base, size, PROT_READ, MAP_SHARED | MAP_FIXED_NOREPLACE, backing, 0) == base);
  }
  ~Mapping()
  {
    if (!local) CHECK(munmap(base, size) == 0);
  }
};

// A process may subscribe to several routes offered by the same remote pool.
std::mutex mappings_mutex;
std::map<uintptr_t, std::weak_ptr<Mapping>> mappings;

struct Incoming;
struct Sample
{
  Incoming * connection;
  size_t slot;
  void * ptr;
};

// Poll the data descriptors directly from the RMW. The control thread
// handles discovery and peer exit even with a stalled executor.
// Serialize both sides of the single-consumer CAL port.
struct Inbox
{
  File ready{epoll_create1(EPOLL_CLOEXEC)};
  std::mutex mutex;
  std::map<int64_t, Sample> held;
  int64_t next = 0;
  std::atomic<unsigned> matched{0};
};

struct Incoming
{
  Inbox & inbox;
  const int loop;
  const uint64_t id;
  const std::string path;
  const Layout layout;
  File sock{socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0)};
  File wake{eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)};
  File death, data;
  std::unique_ptr<Table> table;
  std::shared_ptr<Mapping> pool;
  Handle * rx = nullptr;
  bool paused = false;
  size_t outstanding = 0;
  Sample head{};
  bool replay_pending = false;
  bool counted = false, closing = false, finished = false, dead = false, awaiting_ack = false;

  Incoming(Inbox & owner, int ep, uint64_t key, std::string name, const Request & request)
  : inbox(owner),
    loop(ep),
    id(key),
    path(std::move(name)),
    layout{request.depth},
    replay_pending(request.replay)
  {
  }

  bool start(const Request & request, bool ignore)
  {
    auto addr = route(path);
    if (connect(sock, reinterpret_cast<sockaddr *>(&addr), length(path))) return false;
    if (ignore) {
      ucred peer{};
      socklen_t len = sizeof peer;
      CHECK(!getsockopt(sock, SOL_SOCKET, SO_PEERCRED, &peer, &len));
      if (peer.pid == getpid()) return false;
    }
    death.fd = peer_pidfd(sock);
    if (send(sock, &request, sizeof request, MSG_NOSIGNAL) != sizeof request) return false;
    // A paused writer may not answer yet. Never wait here for the offer.
    watch(loop, sock, id, Socket);
    watch(loop, wake, id, Wake);
    return true;
  }

  // A local MOD rechecks the permanently readable descriptor for this
  // reader only. ADD does the same after a pause for exhausted credits.
  void arm(int op)
  {
    epoll_event event{};
    event.events = EPOLLIN | EPOLLET;
    event.data.u64 = (id << event_bits) | Data;
    CHECK(epoll_ctl(inbox.ready, op, data, &event) == 0);
  }

  bool accept_offer()
  {
    Offer offer{};
    int fds[4];
    if (!transfer(sock, offer, fds, false)) return false;
    File backing(fds[0]), lock(fds[1]), file(fds[3]);
    data.fd = fds[2];
    table = std::make_unique<Table>(layout, file, false);
    {
      std::lock_guard guard(mappings_mutex);
      auto & entry = mappings[offer.address];
      pool = entry.lock();
      if (!pool) entry = pool = std::make_shared<Mapping>(offer.address, backing, lock);
    }
    rx = layout.open(offer.generation, false);
    watch(loop, death, id, Death);
    arm(EPOLL_CTL_ADD);

    if (control(sock, 'R')) {
      counted = true;
      ++inbox.matched;
    } else
      disconnect();
    return true;
  }

  void unmatched()
  {
    if (counted) {
      --inbox.matched;
      counted = false;
    }
  }

  void disconnect()
  {
    unmatched();
    replay_pending = false;
    sock.reset();
  }

  void begin_close()
  {
    if (closing) return;
    unmatched();
    closing = true;
    if (sock >= 0 && !control(sock, 'S')) disconnect();
  }

  bool retire()
  {
    unmatched();
    CHECK(!paused && !outstanding);
    CHECK(epoll_ctl(inbox.ready, EPOLL_CTL_DEL, data, nullptr) == 0);
    if (dead) CHECK(probe_retire_orphan(rx, 0) == 0);
    probe_close(rx);
    std::lock_guard guard(mappings_mutex);
    if (pool.use_count() == 1) mappings.erase(reinterpret_cast<uintptr_t>(pool->base));
    pool.reset();
    return false;
  }

  // Hold at most one CAL credit while comparing durable writers. The
  // connection stays alive until the head is admitted or returned on close.
  Sample pull()
  {
    // An edge can cover a burst or a different reader's history replay.
    // Check the queue itself and rearm this reader only for a backlog.
    int code = stream_take(rx);
    CHECK(code >= 0);
    if (!code) return {};
    size_t i = code - 1;
    CHECK(i < layout.count());
    auto offset = table->entries[i].offset;
    CHECK(offset < pool->size);
    ++outstanding;
    return {this, i, static_cast<char *>(pool->base) + offset};
  }

  bool peek()
  {
    if (!head.connection && rx && !paused && !awaiting_ack) head = pull();
    return head.connection != nullptr;
  }

  uint64_t stamp() const { return table->entries[head.slot].published_ns; }

  Sample take()
  {
    auto sample = head.connection ? std::exchange(head, Sample{}) : pull();
    if (!sample.connection) return {};
    if (outstanding == layout.credits()) {
      CHECK(epoll_ctl(inbox.ready, EPOLL_CTL_DEL, data, nullptr) == 0);
      paused = true;
    } else if (stream_ready(rx))
      arm(EPOLL_CTL_MOD);
    return sample;
  }

  // The pinned CAL completion queue holds depth + credits + 1 offsets,
  // exactly the descriptor count. Each slot has at most one live claim,
  // so even a stopped writer has room for every distinct return.
  void give_back(size_t slot)
  {
    CHECK(outstanding && probe_try_release(rx, slot) == 0);
    --outstanding;
    if (paused) {
      arm(EPOLL_CTL_ADD);
      paused = false;
    }
    // Only the control thread may retire the mapping.
    if (finished && !outstanding) notify(wake);
  }

  bool dispatch(Event event, bool stopping)
  {
    if (event == Wake) clear(wake);
    if (!rx) {
      if (event != Socket) return true;
      if (!accept_offer()) return false;
    } else if (event == Death) {
      CHECK(epoll_ctl(loop, EPOLL_CTL_DEL, death, nullptr) == 0);
      dead = finished = true;
      disconnect();
      if (awaiting_ack) return retire();
    } else if (event == Socket && sock >= 0) {
      char op = command(sock);
      if (!op)
        disconnect();
      else if (op == 'H') {
        CHECK(replay_pending);
        replay_pending = false;
      } else if (op == 'D') {
        CHECK(awaiting_ack);
        return retire();
      } else if (op == 'E')
        begin_close();
      else {
        CHECK(op == 'F' && closing);
        finished = true;
      }
    }
    if (awaiting_ack) return true;
    if (stopping) {
      begin_close();
      if (head.connection) give_back(std::exchange(head, Sample{}).slot);
    }

    // After the RMW stops, this thread is the only possible consumer.
    // Discard unadmitted offsets, respecting the same credit bound.
    if (stopping) {
      while (outstanding < layout.credits()) {
        int code = stream_take(rx);
        CHECK(code >= 0);
        if (!code) break;
        CHECK(probe_try_release(rx, code - 1) == 0);
      }
    }
    if (finished && !outstanding) {
      if (stream_ready(rx)) {
        // A writer can die between committing a slot and signaling it.
        if (stopping)
          notify(wake);
        else if (!paused)
          arm(EPOLL_CTL_MOD);
      } else {
        if (dead) return retire();
        awaiting_ack = true;
        if (sock >= 0 && !control(sock, 'C')) disconnect();
      }
    } else if (finished && !stopping && !paused && stream_ready(rx)) {
      arm(EPOLL_CTL_MOD);
    }
    return true;
  }
};

struct Subscriber
{
  LocalJoin local;
  Inbox inbox;
  std::condition_variable initial;
  bool scanned = false;
  uint64_t last_initial = 0;
  bool durable = false;
  File loop{epoll_create1(EPOLL_CLOEXEC)};
  File wake{eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)};
  File changes{socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0)};
  std::map<uint64_t, std::unique_ptr<Incoming>> writers;
  std::set<std::string> known;
  uint64_t next = 0;
  std::thread worker;

  Subscriber(const std::string & topic, const rmw_qos_profile_t & qos, bool ignore)
  : local(topic, false, ignore)
  {
    Request request{};
    request.reader = local.id;
    request.depth = history_depth(qos);
    durable = qos.durability == RMW_QOS_POLICY_DURABILITY_TRANSIENT_LOCAL;
    request.replay = durable;
    if (topic.size() >= sizeof request.topic) throw std::invalid_argument("oversized route");
    memcpy(request.topic, topic.c_str(), topic.size() + 1);
    auto key = prefix(topic);
    auto path = key + "reader." + std::to_string(identity());
    auto addr = route(path);
    if (bind(changes, reinterpret_cast<sockaddr *>(&addr), length(path)))
      throw std::system_error(errno, std::generic_category(), "bind iceoryx2 notifications");
    watch(loop, wake, 0, Stop);
    watch(loop, changes, 0, Discover);
    worker = std::thread([this, key, request, ignore] {
      auto discover = [&] {
        enumerate_routes(key, [&](auto & name) {
          if (known.contains(name)) return;
          auto connection = std::make_unique<Incoming>(inbox, loop, ++next, name, request);
          if (connection->start(request, ignore)) {
            known.insert(name);
            std::lock_guard guard(inbox.mutex);
            writers.emplace(next, std::move(connection));
          }
        });
      };
      discover();
      if (durable) {
        std::lock_guard guard(inbox.mutex);
        last_initial = next;
        scanned = true;
        initial.notify_one();
      }
      bool stopping = false;
      while (!stopping || !writers.empty()) {
        dispatch_ready(loop, [&](Event kind, uint64_t id) {
          if (kind == Stop) {
            clear(wake);
            stopping = true;
            changes.reset();
            for (auto & [id, connection] : writers) notify(connection->wake);
          } else if (kind == Discover) {
            if (stopping) return;
            char byte;
            // The notification is a hint. Snapshot after draining, so
            // overlapping writer startups can share a single scan.
            while (recv(changes, &byte, 1, 0) > 0) {
            }
            discover();
          } else {
            std::lock_guard guard(inbox.mutex);
            auto it = writers.find(id);
            if (it != writers.end() && !it->second->dispatch(kind, stopping)) {
              known.erase(it->second->path);
              writers.erase(it);
            }
            if (id <= last_initial) initial.notify_one();
          }
        });
      }
    });
    if (durable) {
      // Wait once for already advertised histories, never per writer. A
      // paused remote writer stays eligible to join after this deadline.
      std::unique_lock guard(inbox.mutex);
      initial.wait_for(guard, std::chrono::milliseconds(100), [&] {
        if (!scanned) return false;
        for (const auto & [id, writer] : writers)
          if (id <= last_initial && writer->replay_pending) return false;
        return true;
      });
    }
  }
  ~Subscriber()
  {
    local.leave();
    notify(wake);
    worker.join();
  }
};
using Subscribers = Registry<Subscriber>;
}  // namespace

IpcSubscription::IpcSubscription(
  const std::string &, const std::string & topic, const rmw_qos_profile_t & qos, bool ignore_local)
: topic_name_(topic),
  id_(Subscribers::instance().add(std::make_unique<Subscriber>(topic, qos, ignore_local))),
  notify_eventfd_(Subscribers::instance().get(id_).inbox.ready)
{
}
IpcSubscription::~IpcSubscription()
{
  Subscribers::instance().erase(id_);
}
uint32_t IpcSubscription::get_publisher_count() const
{
  return Subscribers::instance().get(id_).inbox.matched;
}

void release_subscriber_reference(const std::string &, topic_local_id_t id, int64_t entry)
{
  auto & s = Subscribers::instance().get(id).inbox;
  std::lock_guard guard(s.mutex);
  auto sample = s.held.at(entry);
  s.held.erase(entry);
  sample.connection->give_back(sample.slot);
}
void IpcSubscription::receive(const std::function<void(Loan)> & admit)
{
  auto & subscriber = Subscribers::instance().get(id_);
  auto & s = subscriber.inbox;
  std::unique_lock guard(s.mutex);
  // epoll rotates ready writers. Check one head per admission, including
  // when another wait set won the race and the descriptor went quiet.
  epoll_event e{};
  int n;
  do {
    n = epoll_wait(fd(), &e, 1, 0);
  } while (n < 0 && errno == EINTR);
  CHECK(n >= 0);
  if (!n) return;
  auto & connection = subscriber.writers.at(e.data.u64 >> event_bits);
  auto * selected = connection.get();
  if (subscriber.durable && subscriber.writers.size() > 1) {
    // Merge available FIFO heads. Only the signaled writer lost its
    // epoll edge. Restore it if another writer wins this admission.
    if (!selected->peek()) return;
    for (const auto & [id, peer] : subscriber.writers)
      if (peer->peek() && peer->stamp() < selected->stamp()) selected = peer.get();
    if (selected != connection.get()) connection->arm(EPOLL_CTL_MOD);
  }
  auto sample = selected->take();
  if (!sample.connection) return;
  auto token = ++s.next;
  s.held.emplace(token, sample);
  Loan loan(sample.ptr, topic_name_, id_, token);
  guard.unlock();
  admit(std::move(loan));
}
}  // namespace agnocast
