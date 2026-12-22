#include "message_codec.hpp"

using namespace rmw_agnocast;
using namespace rmw_agnocast::endpoints;

/// Keep selection and transfer atomic. Release displaced backends after unlocking.
static rmw_ret_t take_locked(
  Reader & r, void * msg, void ** loan, bool * taken, rmw_message_info_t * info,
  const rmw_subscription_allocation_t * allocation, std::vector<Buffer> & retired)
{
  const CopyPlan * plan = nullptr;
  if (allocation) {
    const auto result = resolve_plan(r, *allocation, plan);
    if (result != RMW_RET_OK) return result;
  }
  *taken = false;
  if (r.failure) return r.report_failure();
  const auto * next = r.samples.front();
  if (!next) return RMW_RET_OK;
  if (msg) {
    const auto result = read_message(r, next->loan, msg, plan, retired);
    if (result != RMW_RET_OK) return result;
  }
  const auto result = r.samples.finish_take(loan, info);
  *taken = result == RMW_RET_OK;
  return result;
}
/// Validate the take request and acquire the context lock before accessing the reader queue.
static rmw_ret_t take(
  const rmw_subscription_t * sub, void * msg, void ** loan, bool * taken, rmw_message_info_t * info,
  rmw_subscription_allocation_t * allocation = nullptr)
{
  if (auto ret = check_initialized_handle(sub); ret != RMW_RET_OK) return ret;
  if (loan && !sub->can_loan_messages) return RMW_RET_UNSUPPORTED;
  if ((!msg && !loan) || !taken) return RMW_RET_INVALID_ARGUMENT;
  auto & r = *static_cast<Reader *>(sub->data);
  r.before_take();
  std::vector<Buffer> retired;
  std::lock_guard lock(r.context->mutex);
  return take_locked(r, msg, loan, taken, info, allocation, retired);
}

/// Take multiple incoming ROS messages with their metadata.
rmw_ret_t rmw_take_sequence(
  const rmw_subscription_t * sub, size_t count, rmw_message_sequence_t * messages,
  rmw_message_info_sequence_t * infos, size_t * taken, rmw_subscription_allocation_t * allocation)
{
  if (
    !sub || !taken || !messages || !infos || !count || messages->capacity < count ||
    infos->capacity < count || !messages->data || !infos->data) {
    RMW_SET_ERROR_MSG("invalid batch take arguments or insufficient capacity");
    return RMW_RET_INVALID_ARGUMENT;
  }
  if (sub->implementation_identifier != rmw_agnocast::id) {
    RMW_SET_ERROR_MSG("subscription belongs to another middleware");
    return RMW_RET_INCORRECT_RMW_IMPLEMENTATION;
  }
  for (size_t i = 0; i < count; ++i) {
    if (!messages->data[i]) {
      RMW_SET_ERROR_MSG("batch take requires initialized destination messages");
      return RMW_RET_INVALID_ARGUMENT;
    }
  }
  auto & reader = *static_cast<Reader *>(sub->data);
  reader.before_take();
  std::vector<Buffer> retired;
  std::lock_guard lock(reader.context->mutex);
  *taken = 0;
  while (*taken < count) {
    bool received;
    auto result = take_locked(
      reader, messages->data[*taken], nullptr, &received, &infos->data[*taken], allocation, retired);
    if (result != RMW_RET_OK) return result;
    if (!received) break;
    ++*taken;
    messages->size = infos->size = *taken;
  }
  return RMW_RET_OK;
}
/// Take an incoming ROS message with its metadata.
rmw_ret_t rmw_take_with_info(
  const rmw_subscription_t * s, void * m, bool * t, rmw_message_info_t * i,
  rmw_subscription_allocation_t * allocation)
{
  if (!i) return RMW_RET_INVALID_ARGUMENT;
  return take(s, m, nullptr, t, i, allocation);
}
/// Take a native loan and return its publication and reception metadata.
rmw_ret_t rmw_take_loaned_message_with_info(
  const rmw_subscription_t * s, void ** m, bool * t, rmw_message_info_t * i,
  rmw_subscription_allocation_t *)
{
  if (!i) return RMW_RET_INVALID_ARGUMENT;
  return take(s, nullptr, m, t, i);
}
/// Take an incoming ROS message, loaned by the middleware.
rmw_ret_t rmw_take_loaned_message(
  const rmw_subscription_t * s, void ** m, bool * t, rmw_subscription_allocation_t *)
{
  return take(s, nullptr, m, t, nullptr);
}
/// Return a loaned ROS message previously taken from a subscription.
rmw_ret_t rmw_return_loaned_message_from_subscription(const rmw_subscription_t * s, void * msg)
{
  if (auto ret = check_initialized_handle(s); ret != RMW_RET_OK) return ret;
  if (!s->can_loan_messages) return RMW_RET_UNSUPPORTED;
  if (!msg) return RMW_RET_INVALID_ARGUMENT;
  auto & r = *static_cast<Reader *>(s->data);
  std::lock_guard lock(r.context->mutex);
  return r.samples.return_loan(msg) ? RMW_RET_OK : RMW_RET_INVALID_ARGUMENT;
}

/// Copy the next available sample into the caller’s initialized message.
rmw_ret_t rmw_take(
  const rmw_subscription_t * s, void * m, bool * t, rmw_subscription_allocation_t * a)
{
  return take(s, m, nullptr, t, nullptr, a);
}

/// Take an incoming ROS message as a byte stream with its metadata.
rmw_ret_t rmw_take_serialized_message_with_info(
  const rmw_subscription_t * sub, rmw_serialized_message_t * msg, bool * taken,
  rmw_message_info_t * info, rmw_subscription_allocation_t *)
{
  if (auto ret = check_initialized_handle(sub); ret != RMW_RET_OK) return ret;
  if (!msg || !taken || !info) return RMW_RET_INVALID_ARGUMENT;
  auto & reader = *static_cast<Reader *>(sub->data);
  reader.before_take();
  std::lock_guard lock(reader.context->mutex);
  *taken = false;
  if (reader.failure) return reader.report_failure();
  const auto * sample = reader.samples.front();
  if (!sample) return RMW_RET_OK;
  rmw_ret_t ret;
  try {
    ret = serialize_sample(reader, sample->loan, msg);
  } catch (const std::exception & e) {
    RMW_SET_ERROR_MSG(e.what());
    return RMW_RET_ERROR;
  }
  if (ret != RMW_RET_OK) return ret;
  ret = reader.samples.finish_take(nullptr, info);
  *taken = ret == RMW_RET_OK;
  return ret;
}
/// Take an incoming ROS message as a byte stream.
rmw_ret_t rmw_take_serialized_message(
  const rmw_subscription_t * sub, rmw_serialized_message_t * msg, bool * taken,
  rmw_subscription_allocation_t * allocation)
{
  rmw_message_info_t info{};
  return rmw_take_serialized_message_with_info(sub, msg, taken, &info, allocation);
}
