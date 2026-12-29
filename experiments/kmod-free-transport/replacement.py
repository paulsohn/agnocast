"""Run independent executables with no inherited pool or connection handles."""
import os
import signal
import subprocess
import sys
import tempfile
from pathlib import Path


def trial(binary, hook, first, reader_first):
    children = []

    def start(role, generation):
        child = subprocess.Popen(
            [binary, role, str(generation)], cwd=directory, close_fds=True,
            env=dict(os.environ, LD_PRELOAD=hook), stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True,
        )
        children.append(child)
        assert child.stdout.readline().strip() == "started"
        return child

    with tempfile.TemporaryDirectory() as directory:
        try:
            if reader_first:
                reader = start("reader", first)
                old = start("writer", first)
            else:
                old = start("writer", first)
                reader = start("reader", first)
            assert reader.stdout.readline().strip() == "held"
            old.kill()
            assert old.wait(timeout=5) == -signal.SIGKILL
            second = start("writer", first + 1)
            assert reader.stdout.readline().strip() == "full"
            extra = subprocess.run(
                [binary, "writer", str(first + 3)], cwd=directory,
                env=dict(os.environ, LD_PRELOAD=hook), timeout=5,
            )
            assert extra.returncode == 71
            reader.stdin.write("!")
            reader.stdin.flush()
            assert reader.stdout.readline().strip() == "released"
            third = start("writer", first + 2)
            for child in (reader, second, third):
                assert child.wait(timeout=5) == 0
        finally:
            for child in children:
                if child.poll() is None:
                    child.kill()
                child.wait()
                child.stdin.close()
                child.stdout.close()


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("This test requires Python assertions")
    binary, hook = (str(Path(p).resolve(strict=True)) for p in sys.argv[1:])
    for i in range(16):
        trial(binary, hook, (os.getpid() << 32) + 3 * i, i % 2 == 0)
    print("16 replacements, 48 nested messages, 48 collisions, 16 exhausted pools and 16 stale returns passed")
