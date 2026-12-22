#include "endpoints.hpp"

#include <agnocast_buffer/agnocast_buffer.hpp>

#include <algorithm>

namespace rmw_agnocast::endpoints
{
Reader::Reader(
  const rmw_node_t * owner, const rosidl_message_type_support_t * ts, const char * name,
  const rmw_qos_profile_t & q, const rmw_subscription_options_t & options, bool rpc)
: Endpoint(owner, ts, name, q, rpc), context(state(owner->context)), transport(*this)
{
  configure_deadline(false);
  if (cdr_wire && !library && options.acceptable_buffer_backends) {
    const std::string accepted = options.acceptable_buffer_backends;
    borrow_buffers = accepted == "any" ||
      ("," + accepted + ",").find(std::string(",") + agnocast_buffer::backend + ",") !=
        std::string::npos;
  }
  if (qos.history == RMW_QOS_POLICY_HISTORY_KEEP_ALL) {
    admission_loss =
      std::shared_ptr<Event>(new Event{context, topic, type, false, qos, RMW_EVENT_MESSAGE_LOST});
    events.emplace(RMW_EVENT_MESSAGE_LOST, admission_loss);
  }
  if (
    !typed_wire() && options.content_filter_options &&
    options.content_filter_options->filter_expression &&
    *options.content_filter_options->filter_expression)
    throw std::runtime_error("filters on serialized messages unsupported");
  if (!rpc && options.content_filter_options)
    filter = Filter(*members, *options.content_filter_options);
  auto attach = [&](const std::string & suffix) {
    transport.attach(route + suffix, options.ignore_local_publications);
  };
  auto attach_durabilities = [&](const std::string & reliability) {
    attach(reliability + "/t");
    if (qos.durability == RMW_QOS_POLICY_DURABILITY_VOLATILE) attach(reliability + "/v");
  };
  attach_durabilities("/r");
  if (qos.reliability == RMW_QOS_POLICY_RELIABILITY_BEST_EFFORT) attach_durabilities("/b");
  handle.implementation_identifier = id;
  handle.data = this;
  handle.topic_name = topic.c_str();
  handle.options = options;
  handle.can_loan_messages = !library && typed_wire();
  handle.is_cft_enabled = bool(filter.matches);
  handle.is_cft_supported = typed_wire();
  if (!rpc) lease.announce(owner, 'S', topic, type, ts->get_type_hash_func(ts), &qos);
  const char * selected = std::getenv("AGNOCAST_RMW_POLL_TOPIC");
  direct = !rpc && selected && topic == selected;
  if (!direct) transport.start();
}

void Reader::reclaim_expired()
{
  const auto now = monotonic_ns();
  if (now < earliest_expiry) return;

  // Publishers can offer different lifespans. Admission order therefore
  // does not imply expiry order. Preserve the order of all survivors.
  earliest_expiry = 0;
  auto expired = [&](const QueuedSample & sample) {
    const auto expiry = sample.header.expiry;
    if (!expiry) return false;
    if (expiry <= now) return true;
    if (!earliest_expiry || expiry < earliest_expiry) earliest_expiry = expiry;
    return false;
  };
  pending.erase(std::remove_if(pending.begin(), pending.end(), expired), pending.end());
}

void Reader::admit(Loan sample)
{
  bool rejected = false;
  {
    std::lock_guard lock(context->mutex);
    SampleHeader header;
    std::memcpy(
      &header, static_cast<const char *>(sample.get()) + wire_size(), sizeof(header));
    if (header.offered_deadline > deadline_period) return;
    if (header.expiry && monotonic_ns() >= header.expiry) return;
    if (filter.matches && !filter.matches(sample.get())) return;
    if (deadline) deadline->sample();
    const auto limit = admission_loss ? history_limit : qos.depth;
    if (earliest_expiry && pending.size() >= limit) reclaim_expired();
    if (admission_loss && ready() && pending.size() >= history_limit) {
      ++admission_loss->added;
      ++admission_loss->total;
      admission_loss->pending = true;
      rejected = true;
    } else {
      if (!admission_loss && pending.size() == qos.depth) pending.pop_front();
      pending.push_back({std::move(sample), header, system_ns(), ++sequence});
      if (header.expiry && (!earliest_expiry || header.expiry < earliest_expiry)) {
        earliest_expiry = header.expiry;
      }
    }
  }
  if (direct && !rejected && !deadline) {
    // A wait set watching a direct reader always polls its native descriptors.
    // Other pollers may need the queued sample after this worker drains the route.
    std::lock_guard lock(context->signals_mutex);
    for (int fd : context->signals) {
      while (eventfd_write(fd, 1) == -1 && errno == EINTR) {
      }
    }
  } else {
    // RPC handles and event-only wait sets do not list the reader as a subscription.
    context->notify(internal || rejected || deadline ? nullptr : this);
  }
  if (rejected) {
    std::lock_guard lock(admission_loss->callback_mutex);
    if (admission_loss->callback)
      admission_loss->callback(admission_loss->data, 1);
    else
      ++admission_loss->unreported;
    return;
  }
  std::lock_guard callback_lock(callback_mutex);
  if (callback)
    callback(callback_data, 1);
  else
    ++unreported;
}

void Reader::fail(std::exception_ptr error)
{
  {
    std::lock_guard lock(context->mutex);
    if (failure) return;
    failure = std::move(error);
  }
  context->notify();
}

rmw_ret_t Reader::report_failure() const
{
  try {
    std::rethrow_exception(failure);
  } catch (const std::bad_alloc &) {
    RMW_SET_ERROR_MSG("reader allocation failed");
    return RMW_RET_BAD_ALLOC;
  } catch (const std::exception & error) {
    RMW_SET_ERROR_MSG(error.what());
  } catch (...) {
    RMW_SET_ERROR_MSG("unknown reader failure");
  }
  return RMW_RET_ERROR;
}

void Reader::before_take()
{
  if (!direct) return;
  {
    std::lock_guard lock(context->mutex);
    if (failure || ready()) return;
  }
  try {
    transport.acquire();
  } catch (...) {
    fail(std::current_exception());
  }
}

bool Reader::ready()
{
  while (!pending.empty() && pending.front().header.expiry &&
         monotonic_ns() >= pending.front().header.expiry)
    pending.pop_front();
  return !pending.empty();
}

Reader::~Reader()
{
  transport.stop();
}
}  // namespace rmw_agnocast::endpoints

using namespace rmw_agnocast::endpoints;

bool rmw_agnocast::is_direct_reader(void * sub) { return static_cast<Reader *>(sub)->direct; }
void rmw_agnocast::append_routes(void * sub, std::vector<pollfd> & descriptors)
{
  auto & reader = *static_cast<Reader *>(sub);
  if (reader.direct || (!reader.worker_only && !reader.deadline && !reader.admission_loss))
    reader.transport.append_routes(descriptors);
}
bool rmw_agnocast::acquire_routes(void * sub, const pollfd * descriptors, size_t count)
{
  auto & reader = *static_cast<Reader *>(sub);
  try {
    if (reader.worker_only) return false;
    return reader.transport.acquire_ready(descriptors, count, !reader.direct);
  } catch (...) {
    reader.fail(std::current_exception());
    return true;
  }
}
bool rmw_agnocast::ready(void * sub)
{
  auto & reader = *static_cast<Reader *>(sub);
  return reader.failure || reader.ready();
}
