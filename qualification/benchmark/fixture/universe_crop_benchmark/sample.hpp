#pragma once
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <cstring>
#include <unistd.h>
#include <sched.h>
#include <sys/mman.h>
namespace {
struct Sample {
  long time,cpu,stamp;
  int core;
  const char * phase;
  const char * sensor;
};
struct ThreadSamples {
  Sample * records=static_cast<Sample *>(mmap(nullptr,8192*sizeof(Sample),PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0));
  ThreadSamples(){if(records==MAP_FAILED) std::abort();}
  int used=0;
  ~ThreadSamples() {
    if(!used) return;
    char file[128];
    snprintf(file,sizeof(file),"/logs/cie-%d-%d-%p",getpid(),gettid(),static_cast<void*>(this));
    auto f=fopen(file,"w");
    if(!f) std::abort();
    for(int i=0;i<used;++i){
      const auto & s=records[i];
      fprintf(f,"%s,%s,%ld,%ld,%ld,%d\n",s.phase,s.sensor,s.stamp,s.time,s.cpu,s.core);
    }
    fclose(f);
    munmap(records,8192*sizeof(Sample));
  }
};
inline long nanos(clockid_t id){
  timespec t;
  if(clock_gettime(id,&t)) std::abort();
  return t.tv_sec*1000000000L+t.tv_nsec;
}
inline const char * channel(const char * name){
  if(strstr(name,"/sync/top")) return "top";
  if(strstr(name,"/sync/left")) return "left";
  if(strstr(name,"/sync/right")) return "right";
  if(strstr(name,"/output")) return "output";
  return nullptr;
}
inline void record_cie(const char * phase,const char * sensor,long stamp=0){
  static thread_local ThreadSamples samples;
  if(samples.used>=8192) std::abort();
  samples.records[samples.used++]={nanos(CLOCK_REALTIME),nanos(CLOCK_THREAD_CPUTIME_ID),stamp,sched_getcpu(),phase,sensor};
}
}
