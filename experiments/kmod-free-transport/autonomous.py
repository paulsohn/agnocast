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


def trial(binary, hook, mode, outcome=None):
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
        request(fast, "?")
        return int(line(fast, "progress ").split()[1])

    def request(child, op):
        child.stdin.write(op)
        child.stdin.flush()

    def advance(distance):
        first = progress()
        while progress() < first + distance:
            pass
        return first

    def pressure():
        slow = launch("reader", "pressure")
        line(slow, "mapping")
        _, status = os.waitpid(slow.pid, os.WUNTRACED)
        check(os.WIFSTOPPED(status), status)
        first = advance(20)  # No acknowledgement for the second page.
        if outcome == "mapping-exit":
            slow.kill()
            finish(slow, -signal.SIGKILL)
            line(writer, "reaped")
            check(progress() > first + 20, "stalled after mapping exit")
            return

        if outcome != "map-idle":
            slow.send_signal(signal.SIGCONT)
            line(slow, "pending")
            # Four posted returns, one deferred and one queued. The
            # cooperative reader must keep draining on the third page.
            first = advance(32)

        if outcome in ("map-idle", "return-idle", "writer", "closing"):
            request(writer, "P")
            final = int(line(writer, "paused ").split()[1])
            if outcome == "writer":
                writer.kill()
                finish(writer, -signal.SIGKILL)
                for child in (slow, fast):
                    parts = line(child, "orphan ").split()
                    if child is slow:
                        check(parts[1:3] == ["3", "2"], parts)
                    check(int(parts[3]) == final, (parts, final))
                    finish(child)
                return
            if outcome == "closing":
                request(slow, "S")
                line(slow, "closing under pressure")
            request(writer, "U")
            if outcome == "map-idle":
                slow.send_signal(signal.SIGCONT)
            if outcome != "closing":
                check(line(writer, "idle ") == f"idle {final}", "stranded return")
                request(slow, "S")
            check(line(slow, "last ") == f"last {final}", "lost final publication")
            finish(slow)
            line(writer, "drained")
            return

        if outcome == "reader":
            slow.kill()
            finish(slow, -signal.SIGKILL)
            line(writer, "reaped")
            request(writer, "U")
        else:
            request(writer, "U")
            request(slow, "?")
            check(int(line(slow, "progress ").split()[1]) > first, "stale after retry")
            request(slow, "S")
            finish(slow)
            line(writer, "drained")
        check(progress() > first + 32, "survivor stalled")
        # A new session must map the previously grown pages too.
        finish(launch("reader", "late"))
        line(writer, "drained")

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
            if mode == "pressure":
                fast = launch("reader", "persistent")
                progress()
                pressure()
                if outcome == "writer":
                    print("writer death with deferred and queued samples", flush=True)
                    return
                request(fast, "S")
                finish(fast)
                line(writer, "drained")
            elif mode == "idle":
                reader = launch("reader", "persistent")
                line(writer, "returned while idle")
                request(reader, "S")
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
                request(fast, "S")
                finish(fast)
                line(writer, "drained")
            request(writer, "Q")
            result = line(writer, "balanced ")
            if mode in ("once", "idle"):
                check(result == "balanced 1", result)
            finish(writer)
            print(outcome or mode, result, flush=True)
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
    for outcome in ("resume", "reader", "writer", "map-idle", "return-idle", "mapping-exit", "closing"):
        trial(binary, hook, "pressure", outcome)
