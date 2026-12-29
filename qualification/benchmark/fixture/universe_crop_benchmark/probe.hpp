#pragma once
#include "sample.hpp"
#include <agnocast/ipc_utils.hpp>
#include <sys/resource.h>
#include <utility>
namespace {
inline const char * crop_name(const char * name) {
  if(strstr(name,"left")) return "left";
  if(strstr(name,"right")) return "right";
  if(strstr(name,"top")) return "top";
  std::abort();
}
inline long faults() {
  rusage u{};
  if(getrusage(RUSAGE_THREAD,&u)) std::abort();
  return u.ru_minflt;
}
}

#include <agnocast_buffer/reserve.hpp>
