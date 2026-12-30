"""Replay real ROS publishers and subscribers in an isolated Linux container."""
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time


def trial(binary, kinds, writer_first, loan=None, crash=False, reconnect=False, lose_reader=False):
    env = dict(os.environ, LD_PRELOAD=os.environ["AGNOCAST_HOOK"],
               RMW_IMPLEMENTATION="rmw_agnocast", ROS_DISABLE_LOANED_MESSAGES="0")
    children = []
    with tempfile.TemporaryDirectory() as directory:
        def start(*args):
            proc = subprocess.Popen([binary, *args], env=env, cwd=directory)
            children.append(proc)
            return proc

        def ready(name, previous=None):
            end = time.monotonic() + 5
            while not Path(directory, name).exists():
                if time.monotonic() > end or any(p.poll() is not None for p in children if p is not previous):
                    raise RuntimeError(f"Startup failed for {name}")
                time.sleep(.002)

        def check(proc):
            if proc.wait(timeout=12):
                raise RuntimeError((proc.args, proc.returncode))

        try:
            ordinary = kinds == ["string"]
            if crash:
                env["CRASH_AFTER_ACK"] = "1"
            if reconnect:
                env["RECONNECT"] = "1"
            if lose_reader:
                env["CRASH_READER"] = "1"
            if loan:
                env["CHECK_NATIVE_LOAN"] = loan
            args = ["/text"] if ordinary else [kinds[0], str(len(kinds))]
            writer = start("writer", *args) if writer_first else None
            if writer_first and not ordinary:
                ready("writer-ready")
            readers = [start("reader", *(["/text"] if ordinary else [kind, str(index)]))
                       for index, kind in enumerate(kinds, 1)]
            if writer is None:
                if not ordinary:
                    for index in range(1, len(kinds) + 1):
                        ready(f"reader-{index}")
                writer = start("writer", *args)
            if crash:
                if writer.wait(timeout=12) != -signal.SIGKILL:
                    raise RuntimeError("Writer did not exit by SIGKILL")
            else:
                check(writer)
            if reconnect:
                # Bring up a replacement while the old generation is still borrowed.
                env.pop("CRASH_AFTER_ACK", None)
                env["SECOND_WRITER"] = "1"
                replacement = start("writer", *args)
                ready("replacement-ready", writer)
            Path(directory, "exited").touch()
            if reconnect:
                check(replacement)
                Path(directory, "second-exit").touch()
            if lose_reader:
                if readers.pop(0).wait(timeout=12) != -signal.SIGKILL:
                    raise RuntimeError("Reader did not exit by SIGKILL")
            for reader in readers:
                check(reader)
            stale = list(Path("/dev/shm").glob("iox2_*_experiment_*"))
            if stale:
                raise RuntimeError((kinds, writer_first, crash, stale))
            print("PASS", kinds, "writer_first", writer_first, "loan", loan,
                  "writer_crash", crash, "restart", reconnect, "reader_crash", lose_reader,
                  flush=True)
        finally:
            for child in children:
                if child.poll() is None:
                    child.kill()
                child.wait()


if __name__ == "__main__":
    if Path("/dev/agnocast").exists():
        raise RuntimeError("Run without the device")
    root = Path(sys.argv[1]).resolve(strict=True)
    for first in (True, False):
        for loan in (None, "topic_loan", "topic_handoff"):
            trial(root / "topic_check", ["string"], first, loan)
        for kinds in (["path"], ["view"], ["cpu"], ["view", "cpu"], ["path", "path"]):
            trial(root / "loan_check", kinds, first)
        for kinds in (["path"], ["view", "cpu"]):
            trial(root / "loan_check", kinds, first, crash=True)
        for crash in (False, True):
            trial(root / "loan_check", ["path"], first, crash=crash, reconnect=True)
        trial(root / "loan_check", ["view", "cpu"], first, lose_reader=True)
