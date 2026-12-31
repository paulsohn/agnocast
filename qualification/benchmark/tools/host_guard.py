"""Host supervision for one retained-overlay launch at a time."""
import os
from pathlib import Path
import shutil
import signal
import subprocess as sp
import time
import uuid


def condition(memory, disk, temperature, ac, display):
    """Reserve enough memory to stop safely even while a graph is active."""
    if memory < 4096 or disk < 5 or temperature >= 98:
        raise RuntimeError(f'Host limit hit: {memory} MiB RAM, {disk} GiB disk, {temperature} C')
    if memory < 6144 or disk < 15 or temperature >= 95:
        return 'resource pressure'
    if not ac or not display:
        return 'AC disconnected or display off'


def sample(root):
    def read(path):
        return Path(path).read_text().strip()

    if (root / 'STOP').exists() or (root / 'lock').resolve().with_name('STOP').exists():
        raise RuntimeError('STOP requested')
    if time.time() >= int(read(root / 'deadline')):
        raise RuntimeError('Campaign deadline reached')
    if read('/sys/module/agnocast/srcversion') != 'EC5AE9753A89A370697274E':
        raise RuntimeError('Driver changed')
    mem = {s.split(':')[0]: int(s.split()[1]) for s in read('/proc/meminfo').splitlines()}
    if mem['SwapTotal']:
        raise RuntimeError('Swap enabled')
    free = mem['MemAvailable'] // 1024
    disk = shutil.disk_usage(root).free // 2**30
    temp = int(read('/sys/class/thermal/thermal_zone0/temp')) // 1000
    ac = read('/sys/class/power_supply/ACAD/online') == '1'
    display = read('/sys/class/drm/card2-eDP-2/dpms') == 'On'
    with (root / 'health').open('a') as log:
        print(time.strftime('%FT%T'), free, disk, temp, os.getloadavg()[0], ac, display, file=log)
    return condition(free, disk, temp, ac, display)


def readiness(root):
    reason = sample(root)
    if Path('/sys/module/agnocast/refcnt').read_text().strip() != '0':
        return 'driver still busy'
    return reason


def wait_ready(root):
    reason = readiness(root)
    if reason:
        print('Waiting for host recovery:', reason, flush=True)
        stable = 0
        while stable < 3:
            time.sleep(3)
            stable = 0 if readiness(root) else stable + 1
        print('Host recovered', flush=True)


def suspend_time():
    return time.clock_gettime(time.CLOCK_BOOTTIME) - time.monotonic()


def cleanup(child, label):
    """Stop only this dispatch group and its uniquely labelled containers."""
    try:
        os.killpg(child.pid, signal.SIGKILL)
    except ProcessLookupError:
        pass
    child.communicate(timeout=10)
    query = ['docker', 'ps', '-aq', '--filter', 'label=' + label]
    ids = sp.check_output(query, timeout=15).split()
    if ids:
        sp.run(['docker', 'rm', '-f', *ids], timeout=20, check=True)
    if sp.check_output(query, timeout=15).strip():
        raise RuntimeError('Timed-out container still present')


def dispatch(command, *, cwd, env, timeout=240):
    wait_ready(cwd)
    label = 'agnocast.launch=' + uuid.uuid4().hex
    started = suspend_time()
    deadline = time.monotonic() + timeout
    reason = None
    child = sp.Popen(command, cwd=cwd, env=dict(env, P6_LAUNCH_LABEL=label),
                     start_new_session=True, stdout=sp.PIPE, stderr=sp.STDOUT)
    try:
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                cleanup(child, label)
                return sp.CompletedProcess(command, 124, b'Dispatch timeout')
            try:
                output, _ = child.communicate(timeout=min(3, remaining))
            except sp.TimeoutExpired:
                output = None
            observation = sample(cwd)
            if abs(suspend_time() - started) >= .25:
                reason = 'suspend during launch'
            reason = reason or observation
            if output is not None:
                if reason:
                    return sp.CompletedProcess(command, 125, output + b'\n' + reason.encode())
                return sp.CompletedProcess(command, child.returncode, output)
    except BaseException:
        if child.poll() is None:
            cleanup(child, label)
        raise
