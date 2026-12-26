#include "agnocast/agnocast_publisher.hpp"
#include "loan_pool.hpp"

#include <rclcpp/typesupport_helpers.hpp>
#include <rosidl_typesupport_introspection_cpp/field_types.hpp>

#include <rclcpp/version.h>

#include <cstdlib>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace agnocast::detail
{
namespace introspection = rosidl_typesupport_introspection_cpp;
using introspection::MessageMember;
using introspection::MessageMembers;
using introspection::ROS_TYPE_BOOLEAN;
using introspection::ROS_TYPE_MESSAGE;
using introspection::ROS_TYPE_STRING;
using introspection::ROS_TYPE_WSTRING;

struct FieldCheck
{
  const MessageMember * member;
  size_t offset;
  std::string path;
  std::vector<FieldCheck> children;
};

struct LoanValidator
{
  std::shared_ptr<rcpputils::SharedLibrary> library;
  size_t size;
  std::vector<FieldCheck> fields;
};

// Earlier ROS releases have no Buffer field in the introspection record.
template <typename T>
auto is_buffer(const T & field, int) -> decltype(field.is_rosidl_buffer_)
{
  return field.is_rosidl_buffer_;
}

template <typename T>
bool is_buffer(const T &, long)
{
  return false;
}

// Fold inline submessages into their parent. Only descend at runtime when
// the element address depends on a sequence or array index.
static void compile_fields(
  const MessageMembers & members, std::vector<FieldCheck> & out, const std::string & prefix,
  size_t base = 0, unsigned depth = 0)
{
  constexpr unsigned max_depth = 32;
  if (depth > max_depth) {
    throw std::runtime_error("Nested message depth exceeded at " + prefix);
  }
  for (size_t i = 0; i < members.member_count_; ++i) {
    // ROSIDL exposes members as a pointer and a count.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic)
    const auto & field = members.members_[i];
    FieldCheck check{&field, base + field.offset_, prefix + field.name_, {}};
    const bool dynamic = field.is_array_ && (!field.array_size_ || field.is_upper_bound_);
    if (field.type_id_ == ROS_TYPE_MESSAGE) {
      if (!field.members_ || !field.members_->data) {
        throw std::runtime_error("Missing introspection for " + check.path);
      }
      const auto & child = *static_cast<const MessageMembers *>(field.members_->data);
      if (!field.is_array_) {
        compile_fields(child, out, check.path + ".", check.offset, depth + 1);
        continue;
      }
      compile_fields(child, check.children, check.path + "[].", 0, depth + 1);
    }
    if (
      !dynamic && check.children.empty() && field.type_id_ != ROS_TYPE_STRING &&
      field.type_id_ != ROS_TYPE_WSTRING) {
      continue;
    }
    if (
      is_buffer(field, 0) ||
      (field.is_array_ &&
       (!field.size_function || !field.get_const_function || field.type_id_ == ROS_TYPE_BOOLEAN))) {
      RCLCPP_WARN(logger, "Loan validation skips unsupported field %s", check.path.c_str());
      continue;
    }
    out.push_back(std::move(check));
  }
}

std::shared_ptr<const LoanValidator> make_loan_validator(const char * type_name, size_t size)
{
  const char * enabled = std::getenv("AGNOCAST_VALIDATE_SHARED_MEMORY");
  if (!enabled || std::string_view(enabled) != "1") {
    return {};
  }
  auto plan = std::make_shared<LoanValidator>();
  constexpr const char * id = "rosidl_typesupport_introspection_cpp";
  plan->library = get_typesupport_library_cached(type_name, id);
#if RCLCPP_VERSION_MAJOR >= 28
  const auto * handle = rclcpp::get_message_typesupport_handle(type_name, id, *plan->library);
#else
  const auto * handle = rclcpp::get_typesupport_handle(type_name, id, *plan->library);
#endif
  const auto * members = handle ? static_cast<const MessageMembers *>(handle->data) : nullptr;
  if (!members || members->size_of_ != size) {
    throw std::runtime_error(std::string("Incompatible introspection for ") + type_name);
  }
  plan->size = size;
  compile_fields(*members, plan->fields, std::string(type_name) + ".");
  return plan;
}

template <typename String>
static bool check_string(LoanPool pool, const void * ptr)
{
  const auto & value = *static_cast<const String *>(ptr);
  return pool.contains(value.data(), (value.size() + 1) * sizeof(typename String::value_type));
}

// ROSIDL offsets are byte offsets from the enclosing message.
static const void * field_at(const void * object, size_t offset)
{
  // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  return static_cast<const char *>(object) + offset;
}

static const FieldCheck * first_private(
  LoanPool pool, const std::vector<FieldCheck> & fields, const void * object)
{
  for (const auto & check : fields) {
    const auto & f = *check.member;
    const auto * field = field_at(object, check.offset);
    const auto count = f.is_array_ ? f.size_function(field) : 1;
    // Introspection has no capacity accessor. Never request element 0 of an
    // empty sequence, even if it might retain a private reserve.
    if (!count) {
      continue;
    }
    if (
      f.is_array_ && (!pool.contains(f.get_const_function(field, 0), 1) ||
                      !pool.contains(f.get_const_function(field, count - 1), 1))) {
      return &check;
    }
    if (check.children.empty() && f.type_id_ != ROS_TYPE_STRING && f.type_id_ != ROS_TYPE_WSTRING) {
      continue;
    }
    // For a sequence with one inline string leaf, resolve its offset once.
    // Still use the generated accessor and check every string independently.
    if (check.children.size() == 1) {
      const auto & leaf = check.children.front();
      if (!leaf.member->is_array_ && leaf.member->type_id_ == ROS_TYPE_STRING) {
        for (size_t i = 0; i < count; ++i) {
          const auto * element = f.get_const_function(field, i);
          if (!check_string<std::string>(pool, field_at(element, leaf.offset))) {
            return &leaf;
          }
        }
        continue;
      }
    }
    for (size_t i = 0; i < count; ++i) {
      const void * element = f.is_array_ ? f.get_const_function(field, i) : field;
      if (f.type_id_ == ROS_TYPE_STRING) {
        if (!check_string<std::string>(pool, element)) return &check;
      } else if (f.type_id_ == ROS_TYPE_WSTRING) {
        if (!check_string<std::u16string>(pool, element)) return &check;
      } else if (auto * failure = first_private(pool, check.children, element)) {
        return failure;
      }
    }
  }
  return nullptr;
}

void validate_loan(const LoanValidator & plan, const void * message, const std::string & topic)
{
  const auto pool = local_loan_pool();
  if (!pool.contains(message, plan.size)) {
    throw std::invalid_argument("Loan outside the publisher pool on " + topic);
  }
  if (auto * failure = first_private(pool, plan.fields, message)) {
    throw std::invalid_argument(
      "Storage outside the publisher pool on " + topic + ": " + failure->path);
  }
}
}  // namespace agnocast::detail
