#pragma once

#include "agnocast/ipc_utils.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <cstring>

namespace agnocast
{
template <typename Func>
pid_t spawn_daemon_process(Func && func)
{
  auto fail = [](const char * err_fmt) {
    RCUTILS_LOG_ERROR_NAMED(ipc_logger, err_fmt, strerror(errno));
    close(agnocast_fd);
    exit(EXIT_FAILURE);
  };

  pid_t pid = fork();
  if (pid < 0) {
    fail("fork failed: %s");
  }
  if (pid == 0) {
    unsetenv("LD_PRELOAD");

    // Redirect stdio to /dev/null when stdout or stderr is an inherited pipe or socket. In that
    // case, a process may be reading from the pipe and waiting on it to close, which can cause
    // the process to hang because the daemon never closes it. Redirecting to /dev/null works around
    // this issue.
    struct stat st_out = {};
    struct stat st_err = {};
    if (fstat(STDOUT_FILENO, &st_out) < 0) {
      fail("fstat for stdout failed: %s");
    }
    if (fstat(STDERR_FILENO, &st_err) < 0) {
      fail("fstat for stderr failed: %s");
    }

    if (
      S_ISFIFO(st_out.st_mode) || S_ISFIFO(st_err.st_mode) || S_ISSOCK(st_out.st_mode) ||
      S_ISSOCK(st_err.st_mode)) {
      int devnull = open("/dev/null", O_RDWR);
      if (devnull < 0) {
        fail("Failed to open /dev/null: %s");
      }

      // Send the output to the terminal rather than discarding it. Must be opened before setsid(),
      // which drops the controlling terminal /dev/tty resolves against. stdin stays on /dev/null
      // because this is write-only, so reads see EOF rather than EBADF.
      const int tty = open("/dev/tty", O_WRONLY);
      const int out_fd = (tty >= 0) ? tty : devnull;

      if (dup2(devnull, STDIN_FILENO) < 0) {
        fail("dup2 for stdin failed: %s");
      }
      if (dup2(out_fd, STDOUT_FILENO) < 0) {
        fail("dup2 for stdout failed: %s");
      }
      if (dup2(out_fd, STDERR_FILENO) < 0) {
        fail("dup2 for stderr failed: %s");
      }
      if (out_fd != devnull) {
        close(out_fd);
      }
      close(devnull);
    }

    if (setsid() == -1) {
      fail("setsid failed: %s");
    }

    func();
    exit(0);
  }

  return pid;
}
}  // namespace agnocast
