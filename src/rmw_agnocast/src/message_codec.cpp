#include "message_codec.hpp"
#include "metadata_plan.hpp"
#include "serialized_message.hpp"

#include <agnocast_buffer/agnocast_buffer.hpp>

#include <rosidl_typesupport_introspection_cpp/field_types.hpp>
#include <optional>
#include <typeinfo>

namespace rmw_agnocast::endpoints
{
using namespace rosidl_typesupport_introspection_cpp;

std::shared_ptr<const BufferPlan> make_buffer_plan(const MessageMembers & members)
{
  auto plan = std::make_shared<BufferPlan>();
  if (!plan->build(members)) return {};
  return plan;
}

void Writer::publish_bytes(
  const rmw_serialized_message_t & bytes,
  const std::vector<const rosidl::Buffer<uint8_t> *> & fields,
  rosidl::Buffer<uint8_t> * transferable, const void * source)
{
  auto loan = publisher.borrow_loaned_message(wire_size() + sizeof(SampleHeader));
  auto * frame = new (loan.get()) BufferFrame;
  try {
    // Construct strings and vectors only while the publisher pool is active.
    frame->prepared = source != nullptr;
    if (source)
      buffer_plan->store(source, frame->metadata);
    else
      frame->metadata.assign(bytes.buffer, bytes.buffer + bytes.buffer_length);
    // Allocate every payload inside the active publisher pool.
    frame->payloads.reserve(fields.size());
    for (const auto * field : fields) {
      if (field == transferable) {
        auto & storage = static_cast<std::vector<uint8_t> &>(*transferable);
        frame->payloads.push_back(std::move(storage));
      } else {
        frame->payloads.push_back(field->to_vector());
      }
    }
  } catch (...) {
    publisher.cancel_message(std::move(loan), [this](void * p) { destroy(p); });
    throw;
  }
  send(std::move(loan));
}

namespace
{
/// Copy a ROS C++ message field by field using its introspection metadata.
void copy_message(
  const MessageMembers & members, const void * from, void * to,
  std::vector<const Buffer *> * fields = nullptr)
{
  for (size_t i = 0; i < members.member_count_; ++i) {
    auto & f = members.members_[i];
    const void * src = static_cast<const char *>(from) + f.offset_;
    void * dst = static_cast<char *>(to) + f.offset_;
    if (fields && f.is_rosidl_buffer_) {
      if (f.type_id_ != ROS_TYPE_UINT8) throw std::runtime_error("unsupported Buffer element");
      fields->push_back(static_cast<const Buffer *>(src));
      *static_cast<Buffer *>(dst) = Buffer{};
      continue;
    }
    if (f.is_array_) {
      size_t n = f.size_function(src);
      if (f.resize_function) f.resize_function(dst, n);
      // Generated C++ float32 arrays, including bounded sequences, have contiguous storage.
      if (f.type_id_ == ROS_TYPE_FLOAT && f.get_function && f.get_const_function) {
        if (n != 0) {
          std::memcpy(f.get_function(dst, 0), f.get_const_function(src, 0), n * sizeof(float));
        }
        continue;
      }
      for (size_t j = 0; j < n; ++j) {
        if (fields && f.type_id_ == ROS_TYPE_MESSAGE) {
          copy_message(*static_cast<const MessageMembers *>(f.members_->data),
            f.get_const_function(src, j), f.get_function(dst, j), fields);
        } else if (f.type_id_ == ROS_TYPE_BOOLEAN) {
          bool v;
          f.fetch_function(src, j, &v);
          f.assign_function(dst, j, &v);
        } else {
          f.assign_function(dst, j, f.get_const_function(src, j));
        }
      }
      continue;
    }
    switch (f.type_id_) {
      case ROS_TYPE_MESSAGE:
        copy_message(*static_cast<const MessageMembers *>(f.members_->data), src, dst, fields);
        break;
      case ROS_TYPE_STRING:
        *static_cast<std::string *>(dst) = *static_cast<const std::string *>(src);
        break;
      case ROS_TYPE_WSTRING:
        *static_cast<std::u16string *>(dst) = *static_cast<const std::u16string *>(src);
        break;
      case ROS_TYPE_LONG_DOUBLE:
        std::memcpy(dst, src, sizeof(long double));
        break;
      case ROS_TYPE_DOUBLE:
      case ROS_TYPE_INT64:
      case ROS_TYPE_UINT64:
        std::memcpy(dst, src, 8);
        break;
      case ROS_TYPE_FLOAT:
      case ROS_TYPE_INT32:
      case ROS_TYPE_UINT32:
        std::memcpy(dst, src, 4);
        break;
      case ROS_TYPE_WCHAR:
      case ROS_TYPE_INT16:
      case ROS_TYPE_UINT16:
        std::memcpy(dst, src, 2);
        break;
      case ROS_TYPE_BOOLEAN:
      case ROS_TYPE_CHAR:
      case ROS_TYPE_OCTET:
      case ROS_TYPE_INT8:
      case ROS_TYPE_UINT8:
        std::memcpy(dst, src, 1);
        break;
      default:
        throw std::runtime_error("unsupported native field");
    }
  }
}
/// Traverse the restored sequence lengths in the same order as copy_message.
template<typename Visit>
void visit_buffers(const MessageMembers & members, void * msg, const Visit & visit)
{
  for (size_t i = 0; i < members.member_count_; ++i) {
    const auto & f = members.members_[i];
    void * value = static_cast<char *>(msg) + f.offset_;
    if (f.is_rosidl_buffer_) {
      if (f.type_id_ != ROS_TYPE_UINT8) throw std::runtime_error("unsupported Buffer element");
      visit(*static_cast<Buffer *>(value));
    } else if (f.type_id_ == ROS_TYPE_MESSAGE) {
      const auto & nested = *static_cast<const MessageMembers *>(f.members_->data);
      if (f.is_array_) {
        const size_t count = f.size_function(value);
        for (size_t j = 0; j < count; ++j)
          visit_buffers(nested, f.get_function(value, j), visit);
      } else {
        visit_buffers(nested, value, visit);
      }
    }
  }
}

/// Restore a C++ sample. One shared owner pins every field of the same publication.
rmw_ret_t restore(
  Reader & reader, const Loan & loan, void * msg, bool borrow,
  std::vector<Buffer> * retired = nullptr)
{
  const auto & frame = *static_cast<const BufferFrame *>(loan.get());
  // A reused destination may own a backend with an application-defined deleter.
  // Move it out before deserializing. The moved-from Buffer has empty CPU storage.
  const auto visit = [&](auto fn) {
    if (reader.buffer_plan) {
      for (auto offset : reader.buffer_plan->fields.buffers)
        fn(*reinterpret_cast<Buffer *>(static_cast<char *>(msg) + offset));
    } else {
      visit_buffers(*reader.members, msg, fn);
    }
  };
  if (retired) {
    visit([retired](Buffer & buffer) {
      const auto * impl = buffer.get_impl();
      if (typeid(*impl) != typeid(rosidl::CpuBufferImpl<uint8_t>))
        retired->emplace_back(std::move(buffer));
    });
  }
  if (frame.prepared) {
    if (!reader.buffer_plan || frame.payloads.size() != reader.buffer_plan->fields.buffers.size())
      throw std::runtime_error("incompatible shared Buffer plan");
    reader.buffer_plan->restore(frame.metadata, msg);
  } else {
    rmw_serialized_message_t bytes{};
    bytes.buffer = const_cast<uint8_t *>(frame.metadata.data());
    bytes.buffer_length = bytes.buffer_capacity = frame.metadata.size();
    auto ret = rmw_deserialize(&bytes, reader.native_ts, msg);
    if (ret != RMW_RET_OK || frame.payloads.empty()) return ret;
  }
  std::vector<Buffer *> fields;
  visit([&](Buffer & b) { fields.push_back(&b); });
  if (fields.size() != frame.payloads.size()) throw std::runtime_error("Buffer count mismatch");
  auto owner = borrow ? reader.transport.retain(loan) : nullptr;
  for (size_t i = 0; i < fields.size(); ++i) {
    const auto & payload = frame.payloads[i];
    if (owner) {
      std::shared_ptr<const std::vector<uint8_t>> bytes_owner(owner, &payload);
      *fields[i] = Buffer(std::make_unique<agnocast_buffer::AgnocastBufferImpl>(
        std::move(bytes_owner)));
    } else {
      *fields[i] = payload;
    }
  }
  return RMW_RET_OK;
}

/// Produce ordinary CDR for a logger, gateway or C subscriber.
rmw_ret_t serialize_frame(Reader & reader, const Loan & loan, rmw_serialized_message_t * msg)
{
  const auto & frame = *static_cast<const BufferFrame *>(loan.get());
  if (frame.prepared || !frame.payloads.empty()) {
    LocalMessage local(*reader.members);
    const auto ret = restore(reader, loan, local.get(), false);
    if (ret != RMW_RET_OK) return ret;
    return rmw_serialize(local.get(), reader.native_ts, msg);
  }
  if (msg->buffer_capacity < frame.metadata.size()) {
    const auto ret = rmw_serialized_message_resize(msg, frame.metadata.size());
    if (ret != RMW_RET_OK) return ret;
  }
  std::memcpy(msg->buffer, frame.metadata.data(), frame.metadata.size());
  msg->buffer_length = frame.metadata.size();
  return RMW_RET_OK;
}

/// Encode metadata separately and move only an explicitly surrendered pool vector.
rmw_ret_t publish_buffer_frame(Writer & w, const void * msg, Buffer * transferable)
{
  std::vector<const Buffer *> fields;
  // Preserve lazy codec retry for endpoints whose CDR support was absent at creation.
  if (w.buffer_plan && !w.library &&
      std::strcmp(w.application_ts->typesupport_identifier, "rosidl_typesupport_fastrtps_cpp") == 0) {
    fields.reserve(w.buffer_plan->fields.buffers.size());
    for (auto offset : w.buffer_plan->fields.buffers)
      fields.push_back(reinterpret_cast<const Buffer *>(static_cast<const char *>(msg) + offset));
    w.publish_bytes({}, fields, transferable, msg);
    return RMW_RET_OK;
  }

  SerializedMessage scratch;
  auto & bytes = scratch.data;
  std::optional<LocalMessage> metadata;
  if (!w.library) {
    metadata.emplace(*w.members);
    copy_message(*w.members, msg, metadata->get(), &fields);
    msg = metadata->get();
  }
  auto ret = rmw_serialize(msg, w.application_ts, &bytes);
  if (ret != RMW_RET_OK) return ret;
  w.publish_bytes(bytes, fields, transferable);
  return RMW_RET_OK;
}

}  // namespace

rmw_ret_t resolve_plan(
  const Reader & reader, const rmw_subscription_allocation_t & allocation, const CopyPlan *& plan)
{
  if (allocation.implementation_identifier != rmw_agnocast::id)
    return RMW_RET_INCORRECT_RMW_IMPLEMENTATION;
  plan = static_cast<const CopyPlan *>(allocation.data);
  if (!plan || plan->type != reader.members || reader.library) return RMW_RET_INVALID_ARGUMENT;
  return RMW_RET_OK;
}

rmw_ret_t publish_message(Writer & w, const void * msg, Buffer * transferable)
{
  try {
    if (w.cdr_wire) {
      return publish_buffer_frame(w, msg, transferable);
    }
    auto loan = w.borrow();
    try {
      if (w.library) {
        SerializedMessage scratch;
        auto & bytes = scratch.data;
        auto ret = rmw_serialize(msg, w.application_ts, &bytes);
        if (ret == RMW_RET_OK) ret = rmw_deserialize(&bytes, w.native_ts, loan.get());
        if (ret != RMW_RET_OK) {
          w.cancel(std::move(loan));
          return ret;
        }
      } else {
        copy_message(*w.members, msg, loan.get());
      }
    } catch (...) {
      w.cancel(std::move(loan));
      throw;
    }
    w.send(std::move(loan));
    return RMW_RET_OK;
  } catch (const std::bad_alloc & e) {
    RMW_SET_ERROR_MSG(e.what());
    return RMW_RET_BAD_ALLOC;
  } catch (const std::exception & e) {
    RMW_SET_ERROR_MSG(e.what());
    return RMW_RET_ERROR;
  }
}

rmw_ret_t read_message(
  Reader & r, const Loan & sample, void * msg, const CopyPlan * plan,
  std::vector<Buffer> & retired)
{
  try {
    if (r.cdr_wire) {
      rmw_ret_t ret;
      if (r.library) {
        SerializedMessage scratch;
        auto & bytes = scratch.data;
        ret = serialize_frame(r, sample, &bytes);
        if (ret == RMW_RET_OK) ret = rmw_deserialize(&bytes, r.application_ts, msg);
      } else {
        ret = restore(r, sample, msg, r.borrow_buffers, &retired);
      }
      if (ret != RMW_RET_OK) return ret;
    } else if (r.library) {
      SerializedMessage scratch;
      auto & bytes = scratch.data;
      auto ret = rmw_serialize(sample.get(), r.native_ts, &bytes);
      if (ret == RMW_RET_OK) ret = rmw_deserialize(&bytes, r.application_ts, msg);
      if (ret != RMW_RET_OK) return ret;
    } else if (plan)
      plan->copy(sample.get(), msg);
    else
      copy_message(*r.members, sample.get(), msg);
  } catch (const std::bad_alloc & e) {
    RMW_SET_ERROR_MSG(e.what());
    return RMW_RET_BAD_ALLOC;
  } catch (const std::exception & e) {
    RMW_SET_ERROR_MSG(e.what());
    return RMW_RET_ERROR;
  }
  return RMW_RET_OK;
}

rmw_ret_t serialize_sample(Reader & reader, const Loan & sample, rmw_serialized_message_t * msg)
{
  return reader.cdr_wire ? serialize_frame(reader, sample, msg)
                         : rmw_serialize(sample.get(), reader.native_ts, msg);
}
}  // namespace rmw_agnocast::endpoints

using namespace rmw_agnocast;
using namespace rmw_agnocast::endpoints;

/// Prepare a reusable copy plan for a fixed-size C++ message.
rmw_ret_t rmw_init_subscription_allocation(
  const rosidl_message_type_support_t * ts, const rosidl_runtime_c__Sequence__bound *,
  rmw_subscription_allocation_t * allocation)
{
  if (!ts || !allocation || allocation->data || allocation->implementation_identifier)
    return RMW_RET_INVALID_ARGUMENT;
  auto intro = get_message_typesupport_handle(ts, "rosidl_typesupport_introspection_cpp");
  if (!intro) {
    RMW_SET_ERROR_MSG("subscription allocation requires C++ introspection");
    return RMW_RET_UNSUPPORTED;
  }
  try {
    auto plan = std::make_unique<CopyPlan>();
    plan->type = static_cast<const MessageMembers *>(intro->data);
    if (!plan->append(*plan->type, 0)) {
      RMW_SET_ERROR_MSG("subscription allocation requires fixed-size fields");
      return RMW_RET_UNSUPPORTED;
    }
    *allocation = {rmw_agnocast::id, plan.release()};
    return RMW_RET_OK;
  } catch (const std::bad_alloc &) {
    return RMW_RET_BAD_ALLOC;
  }
}
/// Release the copy plan created for subscription takes.
rmw_ret_t rmw_fini_subscription_allocation(rmw_subscription_allocation_t * a)
{
  if (!a || !a->data) return RMW_RET_INVALID_ARGUMENT;
  if (a->implementation_identifier != rmw_agnocast::id) return RMW_RET_INCORRECT_RMW_IMPLEMENTATION;
  delete static_cast<CopyPlan *>(a->data);
  *a = {};
  return RMW_RET_OK;
}
