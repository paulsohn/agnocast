#pragma once

#include "rmw_agnocast.hpp"
#include "transport.hpp"

#include <chrono>
#include <cstring>
#include <deque>
#include <map>

namespace rmw_agnocast::endpoints
{
/// Read the monotonic clock in nanoseconds for local expiry checks.
inline int64_t monotonic_ns()
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
           std::chrono::steady_clock::now().time_since_epoch())
    .count();
}
/// Read the system clock in nanoseconds for ROS message timestamps.
inline int64_t system_ns()
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
           std::chrono::system_clock::now().time_since_epoch())
    .count();
}

struct SampleHeader
{
  uint8_t gid[RMW_GID_STORAGE_SIZE];
  int64_t offered_deadline;
  int64_t expiry;
  int64_t stamp;
  uint64_t sequence;
};
struct QueuedSample
{
  Loan loan;
  SampleHeader header;
  int64_t received;
  uint64_t sequence;
  /// Build RMW message metadata from the queued sample's publication and reception records.
  rmw_message_info_t info() const
  {
    rmw_message_info_t out{};
    out.source_timestamp = header.stamp;
    out.received_timestamp = received;
    out.publication_sequence_number = header.sequence;
    out.reception_sequence_number = sequence;
    out.publisher_gid.implementation_identifier = id;
    std::memcpy(out.publisher_gid.data, header.gid, sizeof(header.gid));
    return out;
  }
};

/// One reader owns both unread and handed-out loans. All operations require
/// the context mutex. The transport registrations must outlive this queue.
class SampleQueue
{
public:
  /// KEEP_ALL rejects a live overflow. KEEP_LAST replaces the oldest survivor.
  bool admit(Loan && loan, const SampleHeader & header, size_t depth, size_t history_limit);

  /// Select the next live sample. Its address is valid until the next mutation.
  const QueuedSample * front()
  {
    while (!pending_.empty()) {
      const auto expiry = pending_.front().header.expiry;
      if (!expiry || monotonic_ns() < expiry) return &pending_.front();
      pending_.pop_front();
    }
    return nullptr;
  }

  /// Commit a successful copy or move the selected loan into the return table.
  /// Conversion failures leave the front intact for retry.
  rmw_ret_t finish_take(void ** loan, rmw_message_info_t * info);

  /// Transfer the selected envelope to RPC for decoding outside the lock.
  Loan extract()
  {
    auto loan = std::move(pending_.front().loan);
    pending_.pop_front();
    return loan;
  }

  /// Drop undeliverable samples after terminal failure. Outstanding loans remain returnable.
  void discard_pending() { pending_.clear(); }

  /// Reject pointers that this reader never handed out.
  bool return_loan(const void * message) { return held_.erase(message) != 0; }

private:
  /// Reclaim expired slots before rejecting or displacing a live sample.
  void reclaim_expired();

  std::deque<QueuedSample> pending_;
  std::map<const void *, Loan> held_;
  uint64_t sequence_{};
  // A take may leave this earlier than the actual minimum, never later.
  int64_t earliest_expiry_{};
};
}  // namespace rmw_agnocast::endpoints
