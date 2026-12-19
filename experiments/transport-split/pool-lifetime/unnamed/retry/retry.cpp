#include <sys/resource.h>

#include <agnocast/ipc_utils.hpp>
#include <system_error>

#include "../fixture.hpp"

static const name_info topic{"/retry", 6};

static void writer(int commands, int results) {
  if (register_owner(false) < 0) _exit(errno == ENOMEM ? 42 : 90);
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
  check(argc == 2 && getenv("GUEST_TEST"), "guest only");
  setbuf(stdout, nullptr);
  const std::string mode(argv[1]);
  if (mode == "pages") {
    printf("%lu\n", available());
    return 0;
  }
  const bool pressure =
      mode == "pressure" || mode == "discard" || mode == "mapped";
  check(register_owner(false) == 0, "reader");
  agnocast_fd = device;
  ioctl_add_subscriber_args sub{};
  sub.topic_name = topic;
  sub.node_name = {"/sub", 4};
  sub.qos_depth = 2;
  sub.qos_is_reliable = true;
  sub.eventfd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  check(!ioctl(device, AGNOCAST_ADD_SUBSCRIBER_CMD, &sub), "subscriber");
  const auto initial = available();
  for (int i = 0; i < (pressure ? 17 : 2); ++i) {
    int go[2], ready[2];
    check(!pipe(go) && !pipe(ready), "pipe");
    auto child = fork();
    if (!child) {
      close(go[1]);
      close(ready[0]);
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
        printf("%s capacity at %d publishers, retained=%lu pages\n", argv[1], i,
               initial - available());
        return 0;
      }
      ioctl_receive_msg_args batch{};
      batch.topic_name = topic;
      batch.subscriber_id = sub.ret_id;
      publisher_shm_info info{};
      batch.pub_shm_info_addr = reinterpret_cast<uint64_t>(&info);
      batch.pub_shm_info_size = 1;
      uint16_t granted = 0;
      const bool raw = mode == "raw" || mode == "discard";
      const bool exhaust =
          (pressure || !i) && !round &&
          (mode == "raw" || mode == "pressure" || mode == "fd");
      const bool collide = !i && !round && mode == "collision";
      struct rlimit limit{};
      check(!getrlimit(RLIMIT_NOFILE, &limit), "limit");
      rlimit none{0, limit.rlim_max};
      if (exhaust) check(!setrlimit(RLIMIT_NOFILE, &none), "exhaust");
      if (collide)
        check(mmap(reinterpret_cast<void*>(addr), 4096, PROT_NONE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1,
                   0) != MAP_FAILED,
              "reserve");
      int error = 0;
      if (raw) {
        check(!ioctl(device, AGNOCAST_RECEIVE_MSG_CMD, &batch), "raw receive");
        granted = batch.ret_entry_num;
        if (exhaust) {
          check(ioctl(device, AGNOCAST_OPEN_POOL_CMD, &info.pool_id) < 0 &&
                    errno == EMFILE,
                "raw limit");
          error = errno;
        }
      } else {
        try {
          receive_and_map(batch, granted);
        } catch (const std::system_error& e) {
          error = e.code().value();
        }
      }
      if (exhaust) check(!setrlimit(RLIMIT_NOFILE, &limit), "restore");
      if (collide)
        check(!munmap(reinterpret_cast<void*>(addr), 4096), "release");
      check(granted == 1 && batch.ret_entry_addrs[0] == addr + round, "sample");
      if (exhaust) check(error == EMFILE, "expected EMFILE");
      if (collide) check(error == EEXIST, "expected collision");
      if (raw && exhaust) {
        int fd = ioctl(device, AGNOCAST_OPEN_POOL_CMD, &info.pool_id);
        check(fd >= 0, "retry grant");
        char c;
        check(pread(fd, &c, 1, 0) == 1 && c == 'x', "retry data");
        close(fd);
        puts("raw retry read x");
      }
      if (!raw && !error)
        check(*reinterpret_cast<const char*>(addr) == 'x', "data");
      if (i && !pressure) check(!error, "new publisher");
      if (!pressure)
        printf("%s writer=%d round=%d errno=%d mappings=%u\n", argv[1], i,
               round, error, batch.ret_pub_shm_num);
      ioctl_update_entry_args release{topic, sub.ret_id,
                                      batch.ret_entry_ids[0]};
      check(!ioctl(device, AGNOCAST_RELEASE_SUB_REF_CMD, &release),
            "release entry");
    }
    close(go[1]);
    close(ready[0]);
    reap(child);
    usleep(50000);
  }
  if (pressure) puts("all 17 publishers admitted");
  printf("%s retained=%lu pages\n", argv[1], initial - available());
}
