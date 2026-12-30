#include <utility>
// Opt-in, bounded userspace implementation of the transport's C++ IPC endpoints.
// Run in an isolated network and IPC namespace with cooperating processes.
#include "link.hpp"
#include "returns.hpp"

#include <agnocast/ipc_publisher.hpp>
#include <agnocast/ipc_subscription.hpp>

#include <sys/random.h>
#include <sys/un.h>

#include <algorithm>
#include <array>
#include <bit>
#include <map>
#include <system_error>
#include <thread>

namespace agnocast
{
namespace
{
int lease = -1;
constexpr unsigned limit = width * segments;
constexpr unsigned readers = 2;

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

sockaddr_un route(const std::string & name)
{
  return address(get_registered_domain_id(), std::hash<std::string>{}(name), 'T');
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
  ~File() { close(fd); }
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

// Only the RMW knows the message destructor. Hand completed addresses
// back to its normal publish/retirement loop in bounded batches.
struct Writer
{
  File listener{socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0)};
  File wake{eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)};
  std::mutex mutex;
  Pages pages;
  Link peers[readers];
  unsigned owners[limit]{};
  uint64_t objects[limit]{};
  uint64_t serial = 0;
  bool retiring = false, done = false;
  std::thread worker;

  explicit Writer(const std::string & topic)
  {
    auto addr = route(topic);
    if (
      bind(listener, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) ||
      listen(listener, readers))
      throw std::system_error(errno, std::generic_category(), "bind iceoryx2 route");
    pages.grow();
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

  void release(unsigned bit, int mask)
  {
    CHECK(mask >= 0 && unsigned(mask) < (1u << limit));
    for (unsigned i = 0; i < limit; ++i) {
      if (!(mask & (1 << i))) continue;
      CHECK(owners[i] & bit);
      owners[i] &= ~bit;
    }
  }

  void submit(Handle * tx, unsigned bit, unsigned slot)
  {
    CHECK(owners[slot] & bit);
    release(bit, probe_send(tx, slot));
  }

  void run()
  {
    std::unique_lock guard(mutex);
    while (!done) {
      pollfd events[2 + readers * 3]{};
      for (auto & e : events) e.fd = -1;
      events[0].events = POLLIN;
      events[1] = {wake, POLLIN, 0};
      for (auto & l : peers) {
        if (!l.tx && !retiring) events[0].fd = listener;
        if (!l.tx) continue;
        l.offer_page(pages);
        if (retiring && l.state == State::Active && !l.deferred && !l.stop_requested) {
          l.stop_requested = true;
          if (!control(l.sock, 'E')) l.state = State::AwaitExit;
        }
        auto e = events + 2 + (&l - peers) * 3;
        e[0] = {l.death, POLLIN, 0};
        e[1] = {l.returns, POLLIN, 0};
        e[2] = {l.state == State::AwaitExit ? -1 : l.sock, POLLIN, 0};
      }
      guard.unlock();
      int rc;
      do {
        rc = poll(events, std::size(events), -1);
      } while (rc < 0 && errno == EINTR);
      CHECK(rc > 0);
      guard.lock();
      if (events[1].revents) clear(wake);
      for (unsigned i = 0; i < readers; ++i) peers[i].dispatch(*this, 1u << i, events + 2 + 3 * i);
      if (!retiring && events[0].revents) {
        int fd = accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
        if (fd < 0) continue;
        for (auto & l : peers) {
          if (l.tx) continue;
          l.attach(
            fd, identity(), reinterpret_cast<void *>(local_pool_range().begin), agnocast_fd, lease);
          break;
        }
      }
    }
  }

  template <class Batch>
  void collect(Batch & batch)
  {
    for (unsigned i = 0; i < limit && batch.ret_released_num < MAX_RELEASE_NUM; ++i) {
      if (!objects[i] || owners[i]) continue;
      batch.ret_released_addrs[batch.ret_released_num++] = objects[i];
      objects[i] = 0;
    }
  }

  ioctl_publish_msg_args publish(uint64_t ptr)
  {
    std::lock_guard guard(mutex);
    CHECK(!retiring && is_in_local_mempool(reinterpret_cast<void *>(ptr), 1));
    unsigned slot = 0;
    while (slot < limit && owners[slot]) ++slot;
    if (slot == limit) throw PublishRejected{};
    ioctl_publish_msg_args batch{};
    collect(batch);
    if (slot >= pages.count * width) {
      pages.grow();
      notify(wake);
    }
    objects[slot] = ptr;
    auto & d = pages.at(slot);
    d = {++serial, ptr - local_pool_range().begin};
    for (unsigned i = 0; i < readers; ++i) {
      auto & l = peers[i];
      if (l.state != State::Active) continue;
      unsigned bit = 1u << i;
      l.discard(*this, bit);
      owners[slot] |= bit;
      if (!l.eligible(slot)) {
        l.deferred = slot;
        continue;
      }
      submit(l.tx, bit, slot);
      notify(l.data);
    }
    return batch;
  }
};
using Writers = Registry<Writer>;
}  // namespace

IpcPublisher::IpcPublisher(
  const std::string &, const std::string & topic, const rmw_qos_profile_t &)
: topic_name_(topic), id_(Writers::instance().add(std::make_unique<Writer>(topic)))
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
  return std::count_if(std::begin(w.peers), std::end(w.peers), [](auto & l) {
    return l.state == State::Active && l.mapped;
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
      w.retiring = true;
      notify(w.wake);
    }
    w.collect(request.batch);
    for (unsigned i = 0; i < limit; ++i)
      if (w.objects[i] && !w.owners[i]) request.batch.ret_more = 1;
    for (auto & l : w.peers)
      if (l.tx) request.ret_pending = 1;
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

struct Subscriber
{
  File ready{eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)};
  File wake{eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)};
  std::mutex mutex;
  std::shared_ptr<Mapping> pool;
  Pages pages;
  std::atomic<bool> connected{false}, stopping{false};
  int queued = 0, returned = 0, held = 0;
  std::thread worker;

  explicit Subscriber(const std::string & topic, bool ignore_local)
  : worker([this, addr = route(topic), ignore_local] { run(addr, ignore_local); })
  {
  }

  ~Subscriber()
  {
    stopping = true;
    notify(wake);
    worker.join();
  }

  // The session has drained the queue and all application references.
  void detach()
  {
    CHECK(!queued && !held && !returned);
    pages.reset();
    std::lock_guard guard(mappings_mutex);
    if (pool && pool.use_count() == 1) mappings.erase(reinterpret_cast<uintptr_t>(pool->base));
    pool.reset();
  }

  void release(int mask)
  {
    std::lock_guard guard(mutex);
    CHECK((held & mask) == mask);
    held &= ~mask;
    returned |= mask;
    notify(wake);
  }

  void run(sockaddr_un addr, bool ignore_local)
  {
    while (!stopping) {
      File sock(socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0));
      if (connect(sock, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0) {
        session(sock, ignore_local);
        detach();
      }
      pollfd e{wake, POLLIN, 0};
      poll(&e, 1, 20);
    }
  }

  void session(int sock, bool ignore_local)
  {
    File death(peer_pidfd(sock));
    pollfd setup[] = {{sock, POLLIN, 0}, {wake, POLLIN, 0}};
    if (poll(setup, 2, -1) < 0 || stopping) return;
    Offer offer{};
    int fds[5];
    if (!transfer(sock, offer, fds, false)) return;
    File backing(fds[0]), lock(fds[1]), data(fds[2]), completions(fds[3]), space(fds[4]);
    {
      std::lock_guard guard(mappings_mutex);
      auto & entry = mappings[offer.address];
      pool = entry.lock();
      if (!pool) entry = pool = std::make_shared<Mapping>(offer.address, backing, lock);
    }
    Handle * rx = probe_open_segments(offer.generation, false, width, 1, segments);
    CHECK(rx);
    Returns fifo{rx};
    bool open = control(sock, 'R'), closing = false, finished = false, dead = false;
    unsigned outstanding = 0;
    for (;;) {
      bool take = !fifo.pending && outstanding < credits;
      pollfd e[] = {
        {dead ? -1 : int(death), POLLIN, 0},
        {open ? sock : -1, POLLIN, 0},
        {wake, POLLIN, 0},
        {take ? int(data) : -1, POLLIN, 0},
        {fifo.pending && !dead ? int(space) : -1, POLLIN, 0}};
      int n;
      do {
        n = poll(e, std::size(e), -1);
      } while (n < 0 && errno == EINTR);
      CHECK(n > 0);
      if (e[0].revents) {
        dead = finished = true;
        open = false;
      }
      if (e[2].revents) clear(wake);
      if (e[3].revents) clear(data);
      if (e[4].revents) clear(space);
      if (open && e[1].revents) {
        char peek;
        auto size = recv(sock, &peek, 1, MSG_PEEK | MSG_TRUNC);
        if (size == sizeof(Offer)) {
          Offer page{};
          int file[1];
          CHECK(transfer(sock, page, file, false));
          CHECK(page.generation == offer.generation && page.address == pages.count);
          {
            std::lock_guard guard(mutex);
            pages.map(file[0], PROT_READ);
          }
          open = control(sock, 'M');
          connected = open;
        } else if (size == 1) {
          char op = command(sock);
          if (op == 'E') {
            if (!closing) open = control(sock, 'S');
            closing = true;
          } else {
            CHECK(op == 'F' && closing);
            finished = true;
          }
        } else
          open = false;
      }
      if (open && !closing && stopping) {
        closing = true;
        open = control(sock, 'S');
      }
      // Keep all Rust receiver operations on this thread. The final ROS
      // reference can be released by any thread, including the executor.
      int releases;
      bool busy;
      {
        std::lock_guard guard(mutex);
        if (stopping && queued) {
          returned |= queued;
          queued = 0;
        }
        releases = std::exchange(returned, 0);
        busy = queued;
      }
      unsigned before = fifo.pending + std::popcount(unsigned(releases));
      fifo.flush();
      while (releases) {
        unsigned slot = std::countr_zero(unsigned(releases));
        releases &= releases - 1;
        fifo.release(slot);
      }
      outstanding -= before - fifo.pending;
      if (before > fifo.pending) notify(completions);
      bool empty = false;
      if (!busy && outstanding < credits && (dead || !fifo.pending)) {
        int mask = probe_take(rx);
        CHECK(mask >= 0);
        if (!mask)
          empty = true;
        else {
          ++outstanding;
          std::lock_guard guard(mutex);
          if (stopping || (ignore_local && pool->local)) {
            returned |= mask;
            notify(wake);
          } else {
            queued = mask;
            notify(ready);
          }
        }
      }
      if (finished && outstanding == fifo.pending && (empty || outstanding == credits)) {
        if (dead)
          CHECK(probe_retire_orphan(rx, fifo.mask()) == 0);
        else if (fifo.pending)
          continue;
        break;
      }
    }
    connected = false;
    // Keep the receiver until the sender confirms destruction. Otherwise
    // writer exit between F and D can strand the named iceoryx2 connection.
    if (!dead) {
      char op = control(sock, 'C') ? command(sock) : 0;
      if (!op) {
        pollfd exit_event{death, POLLIN, 0};
        int rc;
        do {
          rc = poll(&exit_event, 1, -1);
        } while (rc < 0 && errno == EINTR);
        CHECK(rc == 1 && (exit_event.revents & POLLIN));
        CHECK(probe_retire_orphan(rx, 0) == 0);
      } else
        CHECK(op == 'D');
    }
    probe_close(rx);
  }
};
using Subscribers = Registry<Subscriber>;
}  // namespace

IpcSubscription::IpcSubscription(
  const std::string &, const std::string & topic, const rmw_qos_profile_t &, bool ignore_local)
: topic_name_(topic),
  id_(Subscribers::instance().add(std::make_unique<Subscriber>(topic, ignore_local))),
  notify_eventfd_(Subscribers::instance().get(id_).ready)
{
}

IpcSubscription::~IpcSubscription()
{
  Subscribers::instance().erase(id_);
}

uint32_t IpcSubscription::get_publisher_count() const
{
  return Subscribers::instance().get(id_).connected;
}

void release_subscriber_reference(const std::string &, topic_local_id_t id, int64_t entry)
{
  Subscribers::instance().get(id).release(static_cast<int>(entry));
}

void IpcSubscription::receive(const std::function<void(Loan)> & admit)
{
  auto & s = Subscribers::instance().get(id_);
  std::unique_lock guard(s.mutex);
  if (!s.queued) return;
  unsigned index = std::countr_zero(unsigned(s.queued));
  auto offset = s.pages.at(index).offset;
  CHECK(offset < s.pool->size);
  Loan sample(static_cast<char *>(s.pool->base) + offset, topic_name_, id_, s.queued);
  clear(fd());
  s.held |= s.queued;
  s.queued = 0;
  ::notify(s.wake);
  guard.unlock();
  admit(std::move(sample));
}
}  // namespace agnocast
