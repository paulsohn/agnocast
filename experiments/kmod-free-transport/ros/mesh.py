"""Real ROS connections in a private, device-free Linux container."""
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time


def idle(pid):
    # The test's main thread waits on a file gate. Exclude it from the
    # switch count, but include all middleware and ROS background threads.
    def snapshot():
        tasks = Path(f"/proc/{pid}/task")
        switches = {}
        for task in tasks.iterdir():
            if int(task.name) == pid:
                continue
            status = (task / "status").read_text().splitlines()
            switches[task.name] = int(next(line.split()[1] for line in status
                                           if line.startswith("voluntary_ctxt_switches:")))
        reads = int(next(line.split()[1] for line in Path(f"/proc/{pid}/io").read_text().splitlines()
                         if line.startswith("syscr:")))
        return switches, reads

    time.sleep(.2)
    before, reads = snapshot()
    time.sleep(1)
    after, end = snapshot()
    if before.keys() != after.keys():
        raise RuntimeError("thread count changed during idle sample")
    print("idle threads", len(after)+1, "background voluntary switches",
          sum(after.values()) - sum(before.values()), "read calls", end-reads, flush=True)


def trial(writers, depths, count, replay=0, stall=False, crash=False, measure=False, blocked=False, burst=False,
          pressure=False):
    env = dict(os.environ, LD_PRELOAD=os.environ["AGNOCAST_HOOK"],
               RMW_IMPLEMENTATION="rmw_agnocast", ROS_DISABLE_LOANED_MESSAGES="0")
    binary = Path(sys.argv[1], "mesh").resolve(strict=True)
    children = {}
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)

        def spawn(role, index, peers, depth, expected):
            args = [role, index, peers, depth, count, int(bool(replay)), expected]
            children[f"{role}{index}"] = subprocess.Popen(
                [binary, *map(str, args)], cwd=tmp, env=env)

        def wait(name):
            deadline = time.monotonic() + 12
            while not (root / name).exists():
                for key, process in children.items():
                    if process.poll() is not None:
                        raise RuntimeError((key, process.returncode, name))
                if time.monotonic() >= deadline:
                    raise RuntimeError((name, list(root.iterdir())))
                time.sleep(.002)

        def readers():
            for i, depth in enumerate(depths):
                want = min(depth, replay or count)
                spawn("r", i, writers, depth, want)

        def touch(name):
            (root / name).touch()

        def pause(key):
            process = children[key]
            process.send_signal(signal.SIGSTOP)
            if not os.WIFSTOPPED(os.waitpid(process.pid, os.WUNTRACED)[1]):
                raise RuntimeError("stop failed")

        try:
            if blocked:
                # This real publisher listens but cannot answer a handshake.
                spawn("w", 99, 1, count, 0)
                wait("boundw99")
                pause("w99")
            if crash:
                touch("crash")
            if pressure:
                touch("return_pressure")
            if not replay:
                readers()
            if burst or (blocked and not replay):
                wait("boundr0")
            if burst:
                pause("r0")
            for i in range(writers):
                spawn("w", i, len(depths), replay or count, 0)
            if burst:
                for i in range(writers):
                    wait(f"boundw{i}")
                children["r0"].send_signal(signal.SIGCONT)
            for i in range(writers):
                wait(f"w{i}")
            if measure:
                wait("r0")
                idle(children["r0"].pid)
            if stall:
                wait("r0")
                pause("r0")
            touch("start")
            for i in range(writers):
                wait(f"donew{i}")
            if replay:
                readers()
            for i in reversed(range(len(depths))):
                if stall and i == 0:
                    children["r0"].send_signal(signal.SIGCONT)
                touch(f"taker{i}")
                wait(f"heldr{i}")
            if blocked:
                # All samples from the other writers must already be held.
                stuck = children.pop("w99")
                stuck.kill()
                if stuck.wait(timeout=5) != -signal.SIGKILL:
                    raise RuntimeError("paused writer survived SIGKILL")
            if crash:
                for key in ("r0", "w0"):
                    p = children.pop(key)
                    p.kill()
                    if p.wait(timeout=5) != -signal.SIGKILL:
                        raise RuntimeError(key)
                    # Wait for each survivor to observe the departure before
                    # killing the opposite endpoint or ending the trial.
                    for survivor in children:
                        if key[0] != survivor[0]:
                            wait(f"reaped{survivor}")
            if pressure:
                # Neither connection may rely on a live writer to return loans.
                # Kill one reader with all its completions still unreclaimed.
                pause("w0")
                touch("release")
                wait("returnedr0")
                wait("returnedr1")
                dead = children.pop("r0")
                dead.kill()
                if dead.wait(timeout=5) != -signal.SIGKILL:
                    raise RuntimeError("reader survived SIGKILL")
                touch("disconnect")
                children["w0"].send_signal(signal.SIGCONT)
                wait("drainedw0")
            touch("exit")
            for key, child in children.items():
                if key.startswith("w") and child.wait(timeout=12):
                    raise RuntimeError(key)
            touch("release")
            for key, child in children.items():
                if child.wait(timeout=12):
                    raise RuntimeError(key)
            stale = list(Path("/dev/shm").glob("iox2_*_experiment_*"))
            # The concurrent endurance runner checks the shared namespace
            # once its persistent endpoints have drained.
            if stale and "--concurrent" not in sys.argv:
                raise RuntimeError(stale)
            print("PASS", writers, depths, count, replay, stall, crash, blocked, burst, pressure, flush=True)
        finally:
            for child in children.values():
                if child.poll() is None:
                    child.kill()
                child.wait()


if __name__ == "__main__":
    if Path("/dev/agnocast").exists():
        raise RuntimeError("Run without the device")
    if "--idle" in sys.argv:
        for n in (1, 4, 12):
            trial(n, [64], 2, measure=True)
        sys.exit()
    trial(3, [64] * 8, 20)
    trial(3, [128] * 4, 40, crash=True)
    trial(1, [1, 128, 128], 128, stall=True)
    trial(1, [7, 512, 512], 512, stall=True)
    trial(1, [5000], 5000)
    trial(1, [5000, 5000], 5000, pressure=True)
    trial(1, [1, 4, 64, 128], 120, replay=64)
    trial(3, [64] * 4, 45, replay=16)
    trial(2, [128, 128], 64, blocked=True)
    trial(2, [64, 64], 32, replay=16, blocked=True)
    trial(16, [64], 4, burst=True)
