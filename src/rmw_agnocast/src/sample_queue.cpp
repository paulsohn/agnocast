#include "sample_queue.hpp"

#include <algorithm>

namespace rmw_agnocast::endpoints
{
void SampleQueue::reclaim_expired()
{
  const auto now = monotonic_ns();
  if (now < earliest_expiry_) return;

  // Publishers can offer different lifespans. Admission order therefore
  // does not imply expiry order. Preserve the order of all survivors.
  earliest_expiry_ = 0;
  auto expired = [&](const QueuedSample & sample) {
    const auto expiry = sample.header.expiry;
    if (!expiry) return false;
    if (expiry <= now) return true;
    if (!earliest_expiry_ || expiry < earliest_expiry_) earliest_expiry_ = expiry;
    return false;
  };
  pending_.erase(std::remove_if(pending_.begin(), pending_.end(), expired), pending_.end());
}

bool SampleQueue::admit(
  Loan && loan, const SampleHeader & header, size_t depth, size_t history_limit)
{
  const auto limit = history_limit ? history_limit : depth;
  if (earliest_expiry_ && pending_.size() >= limit) reclaim_expired();
  if (history_limit) {
    if (front() && pending_.size() >= limit) return false;
  } else if (pending_.size() == depth) {
    pending_.pop_front();
  }
  pending_.push_back({std::move(loan), header, system_ns(), ++sequence_});
  if (header.expiry && (!earliest_expiry_ || header.expiry < earliest_expiry_)) {
    earliest_expiry_ = header.expiry;
  }
  return true;
}

rmw_ret_t SampleQueue::finish_take(void ** loan, rmw_message_info_t * info)
{
  auto & sample = pending_.front();
  if (loan) {
    const auto * ptr = sample.loan.get();
    try {
      if (!held_.try_emplace(ptr, std::move(sample.loan)).second) {
        RMW_SET_ERROR_MSG("reader already holds this loan");
        return RMW_RET_ERROR;
      }
    } catch (const std::bad_alloc &) {
      RMW_SET_ERROR_MSG("failed to retain subscription loan");
      return RMW_RET_BAD_ALLOC;
    }
    *loan = const_cast<void *>(ptr);
  }
  if (info) *info = sample.info();
  pending_.pop_front();
  return RMW_RET_OK;
}
}  // namespace rmw_agnocast::endpoints
