#include <fcntl.h>
#include <sched.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <agnocast/agnocast_ioctl.hpp>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace agnocast;

static void check(bool condition, const char* step) {
  if (!condition) {
    perror(step);
    _exit(90);
  }
}

static int device;
static uint64_t base;

static int register_owner() {
  int dev = open("/dev/agnocast", O_RDWR);
  check(dev >= 0, "device");
  ioctl_add_process_args args{};
  args.role = PROCESS_ROLE_APPLICATION;
  if (ioctl(dev, AGNOCAST_ADD_PROCESS_CMD, &args)) return -1;
  device = dev;
  base = args.ret_addr;
  int fd = memfd_create("agnocast_shm", MFD_ALLOW_SEALING | MFD_CLOEXEC);
  check(fd >= 0 && !ftruncate(fd, args.ret_shm_size), "memfd");
  auto* page = static_cast<char*>(
      mmap(reinterpret_cast<void*>(base), args.ret_shm_size,
           PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED_NOREPLACE, fd, 0));
  check(page != MAP_FAILED, "owner map");
  check(!fcntl(fd, F_ADD_SEALS,
               F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_FUTURE_WRITE),
        "seal");
  ioctl_register_process_shm_args reg{fd};
  check(!ioctl(dev, AGNOCAST_REGISTER_PROCESS_SHM_CMD, &reg), "register memfd");
  close(fd);
  *page = 'x';
  return 0;
}

static void reap(pid_t pid, bool killed = false) {
  int status;
  check(pid > 0 && waitpid(pid, &status, 0) == pid, "wait");
  check(killed ? WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL
               : WIFEXITED(status) && WEXITSTATUS(status) == 0,
        "child");
}
#include <sys/resource.h>

#include <string>
static const name_info topic{"/retry", 6};

static void writer(int commands, int results) {
  if (register_owner() < 0) _exit(errno == ENOMEM ? 42 : 90);
  ioctl_add_publisher_args pub{};
  pub.topic_name = topic;
  pub.node_name = {"/pub", 4};
  pub.qos_depth = 2;
  check(!ioctl(device, AGNOCAST_ADD_PUBLISHER_CMD, &pub), "publisher");
  char c;
  unsigned offset = 0;
  while (read(commands, &c, 1) == 1) {
    ioctl_publish_msg_args msg{};
    msg.topic_name = topic;
    msg.publisher_id = pub.ret_id;
    msg.msg_virtual_address = base + offset++;
    check(!ioctl(device, AGNOCAST_PUBLISH_MSG_CMD, &msg), "publish");
    check(write(results, &base, sizeof(base)) == sizeof(base), "ready");
  }
  _exit(0);
}

int main(int argc, char** argv) {
  check(argc == 2 && getppid() == 1, "guest only");
  setbuf(stdout, nullptr);
  const std::string mode(argv[1]);
  if (mode == "turnover") {
    for (int i = 0; i < 450; ++i) {
      auto child = fork();
      if (!child) {
        check(!unshare(CLONE_NEWIPC), "new IPC namespace");
        check(!register_owner(), "owner");
        if (i % 2) kill(getpid(), SIGKILL);
        _exit(0);
      }
      reap(child, i % 2);
      usleep(3000);
    }
    puts("450 registrations, 225 forced exits");
    return 0;
  }
  const bool pressure = mode == "mapped";
  const bool take = mode == "take";
  check(register_owner() == 0, "reader");
  ioctl_add_subscriber_args sub{};
  sub.topic_name = topic;
  sub.node_name = {"/sub", 4};
  sub.qos_depth = 2;
  sub.qos_is_reliable = true;
  sub.is_take_sub = take;
  sub.eventfd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  check(!ioctl(device, AGNOCAST_ADD_SUBSCRIBER_CMD, &sub), "subscriber");

  for (int i = 0; i < (pressure ? 17 : 1); ++i) {
    int go[2], ready[2];
    check(!pipe(go) && !pipe(ready), "pipe");
    auto child = fork();
    if (!child) {
      close(go[1]);
      close(ready[0]);
      if (mode == "mount") {
        check(!unshare(CLONE_NEWNS), "new mount namespace");
        check(!mount(nullptr, "/", nullptr, MS_PRIVATE | MS_REC, nullptr),
              "private");
        check(!mount("tmpfs", "/dev/shm", "tmpfs", 0, "size=1m"), "new tmpfs");
      }
      writer(go[0], ready[1]);
    }
    check(child > 0, "fork");
    close(go[0]);
    close(ready[1]);
    for (int round = 0; round < (pressure ? 1 : 2); ++round) {
      uint64_t addr;
      check(write(go[1], "s", 1) == 1, "start");
      if (read(ready[0], &addr, sizeof(addr)) != sizeof(addr)) {
        int status;
        check(pressure && waitpid(child, &status, 0) == child &&
                  WIFEXITED(status) && WEXITSTATUS(status) == 42,
              "writer failed");
        printf("capacity at %d publishers\n", i);
        check(i == 15, "capacity");
        return 0;
      }
      publisher_shm_info info{};
      info.memfd = -1;
      ioctl_receive_msg_args batch{};
      ioctl_take_msg_args sample{};
      auto prepare = [&](auto& args) {
        args.topic_name = topic;
        args.subscriber_id = sub.ret_id;
        args.pub_shm_info_addr = reinterpret_cast<uint64_t>(&info);
        args.pub_shm_info_size = 1;
      };
      prepare(batch);
      prepare(sample);
      bool exhaust = !round && (take || mode == "receive");
      rlimit saved{};
      check(!getrlimit(RLIMIT_NOFILE, &saved), "limit");
      rlimit none{0, saved.rlim_max};
      if (exhaust) check(!setrlimit(RLIMIT_NOFILE, &none), "exhaust");
      int rc = take ? ioctl(device, AGNOCAST_TAKE_MSG_CMD, &sample)
                    : ioctl(device, AGNOCAST_RECEIVE_MSG_CMD, &batch);
      int err = errno;
      if (exhaust) {
        check(!setrlimit(RLIMIT_NOFILE, &saved), "restore");
        check(rc < 0 && err == EMFILE, "fd pressure");
        puts("first delivery: EMFILE");
        continue;
      }
      check(rc == 0, "read");
      auto maps = take ? sample.ret_pub_shm_num : batch.ret_pub_shm_num;
      auto ptr = take ? sample.ret_addr : batch.ret_entry_addrs[0];
      check(ptr == addr + round, "next sample");
      if (!pressure)
        printf("%s round=%d maps=%u fd=%d\n", argv[1], round, maps, info.memfd);
      if (maps) {
        check(info.memfd >= 0 && info.shm_addr == addr, "descriptor");
        if (mode == "late") {
          close(go[1]);
          reap(child);
          usleep(100000);
        }
        auto* view = static_cast<const char*>(
            mmap(reinterpret_cast<void*>(addr), info.shm_size, PROT_READ,
                 MAP_SHARED | MAP_FIXED_NOREPLACE, info.memfd, 0));
        close(info.memfd);
        check(view != MAP_FAILED && *view == 'x', "data");
        if (mode == "late") {
          puts("read after writer exit");
          return 0;
        }
      } else if (!round)
        check(false, "missing initial map");
      // Never dereference an address without a successful mapping.
      ioctl_update_entry_args release{
          topic, sub.ret_id,
          take ? sample.ret_entry_id : batch.ret_entry_ids[0]};
      check(!ioctl(device, AGNOCAST_RELEASE_SUB_REF_CMD, &release), "release");
    }
    close(go[1]);
    close(ready[0]);
    reap(child);
    usleep(50000);
  }
  check(!pressure, "expected slot limit");
}
