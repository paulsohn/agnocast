#pragma once
#include "fixture.hpp"

namespace
{
// A connection negotiates a ceiling. Descriptor pages are mapped only on
// demand. The payload and existing pages never move during activation.
constexpr unsigned width = 3, segments = 3;
constexpr size_t page_bytes = width * sizeof(Descriptor);
using Claims = SlotLedger<width * segments>;

struct Pages {
  Descriptor *page[segments]{};
  int files[segments]{};
  unsigned count = 0;

  Pages() = default;
  Pages(const Pages &) = delete;
  ~Pages()
  {
    for (unsigned i = 0; i < count; ++i) {
      CHECK(munmap(page[i], page_bytes) == 0);
      close(files[i]);
    }
  }

  void map(int fd, int prot)
  {
    CHECK(count < segments);
    auto p = mmap(nullptr, page_bytes, prot, MAP_SHARED, fd, 0);
    CHECK(p != MAP_FAILED);
    files[count] = fd;
    page[count++] = static_cast<Descriptor *>(p);
  }

  void grow()
  {
    int fd = memfd_create("autonomous-descriptors", MFD_CLOEXEC);
    CHECK(fd >= 0 && ftruncate(fd, page_bytes) == 0);
    map(fd, PROT_READ | PROT_WRITE);
  }

  Descriptor &at(unsigned slot)
  {
    CHECK(slot / width < count);
    return page[slot / width][slot % width];
  }
};
} // namespace
