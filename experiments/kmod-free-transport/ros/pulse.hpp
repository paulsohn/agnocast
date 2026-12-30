#pragma once

#include "../link.hpp"

#include <chrono>
#include <fstream>
#include <iterator>

// Diagnostic-only instrumentation for a single publication probe writer.
// The control thread must be joined before dumping the timestamps.
struct PulseTrace
{
  struct Mark
  {
    long long begin, end;
    int pid;
  };
  Mark marks[1024 * 16]{};
  size_t used = 0;
  void pulse(int fd, int pid)
  {
    CHECK(used < std::size(marks));
    auto & mark = marks[used++];
    mark.pid = pid;
    auto now = [] {
      return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
    };
    mark.begin = now();
    notify(fd);
    mark.end = now();
  }
  void dump()
  {
    if (used) {
      std::ofstream f("pulses");
      for (size_t i = 0; i < used; i++)
        f << marks[i].begin << ' ' << marks[i].end << ' ' << marks[i].pid << '\n';
    }
  }
};
