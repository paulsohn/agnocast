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
