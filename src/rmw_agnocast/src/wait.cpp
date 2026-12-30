#include "events.hpp"
#include "rmw_agnocast.hpp"

#include <chrono>
#include <cstdlib>
#include <string_view>
#include <new>
#include <optional>

using namespace rmw_agnocast;

namespace
{
/// Borrowed for one rmw_wait call. No registration survives filtering.
struct WaitInputs
{
  Context & context;
  rmw_subscriptions_t * subs;
  rmw_guard_conditions_t * guards;
  rmw_services_t * services;
  rmw_clients_t * clients;
  rmw_events_t * events;

  /// Recheck all sources under the context lock after every wake.
  bool ready_now() const
  {
    if (context.stopped) return true;
    if (guards)
      for (size_t i = 0; i < guards->guard_condition_count; ++i)
        if (auto g = static_cast<Guard *>(guards->guard_conditions[i]); g && g->triggered)
          return true;
    if (events)
      for (size_t i = 0; i < events->event_count; ++i)
        if (event_ready(events->events[i])) return true;
    if (services)
      for (size_t i = 0; i < services->service_count; ++i)
        if (services->services[i] && rpc_ready(services->services[i])) return true;
    if (clients)
      for (size_t i = 0; i < clients->client_count; ++i)
        if (clients->clients[i] && rpc_ready(clients->clients[i])) return true;
    if (subs)
      for (size_t i = 0; i < subs->subscriber_count; ++i)
        if (subs->subscribers[i] && ready(subs->subscribers[i])) return true;
    return false;
  }

  /// Remove inactive slots and consume triggered guards under the same lock.
  void filter() const
  {
    if (guards)
      for (size_t i = 0; i < guards->guard_condition_count; ++i) {
        auto g = static_cast<Guard *>(guards->guard_conditions[i]);
        if (!g || !g->triggered)
          guards->guard_conditions[i] = nullptr;
        else
          g->triggered = false;
      }
    if (subs)
      for (size_t i = 0; i < subs->subscriber_count; ++i)
        if (subs->subscribers[i] && !ready(subs->subscribers[i])) subs->subscribers[i] = nullptr;
    if (services)
      for (size_t i = 0; i < services->service_count; ++i)
        if (services->services[i] && !rpc_ready(services->services[i]))
          services->services[i] = nullptr;
    if (clients)
      for (size_t i = 0; i < clients->client_count; ++i)
        if (clients->clients[i] && !rpc_ready(clients->clients[i])) clients->clients[i] = nullptr;
    if (events)
      for (size_t i = 0; i < events->event_count; ++i)
        if (!event_ready(events->events[i])) events->events[i] = nullptr;
  }
};

// Experimental wait-set-local scheduling hints. They never postpone route
// readiness or replace the worker. Only actual subscriber readiness trains them.
struct ArrivalWindow
{
  using Clock = std::chrono::steady_clock;
  using Time = Clock::time_point;
  using Duration = Clock::duration;
  enum Mode {blocking, fixed, recent, predicted};
  static Mode select()
  {
    const char * value = std::getenv("D6_WAIT");
    if (!value) return blocking;
    const std::string_view mode(value);
    if (mode == "fixed") return fixed;
    if (mode == "recent") return recent;
    if (mode == "predicted") return predicted;
    return blocking;
  }

  Mode mode = select();
  Time last{}, begin{}, end{};
  Duration period{};

  void observe(Time now)
  {
    using namespace std::chrono_literals;
    if (mode == blocking || mode == fixed) return;
    auto elapsed = now - last;
    last = now;
    if (elapsed > 250ms || elapsed < 1ms) {
      period = Duration{};
      end = now;
      return;
    }
    // Reset on a rate change. Filter modest jitter over recent arrivals.
    if (elapsed < period / 2 || elapsed > period * 2)
      period = elapsed;
    else
      period += (elapsed - period) / 4;
    begin = mode == recent ? now : now + period - 4ms;
    end = now + period + 4ms;
  }

  Time next(Time now) const
  {
    using namespace std::chrono_literals;
    if (mode == fixed) return now + 1ms;
    if (now >= end) return Time::max();
    if (now < begin) return begin;
    return std::min(end, now + 1ms);
  }
};

struct LocalWaitSet : rmw_wait_set_t
{
  std::condition_variable changed;
  WaitRegistry::WaitSignal signal;
  int worker_fd = -1;
  ArrivalWindow window;
  ~LocalWaitSet()
  {
    if (worker_fd >= 0) close(worker_fd);
  }
  /// Lazily attach one eventfd on the first wait that includes a direct reader.
  explicit LocalWaitSet(Context * ctx) : rmw_wait_set_t{id, nullptr, ctx}, signal{ctx->waits} {}
};
}  // namespace

/// Create a wait set to store conditions that the middleware can wait on.
rmw_wait_set_t * rmw_create_wait_set(rmw_context_t * ctx, size_t)
{
  if (!state(ctx)) return nullptr;
  return new (std::nothrow) LocalWaitSet(state(ctx));
}
/// Destroy a wait set.
rmw_ret_t rmw_destroy_wait_set(rmw_wait_set_t * set)
{
  if (auto ret = check_initialized_handle(set); ret != RMW_RET_OK) return ret;
  delete static_cast<LocalWaitSet *>(set);
  return RMW_RET_OK;
}
/// Block until an entity becomes ready or the timeout expires, clearing inactive entries in the wait set.
rmw_ret_t rmw_wait(
  rmw_subscriptions_t * subs, rmw_guard_conditions_t * guards, rmw_services_t * services,
  rmw_clients_t * clients, rmw_events_t * events, rmw_wait_set_t * set, const rmw_time_t * timeout)
{
  if (auto ret = check_initialized_handle(set); ret != RMW_RET_OK) return ret;

  auto s = static_cast<Context *>(set->data);
  std::unique_lock lock(s->mutex);
  const WaitInputs inputs{*s, subs, guards, services, clients, events};
  auto active = [&] { return inputs.ready_now(); };
  bool awake = true;
  ArrivalWindow * observe_after_filter = nullptr;
  std::vector<pollfd> descriptors;
  std::vector<std::pair<size_t, void *>> starts;
  try {
    auto & local = *static_cast<LocalWaitSet *>(set);
    bool competing = false;
    if (subs) {
      for (size_t i = 0; i < subs->subscriber_count; ++i) {
        auto sub = subs->subscribers[i];
        if (!sub) continue;
        const bool direct = is_direct_reader(sub);
        if (!direct && (subs->subscriber_count != 1 ||
                        (timeout && !timeout->sec && !timeout->nsec) || active()))
          continue;
        auto start = descriptors.size();
        append_routes(sub, descriptors);
        if (descriptors.size() == start) continue;
        if (!direct) {
          // The worker is still running. If a new eventfd is unavailable, leave
          // the routes to it and use the ordinary condition-variable wait.
          if (local.worker_fd < 0) local.worker_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
          if (local.worker_fd < 0) {
            descriptors.resize(start);
            continue;
          }
          competing = true;
        }
        starts.emplace_back(start, sub);
      }
    }
    if (!starts.empty()) {
      descriptors.push_back({-1, POLLIN, 0});
      std::optional<WaitRegistry::ScopedWaiter> interest;
      const int fd = competing ? local.worker_fd : local.signal.attach();
      if (competing) interest.emplace(s->waits, subs, local.changed, fd);
      if (fd < 0) {
        RMW_SET_ERROR_MSG("wait eventfd failed");
        return RMW_RET_ERROR;
      }
      // A zero-timeout poll already consumes stale notifications without retrying.
      if (!timeout || timeout->sec || timeout->nsec) {
        // Notifications are hints. Recheck every readiness predicate under the context lock
        // before blocking, including state changes represented by a token removed here.
        eventfd_t previous;
        int ret;
        do {
          ret = eventfd_read(fd, &previous);
        } while (ret < 0 && errno == EINTR);
        if (ret < 0 && errno != EAGAIN) {
          RMW_SET_ERROR_MSG("cannot clear wait eventfd");
          return RMW_RET_ERROR;
        }
      }
      descriptors.back().fd = fd;
      using Clock = std::chrono::steady_clock;
      auto start = Clock::now();
      auto end = Clock::time_point::max();
      if (
        timeout &&
        timeout->sec < static_cast<uint64_t>(
                         std::chrono::duration_cast<std::chrono::seconds>(end - start).count()))
        end = start + std::chrono::seconds(timeout->sec) + std::chrono::nanoseconds(timeout->nsec);
      // The post-poll check below also covers the next iteration. The
      // context lock stays held until we poll again.
      awake = active();
      while (true) {
        timespec ts{};
        const auto now = Clock::now();
        const auto until = competing ? std::min(end, local.window.next(now)) : end;
        const bool bounded = awake || until != Clock::time_point::max();
        if (!awake && bounded) {
          auto remaining = std::max(Clock::duration::zero(), until - now);
          auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(remaining).count();
          ts = {ns / 1000000000, ns % 1000000000};
        }
        // Route acquisition below can enqueue a sample under this same mutex. Release it
        // before polling and reacquire it before inspecting the queues.
        lock.unlock();
        int n = ppoll(
          descriptors.data(), descriptors.size(), bounded ? &ts : nullptr,
          nullptr);
        if (n < 0 && errno != EINTR) {
          RMW_SET_ERROR_MSG("native ppoll failed");
          return RMW_RET_ERROR;
        }
        if (n > 0) {
          for (auto & d : descriptors)
            if (d.revents & (POLLERR | POLLHUP | POLLNVAL)) {
              RMW_SET_ERROR_MSG("invalid native wait descriptor");
              return RMW_RET_ERROR;
            }
          if (descriptors.back().revents & POLLIN) {
            // If only the eventfd fired, there is no readable route
            // to acquire. A successful wait can leave this token for
            // the next blocking registration to clear before polling.
            if (competing && n == 1) {
              lock.lock();
              awake = active();
              if (awake) break;
              lock.unlock();
            }
            eventfd_t count;
            while (eventfd_read(fd, &count) < 0 && errno == EINTR) {
            }
          }
          for (size_t i = 0; i < starts.size(); ++i) {
            size_t stop = i + 1 < starts.size() ? starts[i + 1].first : descriptors.size() - 1;
            auto first = starts[i].first;
            bool readable = false;
            for (size_t j = first; j < stop; ++j)
              if (descriptors[j].revents & POLLIN) readable = true;
            if (readable && !acquire_routes(starts[i].second, descriptors.data() + first, stop - first)) {
              // Another receiver owns admission. Sleep on the queue signal for
              // the rest of this wait instead of polling a still-readable route.
              for (size_t j = first; j < stop; ++j) descriptors[j].fd = -1;
            }
          }
        }
        lock.lock();
        awake = active();
        if (awake || (timeout && Clock::now() >= end)) break;
      }
      if (competing && awake) observe_after_filter = &local.window;
    } else if (!active()) {
      auto & changed = local.changed;
      WaitRegistry::ScopedWaiter registration(s->waits, subs, changed);
      if (timeout)
        awake = changed.wait_for(
          lock, std::chrono::seconds(timeout->sec) + std::chrono::nanoseconds(timeout->nsec), active);
      else
        changed.wait(lock, active);
    }
  } catch (const std::bad_alloc &) {
    RMW_SET_ERROR_MSG("native wait allocation failed");
    return RMW_RET_BAD_ALLOC;
  } catch (const std::exception & error) {
    RMW_SET_ERROR_MSG(error.what());
    return RMW_RET_ERROR;
  }
  inputs.filter();
  // A competing wait has exactly one subscription. Use its final filtered
  // readiness, after dropping the borrowed registration.
  if (observe_after_filter && subs->subscribers[0])
    observe_after_filter->observe(std::chrono::steady_clock::now());
  return awake ? RMW_RET_OK : RMW_RET_TIMEOUT;
}
