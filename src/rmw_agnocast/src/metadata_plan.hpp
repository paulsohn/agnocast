#pragma once

#include <rosidl_typesupport_introspection_cpp/field_types.hpp>
#include <rosidl_typesupport_introspection_cpp/message_introspection.hpp>

#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace rmw_agnocast
{
namespace endpoints __attribute__((visibility("hidden")))
{
using namespace rosidl_typesupport_introspection_cpp;

struct BufferPlan;
struct SequenceField
{
  size_t offset;
  const MessageMember * member;
  std::unique_ptr<BufferPlan> element;
};

struct BufferFields
{
  std::vector<size_t> buffers;
  std::vector<size_t> strings;
  std::vector<SequenceField> sequences;
};

// Build the copy schedule once. Only primitive subobjects are copied, never
// message padding, container control blocks or C++ object headers.
struct CopyPlan
{
  const MessageMembers * type;
  struct Span
  {
    size_t offset, bytes;
  };
  std::vector<Span> spans;
  /// Extend the copy plan with the fixed-size fields at the supplied base offset.
  bool append(const MessageMembers & members, size_t base, BufferFields * fields = nullptr)
  {
    for (size_t i = 0; i < members.member_count_; ++i) {
      const auto & f = members.members_[i];
      if (fields && f.is_rosidl_buffer_ && f.type_id_ == ROS_TYPE_UINT8) {
        fields->buffers.push_back(base + f.offset_);
        continue;
      }
      if (fields && f.type_id_ == ROS_TYPE_STRING && !f.is_array_) {
        fields->strings.push_back(base + f.offset_);
        continue;
      }
      if (fields && f.type_id_ == ROS_TYPE_MESSAGE && f.is_array_ &&
          (!f.array_size_ || f.is_upper_bound_)) {
        if (!f.members_ || !f.members_->data || !f.size_function || !f.resize_function ||
            !f.get_const_function || !f.get_function)
          return false;
        fields->sequences.push_back({base + f.offset_, &f, nullptr});
        continue;
      }
      if (f.is_rosidl_buffer_ || (f.is_array_ && (!f.array_size_ || f.is_upper_bound_)))
        return false;
      size_t offset = base + f.offset_, count = f.is_array_ ? f.array_size_ : 1;
      if (f.type_id_ == ROS_TYPE_MESSAGE) {
        const auto & nested = *static_cast<const MessageMembers *>(f.members_->data);
        for (size_t n = 0; n < count; ++n)
          if (!append(nested, offset + n * nested.size_of_, fields)) return false;
        continue;
      }
      size_t width;
      switch (f.type_id_) {
        case ROS_TYPE_BOOLEAN:
          width = sizeof(bool);
          break;
        case ROS_TYPE_CHAR:
        case ROS_TYPE_OCTET:
        case ROS_TYPE_INT8:
        case ROS_TYPE_UINT8:
          width = 1;
          break;
        case ROS_TYPE_WCHAR:
        case ROS_TYPE_INT16:
        case ROS_TYPE_UINT16:
          width = 2;
          break;
        case ROS_TYPE_FLOAT:
        case ROS_TYPE_INT32:
        case ROS_TYPE_UINT32:
          width = 4;
          break;
        case ROS_TYPE_DOUBLE:
        case ROS_TYPE_INT64:
        case ROS_TYPE_UINT64:
          width = 8;
          break;
        case ROS_TYPE_LONG_DOUBLE:
          width = sizeof(long double);
          break;
        default:
          return false;
      }
      spans.push_back({offset, count * width});
    }
    return true;
  }
  /// Apply the prepared byte ranges to an initialized destination message.
  void copy(const void * source, void * dest) const
  {
    for (auto span : spans)
      std::memcpy(
        static_cast<char *>(dest) + span.offset, static_cast<const char *>(source) + span.offset,
        span.bytes);
  }
};

/// Offsets are relative to an initialized C++ object. No message addresses are cached.
struct BufferPlan
{
  CopyPlan primitives;
  BufferFields fields;

  // Even an empty string or sequence contributes a length. Use this lower
  // bound to reject impossible element counts before resizing a destination.
  size_t minimum{};

  bool build(const MessageMembers & members, unsigned depth = 0)
  {
    primitives.type = &members;
    if (!primitives.append(members, 0, &fields)) return false;
    // Payload offsets must be constant across the entire sample. A Buffer in
    // a sequence element requires the generic recursive payload visitor.
    if (depth == 0 ? fields.buffers.empty() : !fields.buffers.empty()) return false;
    for (const auto & span : primitives.spans) minimum += span.bytes;
    minimum += sizeof(size_t) * (fields.strings.size() + fields.sequences.size());
    for (auto & seq : fields.sequences) {
      // Fall back for recursive or unusually deep type descriptions.
      if (depth >= 32) return false;
      seq.element = std::make_unique<BufferPlan>();
      const auto & nested = *static_cast<const MessageMembers *>(seq.member->members_->data);
      if (!seq.element->build(nested, depth + 1) || !seq.element->minimum) return false;
    }
    return true;
  }

  static void check_count(const MessageMember & member, size_t count)
  {
    if (member.is_upper_bound_ && count > member.array_size_)
      throw std::length_error("shared sequence exceeds bound");
  }

  /// Measure first so the shared allocation never grows during encoding.
  size_t measure(const char * base, size_t available) const
  {
    const auto initial = available;
    auto account = [&](size_t n) {
      if (n > available) throw std::length_error("shared metadata too large");
      available -= n;
    };
    account(minimum);
    for (auto offset : fields.strings)
      account(reinterpret_cast<const std::string *>(base + offset)->size());
    for (const auto & seq : fields.sequences) {
      const auto & f = *seq.member;
      const auto * value = base + seq.offset;
      const auto count = f.size_function(value);
      check_count(f, count);
      if (count > available / seq.element->minimum)
        throw std::length_error("shared sequence too large");
      for (size_t i = 0; i < count; ++i)
        account(seq.element->measure(
          static_cast<const char *>(f.get_const_function(value, i)), available));
    }
    return initial - available;
  }

  /// Each sequence has a count followed by complete element records.
  void encode(const char * base, uint8_t *& out) const
  {
    auto put = [&](const void * src, size_t n) {
      std::memcpy(out, src, n);
      out += n;
    };
    for (const auto & span : primitives.spans) put(base + span.offset, span.bytes);
    for (auto offset : fields.strings) {
      const auto & value = *reinterpret_cast<const std::string *>(base + offset);
      const size_t n = value.size();
      put(&n, sizeof(n));
      put(value.data(), n);
    }
    for (const auto & seq : fields.sequences) {
      const auto & f = *seq.member;
      const auto * value = base + seq.offset;
      const size_t count = f.size_function(value);
      put(&count, sizeof(count));
      for (size_t i = 0; i < count; ++i)
        seq.element->encode(static_cast<const char *>(f.get_const_function(value, i)), out);
    }
  }

  void store(const void * source, std::vector<uint8_t> & out) const
  {
    const auto * base = static_cast<const char *>(source);
    out.resize(measure(base, out.max_size()));
    auto * cursor = out.data();
    encode(base, cursor);
  }

  void decode(const std::vector<uint8_t> & in, size_t & pos, char * base) const
  {
    auto consume = [&](size_t n) {
      if (n > in.size() - pos) throw std::runtime_error("short shared metadata");
      const auto * data = in.data() + pos;
      pos += n;
      return data;
    };
    auto length = [&] {
      size_t n;
      std::memcpy(&n, consume(sizeof(n)), sizeof(n));
      return n;
    };
    for (const auto & span : primitives.spans)
      std::memcpy(base + span.offset, consume(span.bytes), span.bytes);
    for (auto offset : fields.strings) {
      const auto n = length();
      reinterpret_cast<std::string *>(base + offset)->assign(
        reinterpret_cast<const char *>(consume(n)), n);
    }
    for (const auto & seq : fields.sequences) {
      const auto & f = *seq.member;
      auto * value = base + seq.offset;
      const auto count = length();
      check_count(f, count);
      if (count > (in.size() - pos) / seq.element->minimum)
        throw std::runtime_error("short shared sequence");
      f.resize_function(value, count);
      for (size_t i = 0; i < count; ++i)
        seq.element->decode(in, pos, static_cast<char *>(f.get_function(value, i)));
    }
  }

  void restore(const std::vector<uint8_t> & in, void * target) const
  {
    size_t pos = 0;
    decode(in, pos, static_cast<char *>(target));
    if (pos != in.size()) throw std::runtime_error("trailing shared metadata");
  }
};
}  // namespace endpoints
}  // namespace rmw_agnocast
