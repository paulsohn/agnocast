"""Bind the archived concurrent road graph to a local isolated colcon workspace."""
import csv
import json
from pathlib import Path
import sys

from tools.matrix import NATIVE, PILOT, ZENOH
from tools.sources import HERE

SCRIPTS = HERE / 'runner/application/scripts'


def stage(directory):
    directory.mkdir(parents=True, exist_ok=True)
    for name in ('native.py', 'road.launch.py', 'source.py', 'drive.py', 'check.py'):
        text = (SCRIPTS / name).read_text()
        for old, new in (
            ('"/ws/install/agnocastlib/lib/libagnocast_heaphook.so"', 'os.environ["BENCH_HEAPHOOK"]'),
            ('"/ws/install/rmw_agnocast/lib/librmw_agnocast.so"', 'os.environ["BENCH_RMW_LIBRARY"]'),
            ('"/edge/bin/source"', 'os.environ["BENCH_SOURCE"]'),
            ('"/edge/bin/edge"', 'os.environ["BENCH_HANDOFF"]'),
        ):
            text = text.replace(old, new)
        # Root cgroup v2 can lack memory.peak. Leave this auxiliary value
        # absent instead of inventing a peak for the local run.
        text = text.replace('peak = int(Path("/sys/fs/cgroup/memory.peak").read_text())',
                            'peak_file = Path("/sys/fs/cgroup/memory.peak")\n'
                            '    peak = int(peak_file.read_text()) if peak_file.exists() else None')
        # Keep descendants in the supervised group even if the driver fails.
        text = text.replace('start_new_session=True', 'start_new_session=False')
        text = text.replace('os.killpg(p.pid, signal.SIGKILL)', 'p.kill()')
        (directory / name).write_text(text)


def edges(prefix, variant):
    handoff = prefix / 'road_edge/bin/edge'
    producer = handoff
    if variant == 'native':
        producer = prefix.parents[1] / 'producer/install/road_edge/bin/edge'
    return producer, handoff


def check_loan(job, log):
    if job['middleware'] == 'coupled':
        return  # Original source has no direct construction switch.
    expected = job['middleware'] == 'split' or (
        job['middleware'] == PILOT and job['variant'] in ('L', 'B'))
    if f'source_direct={int(expected)}' not in log.read_text(errors='replace'):
        raise ValueError(f'Unexpected source loan path in {log}')


def group_summary(out):
    """Identify missing and duplicate handoffs by input order, independent of timestamps."""
    if not all((out / f'edge-{name}.csv').exists() for name in ('sent', 'received')):
        return ''
    def stamps(name):
        with (out / f'edge-{name}.csv').open() as stream:
            return [row[0] for row in csv.reader(stream) if row]
    sent = stamps('sent')
    received = stamps('received')
    order = {stamp: i for i, stamp in enumerate(sent)}
    missing = [i for i, stamp in enumerate(sent) if stamp not in received]
    repeated = [i for i, stamp in enumerate(sent) if received.count(stamp) > 1]
    unknown = sum(stamp not in order for stamp in received)
    return (f' Handoff sent={len(sent)} received={len(received)} '
            f'missing={missing} repeated={repeated} unknown={unknown}')


def full(job, prefix, tmp, env, start, wait, finished):
    ws = prefix.parents[2]
    install = ws / 'downstream/install'
    if not (install / 'autoware_multi_object_tracker').is_dir():
        raise ValueError('Build the downstream overlay for full road replay')
    scripts = tmp / 'standalone/road'
    stage(scripts)
    for name in ('replay-clusters.py', 'replay-tracks.py', 'summarize-isolation.py'):
        (tmp / name).symlink_to(ws / 'aw' / name)
    (tmp / 'src').symlink_to(ws / 'aw')
    (tmp / 'install').symlink_to(install)
    for subdir in ('perception-replay', 'road'):
        base = tmp / 'build' / subdir
        base.mkdir(exist_ok=True)
        (base / 'install').symlink_to(install)

    stack = job['middleware']
    native = stack in NATIVE
    mode = 'native' if native else 'paired' if stack == PILOT else (
        'zenoh' if env['RMW_IMPLEMENTATION'] == ZENOH else 'cyclone')
    source, handoff = edges(prefix, job['variant'])
    env.update(ROAD_EDGE=mode, SYNC_SHORT_WAIT='1', ENABLE_AGNOCAST='0',
               BENCH_ARM='native' if stack == 'split' else stack,
               BENCH_SOURCE=str(source), BENCH_HANDOFF=str(handoff),
               TRACKER_PREFIX=str(install / 'autoware_multi_object_tracker'),
               LD_LIBRARY_PATH=str(install / 'universe_detection_replay/lib') + ':' + env['LD_LIBRARY_PATH'])
    if native:
        env.pop('LD_PRELOAD')
    if stack == PILOT:
        from ament_index_python.packages import get_package_prefix
        env['BENCH_RMW_LIBRARY'] = str(Path(get_package_prefix(PILOT)) / 'lib/librmw_agnocast.so')
    if job['variant'] != 'B':
        env['CPU_ONLY'] = '1'
    if job['variant'] == 'native':
        env['SOURCE_LOAN'] = '1'
    out = tmp / 'road'
    grid, startup = job['case'].split('-')
    env['STARTUP'] = startup
    count = str(job['frames'])
    for script, args in [('drive.py', [mode, out, count, grid]), ('check.py', [out, count])]:
        proc = start([sys.executable, scripts / script, *args], env)
        finished.add(proc)
        wait(lambda: proc.poll() is not None, 150)
        if proc.returncode:
            raise ValueError(f'{script} exited {proc.returncode}' + group_summary(out))
    check_loan(job, out / 'road_lidar.log')
    if int((out / 'physical_bytes').read_text()):
        raise ValueError('Physical reads by the LiDAR producer')
    with (out / 'edge-sent.csv').open() as stream:
        sent = [(row[0], int(row[1])) for row in csv.reader(stream)]
    frames = json.loads((out / 'result.json').read_text())['frames']
    return {label: [frames[stamp][column] - begin for stamp, begin in sent]
            for label, column in [('cloud', 0), ('cluster', 3), ('tracker', 5)]}
