#pragma once
#include <rosidl_buffer/buffer.hpp>

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

namespace agnocast_buffer
{
inline constexpr char backend[] = "agnocast";

/// Reader-local view. The shared owner pins the transport allocation.
class AgnocastBufferImpl : public rosidl::BufferImplBase<uint8_t>
{
public:
  /// Keep the shared byte storage alive for the lifetime of this buffer view.
  explicit AgnocastBufferImpl(std::shared_ptr<const std::vector<uint8_t>> bytes)
  : bytes_(std::move(bytes))
  {
    if (!bytes_) throw std::invalid_argument("missing Agnocast buffer storage");
  }
  /// Keep the bytes readable even after the message is released.
  std::shared_ptr<const std::vector<uint8_t>> share() const { return bytes_; }
  /// Identify the buffer as an Agnocast host view.
  std::string get_backend_type() const override { return backend; }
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

/// Pin an Agnocast payload. Return empty for other backends, including CPU.
inline std::shared_ptr<const std::vector<uint8_t>> try_share(const rosidl::Buffer<uint8_t> & data)
{
  const auto * view = dynamic_cast<const AgnocastBufferImpl *>(data.get_impl());
  return view ? view->share() : nullptr;
}
}  // namespace agnocast_buffer
