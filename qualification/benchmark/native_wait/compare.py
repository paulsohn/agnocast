"""Compare receiver waiting policies using the retained Pilot 6 payload fixture."""
import argparse
import csv
import fcntl
import json
import os
from pathlib import Path
import re
import shutil
import statistics as stats
import sys
import tempfile
import time

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from tools import campaign as c

ARMS = ('default', 'fixed', 'adaptive', 'pilot6')
REFERENCE = HERE.parents[1] / 'performance/updated'
NATIVE = Path('agnocastlib/lib/libagnocast.so')
ROUNDS = 8


def reference():
    ref=c.read(REFERENCE/'provenance.json')
    # The disclosure helper adds two offline checks to "benchmark check".
    assert ref['scripts']['benchmark']=='756a6a19222983a8c999151bd7f8024d0ee0fd4f9cfea5247a2ff048405df62f'
    ref['scripts']['benchmark']='f4c34dcfe5cf4dc4ded269d528cfc14a6c9fc84df55702c3443b93f4a08d82ae'
    # The public runner now supports reserved-view and direct crop endpoints. Retained jobs use suite/data.
    assert ref['scripts']['tools/execute.py']=='667b8d72f7ed2fba0dea6e01fa4804a4756511331fbd55b46be4a9d47dfa7acb'
    ref['scripts']['tools/execute.py']='0e302ef0672d66727a65106583a6fb5cba92b9e4c64d7122c4fb482d08f318ce'
    return ref


def schedule():
    # Each arm occupies each position twice, with every ordered neighbour twice.
    for n in range(ROUNDS):
        for i in (0, 1, 3, 2):
            yield n + 1, ARMS[(i + n) % 4]


def policy_counts(log, arm):
    observations = re.findall(r'wait-policy (\w+) (\d+) (\d+) (\d+)', log)
    c.require(len(observations) == 1, observations)
    name, timeout, arrivals, short = observations[0]
    c.require((name, timeout, arrivals) == (arm, '50', '60'), observations)
    c.require((int(short) == 0) == (arm == 'default'), observations)
    return int(short)


def adapt(suite):
    """Only change generated copies. The publisher inherits no wait selection."""
    script = suite / 'data'
    script.write_text(script.read_text().replace('docker run ', 'docker run -e WAIT_ARM '))
    probe = suite / 'probe/measure.py'
    text = probe.read_text()
    before = 'children.append(sp.Popen(args, env=child_env,'
    after = '''receiver = dict(child_env, BENCH_RECEIVER_WAIT=os.environ["WAIT_ARM"]) if native and stage == 1 else child_env
                children.append(sp.Popen(args, env=receiver,'''
    cpu = 'after.ru_stime-before.ru_stime]'
    c.require(text.count(before) == text.count(cpu) == 1, 'Changed fixture')
    probe.write_text(text.replace(before, after).replace(cpu, '''after.ru_stime-before.ru_stime,
                after.ru_nvcsw-before.ru_nvcsw, after.ru_nivcsw-before.ru_nivcsw]'''))
    compile(probe.read_text(), str(probe), 'exec')


def samples(dest, arm):
    c.require((dest / 'passed').exists(), dest)
    with (dest / 'cpu.csv').open() as f:
        rows = list(csv.reader(f))
    with (REFERENCE / 'history/summary.csv').open() as f:
        names = {r['case'] for r in csv.DictReader(f) if r['section'] == 'payload'
                 and r['stack'] == ('route' if arm == 'pilot6' else 'coupled')}
    c.require(len(rows) == len(names) and {r[0] for r in rows} == names, dest)
    result = {}
    for case, user, system, voluntary, involuntary in rows:
        short = ''
        if arm != 'pilot6':
            short = policy_counts((dest / (case + '.log')).read_text(), arm)
        with (dest / (case + '.csv')).open() as f:
            frames = list(csv.DictReader(f))
        c.require(len(frames) == 60, case)
        values = [float(frames[0]['delivery']) / 1000]
        for metric in ('delivery', 'total'):
            steady = [int(r[metric]) / 1000 for r in frames[10:]]
            values.extend([stats.median(steady), stats.quantiles(steady, n=100, method='inclusive')[94]])
        result[case] = [*values, float(user) + float(system), int(voluntary), int(involuntary), short]
    return result


METRICS = ['first_us', 'median_us', 'p95_us', 'total_median_us', 'total_p95_us',
           'cpu_s', 'voluntary', 'involuntary', 'short_waits']


def report(root):
    results = {}
    for n, arm in schedule():
        dest = root / 'accepted' / f'{n}-{arm}'
        c.require(c.clean(c.read(dest / 'io.json')), dest)
        results[n, arm] = samples(dest, arm)
    with (root / 'rounds.csv').open('w') as f:
        writer = csv.writer(f)
        writer.writerow(['round', 'arm', 'case', *METRICS])
        for (n, arm), cases in results.items():
            for case, values in cases.items():
                writer.writerow([n, arm, case, *values])
    with (root / 'comparison.csv').open('w') as f:
        writer = csv.writer(f)
        writer.writerow(['case', 'arm', 'native_case', *METRICS, 'pilot_over_arm_median',
                         'pilot_over_arm_p95', 'pilot_faster_median_rounds', 'pilot_faster_p95_rounds'])
        for case in sorted(results[1, 'pilot6']):
            control = case.replace('imageView', 'image')
            def rounds(a):
                return [results[i, a][case if a == 'pilot6' else control] for i in range(1, ROUNDS+1)]
            def aggregate(rows):
                return [stats.median(col) if col[0] != '' else '' for col in zip(*rows)]
            pilot = aggregate(rounds('pilot6'))
            for arm in ARMS:
                values = aggregate(rounds(arm))
                ratios = [] if arm == 'pilot6' else [
                    *(pilot[k] / values[k] for k in (1, 2)),
                    *(sum(a[k] < b[k] for a, b in zip(rounds('pilot6'), rounds(arm))) for k in (1, 2))]
                writer.writerow([case, arm, control, *values, *ratios])


def trials(root, data, sequence):
    for retry in range(3):
        deferred = []
        for n, arm, mode in sequence:
            stack = 'route' if arm == 'pilot6' else 'coupled'
            job = ['payload', 1 + n * 4 + ARMS.index(arm), stack, 'matrix', 'baseline', 'fresh']
            os.environ['WAIT_ARM'] = arm
            print(f'Round {n} {arm} {mode} retry={retry}', flush=True)
            index = job[1]
            if not c.attempt(root, data, job, index, f'{mode}-{retry}'):
                deferred.append((n, arm, mode))
                continue
            if mode == 'measure':
                dest = c.location(root, job)
                samples(dest, arm)
                shutil.copytree(dest, root / 'accepted' / f'{n}-{arm}')
                shutil.rmtree(dest)
            else:
                samples(root / 'excluded' / f'{mode}-{retry}-{index}/output', arm)
        sequence = deferred
        if not deferred:
            return
    raise RuntimeError(f'Incomplete measurements: {deferred}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('lab', type=Path)
    parser.add_argument('build', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--measure', action='store_true')
    args = parser.parse_args()
    lab, build, root = [p.resolve() for p in (args.lab, args.build, args.output)]
    identity = reference()
    candidate = lab / 'matched-dispatch/qualified-ws/install' / c.RMW
    native = build / 'build/agnocastlib/libagnocast.so'
    c.require(c.digest(native) == (build / 'native.sha256').read_text().split()[0], native)
    c.require(c.digest(HERE / 'receiver.patch') == (build / 'patch.sha256').read_text().strip(), 'Patch drift')
    c.require(c.digest(candidate) == identity['candidate_rmw']['candidate'], candidate)
    if not __debug__ or os.getenv('PYTHONOPTIMIZE'):
        raise RuntimeError('Enable Python assertions')
    lock = (lab / 'lock').open()
    if args.measure:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        c.require(not (lab / 'STOP').exists() and not os.environ.get('LD_PRELOAD'), 'Host unavailable')
        c.require((c.DRIVER / 'refcnt').read_text().strip() == '0', 'Driver busy')
    _, road = c.prepare(lab, root, candidate)
    suite = root / 'resident6/suite'
    proof = c.read(root / 'provenance.json')
    for key in identity.keys() - {'revision'}:
        c.require(identity[key] == proof[key], key)
    (root / 'experiment.json').write_text(json.dumps(dict(
        schedule=list(schedule()), native=c.digest(native), original=c.digest(suite / 'coupled/ws/install' / NATIVE),
        patch=c.digest(HERE / 'receiver.patch'), runner=c.digest(Path(__file__))), indent=2))
    adapt(suite)
    if not args.measure:
        c.configure(root, root / 'dry-run')
        print('Offline staging OK. No workloads launched.')
        return
    with tempfile.TemporaryDirectory(dir='/dev/shm') as tmp:
        data = Path(tmp)
        c.require(shutil.disk_usage(data).free > 12 * 2**30, 'Insufficient tmpfs')
        c.configure(root, data)
        c.attach_memory(root, data, road)
        (root / 'deadline').write_text(str(int(time.time() + 3600)))
        with c.stage(root, data):
            target = suite / 'coupled/ws/install' / NATIVE
            c.require(target.resolve().is_relative_to(data) and not target.is_symlink(), target)
            target.unlink()  # Snapshot can deduplicate equal files with hard links.
            shutil.copy2(native, target)
            c.require(c.digest(target) == c.digest(native), target)
            c.require(c.digest(suite / 'split/ws/install' / c.RMW) == c.digest(candidate), candidate)
            for mode in ('warmup', 'qualify'):
                trials(root, data, [(0, arm, mode) for arm in ARMS])
            trials(root, data, [(n, arm, 'measure') for n, arm in schedule()])
    c.verify(lab)
    c.require((c.DRIVER / 'refcnt').read_text().strip() == '0', 'Driver busy')
    report(root)
    (root / 'passed').touch(exist_ok=False)


if __name__ == '__main__':
    main()
