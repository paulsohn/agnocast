#include "message_codec.hpp"
#include "shared_layout.hpp"
#include <agnocast_buffer/reserve.hpp>

using namespace rmw_agnocast;
using namespace rmw_agnocast::endpoints;

/// Publish an application message using the endpoint’s native wire representation.
rmw_ret_t rmw_publish(const rmw_publisher_t * p, const void * msg, rmw_publisher_allocation_t *)
{
  if (auto ret = check_initialized_handle(p); ret != RMW_RET_OK) return ret;
  if (!msg) return RMW_RET_INVALID_ARGUMENT;
  auto & w = *static_cast<Writer *>(p->data);
  return publish_message(w, msg);
}

/// Publish a ROS message as a byte stream.
rmw_ret_t rmw_publish_serialized_message(
  const rmw_publisher_t * pub, const rmw_serialized_message_t * msg, rmw_publisher_allocation_t *)
{
  if (auto ret = check_initialized_handle(pub); ret != RMW_RET_OK) return ret;
  if (!msg) return RMW_RET_INVALID_ARGUMENT;
  auto & writer = *static_cast<Writer *>(pub->data);
  try {
    if (writer.cdr_wire) {
      if (!msg->buffer || !msg->buffer_length || msg->buffer_length > msg->buffer_capacity)
        return RMW_RET_INVALID_ARGUMENT;
      writer.publish_bytes(*msg);
      return RMW_RET_OK;
    }
    // Ordinary typed C++ publishers only need a codec for serialized input.
    const auto * ts = resolve_codec_support(writer.native_ts);
    auto loan = writer.borrow();
    auto ret = rmw_deserialize(msg, ts, loan.get());
    if (ret != RMW_RET_OK) {
      writer.cancel(std::move(loan));
      return ret;
    }
    writer.send(std::move(loan));
    return RMW_RET_OK;
  } catch (const std::exception & e) {
    RMW_SET_ERROR_MSG(e.what());
    return RMW_RET_ERROR;
  }
}

/// Borrow a loaned ROS message.
rmw_ret_t rmw_borrow_loaned_message(
  const rmw_publisher_t * p, const rosidl_message_type_support_t * ts, void ** msg)
{
  if (auto ret = check_initialized_handle(p); ret != RMW_RET_OK) return ret;
  if (!ts || !msg || *msg) return RMW_RET_INVALID_ARGUMENT;
  auto & w = *static_cast<Writer *>(p->data);
  if (!p->can_loan_messages) return RMW_RET_UNSUPPORTED;
  return w.borrow_for_application(msg);
}

// Predict from this sample and the last three completed sizes. The
// caller holds loan_mutex. Update history only after successful publication.
size_t Writer::predict_capacity(size_t bytes) const
{
  size_t peak = bytes;
  for (size_t i = 0; i < std::size(recent_sizes); ++i)
    if (i != recent_index) peak = std::max(peak, recent_sizes[i]);
  if (peak < 4096) {
    size_t step = 1;
    while (step <= peak / 16) step *= 2;
    return (peak + step - 1) / step * step;
  }
  if (peak <= next_capacity && next_capacity <= peak + peak / 8) return next_capacity;
  constexpr size_t overhead = 40;  // Estimate for the x86-64 heaphook and TLSF headers.
  const size_t target = peak + peak / 16;
  size_t bin = 1;
  while (bin <= target / 128) bin *= 2;
  const size_t rounded = (target + overhead + bin - 1) / bin * bin;
  return std::min(reservation_budget, rounded - overhead);
}

rmw_ret_t Writer::borrow_for_application(void ** msg)
{
  std::lock_guard lock(loan_mutex);
  try {
    if (!fixed_loan && !layout) {
      auto loan = std::make_unique<LocalPublisherLoan>(*members);
      auto * ptr = loan->message.get();
      if (buffer_offset) {
        using agnocast_buffer::detail::Bytes;
        using agnocast_buffer::detail::LoanBuffer;
        using agnocast_buffer::detail::Request;
        auto & field = loan_buffer(ptr);
        auto request = std::make_shared<Request>([this, ptr](Bytes & data, size_t n) {
          std::lock_guard guard(loan_mutex);
          auto it = local_loans.find(ptr);
          if (it == local_loans.end() || &loan_buffer(ptr) != &data ||
              n > reservation_budget || !data.empty()) return false;
          auto & owner = *it->second;
          if (data.capacity()) {
            if (owner.address != reinterpret_cast<uintptr_t>(data.data()) ||
                owner.capacity != data.capacity() || n > owner.capacity ||
                n < (owner.capacity + 1) / 2) return false;
          } else {
            if (owner.capacity) return false;  // Application replaced the vector.
            const auto remaining = reservation_budget - reserved_bytes;
            if (n > remaining) return false;
            // Honor an explicit size without speculative headroom.
            owner.reserve(data, n, remaining);
            if (!owner.capacity) return false;
            reserved_bytes += owner.capacity;
          }
          owner.hinted = true;
          return true;
        });
        // Completing the loan revokes the weak capability even if the field escaped.
        loan->request = request;
        field = Bytes(std::make_unique<LoanBuffer>(request));
        if (!defer_reservation)
          loan->reserve(field, next_capacity, reservation_budget - reserved_bytes);
      }
      auto entry = local_loans.emplace(ptr, std::move(loan));
      reserved_bytes += entry.first->second->capacity;
      *msg = ptr;
      return RMW_RET_OK;
    }
    auto loan = borrow();
    void * ptr = loan.get();
    // End the transport's thread-local allocation scope before handing out the pointer.
    agnocast::decrement_borrowed_publisher_num();
    try {
      borrowed.try_emplace(ptr, std::move(loan), layout != nullptr);
    } catch (...) {
      agnocast::increment_borrowed_publisher_num();
      cancel(std::move(loan));
      throw;
    }
    *msg = ptr;
    return RMW_RET_OK;
  } catch (const std::bad_alloc & e) {
    RMW_SET_ERROR_MSG(e.what());
    return RMW_RET_BAD_ALLOC;
  } catch (const std::exception & e) {
    RMW_SET_ERROR_MSG(e.what());
    return RMW_RET_ERROR;
  }
}

/// Consume an outstanding writer loan by publishing or cancelling it.
static rmw_ret_t finish_loan(const rmw_publisher_t * p, void * msg, bool publish)
{
  if (auto ret = check_initialized_handle(p); ret != RMW_RET_OK) return ret;
  if (!p->can_loan_messages) return RMW_RET_UNSUPPORTED;
  if (!msg) return RMW_RET_INVALID_ARGUMENT;
  auto & w = *static_cast<Writer *>(p->data);
  return w.finish_application_loan(msg, publish);
}

rmw_ret_t Writer::finish_application_loan(void * msg, bool publish)
{
  std::unique_lock lock(loan_mutex);
  if (!fixed_loan && !layout) {
    auto entry = local_loans.extract(msg);
    if (!entry) return RMW_RET_INVALID_ARGUMENT;
    entry.mapped()->request.reset();
    lock.unlock();
    return finish_local(std::move(entry.mapped()), publish);
  }
  // Publishing transfers ownership even when admission fails.
  auto entry = borrowed.find(msg);
  if (entry == borrowed.end()) return RMW_RET_INVALID_ARGUMENT;
  auto loan = std::move(entry->second.message);
  borrowed.erase(entry);  // Close the allocation scope on the original thread.
  lock.unlock();

  if (publish && layout && !layout->prepare_for_publish(msg)) {
    // A worker may have filled the loan, or the caller may have moved
    // private storage into it. Keep the source alive until copying finishes.
    const auto result = publish_message(*this, msg);
    agnocast::increment_borrowed_publisher_num();
    cancel(std::move(loan));
    return result;
  }
  // Both send and cancel close this scope on the completing thread.
  agnocast::increment_borrowed_publisher_num();
  try {
    if (publish)
      this->send(std::move(loan));
    else
      cancel(std::move(loan));
  } catch (const std::exception & e) {
    RMW_SET_ERROR_MSG(e.what());
    return RMW_RET_ERROR;
  }
  return RMW_RET_OK;
}

rmw_ret_t Writer::finish_local(std::unique_ptr<LocalPublisherLoan> loan, bool publish)
{
  auto * msg = loan->message.get();
  if (!buffer_offset) return publish ? publish_message(*this, msg) : RMW_RET_OK;

  // Backend conversion and destruction may reenter this writer. Keep the
  // reservation charged until destruction finishes, then update the budget.
  const auto capacity = loan->capacity;
  const bool hinted = loan->hinted;
  size_t size{};
  rmw_ret_t ret = RMW_RET_OK;
  if (publish) {
    try {
      auto & buffer = loan_buffer(msg);
      size = buffer.size();
      ret = publish_message(*this, msg, loan->can_transfer(buffer) ? &buffer : nullptr);
    } catch (const std::bad_alloc & e) {
      RMW_SET_ERROR_MSG(e.what());
      ret = RMW_RET_BAD_ALLOC;
    } catch (const std::exception & e) {
      RMW_SET_ERROR_MSG(e.what());
      ret = RMW_RET_ERROR;
    } catch (...) {
      RMW_SET_ERROR_MSG("Buffer publication failed");
      ret = RMW_RET_ERROR;
    }
  }
  loan.reset();
  std::lock_guard lock(loan_mutex);
  reserved_bytes -= capacity;
  if (publish && ret == RMW_RET_OK) {
    const auto bytes = size <= reservation_budget ? size : 0;
    next_capacity = predict_capacity(bytes);
    recent_sizes[recent_index] = bytes;
    recent_index = (recent_index + 1) % std::size(recent_sizes);
    defer_reservation = hinted;
  }
  return ret;
}

/// Publish a loaned ROS message.
rmw_ret_t rmw_publish_loaned_message(
  const rmw_publisher_t * p, void * msg, rmw_publisher_allocation_t *)
{
  return finish_loan(p, msg, true);
}
/// Return a loaned message previously borrowed from a publisher.
rmw_ret_t rmw_return_loaned_message_from_publisher(const rmw_publisher_t * p, void * msg)
{
  return finish_loan(p, msg, false);
}
