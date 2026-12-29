#include "rmw_agnocast.hpp"

#include <ament_index_cpp/get_package_prefix.hpp>

#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>

extern char ** environ;

namespace
{
struct GatewayCommand
{
  std::string program, config, domain;
  std::vector<std::string> environment;
};

/// Return the context's lease socket once the gateway acknowledges it is ready. The socket
/// stays open after the join helper exits so the gateway can track this context's lifetime.
int acquire(const GatewayCommand & cmd, bool & automatic)
{
  std::vector<char *> env;
  for (const auto & entry : cmd.environment) env.push_back(const_cast<char *>(entry.c_str()));
  char capability[] = "RMW_AGNOCAST_GATEWAY_RECOVERY_LEASE=1";
  env.push_back(capability);
  env.push_back(nullptr);
  int lease[2];
  if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, lease)) {
    return -1;
  }
  const char * args[] = {cmd.program.c_str(), "--join", cmd.config.c_str(), cmd.domain.c_str(), nullptr};
  posix_spawn_file_actions_t actions;
  int error = posix_spawn_file_actions_init(&actions);
  pid_t child;
  if (!error) {
    error = posix_spawn_file_actions_adddup2(&actions, lease[1], STDIN_FILENO);
    if (!error) error = posix_spawn(&child, cmd.program.c_str(), &actions, nullptr, const_cast<char **>(args), env.data());
    posix_spawn_file_actions_destroy(&actions);
  }
  close(lease[1]);
  if (!error) {
    int status;
    pid_t result;
    do { result = waitpid(child, &status, 0); } while (result < 0 && errno == EINTR);
    if (result == child && WIFEXITED(status) && WEXITSTATUS(status) == 0) {
      char ack;
      if (recv(lease[0], &ack, 1, MSG_DONTWAIT) == 1 && (ack == '+' || ack == 'A')) {
        automatic = ack == 'A';
        return lease[0];
      }
    }
  }
  close(lease[0]);
  return -1;
}

/// Poll the descriptors, retrying interrupted system calls.
int wait_descriptors(pollfd * fds, nfds_t n, int timeout)
{
  int rc;
  do { rc = poll(fds, n, timeout); } while (rc < 0 && errno == EINTR);
  return rc;
}

/// Rejoin a lost automatic gateway while the context is live and has recovery attempts left.
void monitor(int & lease, int stop_fd, GatewayCommand cmd)
{
  pollfd stop{stop_fd, POLLIN, 0};
  // Recovery attempts are counted over the context lifetime, including successful rejoins.
  unsigned attempts = 0;
  while (true) {
    pollfd fds[] = {stop, {lease, POLLIN, 0}};
    if (wait_descriptors(fds, 2, -1) < 0 || fds[0].revents) return;
    close(lease);
    lease = -1;
    bool automatic = false;
    while (lease < 0 && attempts < 3) {
      if (wait_descriptors(&stop, 1, 100 << attempts) != 0) return;
      ++attempts;
      try {
        lease = acquire(cmd, automatic);
      } catch (const std::bad_alloc &) {
        std::fprintf(stderr, "rmw_agnocast: gateway recovery allocation failed\n");
        return;
      }
    }
    if (lease < 0) {
      std::fprintf(stderr, "rmw_agnocast: gateway recovery exhausted three attempts in this context\n");
      return;
    }
    std::fprintf(stderr, "rmw_agnocast: rejoined gateway on recovery attempt %u\n", attempts);
    if (!automatic) return;
  }
}
}  // namespace

/// Join before reading the lease because recovery may have replaced it.
rmw_agnocast::GatewayMembership::~GatewayMembership()
{
  if (monitor_.joinable()) {
    while (eventfd_write(stop_, 1) < 0 && errno == EINTR) {}
    monitor_.join();
  }
  if (stop_ >= 0) close(stop_);
  if (lease_ >= 0) close(lease_);
}

bool rmw_agnocast::GatewayMembership::join_if_configured(size_t domain)
{
  const char * config = std::getenv("RMW_AGNOCAST_GATEWAY_CONFIG");
  if (!config || !*config) return true;
  try {
    std::filesystem::path prefix;
    ament_index_cpp::get_package_prefix("rmw_agnocast_gateway", prefix);
    const auto program = prefix / "lib/rmw_agnocast_gateway/topic_gateway";
    if (!std::filesystem::is_regular_file(program) || access(program.c_str(), X_OK) != 0) {
      RMW_SET_ERROR_MSG_WITH_FORMAT_STRING("Cannot execute %s. Check the gateway installation.", program.c_str());
      return false;
    }
    GatewayCommand cmd{program.string(), config, std::to_string(domain), {}};
    for (auto p = environ; *p; ++p)
      if (std::string_view(*p).find("LD_PRELOAD=") != 0 &&
          std::string_view(*p).find("RMW_AGNOCAST_GATEWAY_RECOVERY_LEASE=") != 0)
        cmd.environment.emplace_back(*p);
    bool automatic = false;
    lease_ = acquire(cmd, automatic);
    if (lease_ < 0) {
      RMW_SET_ERROR_MSG("could not join a ready gateway for the configured route");
      return false;
    }
    if (automatic) {
      stop_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
      if (stop_ < 0) {
        RMW_SET_ERROR_MSG("could not create gateway recovery stop descriptor");
        return false;
      }
      monitor_ = std::thread(monitor, std::ref(lease_), stop_, std::move(cmd));
    }
    return true;
  } catch (const ament_index_cpp::PackageNotFoundError &) {
    RMW_SET_ERROR_MSG("Install rmw_agnocast_gateway and source its overlay for configured gateway startup.");
    return false;
  } catch (const std::exception & error) {
    RMW_SET_ERROR_MSG(error.what());
    return false;
  }
}
