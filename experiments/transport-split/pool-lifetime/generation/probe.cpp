#include <fcntl.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <agnocast/agnocast_ioctl.hpp>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
using namespace agnocast;

static void require(bool ok, const char* label) {
  if (!ok) {
    perror(label);
    _exit(90);
  }
}

static uint64_t own_pool;
static int register_process(process_role role) {
  int fd = open("/dev/agnocast", O_RDWR);
  require(fd >= 0, "open");
  ioctl_add_process_args args{};
  args.role = role;
  if (ioctl(fd, AGNOCAST_ADD_PROCESS_CMD, &args) < 0) return -1;
  own_pool = args.ret_pool_id;
  return fd;
}

static int reap(pid_t child) {
  int status;
  require(child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status),
          "child");
  require(WEXITSTATUS(status) != 90, "guest check");
  return WEXITSTATUS(status);
}

static ioctl_get_exit_process_args poll_pool(int fd, uint64_t ack = 0) {
  ioctl_get_exit_process_args args{};
  args.ack_pool_id = ack;
  require(ioctl(fd, AGNOCAST_GET_EXIT_PROCESS_CMD, &args) == 0, "poll");
  return args;
}

static std::string pool_name(uint64_t id) {
  return "/agnocast@g" + std::to_string(id);
}

static void delayed_unlink() {
  const int daemon = register_process(PROCESS_ROLE_UNLINK_DAEMON);
  require(daemon >= 0, "daemon");
  // The guest cycles PIDs 300..511. Leave one real pool awaiting unlink.
  pid_t old = -1;
  for (int i = 0; i < 512; ++i) {
    old = fork();
    if (!old) {
      if (getpid() < 300) _exit(1);
      require(register_process(PROCESS_ROLE_APPLICATION) >= 0, "old");
      require(shm_open(pool_name(own_pool).c_str(), O_CREAT | O_EXCL | O_RDWR,
                       0600) >= 0,
              "old pool");
      _exit(0);
    }
    if (reap(old) == 0) break;
  }
  usleep(50000);
  auto pending = poll_pool(daemon);
  require(pending.ret_pid == old && pending.ret_pool_id, "old generation");
  int started[2], done[2];
  require(pipe(started) == 0 && pipe(done) == 0, "pipes");
  for (int i = 0; i < 1024; ++i) {
    auto child = fork();
    if (!child) {
      if (getpid() != old) _exit(0);
      close(started[0]);
      close(done[1]);
      require(register_process(PROCESS_ROLE_APPLICATION) >= 0, "reuse");
      int fd = shm_open(pool_name(own_pool).c_str(), O_CREAT | O_EXCL | O_RDWR,
                        0600);
      require(fd >= 0 && write(fd, "x", 1) == 1, "new pool");
      require(
          write(started[1], &own_pool, sizeof(own_pool)) == sizeof(own_pool),
          "ready");
      char c;
      require(read(done[0], &c, 1) == 1, "done");
      _exit(0);
    }
    if (child != old) {
      reap(child);
      continue;
    }
    close(started[1]);
    close(done[0]);
    uint64_t current;
    require(read(started[0], &current, sizeof(current)) == sizeof(current),
            "new generation");
    require(current && current != pending.ret_pool_id, "generation reused");
    require(poll_pool(daemon, current).ret_pool_id == pending.ret_pool_id,
            "wrong ack");
    require(shm_unlink(pool_name(pending.ret_pool_id).c_str()) == 0,
            "delayed unlink");
    auto idle = poll_pool(daemon, pending.ret_pool_id);
    require(!idle.ret_daemon_should_exit && !idle.ret_pool_id,
            "live replacement");
    int fd = shm_open(pool_name(current).c_str(), O_RDONLY, 0);
    char c;
    require(fd >= 0 && read(fd, &c, 1) == 1 && c == 'x', "replacement missing");
    require(write(done[1], "d", 1) == 1, "release");
    reap(child);
    usleep(50000);
    require(poll_pool(daemon, pending.ret_pool_id).ret_pool_id == current,
            "stale ack");
    require(shm_unlink(pool_name(current).c_str()) == 0, "second unlink");
    require(poll_pool(daemon, current).ret_daemon_should_exit, "final ack");
    printf(
        "delayed pid=%d distinct generations, replacement readable, stale ack "
        "ignored\n",
        old);
    return;
  }
  require(false, "no pid reuse");
}

static int take(int fd) {
  static uint64_t ack = 0;
  auto args = poll_pool(fd, ack);
  ack = args.ret_pool_id;
  return args.ret_pid;
}

static void inflight() {
  const int daemon = register_process(PROCESS_ROLE_UNLINK_DAEMON);
  require(daemon >= 0, "daemon");
  // The test driver delays the first dequeued event. Reuse that PID
  // before the worker can run, then verify the new owner survives it.
  pid_t old = -1;
  for (int i = 0; i < 512; ++i) {
    old = fork();
    if (!old) {
      if (getpid() < 300) _exit(1);
      require(register_process(PROCESS_ROLE_APPLICATION) >= 0, "old");
      _exit(0);
    }
    if (!reap(old)) break;
  }
  for (int i = 0; i < 1024; ++i) {
    auto child = fork();
    if (!child) {
      if (getpid() != old) _exit(0);
      require(register_process(PROCESS_ROLE_APPLICATION) >= 0, "reuse before cleanup");
      sleep(3);
      require(register_process(PROCESS_ROLE_APPLICATION) < 0 && errno == EINVAL,
              "replacement was removed");
      _exit(0);
    }
    reap(child);
    if (child != old) continue;
    usleep(50000);
    auto first = poll_pool(daemon);
    auto second = poll_pool(daemon, first.ret_pool_id);
    require(first.ret_pid == old && second.ret_pid == old &&
            first.ret_pool_id != second.ret_pool_id, "generations");
    require(poll_pool(daemon, second.ret_pool_id).ret_daemon_should_exit, "drain");
    puts("inflight replacement survived");
    return;
  }
  require(false, "no reuse");
}

static void surviving_mount() {
  int ready[2];
  require(pipe(ready) == 0, "pipe");
  pid_t child = fork();
  if (!child) {
    require(unshare(CLONE_NEWIPC) == 0, "ipc");
    require(register_process(PROCESS_ROLE_APPLICATION) >= 0, "owner");
    require(shm_open(pool_name(own_pool).c_str(), O_CREAT | O_EXCL | O_RDWR, 0600) >= 0, "pool");
    require(write(ready[1], &own_pool, sizeof(own_pool)) == sizeof(own_pool), "ready");
    _exit(0);
  }
  close(ready[1]);
  reap(child);
  uint64_t id;
  require(read(ready[0], &id, sizeof(id)) == sizeof(id), "id");
  usleep(50000);
  int fd = register_process(PROCESS_ROLE_UNLINK_DAEMON);
  require(fd >= 0 && !poll_pool(fd).ret_pool_id, "foreign cleanup");
  require(shm_unlink(pool_name(id).c_str()) == 0, "expected orphan");
  puts("surviving mount: foreign cleanup prevented, orphan confirmed and removed");
}

int main(int argc, char** argv) {
  require(argc == 2 && getppid() == 1, "guest only");
  setbuf(stdout, nullptr);
  if (!strcmp(argv[1], "inflight")) { inflight(); return 0; }
  if (!strcmp(argv[1], "mount")) { surviving_mount(); return 0; }
  if (strcmp(argv[1], "delayed") == 0) {
    delayed_unlink();
    return 0;
  }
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
  const bool unlinked = strcmp(argv[1], "unlinked") == 0;
  if (unlinked || strcmp(argv[1], "lost") == 0) {
    // Crash after reading the request, on either side of shm_unlink.
    auto child = fork();
    if (!child) {
      require(register_process(PROCESS_ROLE_APPLICATION) >= 0, "register");
      require(shm_open(pool_name(own_pool).c_str(), O_CREAT | O_EXCL | O_RDWR,
                       0600) >= 0, "pool");
      _exit(0);
    }
    reap(child);
    usleep(50000);
    int pipefd[2];
    require(pipe(pipefd) == 0, "pipe");
    auto daemon = fork();
    if (!daemon) {
      int fd = register_process(PROCESS_ROLE_UNLINK_DAEMON);
      require(fd >= 0, "daemon");
      auto request = poll_pool(fd);
      require(request.ret_pid == child && request.ret_pool_id, "request");
      if (unlinked)
        require(shm_unlink(pool_name(request.ret_pool_id).c_str()) == 0, "unlink");
      require(write(pipefd[1], &request.ret_pool_id, sizeof(uint64_t)) ==
              sizeof(uint64_t), "ready");
      pause();
      _exit(90);
    }
    close(pipefd[1]);
    uint64_t id;
    require(daemon > 0 && read(pipefd[0], &id, sizeof(id)) == sizeof(id),
            "wait ready");
    require(kill(daemon, SIGKILL) == 0, "daemon stop");
    int status;
    require(waitpid(daemon, &status, 0) == daemon && WIFSIGNALED(status),
            "daemon exit");
    usleep(50000);
    int fd = register_process(PROCESS_ROLE_UNLINK_DAEMON);
    require(fd >= 0, "replacement");
    require(poll_pool(fd).ret_pool_id == id, "lost");
    int result = shm_unlink(pool_name(id).c_str());
    require(unlinked ? result == -1 && errno == ENOENT : result == 0, "retry");
    require(poll_pool(fd, id).ret_daemon_should_exit, "ack");
    printf("%s recovered=1\n", argv[1]);
    return 0;
  }
  if (strcmp(argv[1], "late") == 0) {
    auto child = fork();
    if (!child) _exit(register_process(PROCESS_ROLE_APPLICATION) < 0 ? 90 : 0);
    reap(child);
    usleep(50000);
    int fd = register_process(PROCESS_ROLE_UNLINK_DAEMON);
    require(fd >= 0, "late registration");
    require(take(fd) == child, "late");
    puts("late recovered=1");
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
  require(!failed && !foreign, "unexpected registration or cleanup");
  if (same) {
    usleep(50000);
    int fd = register_process(PROCESS_ROLE_UNLINK_DAEMON);
    require(fd >= 0, "drain backlog");
    for (int i = 0; i < 450; i++) require(take(fd) > 0, "missing backlog");
    require(take(fd) < 0, "extra backlog");
    puts("backlog drained=450");
  }
  printf("%s foreign=%d failed=%d\n", argv[1], foreign, failed);
}
