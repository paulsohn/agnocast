#include "metadata_plan.hpp"

#include <rosidl_typesupport_introspection_cpp/message_type_support_decl.hpp>
#include <sensor_msgs/msg/point_cloud2.hpp>

#include <algorithm>
#include <cstdint>
#include <limits>

using namespace rosidl_typesupport_introspection_cpp;
using rmw_agnocast::endpoints::BufferPlan;
using Cloud = sensor_msgs::msg::PointCloud2;

static void check(bool ok)
{
  if (!ok) throw std::runtime_error("metadata plan contract failed");
}

template<typename F>
static void rejected(F fn)
{
  try {
    fn();
  } catch (const std::length_error &) {
    return;
  } catch (const std::runtime_error &) {
    return;
  }
  throw std::runtime_error("expected metadata rejection");
}

int main()
{
  const auto & type = *static_cast<const MessageMembers *>(
    get_message_type_support_handle<Cloud>()->data);
  BufferPlan plan;
  check(plan.build(type));
  check(plan.fields.sequences.size() == 1 && plan.fields.buffers.size() == 1);
  Cloud src, dst;
  std::vector<uint8_t> bytes;
  for (size_t count : {0, 1, 64, 4, 0}) {
    src.header.frame_id = std::string("a\0b", 3);
    src.fields.resize(count);
    for (size_t i = 0; i < count; ++i) {
      src.fields[i].name.assign(i * 3, 'x');
      src.fields[i].offset = 4 * i;
      src.fields[i].datatype = 7;
      src.fields[i].count = i + 1;
    }
    plan.store(&src, bytes);
    plan.restore(bytes, &dst);
    check(src == dst);
    auto bad = bytes;
    bad.pop_back();
    rejected([&] { plan.restore(bad, &dst); });
    bad = bytes;
    bad.push_back(0);
    rejected([&] { plan.restore(bad, &dst); });
  }
  // The last record is the empty fields sequence.
  const size_t invalid = std::numeric_limits<size_t>::max();
  std::memcpy(bytes.data() + bytes.size() - sizeof(invalid), &invalid, sizeof(invalid));
  rejected([&] { plan.restore(bytes, &dst); });
  check(dst.fields.empty());

  // Compose a two-level sequence from generated Cloud accessors. The inner
  // record exposes only fields. Adding its data member must disable the plan.
  using Rows = std::vector<Cloud>;
  struct Batch {
    Rows rows;
    decltype(Cloud::data) data;
  } batch, restored;
  auto inner = type;
  inner.members_ = plan.fields.sequences.front().member;
  inner.member_count_ = 1;
  auto support = *get_message_type_support_handle<Cloud>();
  support.data = &inner;
  MessageMember members[] = {*inner.members_, *std::find_if(
    type.members_, type.members_ + type.member_count_, [](auto & f) { return f.is_rosidl_buffer_; })};
  auto & rows = members[0];
  rows.members_ = &support;
  auto offset = [&](const void * field) {
    return reinterpret_cast<uintptr_t>(field) - reinterpret_cast<uintptr_t>(&batch);
  };
  rows.offset_ = offset(&batch.rows);
  members[1].offset_ = offset(&batch.data);
  rows.is_upper_bound_ = true;
  rows.array_size_ = 2;
  rows.size_function = [](const void * p) { return static_cast<const Rows *>(p)->size(); };
  rows.resize_function = [](void * p, size_t n) { static_cast<Rows *>(p)->resize(n); };
  rows.get_function = [](void * p, size_t i) -> void * { return &static_cast<Rows *>(p)->at(i); };
  rows.get_const_function = [](const void * p, size_t i) -> const void * {
    return &static_cast<const Rows *>(p)->at(i);
  };
  auto outer = type;
  outer.members_ = members;
  outer.member_count_ = 2;
  BufferPlan nested;
  check(nested.build(outer));
  batch.rows.resize(2);
  batch.rows[1].fields.resize(3);
  batch.rows[1].fields[2].name.assign(128, 'y');
  nested.store(&batch, bytes);
  nested.restore(bytes, &restored);
  check(batch.rows == restored.rows);
  batch.rows.resize(3);
  rejected([&] { nested.store(&batch, bytes); });
  const size_t too_many = 3;
  std::memcpy(bytes.data(), &too_many, sizeof(too_many));
  rejected([&] { nested.restore(bytes, &restored); });
  inner = type;
  check(!BufferPlan{}.build(outer));
  inner.members_ = plan.fields.sequences.front().member;
  inner.member_count_ = 1;
  rows.resize_function = nullptr;
  check(!BufferPlan{}.build(outer));
}
