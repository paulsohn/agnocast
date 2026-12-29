"""Only orchestrate process lifetimes. No test-side coordination of individual sends."""
import os
import signal
import subprocess
import sys
import tempfile
from pathlib import Path


def check(condition, message):
    if not condition:
        raise RuntimeError(message)


def line(child, expected):
    text = child.stdout.readline().strip()
    check(text.startswith(expected), (child.args, expected, text, child.poll()))
    return text


def trial(binary, hook, mode):
    children = []

    def launch(role, case):
        proc = subprocess.Popen(
            [binary, role, case, str(os.getpid() << 32)], cwd=directory,
            env=dict(os.environ, LD_PRELOAD=hook), stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, text=True, bufsize=1,
        )
        children.append(proc)
        return proc

    def finish(child, code=0):
        check(child.wait(timeout=5) == code, (child.args, child.returncode))

    def progress():
        fast.stdin.write("?")
        fast.stdin.flush()
        return int(line(fast, "progress ").split()[1])

    with tempfile.TemporaryDirectory() as directory:
        try:
            writer = launch("writer", mode)
            line(writer, "listening")
            if mode == "silent":
                reader = launch("reader", "orphan")
                finish(writer, -signal.SIGKILL)
                finish(reader)
                print("writer died before notification, reader drained")
                return
            if mode == "idle":
                reader = launch("reader", "persistent")
                line(writer, "returned while idle")
                reader.stdin.write("S")
                reader.stdin.flush()
                finish(reader)
                line(writer, "drained")
            elif mode == "once":
                finish(launch("reader", "released"), -signal.SIGKILL)
                line(writer, "reaped")
            else:
                fast = launch("reader", "persistent")
                previous = progress()
                for case in ("pending", "opening", "taken", "released", "stalled", "reconnect"):
                    reader = launch("reader", case)
                    if case in ("pending", "stalled"):
                        line(reader, "holding")
                        _, status = os.waitpid(reader.pid, os.WUNTRACED)
                        check(os.WIFSTOPPED(status), status)
                        start = progress()
                        while progress() < start + 12:
                            pass
                        if case == "pending":
                            reader.kill()
                        else:
                            reader.send_signal(signal.SIGCONT)
                    crash = case in ("pending", "opening", "taken", "released")
                    finish(reader, -signal.SIGKILL if crash else 0)
                    for _ in range(6 if case == "reconnect" else 1):
                        line(writer, "reaped" if crash else "drained")
                    current = progress()
                    check(current > previous, (previous, current))
                    previous = current
                fast.stdin.write("S")
                fast.stdin.flush()
                finish(fast)
                line(writer, "drained")
            writer.stdin.write("Q")
            writer.stdin.flush()
            result = line(writer, "balanced ")
            if mode in ("once", "idle"):
                check(result == "balanced 1", result)
            finish(writer)
            print(mode, result, flush=True)
        finally:
            for child in children:
                if child.poll() is None:
                    child.kill()
                child.wait()
                child.stdin.close()
                child.stdout.close()


if __name__ == "__main__":
    binary, hook = (str(Path(p).resolve(strict=True)) for p in sys.argv[1:])
    for mode in ("normal", "idle", "once", "silent"):
        trial(binary, hook, mode)
