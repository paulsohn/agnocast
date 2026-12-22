#pragma once

#include <rmw/rmw.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <condition_variable>
#include <list>
#include <mutex>
#include <thread>
#include <vector>

namespace rmw_agnocast
{
/// The context mutex protects readiness. This lock protects borrowed wait
/// arguments and descriptors. Never acquire the context lock while holding it.
class WaitRegistry
{
  struct Waiter
  {
    const rmw_subscriptions_t * subscriptions;
    std::condition_variable & changed;
    int wake_fd;
    std::thread::id thread;

    bool watches(const void * reader) const
    {
      if (!subscriptions) return false;
      for (size_t i = 0; i < subscriptions->subscriber_count; ++i)
        if (subscriptions->subscribers[i] == reader) return true;
      return false;
    }
  };
  // signals_mutex protects both registries and the lifetime of borrowed wait arguments.
  std::vector<Waiter *> waiters;
  std::mutex signals_mutex;
  std::list<int> signals;
  void signal_pollers_locked()
  {
    for (int fd : signals) {
      while (eventfd_write(fd, 1) < 0 && errno == EINTR) {}
    }
  }

public:
  /// Count scoped registrations while the caller holds the context lock.
  size_t registered()
  {
    std::lock_guard lock(signals_mutex);
    return waiters.size();
  }

  /// Direct readers have no condition-variable waiters.
  void notify_pollers()
  {
    std::lock_guard lock(signals_mutex);
    signal_pollers_locked();
  }

  /// Wake context waiters, including wait sets blocked on native descriptors.
  void notify(const void * reader = nullptr)
  {
    std::lock_guard lock(signals_mutex);
    for (auto * waiter : waiters) {
      if (reader && !waiter->watches(reader)) continue;
      if (waiter->wake_fd < 0) {
        waiter->changed.notify_one();
      } else if (waiter->thread != std::this_thread::get_id()) {
        // An executor doing admission will check the queue before it can sleep.
        while (eventfd_write(waiter->wake_fd, 1) < 0 && errno == EINTR) {}
      }
    }
    signal_pollers_locked();
  }

  struct WaitSignal
  {
    WaitRegistry & context;
    int fd = -1;

    explicit WaitSignal(WaitRegistry & registry) : context(registry) {}
    WaitSignal(const WaitSignal &) = delete;
    WaitSignal & operator=(const WaitSignal &) = delete;

    /// Register a wakeup descriptor with the context and return it to the polling thread.
    int attach()
    {
      if (fd >= 0) return fd;
      std::lock_guard lock(context.signals_mutex);
      // Reserve the list entry first so an allocation failure cannot leak a descriptor.
      context.signals.push_back(-1);
      fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
      if (fd < 0)
        context.signals.pop_back();
      else
        context.signals.back() = fd;
      return fd;
    }
    /// Unregister the descriptor before closing it so future notifications cannot write to it.
    ~WaitSignal()
    {
      if (fd < 0) return;
      std::lock_guard lock(context.signals_mutex);
      context.signals.remove(fd);
      close(fd);
    }
  };

  // Register under the context lock before releasing it to sleep. Unregister before
  // rmw_wait clears inactive entries or returns the arrays to the caller.
  struct ScopedWaiter
  {
    WaitRegistry & context;
    Waiter waiter;

    ScopedWaiter(WaitRegistry & ctx, const rmw_subscriptions_t * subs, std::condition_variable & changed,
                 int wake_fd = -1)
    : context(ctx), waiter{subs, changed, wake_fd, std::this_thread::get_id()}
    {
      std::lock_guard lock(context.signals_mutex);
      context.waiters.push_back(&waiter);
    }

    ScopedWaiter(const ScopedWaiter &) = delete;
    ScopedWaiter & operator=(const ScopedWaiter &) = delete;

    ~ScopedWaiter()
    {
      std::lock_guard lock(context.signals_mutex);
      auto & waiters = context.waiters;
      waiters.erase(std::find(waiters.begin(), waiters.end(), &waiter));
    }
  };
};
}  // namespace rmw_agnocast
