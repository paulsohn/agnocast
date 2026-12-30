"""Real ROS connections in a private, device-free Linux container."""
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time


def trial(writers, depths, count, replay=0, stall=False, crash=False):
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

        try:
            if crash:
                touch("crash")
            if not replay:
                readers()
            for i in range(writers):
                spawn("w", i, len(depths), replay or count, 0)
            for i in range(writers):
                wait(f"w{i}")
            if stall:
                wait("r0")
                process = children["r0"]
                process.send_signal(signal.SIGSTOP)
                if not os.WIFSTOPPED(os.waitpid(process.pid, os.WUNTRACED)[1]):
                    raise RuntimeError("stop failed")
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
            touch("exit")
            for key, child in children.items():
                if key.startswith("w") and child.wait(timeout=12):
                    raise RuntimeError(key)
            touch("release")
            for key, child in children.items():
                if child.wait(timeout=12):
                    raise RuntimeError(key)
            stale = list(Path("/dev/shm").glob("iox2_*_experiment_*"))
            if stale:
                raise RuntimeError(stale)
            print("PASS", writers, depths, count, replay, stall, crash, flush=True)
        finally:
            for child in children.values():
                if child.poll() is None:
                    child.kill()
                child.wait()


if __name__ == "__main__":
    if Path("/dev/agnocast").exists():
        raise RuntimeError("Run without the device")
    trial(3, [64] * 8, 20)
    trial(3, [128] * 4, 40, crash=True)
    trial(1, [1, 128, 128], 128, stall=True)
    trial(1, [7, 512, 512], 512, stall=True)
    trial(1, [5000], 5000)
    trial(1, [1, 4, 64, 128], 120, replay=64)
    trial(3, [64] * 4, 45, replay=16)
