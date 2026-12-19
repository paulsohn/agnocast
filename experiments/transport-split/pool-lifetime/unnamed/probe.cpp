#include <agnocast/agnocast_ioctl.hpp>
#include <fcntl.h>
#include <sys/eventfd.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace agnocast;

static void check(bool condition, const char * step) {
  if (!condition) {
    perror(step);
    _exit(90);
  }
}

static unsigned long available() {
  struct statvfs fs{};
  check(statvfs("/dev/shm", &fs) == 0, "statvfs");
  return fs.f_bavail;
}

static int device;
static uint64_t base;

static int register_owner(bool named) {
  int dev = open("/dev/agnocast", O_RDWR);
  check(dev >= 0, "device");
  ioctl_add_process_args args{};
  args.role = PROCESS_ROLE_APPLICATION;
  if (ioctl(dev, named ? AGNOCAST_ADD_PROCESS_CMD : AGNOCAST_ADD_UNNAMED_PROCESS_CMD, &args))
    return -1;
  if (named) return 0;
  device = dev;
  base = args.ret_addr;
  int fd = ioctl(dev, AGNOCAST_OPEN_POOL_CMD, &args.ret_pool_id);
  check(fd >= 0, "open pool");
  check(fcntl(fd, F_GETFD) & FD_CLOEXEC, "cloexec");
  struct stat st{};
  check(!fstat(fd, &st) && st.st_nlink == 0, "unnamed inode");
  check(!ftruncate(fd, args.ret_shm_size), "size");
  auto * page = static_cast<volatile char *>(
    mmap(nullptr, 4096, PROT_WRITE | PROT_READ, MAP_SHARED, fd, 0));
  check(page != MAP_FAILED, "map");
  close(fd);
  *page = 'x';
  check(*page == 'x', "read");
  return 0;
}

static void reap(pid_t pid, bool killed = false) {
  int status;
  check(pid > 0 && waitpid(pid, &status, 0) == pid, "wait");
  check(killed ? WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL :
        WIFEXITED(status) && WEXITSTATUS(status) == 0, "child");
}

// Keep every slot live until the parent has checked exhaustion.
static void burst() {
  pid_t owners[16];
  int ready[2];
  check(pipe(ready) == 0, "pipe");
  for (auto & pid : owners) {
    pid = fork();
    if (!pid) {
      check(register_owner(false) == 0, "register");
      check(write(ready[1], "r", 1) == 1, "ready");
      pause();
      _exit(90);
    }
    char c;
    check(pid > 0 && read(ready[0], &c, 1) == 1, "owner ready");
  }
  auto extra = fork();
  if (!extra) {
    check(register_owner(false) < 0 && errno == ENOMEM, "capacity");
    _exit(0);
  }
  reap(extra);
  for (auto pid : owners) check(kill(pid, SIGKILL) == 0, "kill");
  for (auto pid : owners) reap(pid, true);
  close(ready[0]);
  close(ready[1]);
}

// Deliver the mapping grant, then kill the publisher on either side of open.
static void granted(bool delayed, bool abandon = false) {
  const auto initial_pages = available();
  int ready[2], start[2];
  check(pipe(ready) == 0 && pipe(start) == 0, "sync");
  const name_info topic{"/grant", 6};
  pid_t pid = fork();
  if (!pid) {
    char c;
    check(read(start[0], &c, 1) == 1, "start");
    check(register_owner(false) == 0, "writer");
    ioctl_add_publisher_args pub{};
    pub.topic_name = topic;
    pub.node_name = {"/pub", 4};
    pub.qos_depth = 2;
    check(!ioctl(device, AGNOCAST_ADD_PUBLISHER_CMD, &pub), "publisher");
    ioctl_publish_msg_args msg{};
    msg.topic_name = topic;
    msg.publisher_id = pub.ret_id;
    msg.msg_virtual_address = base;
    check(!ioctl(device, AGNOCAST_PUBLISH_MSG_CMD, &msg), "publish");
    check(write(ready[1], "x", 1) == 1, "ready");
    pause();
    _exit(90);
  }
  close(ready[1]);
  check(pid > 0 && register_owner(false) == 0, "reader");
  ioctl_add_subscriber_args sub{};
  sub.topic_name = topic;
  sub.node_name = {"/sub", 4};
  sub.qos_depth = 2;
  sub.qos_is_reliable = true;
  sub.eventfd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  check(!ioctl(device, AGNOCAST_ADD_SUBSCRIBER_CMD, &sub), "subscriber");
  char c;
  check(write(start[1], "s", 1) == 1 && read(ready[0], &c, 1) == 1, "sync");
  publisher_shm_info info{};
  ioctl_receive_msg_args batch{};
  batch.topic_name = topic;
  batch.subscriber_id = sub.ret_id;
  batch.pub_shm_info_addr = reinterpret_cast<uint64_t>(&info);
  batch.pub_shm_info_size = 1;
  check(!ioctl(device, AGNOCAST_RECEIVE_MSG_CMD, &batch), "receive");
  check(batch.ret_entry_num == 1 && batch.ret_pub_shm_num == 1 &&
        info.shm_addr == batch.ret_entry_addrs[0], "grant");
  auto stop = [&] {
    check(!kill(pid, SIGKILL), "kill");
    reap(pid, true);
    usleep(100000);
  };
  if (delayed) stop();
  if (abandon) {
    check(available() + 2 == initial_pages, "pending grant retained");
    kill(getpid(), SIGKILL);
    _exit(90);
  }
  int fd = ioctl(device, AGNOCAST_OPEN_POOL_CMD, &info.pool_id);
  check(fd >= 0, "open after grant");
  check((fcntl(fd, F_GETFL) & O_ACCMODE) == O_RDONLY, "reader mode");
  auto * page = static_cast<const char *>(mmap(nullptr, 4096, PROT_READ, MAP_SHARED, fd, 0));
  check(page != MAP_FAILED, "reader map");
  close(fd);
  if (!delayed) stop();
  check(*page == 'x', "retained data");
  printf("grant: publisher killed %s open, read-only mapping readable\n",
         delayed ? "before" : "after");
}

int main(int argc, char ** argv) {
  check(argc == 2 && getppid() == 1, "guest only");
  setbuf(stdout, nullptr);
  if (!strcmp(argv[1], "grant") || !strcmp(argv[1], "late")) {
    granted(!strcmp(argv[1], "late"));
    return 0;
  }
  const auto initial = available();
  if (!strcmp(argv[1], "abandon")) {
    for (int i = 0; i < 20; ++i) {
      auto reader = fork();
      if (!reader) {
        granted(true, true);
        _exit(90);
      }
      reap(reader, true);
      for (int j = 0; j < 100 && available() != initial; ++j) usleep(10000);
      check(available() == initial, "abandoned grant leaked");
    }
    puts("abandon: 20 readers died before open, all pages reclaimed");
    return 0;
  }
  if (!strcmp(argv[1], "overflow")) {
    burst();
    sleep(3);
    check(available() == initial, "first reclaim");
    burst();
    sleep(1);
    check(available() == initial, "second reclaim");
    puts("overflow: two complete 16-slot bursts reclaimed");
    return 0;
  }
  if (!strcmp(argv[1], "backlog")) {
    for (int i = 0; i < 9; ++i) {
      auto child = fork();
      if (!child) {
        int rc = register_owner(true);
        check(i < 8 ? rc == 0 : rc < 0 && errno == ENOSPC, "named limit");
        _exit(0);
      }
      reap(child);
      usleep(20000);
    }
    puts("backlog: named registration blocked at 8 unacknowledged exits");
  }
  const bool change = !strcmp(argv[1], "mount");
  for (int i = 0; i < 450; ++i) {
    auto child = fork();
    if (!child) {
      if (change) check(!unshare(CLONE_NEWIPC), "new namespace");
      check(register_owner(false) == 0, "register");
      if (i % 2) kill(getpid(), SIGKILL);
      _exit(0);
    }
    reap(child, i % 2);
    usleep(2000);
  }
  sleep(1);
  check(available() == initial, "pages retained");
  printf("%s: 450 unnamed pools, 225 crashes, all pages reclaimed\n", argv[1]);
}
