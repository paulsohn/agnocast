"""Keep the reader pidfd live across startup and qualify both return races."""
import os
import signal
import socket
import subprocess
import sys
import tempfile
from contextlib import ExitStack
from pathlib import Path


def stop(child):
    if child.poll() is None:
        child.kill()
    child.wait()


def trial(binary, hook, mode, identity):
    with tempfile.TemporaryDirectory() as directory, ExitStack() as stack:
        tx, rx = socket.socketpair(type=socket.SOCK_SEQPACKET)
        stack.enter_context(tx)
        stack.enter_context(rx)

        def start(sock, role, *extra):
            child = subprocess.Popen(
                [binary, str(sock.fileno()), role, mode, str(identity)],
                pass_fds=(sock.fileno(), *extra), cwd=directory,
                env=dict(os.environ, LD_PRELOAD=hook))
            stack.callback(stop, child)
            sock.close()
            return child

        reader = start(rx, "reader")
        death = os.pidfd_open(reader.pid)
        stack.callback(os.close, death)
        writer = start(tx, str(death), death)
        expected = -signal.SIGKILL if mode.startswith("exit-") else 0
        if writer.wait(5) or reader.wait(5) != expected:
            raise RuntimeError((mode, writer.returncode, reader.poll()))


if __name__ == "__main__":
    binary, hook = (str(Path(p).resolve(strict=True)) for p in sys.argv[1:])
    for index, mode in enumerate(("early", "sleep", "gap", "exit-full", "exit-pending")):
        trial(binary, hook, mode, (os.getpid() << 32) + index)
        print(mode, "passed", flush=True)
