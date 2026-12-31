"""PID 1 for a single isolated benchmark container, before the ROS environment is sourced."""
import json
import os
from pathlib import Path
import subprocess
import sys
import time


def udp():
    keys, values = [s.split()[1:] for s in Path('/proc/net/snmp').read_text().splitlines()
                    if s.startswith('Udp:')]
    counters = dict(zip(keys, map(int, values)))
    return {k: counters[k] for k in ('InErrors', 'RcvbufErrors', 'SndbufErrors')}


def clean(report, *, warmup=False):
    return (report.get('tmpfs') is True and report['exit'] == 0 and report['write_bytes'] == 0
            and (report['read_bytes'] == 0 or (warmup and report['read_bytes'] > 0))
            and report['udp'] == dict(InErrors=0, RcvbufErrors=0, SndbufErrors=0))


def counters():
    return {k: int(n) for k, n in (s.split(':') for s in Path('/proc/self/io').read_text().splitlines())
            if k in ('read_bytes', 'write_bytes')}


# Only fixed, non-secret runtime configuration from the isolated image.
# Docker normally creates the first two files on disk for every launch.
CONFIG_FILES = ('hosts', 'resolv.conf', 'nsswitch.conf', 'host.conf', 'gai.conf',
                'passwd', 'group', 'ssl/openssl.cnf')


def verify_mounts(lines, graph, baseline):
    required = {'/usr', '/etc/alternatives', '/etc/ld.so.cache', '/opt/ros/lyrical',
                '/guard.py', '/ws/install', '/tmp', '/logs'}
    required.update('/etc/' + name for name in CONFIG_FILES)
    if graph:
        required.update(('/road', '/road/build/road/clouds.bin', '/road/build/road/index.json',
                         '/road/standalone/road', '/bench', '/edge'))
    else:
        required.update(('/probe', '/libagnocast_heaphook.so'))
        if baseline:
            required.add('/baseline')
    for line in lines:
        left, right = line.split(' - ', 1)
        path = left.split()[4]
        if path in required and right.split()[0] == 'tmpfs':
            required.remove(path)
    if required:
        raise ValueError(f'Missing tmpfs mounts {sorted(required)}')


def main():
    if os.getpid() != 1:
        sys.exit('Run this monitor as container PID 1')
    # Some archived graphs use a separate UID with the host user's group.
    os.umask(0o002)
    verify_mounts(Path('/proc/self/mountinfo').read_text().splitlines(),
                  '/bench/measure.py' in sys.argv, sys.argv[-1] in ('measure', 'smoke'))
    before = udp()
    bootstrap = counters()
    code = subprocess.call(sys.argv[1:])
    # Adopt and reap orphans before reading Linux's cumulative task I/O counters.
    deadline = time.monotonic() + 5
    while True:
        try:
            pid, _ = os.waitpid(-1, os.WNOHANG)
        except ChildProcessError:
            break
        if not pid:
            if time.monotonic() >= deadline:
                sys.exit('Children survived runner shutdown')
            time.sleep(.05)
    delta = {k: v - before[k] for k, v in udp().items()}
    io = counters()
    report = dict(tmpfs=True, exit=code, udp=delta, bootstrap=bootstrap,
                  **{k: io[k] - bootstrap[k] for k in bootstrap})
    with Path('/logs/io.json').open('x') as stream:
        json.dump(report, stream)
    if not clean(report, warmup=os.environ.get('P6_WARMUP') == '1'):
        sys.exit(str(report))


if __name__ == '__main__':
    main()
