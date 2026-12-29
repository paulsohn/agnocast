#pragma once
#include "probe.hpp"
constexpr size_t bytes = 1 << 20;
constexpr uintptr_t base = 0x121000000000;
constexpr unsigned slots = 3;
constexpr size_t prefix = 4096;
struct Pool {
  void *address;
  uint64_t length;
};
extern Pool local;
extern int backing, lease;
extern thread_local uint32_t borrowing;
int reserve(unsigned slot);
void *map_pool(int fd,void *wanted,int prot);
