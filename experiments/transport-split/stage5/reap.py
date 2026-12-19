"""Wait for detached Agnocast children before letting the next group start."""
import ctypes
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile


def check_empty():
    pools = list(Path('/dev/shm').glob('agnocast@*'))
    if pools:
        raise RuntimeError(f"Uncollected pools: {pools}")


def main():
    libc = ctypes.CDLL(None, use_errno=True)
    if libc.prctl(36, 1, 0, 0, 0):  # Linux PR_SET_CHILD_SUBREAPER
        raise OSError(ctypes.get_errno(), "prctl")
    check_empty()
    prime = sys.argv[1:] == ['--prime']
    with tempfile.TemporaryDirectory(dir='/tmp') as tmp:
        env = dict(os.environ, HOME=tmp, TMPDIR=tmp)
        if prime:
            env['LD_PRELOAD'] = env['AGNOCAST_HOOK']
        argv = ['/bin/true'] if prime else ['bash', '-e', '/bench/work']
        result = subprocess.run(argv, env=env)
        # The service and cleanup daemons can outlive the launching shell.
        signal.alarm(15)
        children = []
        while True:
            try:
                pid, status = os.wait()
            except ChildProcessError:
                break
            children.append((pid, os.waitstatus_to_exitcode(status)))
        signal.alarm(0)
        check_empty()
        print(f"cleanup cwd={Path.cwd()} status={result.returncode} children={children}", flush=True)
        if prime and len(children) != 1:
            raise RuntimeError("Expected one initial cleanup daemon")
        if any(rc for _, rc in children):
            raise RuntimeError("Abnormal descendant exit")
        return 0 if result.returncode == 0 else 1


if __name__ == '__main__':
    try:
        sys.exit(main())
    except Exception:
        import traceback
        traceback.print_exc()
        sys.exit(70)
