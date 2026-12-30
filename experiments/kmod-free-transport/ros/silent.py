"""Run only with the fault-injection build described in BROADCAST.md."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

binary = Path("install/iox_ros_checks/bin/mesh").resolve(strict=True)
if Path("/dev/agnocast").exists():
    raise RuntimeError("Use the isolated kernel-free container")


def trial(root, readers):
    def start(role, index, peers):
        return subprocess.Popen(
            [binary, role, str(index), str(peers), "1", "1", "0", "1"], cwd=root,
            env=dict(os.environ, LD_PRELOAD=os.environ["AGNOCAST_HOOK"]))

    def gate(name):
        deadline = time.monotonic() + 8
        while not (root / name).exists():
            if any(p.poll() is not None for p in children[:readers]) or time.monotonic() >= deadline:
                raise RuntimeError(name)
            time.sleep(.002)

    children = []
    try:
        for index in range(readers):
            children.append(start("r", index, 1))
        writer = start("w", 0, readers)
        children.append(writer)
        for index in range(readers):
            gate(f"r{index}")
        gate("w0")
        (root / "crash").touch()
        (root / "start").touch()
        if writer.wait(timeout=5) != 86:
            raise RuntimeError("expected exit after stream_send")
        for index in range(readers):
            (root / f"taker{index}").touch()
            gate(f"heldr{index}")
            gate(f"reapedr{index}")
        (root / "release").touch()
        if any(p.wait(timeout=5) for p in children[:readers]):
            raise RuntimeError("reader failed")
        if list(Path("/dev/shm").glob("iox2_*_experiment_*")):
            raise RuntimeError("reader cleanup failed")
    finally:
        for child in children:
            if child.poll() is None:
                child.kill()
            child.wait()


for i in range(20):
    with tempfile.TemporaryDirectory() as root:
        trial(Path(root), 8 if "--batch" in sys.argv else 1)
    print("PASS silent", i + 1, flush=True)
