// This executable runs alone without the heap hook. Fail one allocation at
// a time, including the temporary root and allocations inside nested copies.
#include <rosidl_storage_cpp/visitor.hpp>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <new>

static int remaining = -1;

void * operator new(std::size_t size)
{
  if (remaining == 0) throw std::bad_alloc();
  if (remaining > 0) --remaining;
  if (void * p = std::malloc(size ? size : 1)) return p;
  throw std::bad_alloc();
}
void operator delete(void * p) noexcept { std::free(p); }
void operator delete(void * p, std::size_t) noexcept { std::free(p); }

struct Large
{
  std::array<unsigned char, 512 * 1024> fixed{};
  std::vector<std::vector<std::string>> nested;
};

static void check(bool mixed)
{
  auto expected = std::make_unique<Large>();
  expected->fixed.back() = 42;
  expected->nested = {{std::string(88, 'a'), "abc"}, {std::string(72, 'b'), std::string(99, 'c')}};
  for (int n = 0; n < 32; ++n) {
    auto msg = std::make_unique<Large>(*expected);
    // The last leaf models the sole reusable allocation in the mixed case.
    const char * retained = mixed ? msg->nested.back().back().data() : nullptr;
    rosidl_storage::Region region{retained,
      [](const void * keep, const void * data, size_t) noexcept {return data == keep;}};
    remaining = n;
    bool ok = rosidl_storage::repair(*msg, region, [](auto & value, auto & op) {
      op(value.nested);
      for (auto & row : value.nested) {
        op(row);
        for (auto & text : row) op(text);
      }
    });
    const bool exhausted = remaining == 0;
    remaining = -1;
    if (!exhausted || msg->fixed != expected->fixed || msg->nested != expected->nested ||
        (mixed && msg->nested.back().back().data() != retained)) std::abort();
    if (ok) {
      if (n < 4) std::abort();
      std::printf("%s recovered %d allocation failures\n", mixed ? "mixed" : "private", n);
      return;
    }
  }
  std::abort();
}

int main()
{
  check(false);
  check(true);
}
