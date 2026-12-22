#include "message_codec.hpp"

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
  std::lock_guard lock(w.mutex);
  try {
    if (!w.fixed_loan) {
      auto loan = std::make_unique<LocalPublisherLoan>(*w.members);
      auto * ptr = loan->message.get();
      if (w.buffer_offset) {
        loan->reserve(
          w.loan_buffer(ptr), w.next_capacity, Writer::reservation_budget - w.reserved_bytes);
      }
      auto entry = w.local_loans.emplace(ptr, std::move(loan));
      w.reserved_bytes += entry.first->second->capacity;
      *msg = ptr;
      return RMW_RET_OK;
    }
    auto loan = w.borrow();
    void * ptr = loan.get();
    // End the transport's thread-local allocation scope before handing out the pointer.
    agnocast::decrement_borrowed_publisher_num();
    try {
      w.borrowed.try_emplace(ptr, std::move(loan));
    } catch (...) {
      agnocast::increment_borrowed_publisher_num();
      w.cancel(std::move(loan));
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
  std::unique_lock lock(w.mutex);
  if (!w.fixed_loan) {
    auto entry = w.local_loans.extract(msg);
    if (!entry) return RMW_RET_INVALID_ARGUMENT;
    lock.unlock();
    // Backend conversions and destruction can call application code. Keep the
    // reservation charged, but release the map lock before invoking either.
    auto & loan = entry.mapped();
    // Dynamic members can be allocated on any thread. Copy them into one
    // transport loan entirely on the publishing thread.
    if (!w.buffer_offset) return publish ? rmw_publish(p, msg, nullptr) : RMW_RET_OK;
    const auto capacity = loan->capacity;
    size_t size{};
    rmw_ret_t ret = RMW_RET_OK;
    if (publish) {
      try {
        auto & buffer = w.loan_buffer(msg);
        size = buffer.size();
        ret = publish_message(w, msg, loan->can_transfer(buffer) ? &buffer : nullptr);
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
    lock.lock();
    w.reserved_bytes -= capacity;
    if (publish && ret == RMW_RET_OK)
      w.next_capacity = size <= Writer::reservation_budget ? size : 0;
    return ret;
  }
  auto it = w.borrowed.find(msg);
  if (it == w.borrowed.end()) return RMW_RET_INVALID_ARGUMENT;
  // Publishing transfers ownership even when admission fails.
  auto loan = w.borrowed.extract(it);
  // Both send and cancel close this scope on the completing thread.
  agnocast::increment_borrowed_publisher_num();
  try {
    if (publish)
      w.send(std::move(loan.mapped()));
    else
      w.cancel(std::move(loan.mapped()));
  } catch (const std::exception & e) {
    RMW_SET_ERROR_MSG(e.what());
    return RMW_RET_ERROR;
  }
  return RMW_RET_OK;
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
