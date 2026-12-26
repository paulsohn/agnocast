"""Pass acknowledgments over a pipe. The Path messages use Agnocast only."""
from collections import Counter
import os
from pathlib import Path
import subprocess
import sys

exe, hook = (str(Path(x).resolve(strict=True)) for x in sys.argv[1:])
env = dict(os.environ, LD_PRELOAD=hook, AGNOCAST_NO_DISCOVERY_AGENT='1',
           AGNOCAST_BRIDGE_MODE='OFF', RMW_IMPLEMENTATION='rmw_cyclonedds_cpp')
read_fd, write_fd = os.pipe()
children = []
try:
    reader = subprocess.Popen([exe, 'reader', str(write_fd)], env=env,
                              pass_fds=(write_fd,), stderr=subprocess.PIPE, text=True)
    children.append(reader)
    os.close(write_fd)
    writer = subprocess.Popen([exe, 'writer'], env=env, stdin=read_fd)
    children.append(writer)
    os.close(read_fd)
    _, output = reader.communicate(timeout=45)
    if reader.returncode or writer.wait(timeout=10):
        raise RuntimeError(output)
    counts = Counter(line for line in output.splitlines()
                     if line.startswith(('copy ', 'direct ', 'move ')))
    expected = 'shared' if 'EXPECT_REJECTION' in env else 'unmapped'
    if counts != {'move ' + expected: 20, 'direct shared': 20, 'copy shared': 20}:
        raise RuntimeError(output)
    for label, count in sorted(counts.items()):
        print(label, count)
finally:
    for child in children:
        if child.poll() is None:
            child.terminate()
            child.wait(timeout=5)
