// Opt-in, bounded userspace implementation of the transport's C++ IPC
// endpoints. Run in an isolated network and IPC namespace with cooperating
// processes.
#include "link.hpp"

#include <agnocast/ipc_publisher.hpp>
#include <agnocast/ipc_subscription.hpp>
#include <agnocast/ipc_utils.hpp>

#include <sys/random.h>
#include <sys/un.h>

#include <algorithm>
#include <deque>
#include <fstream>
#include <list>
#include <map>
#include <memory>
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
  return "agnocast6." + std::to_string(get_registered_domain_id()) + "." +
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
  explicit File(int value) : fd(value) { CHECK(fd >= 0); }
  void reset()
  {
    if (fd >= 0) close(std::exchange(fd, -1));
  }
  ~File() { reset(); }
  File(const File &) = delete;
  operator int() const { return fd; }
};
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
struct Layout
{
  size_t depth;
  size_t credits() const { return depth + 2; }
  size_t count() const { return depth + credits() + 1; }
  size_t bytes() const { return count() * sizeof(Descriptor); }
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
  Descriptor * entries;
  Table(Layout l, int fd, bool writer) : layout(l)
  {
    if (writer) CHECK(ftruncate(fd, l.bytes()) == 0);
    auto p =
      mmap(nullptr, l.bytes(), writer ? PROT_WRITE | PROT_READ : PROT_READ, MAP_SHARED, fd, 0);
    CHECK(p != MAP_FAILED);
    entries = static_cast<Descriptor *>(p);
  }
  ~Table() { munmap(entries, layout.bytes()); }
  Table(const Table &) = delete;
};

struct Request
{
  uint32_t depth;
  bool replay;
  char topic[TOPIC_NAME_BUFFER_SIZE];
};

// A publication has a single destructor, regardless of the number of
// connections or their independent slot indices.
struct Payload
{
  uint64_t ptr, serial;
  size_t owners = 0;
};

struct Outgoing
{
  File sock, death;
  File data{eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)};
  File returns{eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)};
  File space{eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)};
  State state = State::Opening;
  bool replay = false, stop = false;
  std::unique_ptr<Table> table;
  Handle * tx = nullptr;
  std::vector<Payload *> slots;
  std::vector<size_t> free_slots;

  explicit Outgoing(int fd) : sock(fd), death(peer_pidfd(fd)) {}
  bool setup(const std::string & topic)
  {
    Request request{};
    if (
      recv(sock, &request, sizeof request, MSG_TRUNC) != sizeof request || request.depth == 0 ||
      request.depth > max_depth || strnlen(request.topic, sizeof request.topic) != topic.size() ||
      topic != request.topic)
      return false;
    replay = request.replay;
    Layout l{request.depth};
    File file(memfd_create("agnocast-iox-offsets", MFD_CLOEXEC));
    table = std::make_unique<Table>(l, file, true);
    slots.resize(l.count());
    free_slots.reserve(l.count());
    for (size_t n = l.count(); n; n--) free_slots.push_back(n - 1);
    Offer offer{local_pool_range().begin, identity()};
    tx = l.open(offer.generation, true);
    int fds[] = {agnocast_fd, lease, data, returns, space, file};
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
    CHECK(p && p->owners);
    --p->owners;
    p = nullptr;
    free_slots.push_back(i);
  }
  void collect(bool dead = false)
  {
    int n = dead ? stream_reap(tx) : stream_collect(tx);
    CHECK(n >= 0);
    if (n && !dead) notify(space);
    while (n--) release(stream_pop(tx));
  }
  void submit(Payload & p)
  {
    // Reclaim before computing free space, even if the poll worker has
    // not yet consumed the completion notification.
    collect();
    CHECK(!free_slots.empty());
    auto i = free_slots.back();
    free_slots.pop_back();
    slots[i] = &p;
    ++p.owners;
    table->entries[i] = {p.serial, p.ptr - local_pool_range().begin};
    auto old = stream_send(tx, i);
    CHECK(old >= 0);
    if (old) release(old - 1);
    notify(data);
  }
  void prepare(pollfd * e, bool retiring)
  {
    if (retiring && state == State::Active && !stop) {
      stop = true;
      if (!control(sock, 'E')) state = State::AwaitExit;
    }
    e[0] = {death, POLLIN, 0};
    e[1] = {returns, POLLIN, 0};
    e[2] = {state == State::AwaitExit ? -1 : int(sock), POLLIN, 0};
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
  bool dispatch(pollfd * e, const std::string & topic, const std::deque<Payload *> & history)
  {
    if (e[0].revents & POLLIN) return retire(true);
    if (e[1].revents) {
      clear(returns);
      collect();
    }
    if (!e[2].revents) return true;
    if (!tx) return setup(topic);
    switch (command(sock)) {
      case 'R':
        CHECK(state == State::Opening);
        state = State::Active;
        if (replay) {
          auto n = std::min(history.size(), table->layout.depth);
          for (auto i = history.size() - n; i < history.size(); ++i) submit(*history[i]);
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
    return true;
  }
};

struct Writer
{
  File listener{socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0)};
  File wake{eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)};
  std::mutex mutex;
  std::string topic;
  size_t depth;
  std::list<Outgoing> peers;
  std::list<Payload> objects;
  std::deque<Payload *> history;
  uint64_t serial = 0;
  bool retiring = false, done = false;
  std::thread worker;
  Writer(const std::string & name, const rmw_qos_profile_t & qos)
  : topic(name),
    depth(qos.durability == RMW_QOS_POLICY_DURABILITY_TRANSIENT_LOCAL ? history_depth(qos) : 0)
  {
    auto path = prefix(name) + std::to_string(identity());
    auto addr = route(path);
    if (
      bind(listener, reinterpret_cast<sockaddr *>(&addr), length(path)) ||
      listen(listener, SOMAXCONN))
      throw std::system_error(errno, std::generic_category(), "bind iceoryx2 writer");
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
    std::unique_lock guard(mutex);
    std::vector<pollfd> events;
    while (!done) {
      // Stop discovery immediately, even when old samples are retained.
      // Closing the listener also releases queued connection attempts.
      if (retiring) listener.reset();
      events.resize(2 + 3 * peers.size());
      events[0] = {retiring ? -1 : int(listener), POLLIN, 0};
      events[1] = {wake, POLLIN, 0};
      size_t i = 2;
      for (auto & p : peers) {
        p.prepare(events.data() + i, retiring);
        i += 3;
      }
      guard.unlock();
      int rc;
      do {
        rc = poll(events.data(), events.size(), -1);
      } while (rc < 0 && errno == EINTR);
      CHECK(rc > 0);
      guard.lock();
      if (events[1].revents) clear(wake);
      i = 2;
      for (auto p = peers.begin(); p != peers.end(); i += 3) {
        if (!p->dispatch(events.data() + i, topic, history))
          p = peers.erase(p);
        else
          ++p;
      }
      if (!retiring && events[0].revents) {
        int fd = accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
        if (fd >= 0) peers.emplace_back(fd);
      }
    }
  }
  template <class Batch>
  void collect(Batch & batch)
  {
    for (auto it = objects.begin(); it != objects.end();) {
      if (it->owners) {
        ++it;
        continue;
      }
      if (batch.ret_released_num == MAX_RELEASE_NUM) break;
      batch.ret_released_addrs[batch.ret_released_num++] = it->ptr;
      it = objects.erase(it);
    }
  }
  ioctl_publish_msg_args publish(uint64_t ptr)
  {
    std::lock_guard guard(mutex);
    CHECK(!retiring && is_in_local_mempool(reinterpret_cast<void *>(ptr), 1));
    ioctl_publish_msg_args batch{};
    collect(batch);
    auto & p = objects.emplace_back(Payload{ptr, ++serial});
    if (depth) {
      history.push_back(&p);
      ++p.owners;
      if (history.size() > depth) {
        --history.front()->owners;
        history.pop_front();
      }
    }
    for (auto & peer : peers)
      if (peer.state == State::Active) peer.submit(p);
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

uint32_t IpcPublisher::get_subscription_count() const
{
  auto & w = Writers::instance().get(id_);
  std::lock_guard guard(w.mutex);
  return std::count_if(
    std::begin(w.peers), std::end(w.peers), [](auto & l) { return l.state == State::Active; });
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
      w.retiring = true;
      for (auto * p : w.history) --p->owners;
      w.history.clear();
      notify(w.wake);
    }
    w.collect(request.batch);
    if (!w.peers.empty())
      request.ret_pending = 1;
    else if (!w.objects.empty())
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

// All writers of one route share an eventfd. The queue contains at most
// one ready head per writer. A busy peer rejoins at the back on admission.
struct Inbox
{
  File ready{eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)};
  std::mutex mutex;
  std::deque<Sample> queue;
  std::map<int64_t, Sample> held;
  int64_t next = 0;
  std::atomic<unsigned> matched{0};
};

struct Incoming
{
  Inbox & inbox;
  File wake{eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)};
  bool queued = false;
  std::vector<size_t> returned;
  std::atomic<bool> stopping{false}, done{false};
  std::thread worker;
  Incoming(Inbox & owner, const std::string & path, Request request, bool ignore) : inbox(owner)
  {
    returned.reserve(Layout{request.depth}.credits());
    worker = std::thread([this, path, request, ignore] {
      run(path, request, ignore);
      done = true;
    });
  }
  ~Incoming() { worker.join(); }
  void stop()
  {
    stopping = true;
    notify(wake);
  }
  void run(const std::string & path, const Request & request, bool ignore)
  {
    auto addr = route(path);
    File sock(socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0));
    if (connect(sock, reinterpret_cast<sockaddr *>(&addr), length(path))) return;
    File death(peer_pidfd(sock));
    if (ignore) {
      ucred peer{};
      socklen_t len = sizeof peer;
      CHECK(!getsockopt(sock, SOL_SOCKET, SO_PEERCRED, &peer, &len));
      if (peer.pid == getpid()) return;
    }
    if (send(sock, &request, sizeof request, MSG_NOSIGNAL) != sizeof request) return;
    Offer offer{};
    int fds[6];
    if (!transfer(sock, offer, fds, false)) return;
    File backing(fds[0]), lock(fds[1]), data(fds[2]), completions(fds[3]), space(fds[4]),
      file(fds[5]);
    Layout layout{request.depth};
    Table table(layout, file, false);
    std::shared_ptr<Mapping> pool;
    {
      std::lock_guard guard(mappings_mutex);
      auto & entry = mappings[offer.address];
      pool = entry.lock();
      if (!pool) entry = pool = std::make_shared<Mapping>(offer.address, backing, lock);
    }
    Handle * rx = layout.open(offer.generation, false);
    bool open = control(sock, 'R'), closing = false, finished = false, dead = false;
    bool counted = open;
    if (counted) ++inbox.matched;
    size_t outstanding = 0;
    std::vector<size_t> pending;
    pending.reserve(layout.credits());
    bool busy = false;
    for (;;) {
      bool take = !busy && pending.empty() && outstanding < layout.credits();
      pollfd e[] = {
        {dead ? -1 : int(death), POLLIN, 0},
        {open ? int(sock) : -1, POLLIN, 0},
        {wake, POLLIN, 0},
        {take ? int(data) : -1, POLLIN, 0},
        {!pending.empty() && !dead ? int(space) : -1, POLLIN, 0}};
      int rc;
      do {
        rc = poll(e, std::size(e), -1);
      } while (rc < 0 && errno == EINTR);
      CHECK(rc > 0);
      if (e[0].revents) {
        dead = finished = true;
        open = false;
      }
      if (e[2].revents) clear(wake);
      if (e[3].revents) clear(data);
      if (e[4].revents) clear(space);
      if (open && e[1].revents) {
        char op = command(sock);
        if (!op)
          open = false;
        else if (op == 'E') {
          if (!closing) open = control(sock, 'S');
          closing = true;
        } else {
          CHECK(op == 'F' && closing);
          finished = true;
        }
      }
      if (open && !closing && stopping) {
        closing = true;
        open = control(sock, 'S');
      }
      if (counted && (closing || !open)) {
        --inbox.matched;
        counted = false;
      }
      {
        std::lock_guard guard(inbox.mutex);
        if (stopping && queued) {
          auto & q = inbox.queue;
          auto it =
            std::find_if(q.begin(), q.end(), [this](auto & s) { return s.connection == this; });
          CHECK(it != q.end());
          returned.push_back(it->slot);
          q.erase(it);
          queued = false;
          if (q.empty()) clear(inbox.ready);
        }
        pending.insert(pending.end(), returned.begin(), returned.end());
        returned.clear();
        busy = queued;
      }
      auto before = pending.size();
      while (!pending.empty()) {
        int result = probe_try_release(rx, pending.back());
        if (result == 1) break;
        CHECK(result == 0);
        pending.pop_back();
        --outstanding;
      }
      if (before != pending.size()) notify(completions);
      // A wake may represent an entire burst. After each admission the
      // consumer wakes this pump even if no further data event arrives.
      if (!busy && pending.empty() && outstanding < layout.credits()) {
        int code = stream_take(rx);
        CHECK(code >= 0);
        if (code) {
          size_t i = code - 1;
          CHECK(i < layout.count());
          auto offset = table.entries[i].offset;
          CHECK(offset < pool->size);
          ++outstanding;
          std::lock_guard guard(inbox.mutex);
          if (stopping) {
            returned.push_back(i);
            notify(wake);
          } else {
            if (inbox.queue.empty()) notify(inbox.ready);
            inbox.queue.push_back({this, i, static_cast<char *>(pool->base) + offset});
            busy = queued = true;
          }
        } else if (finished && !outstanding)
          break;
      }
    }
    if (!dead) {
      char op = control(sock, 'C') ? command(sock) : 0;
      if (!op) {
        pollfd exit_event{death, POLLIN, 0};
        int rc;
        do {
          rc = poll(&exit_event, 1, -1);
        } while (rc < 0 && errno == EINTR);
        CHECK(rc == 1 && (exit_event.revents & POLLIN));
        dead = true;
      } else
        CHECK(op == 'D');
    }
    if (dead) CHECK(probe_retire_orphan(rx, 0) == 0);
    probe_close(rx);
    std::lock_guard guard(mappings_mutex);
    if (pool.use_count() == 1) mappings.erase(offer.address);
    pool.reset();
  }
};

struct Subscriber
{
  Inbox inbox;
  File wake{eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)};
  std::map<std::string, std::unique_ptr<Incoming>> writers;
  std::atomic<bool> stopping{false};
  std::thread worker;
  Subscriber(const std::string & topic, const rmw_qos_profile_t & qos, bool ignore)
  {
    Request request{};
    request.depth = history_depth(qos);
    request.replay = qos.durability == RMW_QOS_POLICY_DURABILITY_TRANSIENT_LOCAL;
    if (topic.size() >= sizeof request.topic) throw std::invalid_argument("oversized route");
    memcpy(request.topic, topic.c_str(), topic.size() + 1);
    worker = std::thread([this, key = prefix(topic), request, ignore] {
      while (!stopping) {
        std::erase_if(writers, [](auto & w) { return w.second->done.load(); });
        std::ifstream names("/proc/net/unix");
        std::string line;
        auto marker = "@" + key;
        while (std::getline(names, line)) {
          auto pos = line.find(marker);
          if (pos == std::string::npos) continue;
          auto path = line.substr(pos + 1);
          auto suffix = std::string_view(path).substr(key.size());
          if (
            suffix.empty() || suffix.size() > 20 ||
            suffix.find_first_not_of("0123456789") != suffix.npos)
            continue;
          if (!writers.contains(path))
            writers.emplace(path, std::make_unique<Incoming>(inbox, path, request, ignore));
        }
        pollfd e{wake, POLLIN, 0};
        poll(&e, 1, 50);
      }
      for (auto & [key, w] : writers) w->stop();
      writers.clear();
    });
  }
  ~Subscriber()
  {
    stopping = true;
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
  sample.connection->returned.push_back(sample.slot);
  notify(sample.connection->wake);
}
void IpcSubscription::receive(const std::function<void(Loan)> & admit)
{
  auto & s = Subscribers::instance().get(id_).inbox;
  std::unique_lock guard(s.mutex);
  if (s.queue.empty()) return;
  auto sample = s.queue.front();
  auto token = ++s.next;
  s.held.emplace(token, sample);
  Loan loan(sample.ptr, topic_name_, id_, token);
  s.queue.pop_front();
  if (s.queue.empty()) clear(fd());
  sample.connection->queued = false;
  ::notify(sample.connection->wake);
  guard.unlock();
  admit(std::move(loan));
}
}  // namespace agnocast
