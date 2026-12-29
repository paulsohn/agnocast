"""The reader that receives every sample connects first in every trial."""
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile


def trial(binary, hook, mode, identity):
    children = []

    def launch(role, case, ready):
        child = subprocess.Popen(
            [binary, role, str(identity), case], cwd=directory,
            env=dict(os.environ, LD_PRELOAD=hook), stdout=subprocess.PIPE, text=True,
        )
        children.append(child)
        if child.stdout.readline().strip() != ready:
            raise RuntimeError((mode, role, "startup failed"))
        return child

    with tempfile.TemporaryDirectory() as directory:
        try:
            writer = launch("writer", mode, "listening")
            fast = launch("reader", "fast", "connected")
            slow = launch("reader", mode, "connected")
            expected = 0 if mode in ("delayed", "concurrent") else -signal.SIGKILL
            for child, code in [(writer, 0), (fast, 0), (slow, expected)]:
                if child.wait(timeout=8) != code:
                    raise RuntimeError((mode, child.args, child.returncode))
        finally:
            for child in children:
                if child.poll() is None:
                    child.kill()
                child.wait()
                child.stdout.close()


if __name__ == "__main__":
    binary, hook = (str(Path(p).resolve(strict=True)) for p in sys.argv[1:])
    for i, mode in enumerate(("delayed", "concurrent", "mapped", "opened", "queued", "held", "returned")):
        trial(binary, hook, mode, (os.getpid() << 32) + 2 * i)
        print(mode, "passed", flush=True)
