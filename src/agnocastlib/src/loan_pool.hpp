#pragma once

#include <cstddef>
#include <cstdint>

namespace agnocast::detail
{
struct LoanPool
{
  uintptr_t start;
  uint64_t size;

  [[nodiscard]] bool contains(const void * pointer, size_t bytes) const
  {
    const auto offset = reinterpret_cast<uintptr_t>(pointer) - start;
    return offset < size && bytes <= size - offset;
  }
};

LoanPool local_loan_pool();
}  // namespace agnocast::detail
