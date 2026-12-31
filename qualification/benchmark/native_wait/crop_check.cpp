// Lyrical diagnostic for the fixture's three PointCloud2 topics only.
// Store events in private static space and print after the last callback.
#include <agnocast_buffer/agnocast_buffer.hpp>
#include <sensor_msgs/msg/point_cloud2.hpp>
#include <rcl/publisher.h>
#include <rcl/subscription.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <time.h>

namespace {
struct Event {
  long stamp, begin, end;
  const void * bytes;
  char edge, op;
  bool view;
};
Event events[512];
std::atomic<unsigned> count;
long now() {
  timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  return ts.tv_sec * 1000000000L + ts.tv_nsec;
}
char edge(const char * name) {
  if (!name) return 0;
  if (!strcmp(name, "/input")) return 'i';
  if (!strcmp(name, "/stage1")) return 'm';
  if (!strcmp(name, "/output")) return 'o';
  return 0;
}
Event snapshot(char op, char key, const void * sample) {
  if (!key) return {};
  auto & msg = *static_cast<const sensor_msgs::msg::PointCloud2 *>(sample);
  const auto & t = msg.header.stamp;
  const auto owner = agnocast_buffer::try_share(msg.data);
  const auto & bytes = owner ? *owner : static_cast<const std::vector<uint8_t> &>(msg.data);
  return {t.sec * 1000000000L + t.nanosec, 0, 0, bytes.data(), key, op, bool(owner)};
}
void store(Event event, long begin, long end) {
  if (!event.edge) return;
  event.begin = begin;
  event.end = end;
  unsigned i = count++;
  if (i >= 512) std::abort();
  events[i] = event;
}
__attribute__((destructor)) void flush_events() {
  for (unsigned i=0; i<count; ++i) {
    auto & e = events[i];
    std::fprintf(stderr,"EDGE %c %c %ld %ld %ld %p %d\n",
      e.edge, e.op, e.stamp, e.begin, e.end, e.bytes, int(e.view));
  }
}
}

#define NEXT(fn) static auto call = reinterpret_cast<decltype(&fn)>(dlsym(RTLD_NEXT, #fn))
extern "C" rcl_ret_t rcl_take(const rcl_subscription_t * sub, void * msg,
  rmw_message_info_t * info, rmw_subscription_allocation_t * alloc) {
  NEXT(rcl_take);
  long begin=now();
  auto result=call(sub,msg,info,alloc);
  long end=now();
  if (!result) store(snapshot('R',edge(rcl_subscription_get_topic_name(sub)),msg),begin,end);
  return result;
}
extern "C" rcl_ret_t rcl_publish(const rcl_publisher_t * pub, const void * msg,
  rmw_publisher_allocation_t * alloc) {
  NEXT(rcl_publish);
  auto event=snapshot('P',edge(rcl_publisher_get_topic_name(pub)),msg);
  long begin=now();
  auto result=call(pub,msg,alloc);
  if (!result) store(event,begin,now());
  return result;
}
extern "C" rcl_ret_t rcl_publish_loaned_message(const rcl_publisher_t * pub, void * msg,
  rmw_publisher_allocation_t * alloc) {
  NEXT(rcl_publish_loaned_message);
  auto event=snapshot('L',edge(rcl_publisher_get_topic_name(pub)),msg);
  long begin=now();
  auto result=call(pub,msg,alloc);
  if (!result) store(event,begin,now());
  return result;
}
