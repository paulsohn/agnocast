#include <fcntl.h>
#include <sched.h>
#include <sys/wait.h>
#include <unistd.h>

#include <agnocast/agnocast_ioctl.hpp>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
using namespace agnocast;

static void require(bool ok, const char* label) {
  if (!ok) {
    perror(label);
    _exit(90);
  }
}

static int register_process(process_role role) {
  int fd = open("/dev/agnocast", O_RDWR);
  require(fd >= 0, "open");
  ioctl_add_process_args args{};
  args.role = role;
  if (ioctl(fd, AGNOCAST_ADD_PROCESS_CMD, &args) < 0) return -1;
  return fd;
}

static int reap(pid_t child) {
  int status;
  require(child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status),
          "child");
  require(WEXITSTATUS(status) != 90, "guest check");
  return WEXITSTATUS(status);
}

static int take(int fd) {
  ioctl_get_exit_process_args args{};
  require(ioctl(fd, AGNOCAST_GET_EXIT_PROCESS_CMD, &args) == 0, "get_exit");
  return args.ret_pid;
}

int main(int argc, char** argv) {
  require(argc == 2 && getppid() == 1, "guest only");
  setbuf(stdout, nullptr);
  if (strcmp(argv[1], "orderly") == 0) {
    int fd = register_process(PROCESS_ROLE_UNLINK_DAEMON);
    require(fd >= 0, "register daemon");
    for (int i = 0; i < 10; i++) {
      auto child = fork();
      if (!child)
        _exit(register_process(PROCESS_ROLE_APPLICATION) < 0 ? 90 : 0);
      reap(child);
      usleep(30000);
      require(take(fd) == child, "wrong exit");
    }
    require(take(fd) < 0, "extra exit");
    puts("orderly=10");
    return 0;
  }
  if (strcmp(argv[1], "lost") == 0) {
    // Namespace remains alive while its original daemon goes away.
    int pipefd[2];
    require(pipe(pipefd) == 0, "pipe");
    auto daemon = fork();
    if (!daemon) {
      require(register_process(PROCESS_ROLE_UNLINK_DAEMON) >= 0, "daemon");
      require(write(pipefd[1], "r", 1) == 1, "ready");
      pause();
      _exit(90);
    }
    char ready;
    require(daemon > 0 && read(pipefd[0], &ready, 1) == 1, "wait ready");
    auto child = fork();
    if (!child) _exit(register_process(PROCESS_ROLE_APPLICATION) < 0 ? 90 : 0);
    reap(child);
    usleep(30000);
    require(kill(daemon, SIGKILL) == 0, "daemon stop");
    int status;
    require(waitpid(daemon, &status, 0) == daemon && WIFSIGNALED(status),
            "daemon exit");
    usleep(30000);
    int fd = register_process(PROCESS_ROLE_UNLINK_DAEMON);
    require(fd >= 0, "replacement");
    printf("lost recovered=%d\n", take(fd) == child);
    return 0;
  }
  if (strcmp(argv[1], "late") == 0) {
    auto child = fork();
    if (!child) _exit(register_process(PROCESS_ROLE_APPLICATION) < 0 ? 90 : 0);
    reap(child);
    usleep(50000);
    int fd = register_process(PROCESS_ROLE_UNLINK_DAEMON);
    require(fd >= 0, "late registration");
    printf("late recovered=%d\n", take(fd) == child);
    return 0;
  }
  const bool same = strcmp(argv[1], "same") == 0;
  const bool recycle = same || strcmp(argv[1], "recycle") == 0;
  int foreign = 0, failed = 0;
  for (int i = 0; i < (recycle ? 450 : 60); i++) {
    auto child = fork();
    if (!child) {
      if (!same) require(unshare(CLONE_NEWIPC) == 0, "new ipc");
      int fd = register_process(PROCESS_ROLE_APPLICATION);
      if (fd < 0) _exit(errno == EINVAL ? 2 : 90);
      if (!recycle) {
        // Only the parent has a pool in this new namespace, and it is
        // still alive. The daemon must have nothing to collect.
        auto daemon = fork();
        if (!daemon) {
          int cleanup = register_process(PROCESS_ROLE_UNLINK_DAEMON);
          require(cleanup >= 0, "turnover daemon");
          _exit(take(cleanup) > 0 ? 1 : 0);
        }
        _exit(reap(daemon));
      }
      _exit(0);
    }
    int rc = reap(child);
    foreign += rc == 1;
    failed += rc == 2;
    usleep(recycle ? 2000 : 20000);
  }
  printf("%s foreign=%d failed=%d\n", argv[1], foreign, failed);
}
