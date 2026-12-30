"""Run only with the fault-injection build described in HANDOFF.md."""
import os
from pathlib import Path
import subprocess
import tempfile
import time

binary = Path("install/iox_ros_checks/bin/mesh").resolve(strict=True)
if Path("/dev/agnocast").exists():
    raise RuntimeError("Use the isolated kernel-free container")


def trial(root):
    def start(role):
        return subprocess.Popen(
            [binary, role, "0", "1", "1", "1", "0", "1"], cwd=root,
            env=dict(os.environ, LD_PRELOAD=os.environ["AGNOCAST_HOOK"]))

    def gate(name):
        deadline = time.monotonic() + 8
        while not (root / name).exists():
            if reader.poll() is not None or time.monotonic() >= deadline:
                raise RuntimeError(name)
            time.sleep(.002)

    children = []
    try:
        reader = start("r")
        children.append(reader)
        writer = start("w")
        children.append(writer)
        gate("r0")
        gate("w0")
        (root / "crash").touch()
        (root / "start").touch()
        if writer.wait(timeout=5) != 86:
            raise RuntimeError("expected exit after stream_send")
        (root / "taker0").touch()
        gate("heldr0")
        gate("reapedr0")
        (root / "release").touch()
        if reader.wait(timeout=5) or list(Path("/dev/shm").glob("iox2_*_experiment_*")):
            raise RuntimeError("reader cleanup failed")
    finally:
        for child in children:
            if child.poll() is None:
                child.kill()
            child.wait()


for i in range(20):
    with tempfile.TemporaryDirectory() as root:
        trial(Path(root))
    print("PASS silent", i + 1, flush=True)
