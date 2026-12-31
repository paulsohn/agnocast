"""Execute one comparison at a time. Keep per-launch files in tmpfs until shutdown."""
import csv
import json
import os
from pathlib import Path
import re
import resource
import shutil
import signal
import subprocess as sp
import sys
import tempfile
import time
from contextlib import contextmanager

from tools import road
from tools.matrix import CYCLONE, NATIVE, PILOT, SIZES, ZENOH
from tools.sources import HERE, digest, verify_road

RUNNER = HERE / 'runner/application'
DRIVER = Path('/sys/module/agnocast')
CYCLONE_RX = '<Internal><SocketReceiveBufferSize min="16MB"/></Internal>'


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def check_receive_limit():
    require(int(Path('/proc/sys/net/core/rmem_max').read_text()) >= 8388608,
            'Cyclone DDS requires a 16 MB receive buffer. Check net.core.rmem_max.')


def drained():
    # Reaping the last endpoint can precede the driver's deferred pool cleanup.
    for _ in range(150):
        if (DRIVER / 'refcnt').read_text().strip() == '0':
            return
        time.sleep(.1)
    raise ValueError('Driver still busy after endpoint shutdown')


def setup(ws, job, hook):
    stack = job['middleware']
    native = stack in NATIVE
    local = native or stack == PILOT
    arm = stack if native else 'split'
    prefixes = [ws / 'install']
    if native or job['layer'] != 'middleware':
        prefixes.append(ws / f'{arm}-build/install')
    if job['layer'] != 'middleware':
        prefixes.append(ws / 'common/install')
        if job['case'].startswith(('coarse-', 'fine-')):
            prefixes.append(ws / 'downstream/install')
        prefixes.append(ws / job['variant'] / 'overlay/install')
    for prefix in prefixes:
        require((prefix / 'local_setup.bash').exists(), f'Build missing prefix {prefix}')
    raw = sp.check_output(['bash', '-ec', 'for p do source "$p/local_setup.bash" >&2; done; env -0',
                           'overlays', *prefixes])
    env = dict(s.split('=', 1) for s in os.fsdecode(raw).split('\0') if s)
    for key in list(env):
        if key.startswith(('AGNOCAST_', 'RMW_AGNOCAST_', 'ZENOH_', 'SYNC_', 'BENCH_', 'CROP_', 'ROAD_', 'P6_')):
            del env[key]
    for key in ('SHORT', 'PAYLOAD_VIEW', 'ADVERSARIAL', 'AUDIT', 'SHORT_LABELS', 'EMPTY_LABELS',
                'EVENTS', 'APP_MOTION', 'APP_IPC', 'NO_LOAN', 'SOURCE_LOAN', 'ROAD_EDGE', 'P6_EVENTS', 'CONVERT', 'CPU_ONLY', 'PYTHONOPTIMIZE', 'STARTUP'):
        env.pop(key, None)
    rmw = CYCLONE if native else ZENOH if stack == 'zenoh_shm' else stack
    env.update(APP_CASE='C', RMW_IMPLEMENTATION=rmw, ROS_DISABLE_LOANED_MESSAGES='0' if stack == PILOT else '1',
               ENABLE_AGNOCAST=str(int(native)), AGNOCAST_BRIDGE_MODE='OFF',
               AGNOCAST_NO_DISCOVERY_AGENT='1', PYTHONDONTWRITEBYTECODE='1',
               OPENBLAS_NUM_THREADS='1', OMP_NUM_THREADS='1')
    if local:
        require((DRIVER / 'refcnt').read_text().strip() == '0', 'Agnocast driver is busy')
        require((DRIVER / 'version').read_text().strip() == '3.0.0', 'Expected driver 3.0.0')
        require(hook.is_file(), 'Supply --hook with the verified heap hook')
        env.update(LD_PRELOAD=str(hook), BENCH_HEAPHOOK=str(hook))
        if not native:
            sp.run(['ros2', 'run', PILOT, 'check_runtime', '--require-deferred-history'],
                   env=env, check=True, timeout=20)
            drained()
    if rmw == CYCLONE:
        check_receive_limit()
        env['CYCLONEDDS_URI'] = (
            '<CycloneDDS><Domain><General><Interfaces><NetworkInterface name="lo"/>'
            '</Interfaces><AllowMulticast>false</AllowMulticast></General>'
            '<Discovery><Peers><Peer Address="127.0.0.1"/></Peers></Discovery>'
            + CYCLONE_RX + '</Domain></CycloneDDS>')
    if stack == 'zenoh_shm':
        soft, _ = resource.getrlimit(resource.RLIMIT_MEMLOCK)
        require(soft == resource.RLIM_INFINITY or soft >= 16 * 1024**2,
                'Zenoh SHM needs room to lock its 16 MiB pool. Check ulimit -l.')
        env['ZENOH_CONFIG_OVERRIDE'] = ('transport/shared_memory/enabled=true;'
                                        'transport/shared_memory/transport_optimization/pool_size=16777216')
    return prefixes[-1], env


@contextmanager
def processes(tmp):
    tasks = []
    with (tmp / 'launch.log').open('wb') as log:
        def start(cmd, env):
            proc = sp.Popen(cmd, env=env, cwd=tmp, stdout=log, stderr=sp.STDOUT,
                            start_new_session=True)
            tasks.append(proc)
            return proc

        def wait(done, timeout=45):
            end = time.monotonic() + timeout
            while not done():
                for p in tasks:
                    if p.poll() is not None and p not in finished:
                        raise ValueError(f'Unexpected exit {p.returncode} from {p.args[0]}')
                if b'process has died' in (tmp / 'launch.log').read_bytes():
                    raise ValueError('A launched process died')
                if time.monotonic() >= end:
                    raise ValueError('Timeout waiting for delivery or discovery')
                time.sleep(.05)

        finished = set()
        try:
            yield start, wait, finished
            for p in tasks:
                if p.poll() != (0 if p in finished else None):
                    raise ValueError(f'Unexpected exit {p.returncode} from {p.args[0]}')
        finally:
            for p in reversed(tasks):
                try:
                    os.killpg(p.pid, signal.SIGINT)
                except ProcessLookupError:
                    pass
            failures = []
            for p in reversed(tasks):
                try:
                    code = p.wait(timeout=10)
                    if code not in (0, -signal.SIGINT, 130):
                        failures.append((p.args[0], code))
                except sp.TimeoutExpired:
                    os.killpg(p.pid, signal.SIGKILL)
                    p.wait()
                    failures.append((p.args[0], 'shutdown timeout'))
            if failures and sys.exc_info()[0] is None:
                raise ValueError(f'Shutdown failures {failures}')


def payload(job, prefix, tmp, env, start, wait, finished):
    kind, hz = job['case'].rsplit('-', 1)
    native = job['middleware'] in NATIVE
    name = ('native_' if native else 'ros_') + kind.removeprefix('small-')
    exe = prefix / 'benchmark_payload/bin' / name
    if job['frames'] == 12:
        env['SHORT'] = '1'
    reserved = job['variant'] == 'reserved-view'
    if reserved or job['variant'] == 'view':
        env['PAYLOAD_VIEW'] = '1'
    if reserved:
        env['BENCH_IMAGE_RESERVE'] = '1'
    peers = [start([exe, str(i), '1', str(SIZES[kind]), hz, env['RMW_IMPLEMENTATION']], env)
             for i in (1, 0)]
    finished.update(peers)
    wait(lambda: all(p.poll() is not None for p in peers))
    rows = [[list(map(int, line.split())) for line in (tmp / f'bench_{i}').read_text().splitlines()]
            for i in (0, 1)]
    require(all(len(r) == job['frames'] for r in rows), 'Missing probe samples')
    values = dict(prepare=[], delivery=[], total=[])
    for i, (tx, rx) in enumerate(zip(*rows)):
        begin, pub = tx[1:3]
        end = rx[0]
        require(begin <= pub <= end, 'Invalid probe timestamps')
        if native or reserved or (i and job['variant'] == 'view'):
            require(tx[6] == rx[5], 'Shared storage identity check failed')
        values['prepare'].append(pub - begin)
        values['delivery'].append(end - pub)
        values['total'].append(end - begin)
    return values


def read_rows(file):
    with file.open() as stream:
        return [list(map(int, row)) for row in csv.reader(stream)]


def application(job, prefix, tmp, env, start, wait, finished):
    stack = job['middleware']
    native = stack in NATIVE
    case = job['case']
    view = stack == PILOT and job['variant'] == 'B'
    archived = RUNNER / 'bench/run_case.py'
    if case == 'sync':
        launch = prefix / 'universe_sync_benchmark/share/universe_sync_benchmark/launch/three_lidar.launch.py'
        script = tmp / launch.name
        script.write_text(launch.read_text().replace(
            'str(Path(get_package_prefix("agnocastlib")) / "lib/libagnocast_heaphook.so")',
            'os.environ["BENCH_HEAPHOOK"]'))
        mode = 'native' if native else 'zenoh' if env['RMW_IMPLEMENTATION'] == ZENOH else 'cyclone'
        env.update(SYNC_SHORT_WAIT='1', ENABLE_AGNOCAST='0')
        if view:
            env.update(CROP_VIEW='1', SYNC_STANDALONE_OWNERSHIP='crop-view')
        cmd = ['ros2', 'launch', script, 'mode:=' + mode, f'fixture_directory:={tmp}']
    else:
        config = prefix / 'universe_sync_benchmark/share/universe_sync_benchmark/config'
        script = tmp / archived.name
        script.write_text(archived.read_text().replace('Path("/bench/crop_box_filter_node.param.yaml")',
                                                       repr(str(config / 'crop_box_filter_node.param.yaml'))))
        mode = 'agnocast' if native else 'standalone' if stack == PILOT else (
            'zenoh' if env['RMW_IMPLEMENTATION'] == ZENOH else 'cyclone')
        cmd = [sys.executable, script, mode, tmp / 'output.csv', '--period-ms',
               str(1000 // int(case.split('-')[1]))]
        if not native:
            cmd.extend(['--standalone-cie', prefix / 'universe_crop_benchmark/lib/universe_crop_benchmark/crop_standalone_cie'])
        if view:
            env['CROP_VIEW'] = '1'
            env['BENCH_CROP_DIRECT'] = '1'
            cmd.append('--host-view')
        if case.startswith('branched'):
            cmd.append('--branched')
        # run_case starts its own router and applies the hook only to the probes.
        env.pop('LD_PRELOAD', None)
    child = start(cmd, env)
    finished.add(child)
    wait(lambda: child.poll() is not None, 75)
    require(child.returncode == 0, f'{case} runner exited {child.returncode}')
    if case == 'sync':
        log = (tmp / 'launch.log').read_text(errors='replace')
        samples = re.findall(r'\bsample,(\d+),(\w+),(\d+)', log)
        require([int(i) for i, _, _ in samples] == list(range(24))
                and 'verified 24 synchronized clouds' in log, 'Incomplete synchronized output')
        return {'delivery': [int(t) for _, _, t in samples]}
    values = {}
    for suffix in (['', '-tap'] if case.startswith('branched') else ['']):
        rows = read_rows(tmp / f'output{suffix}.csv')
        require([seq for seq, _ in rows] == list(range(60)), 'Incomplete crop output')
        values['tap' if suffix else 'delivery'] = [v for _, v in rows]
    return values


def replay(job, prefix, tmp, env, start, wait, finished):
    """Replay the recorded LiDAR groups through the cloud handoff only."""
    data = tmp / 'build/road'
    groups = json.loads((data / 'index.json').read_text())['groups']
    first = 133 if job['case'] == 'traffic' else 165
    groups = groups[first:first + job['frames']]
    stamps = [g[2][3] for g in groups]
    with (tmp / 'plan').open('w') as plan:
        for stamp, group in zip(stamps, groups):
            print(stamp, *(x for row in group for x in row[1:3]), file=plan)
    road.stage(tmp)
    native = job['middleware'] in NATIVE
    env["BENCH_ARM"] = "native" if job["middleware"] == "split" else job["middleware"]
    env.update(ROAD_EDGE='native' if native else 'paired', SYNC_SHORT_WAIT='1')
    start(['ros2', 'launch', tmp / 'road.launch.py'], env)
    producer, edge = road.edges(prefix, job['variant'])
    if job['variant'] == 'native':
        env['SOURCE_LOAN'] = '1'
    if job['middleware'] == PILOT and job['variant'] == 'B':
        env['AGNOCAST_RMW_HOST_VIEW'] = '1'
    start([edge, 'road_handoff', tmp], env)
    start([producer, 'road_lidar', tmp], env)
    wait(lambda: all((tmp / f'{role}-ready').exists() for role in ('edge', 'handoff')))
    # Allow the crop-to-synchronizer links to settle after endpoint discovery.
    time.sleep(2)
    shift = time.time_ns() + 200_000_000 - stamps[0]
    (tmp / 'offset').write_text(str(shift))
    (tmp / 'offset').rename(tmp / 'shift')
    output = tmp / 'edge-received.csv'
    wait(lambda: output.exists() and output.read_bytes().count(b'\n') >= len(groups))
    time.sleep(.3)
    road.check_loan(job, tmp / 'launch.log')
    sent, received = read_rows(tmp / 'edge-sent.csv'), read_rows(output)
    expected = [t + shift for t in stamps]
    for label, rows in [('source', sent), ('handoff', received)]:
        actual = [row[0] for row in rows]
        if actual != expected:
            order = {stamp: i for i, stamp in enumerate(expected)}
            raise ValueError(f'{label} expected {len(expected)} ordered groups, '
                             f'got {[order.get(stamp, "?") for stamp in actual]}')
    for tx, rx in zip(sent, received):
        require(tx[1] <= tx[2] < rx[1] < rx[2] <= rx[3], 'Invalid handoff timestamps')
    return {label: [rx[column] - tx[1] for tx, rx in zip(sent, received)]
            for label, column in [('view', 1), ('copy_complete', 2)]}


def counters():
    lines = Path('/proc/net/snmp').read_text().splitlines()
    keys, values = [line.split()[1:] for line in lines if line.startswith('Udp:')]
    udp = dict(zip(keys, values))
    errors = {key: int(udp[key]) for key in ('RcvbufErrors', 'SndbufErrors', 'InErrors')}
    # Linux accounts reaped child processes in the parent's counters.
    counts = dict(line.split(': ') for line in Path('/proc/self/io').read_text().splitlines())
    return errors | {k: int(counts[k]) for k in ('read_bytes', 'write_bytes')}


def check_shm_logs(tmp):
    # A provider failure can leave delivery working over a different path.
    for path in tmp.rglob('*.log'):
        if path.is_symlink():
            continue
        with path.open('rb') as stream:
            for line in stream:
                if b'Error creating lazy ShmProvider' in line or b'Unable to create POSIX shm segment' in line:
                    raise ValueError(f'Zenoh SHM initialization failed in {path.name}. Check memlock and /dev/shm.')


def launch(job, ws, hook, tmp, smoke):
    prefix, env = setup(ws, job, hook)
    env.update(ROS_LOG_DIR=str(tmp / 'ros'), ROS_HOME=str(tmp), TMPDIR=str(tmp))
    if job['layer'] != 'middleware':
        env['SYNC_CROP_COMPONENT_PREFIX'] = str(prefix / 'universe_crop_benchmark')
        if job['middleware'] not in NATIVE:
            env['SYNC_CIE_EXECUTABLE'] = 'sync_standalone_cie'
    if job['layer'] == 'replay':
        (tmp / 'build').mkdir()
        data = tmp / 'build/road'
        data.mkdir()
        for name in ('index.json', 'clouds.bin'):
            (data / name).symlink_to(tmp.parent / 'recording' / name)
    full = job['case'].startswith(('coarse-', 'fine-'))
    router = not full and env['RMW_IMPLEMENTATION'] == ZENOH and not job['case'].startswith(('crop', 'branched'))
    before = counters()
    with processes(tmp) as runners:
        if router:
            runners[0](['/opt/ros/lyrical/lib/rmw_zenoh_cpp/rmw_zenohd'], env)
            time.sleep(1)
        runner = {'middleware': payload, 'application': application, 'replay': road.full if full else replay}[job['layer']]
        values = runner(job, prefix, tmp, env, *runners)
    if job['middleware'] in (*NATIVE, PILOT):
        drained()
    if job['middleware'] == 'zenoh_shm':
        check_shm_logs(tmp)
    io = {k: v - before[k] for k, v in counters().items()}
    require(all(len(v) == job['frames'] and min(v) >= 0 for v in values.values()),
            'Incomplete or invalid samples')
    if not smoke:
        require(not any(io.values()), f'Physical I/O or UDP errors during launch {io}')
        (tmp / 'result.json').write_text(json.dumps(dict(job=job, status='accepted', io=io, ns=values)))


def execute(plan, ws, hook, output):
    smoke = output is None
    require(sp.check_output(['stat', '-f', '-c', '%T', '/dev/shm']).strip() == b'tmpfs',
            'Expected tmpfs at /dev/shm')
    if not smoke:
        require(len(Path('/proc/swaps').read_text().splitlines()) == 1, 'Disable swap for timing')
        require(not DRIVER.exists() or (DRIVER / 'refcnt').read_text().strip() == '0',
                'Do not run while the driver is busy')
        if any(job['middleware'] in (*NATIVE, PILOT) for job in plan['jobs']):
            require((DRIVER / 'srcversion').read_text().strip() == plan['expected_driver'],
                    'Expected the qualified Pilot 6 driver build')
        output.mkdir(parents=True)
        plan['host'] = dict(kernel=os.uname().release, machine=os.uname().machine,
                            driver=(DRIVER / 'srcversion').read_text().strip() if DRIVER.exists() else None)
        if any(job['middleware'] in (*NATIVE, PILOT) for job in plan['jobs']):
            plan['host']['hook_sha256'] = digest(hook)
        (output / 'plan.json').write_text(json.dumps(plan, indent=2))
        shutil.copyfile(ws / 'inputs.json', output / 'inputs.json')
    with tempfile.TemporaryDirectory(dir='/dev/shm') as root:
        root = Path(root)
        if plan['jobs'][0]['layer'] == 'replay':
            needed = 2400 if any(j['case'].startswith(('fine-', 'coarse-')) for j in plan['jobs']) else 1200
            require(shutil.disk_usage(root).free > needed * 1024**2,
                    f'Need at least {needed} MiB free in /dev/shm')
            recording = root / 'recording'
            recording.mkdir()
            for name in ('clouds.bin', 'index.json'):
                shutil.copyfile(ws / 'build/road' / name, recording / name)
            verify_road(recording)
        for job in plan['jobs']:
            tmp = root / job['id']
            tmp.mkdir()
            print(job['id'], job['middleware'], job['case'], job['variant'], flush=True)
            try:
                launch(job, ws, hook, tmp, smoke)
            except Exception:
                for log_file in sorted((tmp / "road").glob("*.log")):
                    print(log_file.name, log_file.read_text(errors="replace")[-700:], file=sys.stderr)
                if (tmp / 'launch.log').exists():
                    log = (tmp / 'launch.log').read_text(errors='replace')
                    print(log if len(log) <= 6000 else log[:2500] + '\n...\n' + log[-3500:], file=sys.stderr)
                raise
            finally:
                if not smoke:
                    shutil.copytree(tmp, output / tmp.name, ignore=shutil.ignore_patterns('build', 'bag', 'src', 'install', '*.pyc'),
                                    symlinks=True)
            print(job['frames'], 'frames verified', flush=True)
            shutil.rmtree(tmp)
