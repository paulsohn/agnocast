#pragma once

#include "endpoints.hpp"

namespace rmw_agnocast::endpoints
{
using Buffer = rosidl::Buffer<uint8_t>;
struct CopyPlan;

/// Check a supplied copy plan before selecting a queued sample.
rmw_ret_t resolve_plan(
  const Reader & reader, const rmw_subscription_allocation_t & allocation, const CopyPlan *& plan);

/// Convert an ordinary publish or a local application loan to the writer's wire representation.
/// Only the loan completion path may surrender a transferable payload.
rmw_ret_t publish_message(Writer & writer, const void * message, Buffer * transferable = nullptr);

/// Convert one selected sample without consuming it. Release retired backends after unlocking.
rmw_ret_t read_message(
  Reader & reader, const Loan & sample, void * message, const CopyPlan * plan,
  std::vector<Buffer> & retired);

/// Produce ordinary CDR from a typed wire object or a split Buffer frame.
rmw_ret_t serialize_sample(Reader & reader, const Loan & sample, rmw_serialized_message_t * message);
}  // namespace rmw_agnocast::endpoints
