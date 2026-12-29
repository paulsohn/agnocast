#include "endpoints.hpp"

#include <agnocast/ipc_subscription.hpp>

#include <dlfcn.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <system_error>
#include <thread>

namespace rmw_agnocast
{
namespace
{
thread_local Context::ReaderRetirement * retiring_here = nullptr;

// Only contexts finalized by their own worker need a process-level join.
struct FinalJoin : Context::ReaderRetirement
{
  FinalJoin()
  {
    static const char anchor{};
    Dl_info info{};
    if (!dladdr(&anchor, &info)) throw std::runtime_error("cannot locate reader library");
    auto * handle = dlopen(info.dli_fname, RTLD_LAZY | RTLD_NOLOAD | RTLD_NODELETE);
    if (!handle) throw std::runtime_error("cannot retain reader library");
    dlclose(handle);
  }
  ~FinalJoin() { drain(); }
};

FinalJoin & final_join()
{
  static FinalJoin slot;
  return slot;
}
}

void Context::ReaderRetirement::defer(Context * owner)
{
  // The calling worker remains counted until its callback returns.
  final_join().reserve_join();
  std::lock_guard lock(mutex);
  deferred = owner;
}

void Context::ReaderRetirement::begin_worker()
{
  reserve_join();
  retiring_here = this;
}

void Context::ReaderRetirement::reserve_join()
{
  std::lock_guard lock(mutex);
  ++pending;
}

void Context::ReaderRetirement::complete(std::thread worker)
{
  Context * owner{};
  std::thread final_worker;
  {
    std::lock_guard lock(mutex);
    last.swap(worker);
    if (--pending == 0) {
      if (deferred) {
        owner = deferred;
        final_worker.swap(last);
      } else {
        changed.notify_one();
      }
    }
  }
  // The predecessor has already finished deleting its reader.
  if (worker.joinable()) worker.join();
  if (owner) {
    delete owner;
    final_join().complete(std::move(final_worker));
  }
}

bool Context::ReaderRetirement::drain()
{
  if (retiring_here == this) return false;
  std::unique_lock lock(mutex);
  changed.wait(lock, [this] { return pending == 0; });
  lock.unlock();
  if (last.joinable()) last.join();
  return true;
}
}  // namespace rmw_agnocast

namespace rmw_agnocast::endpoints
{
std::string node_name(const rmw_node_t & owner)
{
  std::string name = owner.namespace_;
  if (name.empty() || name.back() != '/') name += '/';
  return name + owner.name;
}

struct TransportReader::Registrations
{
  std::vector<std::unique_ptr<agnocast::IpcSubscription>> routes;
};

// A retained sample needs the subscriptions, but must never keep a worker alive.
struct TransportReader::Worker
{
  std::mutex acquire_mutex;
  int stop_fd = -1;
  std::thread thread;
  // Only the worker can request retirement, while it owns admission.
  bool retiring = false;
};

TransportReader::TransportReader(Reader & reader)
: reader_(reader), registrations_(std::make_shared<Registrations>()), worker_(std::make_unique<Worker>())
{
}

TransportReader::~TransportReader() = default;

void TransportReader::attach(const std::string & route, bool ignore_local)
{
  registrations_->routes.push_back(std::make_unique<agnocast::IpcSubscription>(
    node_name(*reader_.owner_node), route, reader_.transport_qos(true), ignore_local));
}

void TransportReader::start()
{
  worker_->stop_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  if (worker_->stop_fd < 0)
    throw std::system_error(errno, std::generic_category(), "create IPC stop descriptor");
  try {
    worker_->thread = std::thread([this] {
      run();
      if (worker_->retiring) {
        // run() has unwound. Deleting the reader also destroys this transport.
        // Use only the saved locals afterward. complete() may delete the context.
        auto & retirement = reader_.context->retirement;
        auto self = std::move(worker_->thread);
        close(worker_->stop_fd);
        delete &reader_;
        retirement.complete(std::move(self));
      }
    });
  } catch (...) {
    close(worker_->stop_fd);
    throw;
  }
}

bool TransportReader::retire_from_worker()
{
  if (worker_->thread.get_id() != std::this_thread::get_id()) return false;
  reader_.context->retirement.begin_worker();
  worker_->retiring = true;
  return true;
}

void TransportReader::run() try {
  std::vector<pollfd> descriptors;
  append_routes(descriptors);
  descriptors.push_back({worker_->stop_fd, POLLIN, 0});
  for (;;) {
    if (poll(descriptors.data(), descriptors.size(), -1) < 0) {
      if (errno == EINTR) continue;
      throw std::system_error(errno, std::generic_category(), "poll IPC routes");
    }
    // Check shutdown first, even when a busy route is continuously readable.
    if (descriptors.back().revents) return;
    acquire_ready(descriptors.data(), descriptors.size() - 1);
    if (worker_->retiring || reader_.terminal) return;
  }
} catch (...) {
  if (!worker_->retiring) reader_.fail(std::current_exception());
}

void TransportReader::stop()
{
  if (!worker_->thread.joinable()) return;
  while (eventfd_write(worker_->stop_fd, 1) < 0 && errno == EINTR) {
  }
  worker_->thread.join();
  close(worker_->stop_fd);
}

std::shared_ptr<TransportReader::ViewOwner> TransportReader::retain(const Loan & sample) const
{
  return std::make_shared<ViewOwner>(ViewOwner{registrations_, sample});
}

size_t TransportReader::publisher_count() const
{
  size_t count = 0;
  for (const auto & route : registrations_->routes) count += route->get_publisher_count();
  return count;
}

void TransportReader::append_routes(std::vector<pollfd> & descriptors) const
{
  for (const auto & route : registrations_->routes) descriptors.push_back({route->fd(), POLLIN, 0});
}

bool TransportReader::drain(const pollfd * descriptors, bool opportunistic)
{
  // Several wait sets can signal the same reader. Keep receive and admission in order.
  std::unique_lock lock(worker_->acquire_mutex, std::defer_lock);
  // A new registration must not install a callback between checking
  // eligibility and admission. Never wait for it on an executor thread.
  std::unique_lock registration(reader_.callback_mutex, std::defer_lock);
  if (opportunistic) {
    if (!lock.try_lock() || !registration.try_lock() || reader_.worker_only) return false;
  } else {
    lock.lock();
  }
  if (reader_.terminal) return false;
  const auto & routes = registrations_->routes;
  for (size_t i = 0; i < routes.size(); ++i) {
    if (!descriptors || (descriptors[i].revents & POLLIN))
      routes[i]->receive([this](Loan sample) {
        // Release the rest of an already granted batch without calling the retired reader.
        if (!worker_->retiring) reader_.admit(std::move(sample));
      });
    if (worker_->retiring) break;
  }
  return true;
}

void TransportReader::acquire()
{
  drain(nullptr);
}

bool TransportReader::acquire_ready(const pollfd * descriptors, size_t count, bool opportunistic)
{
  if (count != registrations_->routes.size()) throw std::logic_error("IPC route count mismatch");
  for (size_t i = 0; i < count; ++i) {
    if (descriptors[i].revents & (POLLERR | POLLHUP | POLLNVAL))
      throw std::runtime_error("invalid IPC route descriptor");
  }
  return drain(descriptors, opportunistic);
}

}  // namespace rmw_agnocast::endpoints
