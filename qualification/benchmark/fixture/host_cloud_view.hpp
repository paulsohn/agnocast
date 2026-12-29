#pragma once
#include <rosidl_buffer/buffer.hpp>

namespace rmw_agnocast
{
// This implementation and its ownership state are constructed in the reader process.
// Keep the type non-final for RTTI across locally loaded component and RMW libraries.
class HostCloudView : public rosidl::BufferImplBase<uint8_t>
{
public:
  /// Keep the shared byte storage alive for the lifetime of this buffer view.
  explicit HostCloudView(std::shared_ptr<const std::vector<uint8_t>> bytes)
  : bytes_(std::move(bytes))
  {
  }
  /// Return a read-only reference to the shared point-cloud bytes.
  const std::vector<uint8_t> & bytes() const { return *bytes_; }
  /// Return a weak reference that can be used to check the payload's lifetime.
  std::weak_ptr<const std::vector<uint8_t>> owner() const { return bytes_; }
  /// Identify the buffer as an Agnocast host view.
  std::string get_backend_type() const override { return "agnocast_host_view"; }
  /// Return the number of payload bytes in the view.
  size_t size() const override { return bytes_->size(); }
  /// Copy the shared payload into an independently owned CPU buffer.
  std::unique_ptr<rosidl::BufferImplBase<uint8_t>> clone() const override { return to_cpu(); }
  /// Materialize the payload in a writable CPU buffer.
  std::unique_ptr<rosidl::BufferImplBase<uint8_t>> to_cpu() const override
  {
    auto local = std::make_unique<rosidl::CpuBufferImpl<uint8_t>>();
    local->get_storage() = *bytes_;
    return local;
  }

private:
  std::shared_ptr<const std::vector<uint8_t>> bytes_;
};
}  // namespace rmw_agnocast
