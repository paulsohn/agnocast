"""Launch pinned native endpoints, synchronizing outside both measured intervals."""
import os
import subprocess
import sys

exe, hook = sys.argv[1:]
signal_in, signal_out = os.pipe()
ack_in, ack_out = os.pipe()
children = []


def start(cpu, role, signal, ack):
    args = ['taskset', '-c', str(cpu), 'env', 'LD_PRELOAD=' + hook,
            exe, role, str(signal), str(ack)]
    children.append(subprocess.Popen(args, pass_fds=(signal, ack)))
    os.close(signal)
    os.close(ack)


try:
    start(2, 'sink', signal_in, ack_out)
    start(1, 'source', signal_out, ack_in)
    for child in children:
        if child.wait(timeout=45):
            raise RuntimeError(child.args)
finally:
    for child in children:
        if child.poll() is None:
            child.terminate()
            child.wait(timeout=5)
