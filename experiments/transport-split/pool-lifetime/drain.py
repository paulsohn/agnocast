"""Run in a dedicated test container with no other Agnocast workloads."""
import ctypes
import os
import subprocess
import sys
from pathlib import Path

libc = ctypes.CDLL(None, use_errno=True)
if libc.prctl(36, 1, 0, 0, 0):  # Linux PR_SET_CHILD_SUBREAPER
    raise OSError(ctypes.get_errno(), "prctl")

def run(argv, env):
    status = subprocess.run(argv, env=env).returncode
    reaped = []
    while True:
        try:
            pid, rc = os.wait()
        except ChildProcessError:
            break
        reaped.append((pid, os.waitstatus_to_exitcode(rc)))
    print(argv[0], "status", status, "descendants", reaped, flush=True)
    if status or any(rc for _, rc in reaped):
        raise RuntimeError("workload or cleanup failed")
    if list(Path('/dev/shm').glob('agnocast@*')):
        raise RuntimeError("uncollected pools")
    return reaped

cleanup = run(['/bin/true'], dict(os.environ, LD_PRELOAD=os.environ['AGNOCAST_HOOK']))
if len(cleanup) != 1:
    raise RuntimeError("expected one cleanup daemon")
run(sys.argv[1:], os.environ.copy())
