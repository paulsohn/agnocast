"""Repeat the complete campaign using the retained experimental overlays on Linux."""
import csv
import ctypes
import hashlib
import json
import mmap
import os
import re
from pathlib import Path
import shutil
import subprocess as sp
import sys
import tempfile
import time
from collections import defaultdict
from statistics import median

from tools.execute import CYCLONE_RX, check_receive_limit, check_shm_logs
from tools.io_guard import clean
from tools.residency import stage

HERE = Path(__file__).resolve().parents[1]
DRIVER = Path('/sys/module/agnocast')
FILES = {
    'clouds.bin': '18f9f65bbdcfbc017fc5b560d62c23d5dd5d57b21ac4d1483e307d4162ddaed4',
    'index.json': 'e9e02b482a4e27dd52770d47d1f1c6e40f62aaf28b364873a745a30de52cc3f3',
}
# The helper reads the two sets of retained binaries without rebuilding or editing them.
MANIFESTS = {
    'full6/suite/inputs.sha256': '4879444b49f55b5fb8053f8d8dca4d21960b6575e2230d9b5a8f0ba415abb10b',
    'resident6/inputs.sha256': 'bffd2be5b7bf9de2608a5c0e0e1e809cd5f278f51242cfc81aa480c61820dbe6',
}


def require(condition, detail):
    if not condition:
        raise ValueError(detail)


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def read(path):
    return json.loads(path.read_text())


def verify(lab):
    for name, sha in MANIFESTS.items():
        require(digest(lab / name) == sha, name)
        sp.run(['sha256sum', '--quiet', '-c', name], check=True, cwd=lab)
    road = Path((lab / 'resident6/suite/apps/road-prefix').read_text().strip()) / 'build/road'
    for name, sha in FILES.items():
        require(digest(road / name) == sha, name)
    return road


def check_resident(data):
    # With swap disabled these fully populated tmpfs pages cannot be paged out.
    require(shutil.disk_usage(data).free >= 3 * 2**30, 'Insufficient scratch space')
    require(len(Path('/proc/swaps').read_text().splitlines()) == 1, 'Disable swap')
    libc = ctypes.CDLL(None, use_errno=True)
    for name in FILES:
        file = data / name
        with file.open('rb') as src, mmap.mmap(src.fileno(), 0, access=mmap.ACCESS_COPY) as buf:
            ptr = ctypes.c_void_p(ctypes.addressof(ctypes.c_char.from_buffer(buf)))
            pages = (ctypes.c_ubyte * ((len(buf) + mmap.PAGESIZE - 1) // mmap.PAGESIZE))()
            require(libc.mincore(ptr, ctypes.c_size_t(len(buf)), pages) == 0
                    and all(p & 1 for p in pages), f'Input page missing in {file}')


def protect(script, data, monitor):
    """Wrap every archived entrypoint, preserving the original command and arguments."""
    lines = []
    count = 0
    for line in script.read_text().splitlines(keepends=True):
        if 'docker run ' in line:
            count += 1
            line = line.replace('docker run ', 'docker run -e P6_WARMUP --log-driver none --tmpfs /tmp:rw,exec,mode=1777,size=1g '
                                f'-v "{monitor}:/guard.py:ro" -e PYTHONDONTWRITEBYTECODE=1 ')
        if ':/road:ro"' in line:
            mounts = ' '.join(f'-v "{data}/{f}:/road/build/road/{f}:ro"' for f in FILES)
            line = line.replace(':/road:ro"', ':/road:ro" ' + mounts)
        line = re.sub(r'--entrypoint (python3|bash) ("[^"]+") ',
                      r'--entrypoint python3 \2 -B /guard.py \1 ', line)
        lines.append(line)
    text = ''.join(lines)
    require(count and text.count(' -B /guard.py ') == count, script)
    if script.name == 'container':
        require(all(f'/road/build/road/{f}:ro' in text for f in FILES), script)
    script.write_text(text)
    sp.run(['bash', '-n', script], check=True)


def link(source, target):
    target.symlink_to(source.resolve(strict=True))


def single_counterpart(row):
    """Mirror just the separate-process CIE view and loan cases, including metric keys."""
    if (row[0] == 'graph' and row[2] in ('p5', 'p6')
            and re.fullmatch(r'cloud-cie-(10|50)-(view|loan)', row[3])):
        return [*row[:3], row[3].replace('-cie-', '-single-'), *row[4:]]


def extend_plan(original):
    expanded = []
    for job in original:
        single = single_counterpart(job)
        # Alternate order within each pair across the six rounds.
        if single and job[1] % 2 == 0:
            expanded.append(single)
        expanded.append(job)
        if single and job[1] % 2:
            expanded.append(single)
    return expanded


def match_native_timeout(script):
    # The single-threaded 50 Hz source needs a short wait to service its ROS timer.
    # Apply it to both native executors at both rates, for source and reader alike.
    text = script.read_text()
    condition = "args.stack=='native' and args.executor=='single' and int(env['PERIOD'])==20"
    require(text.count(condition) == 1 and text.count('get_next_timeout_ms:=1') == 1, script)
    script.write_text(text.replace(condition, "args.stack == 'native'"))


def prepare(lab, root):
    road = verify(lab)
    sp.run([sys.executable, HERE / 'runner/restore.py', root], check=True)
    original = root / 'full6/suite'
    suite = root / 'resident6/suite'
    sp.run([sys.executable, '../plan.py'], check=True, cwd=original)
    jobs = read(original / 'measure.json')
    require(jobs == read(lab / 'full6/suite/measure.json') and len(jobs) == 1275, 'Plan drift')
    require({tuple(j) for j in jobs if j[3].startswith('road-')} ==
            set(map(tuple, read(suite / 'measure.json'))), 'Road coverage changed')
    jobs = extend_plan(jobs)
    require(len(jobs) == 1323, 'Missing executor pairs')
    (suite / 'measure.json').write_text(json.dumps(jobs, indent=1) + '\n')
    match_native_timeout(suite / 'graph/bench/compose.py')
    # Reuse the road replay's UDP instrumentation and receive buffer on all graphs.
    for name in ('data', 'probe', 'img', 'recording'):
        shutil.move(original / name, suite / name)
    source = lab / 'full6/suite'
    for name in ('env', 'image', 'img/env', 'img/image', 'pilot5', 'coupled', 'split', 'img/split'):
        link(source / name, suite / name)
    for stack in ('zenoh', 'zenoh_shm'):
        baseline = Path('payload') / ('0-' + stack)
        (suite / baseline).mkdir(parents=True)
        shutil.copyfile(source / baseline / 'received.csv', suite / baseline / 'received.csv')
    for name in ('graph', 'apps', 'motion'):
        folder = root / 'resident6-motion' if name == 'motion' else suite / name
        origin = lab / folder.relative_to(root)
        for file in ('rootfs', 'road-prefix', 'image'):
            link(origin / file, folder / file)
        require(Path((folder / 'road-prefix').read_text().strip()) / 'build/road' == road, name)
        if name == 'motion':
            # The motion fixture rotates libraries in place. Never modify an input overlay.
            for arm in ('native', 'p5'):
                shutil.copytree(origin / arm / 'ws/install', folder / arm / 'ws/install')
        else:
            for arm in (('old', 'new', 'native', 'coupled') if name == 'graph' else ('native',)):
                link(origin / arm, folder / arm)
    for name in ['base', 'full6-native', *('full6-' + v for v in 'UPLRVB'),
                 'design6-final', 'hx6', 'honor6-app', 'portable6-p5', 'design6-road',
                 'direct6-road', 'cold6-road']:
        link(lab / name, root / name)
    link(lab / 'focus6/motion.so', root / 'focus6/motion.so')
    link(lab / 'lock', root / 'lock')
    # Retain the archived dispatch function. Replace the old private file mapping
    # and retry loop, which checked reads only for the road publisher.
    dispatch = (root / 'resident6/run.py').read_text().split('import mmap,ctypes')[0]
    require('def run(' in dispatch and 'mlock' not in dispatch, 'Unexpected runner')
    (root / 'dispatch.py').write_text(dispatch + '\nrun(*json.loads(sys.argv[2]))\n')
    checker = root / 'resident6/check.py'
    observed_check = 'assert len(observed)==len(jobs)'
    require(checker.read_text().count(observed_check) == 1, checker)
    checker.write_text(checker.read_text().replace(observed_check, 'assert len(observed)==2127'))
    hashes = {str(p.relative_to(HERE)): digest(p)
              for p in (HERE / 'benchmark', HERE / 'tools/campaign.py', HERE / 'tools/io_guard.py',
                        HERE / 'tools/execute.py', HERE / 'tools/residency.py')}
    (root / 'provenance.json').write_text(json.dumps(dict(
        driver='EC5AE9753A89A370697274E', cyclone_receive=CYCLONE_RX,
        native_cloud_timeout_ms=1, plan_sha256=digest(suite / 'measure.json'),
        compose_sha256=digest(suite / 'graph/bench/compose.py'), inputs=MANIFESTS, replay=FILES, scripts=hashes,
        image=(suite / 'image').read_text().strip(),
        kernel=os.uname().release, revision=sp.check_output(
            ['git', '-C', HERE, 'rev-parse', 'HEAD'], text=True).strip()), indent=2))
    return jobs, road


def location(root, job):
    section, n, stack, case, variant, state = job
    suite = root / 'resident6/suite'
    if section == 'payload':
        return suite / 'payload' / f'{n}-{stack}'
    if section == 'record':
        return suite / 'recording/results' / f'{n}-{stack}'
    if section == 'image':
        return suite / 'img/payload' / f'{n}-{variant}'
    arm = 'p5' if stack in ('p6', 'previous') else stack
    if section == 'motion':
        code = dict(previous='x', p6='y', native='n')[stack]
        key = f"{n}-{code}-{int(variant == 'motion')}-{int(state == 'traffic')}"
        return root / 'resident6-motion/measure' / key / '0-road-fine' / arm
    return suite / section / 'measure' / f'{stack}-{variant}-{state}' / f'{n}-{case}' / arm


def configure_cyclone(script):
    """Keep archived discovery settings and match the graph runner's buffer minimum."""
    text = script.read_text()
    require(text.count('export CYCLONEDDS_URI=') == 1 and text.count('</General>') == 1, script)
    if 'SocketReceiveBufferSize' in text:
        require(text.count('SocketReceiveBufferSize') == 1 and CYCLONE_RX in text, script)
        return
    require('<Internal>' not in text, script)
    script.write_text(text.replace('</General>', '</General>' + CYCLONE_RX))
    sp.run(['bash', '-n', script], check=True)


def configure(root, data):
    suite = root / 'resident6/suite'
    for script in (suite / 'probe/inside', suite / 'img/probe/inside', suite / 'recording/inside',
                   suite / 'graph/bench/work', suite / 'apps/bench/work', root / 'resident6-motion/bench/work'):
        configure_cyclone(script)
    for script in (suite / 'data', suite / 'img/data', suite / 'graph/container',
                   suite / 'apps/container', root / 'resident6-motion/container'):
        protect(script, data, HERE / 'tools/io_guard.py')


def summarize(csv_path, dest, *, extended=False):
    groups = defaultdict(dict)
    expected = set()
    for part in ('nonroad', 'road'):
        with (HERE.parent / 'performance' / (part + '-launches.csv')).open() as f:
            for row in csv.reader(f):
                expected.add(tuple(row[:7]))
                if extended and (single := single_counterpart(row[:7])):
                    expected.add(tuple(single))
    with csv_path.open() as f:
        for row in csv.reader(f):
            expected.remove(tuple(row[:7]))
            if row[0] == 'section':
                continue
            section, run, stack, case, app, start, metric, count, first, mid, tail = row
            require(int(count) > 0, row)
            groups[section, case, start, stack, app, metric][run] = (
                float(mid), float(tail), float(first) if first else None)
    require(not expected, f'{len(expected)} missing metric rows')
    with dest.open('x') as f:
        writer = csv.writer(f, lineterminator='\n')
        writer.writerow('section case start stack variant metric rounds median p95 first_retained'.split())
        for key, runs in sorted(groups.items()):
            values = [round(median(col), 5) if None not in col else '' for col in zip(*runs.values())]
            writer.writerow([*key, len(runs), *values])


def preflight(jobs):
    # Warm executable pages and the recording without reusing a measured process.
    selected = []
    seen = set()
    for job in jobs:
        section, _, stack, case, variant, state = job
        key = (section, stack, case.split('-')[0])
        if section in ('apps', 'motion'):
            key += (variant,)
        if section == 'graph' and case.startswith('cloud-'):
            if stack in ('native', 'coupled', 'p5', 'p6'):
                key += (case,)
            else:
                key += (case.split('-')[1],)
        if section == 'graph' and case == 'sync-regions':
            key += ('crop',)
        if key not in seen:
            selected.append(job)
            seen.add(key)
    return selected


def attach_memory(root, data, road):
    for name, sha in FILES.items():
        shutil.copyfile(road / name, data / name)
        require(digest(data / name) == sha, name)
        (data / name).chmod(0o444)
    check_resident(data)
    suite = root / 'resident6/suite'
    roots = [suite / 'payload', suite / 'img/payload', suite / 'recording/results',
             suite / 'graph/measure', suite / 'apps/measure', root / 'resident6-motion/measure']
    for folder in roots:
        target = data / folder.relative_to(root)
        target.mkdir(parents=True)
        if folder.exists():
            shutil.copytree(folder, target, dirs_exist_ok=True)
            shutil.rmtree(folder)
        link(target, folder)


def attempt(root, data, job, number, phase):
    dest = location(root, job)
    require(not dest.exists(), f'Unexpected output reuse {dest}')
    check_resident(data)
    print(time.strftime('%FT%T'), phase, number, *job, flush=True)
    # Explicitly reset the inherited flag for every strict launch.
    warmup = phase.startswith('warmup')
    excluded = warmup or phase.startswith('qualify')
    env = dict(os.environ, P6_WARMUP='1' if warmup else '0')
    rc = sp.run([sys.executable, '-B', 'dispatch.py', 'measure', json.dumps(job)], cwd=root,
                env=env, timeout=240, stdout=sp.PIPE, stderr=sp.STDOUT)
    check_resident(data)
    report = read(dest / 'io.json') if (dest / 'io.json').is_file() else None
    ok = rc.returncode == 0 and report is not None and clean(report, warmup=warmup)
    if job[3].startswith('road-'):
        proof = dest / 'road/physical_bytes'
        source_reads = int(proof.read_text()) if proof.is_file() else -1
        if report is not None:
            report['source_reads'] = source_reads
        ok = ok and (source_reads == 0 or (warmup and source_reads > 0))
    if ok and job[2] == 'zenoh_shm':
        try:
            check_shm_logs(dest)
        except ValueError as error:
            report['provider_error'] = str(error)
            ok = False
    if job[2] == 'zenoh_shm' and job[0] in ('graph', 'apps'):
        plain = location(root, [*job[:2], 'zenoh', *job[3:]]) / 'loopback'
        if plain.exists():
            ok = ok and 0 < int((dest / 'loopback').read_text()) < .30 * int(plain.read_text())
    record = dict(index=number, phase=phase, job=job, guard=report, code=rc.returncode, passed=ok)
    with (root / 'attempts.jsonl').open('a') as stream:
        print(json.dumps(record), file=stream)
    if not ok or excluded:
        # A later launch must never see a cached result from preparation or failure.
        logs = root / 'excluded' / f'{phase}-{number}'
        logs.mkdir(parents=True)
        (logs / 'runner.log').write_bytes(rc.stdout)
        if dest.exists():
            shutil.copytree(dest, logs / 'output', ignore=shutil.ignore_patterns('*.mcap'))
            shutil.rmtree(dest)
        if dest.with_suffix('.log').exists():
            shutil.move(dest.with_suffix('.log'), logs / 'launch.log')
    if not ok:
        print('Excluded', record, flush=True)
    elif excluded:
        print(phase, 'physical reads', report['read_bytes'], flush=True)
    return ok


def warmup(root, data, selected):
    for i, job in enumerate(selected, 1):
        for phase in ('warmup', 'warmup-retry-first', 'warmup-retry-last'):
            if attempt(root, data, job, i, phase):
                break
        else:
            raise ValueError(f'Persistently failed warmup {job}')


def qualify(root, data, selected):
    for i, job in enumerate(selected, 1):
        for suffix in ('', '-repeat', '-final'):
            if suffix:
                require(attempt(root, data, job, i, 'warmup' + suffix), f'Rewarm failed {job}')
            if attempt(root, data, job, i, 'qualify' + suffix):
                break
        else:
            raise ValueError(f'Persistently failed qualification {job}')
    (root / 'qualified').touch(exist_ok=False)


def run_jobs(root, data, jobs):
    selected = preflight(jobs)
    warmup(root, data, selected)
    qualify(root, data, selected)
    measure(root, data, jobs)


def measure(root, data, jobs):
    pending = []
    for i, job in enumerate(jobs, 1):
        if not attempt(root, data, job, i, 'measure'):
            pending.append(i)
        require(len(pending) <= 80, 'Excessive rejected launches, inspect attempts.jsonl')
    # A matched default Zenoh run may follow its SHM counterpart.
    for i, job in enumerate(jobs, 1):
        if job[2] == 'zenoh_shm' and job[0] in ('graph', 'apps') and i not in pending:
            plain = location(root, [*job[:2], 'zenoh', *job[3:]]) / 'loopback'
            dest = location(root, job)
            if plain.exists() and not 0 < int((dest / 'loopback').read_text()) < .30 * int(plain.read_text()):
                pending.append(i)
                with (root / 'attempts.jsonl').open('a') as stream:
                    print(json.dumps(dict(index=i, phase='traffic', job=job, passed=False)), file=stream)
                logs = root / 'excluded' / f'traffic-{i}'
                logs.mkdir(parents=True)
                shutil.move(dest, logs / 'output')
                shutil.move(dest.with_suffix('.log'), logs / 'launch.log')
    for phase in ('retry', 'retry-final'):
        if not pending:
            break
        rejected = []
        for i in sorted(pending, key=lambda i: jobs[i-1][2] == 'zenoh_shm'):
            job = jobs[i-1]
            if not attempt(root, data, job, i, 'warmup-' + phase):
                rejected.append(i)
                continue
            if not attempt(root, data, job, i, phase):
                rejected.append(i)
        pending = rejected
    require(not pending, f'Unresolved launches {pending}')
    for job in jobs:
        require(clean(read(location(root, job) / 'io.json')), job)
    sp.run([sys.executable, '-B', 'resident6/check.py', 'measure'], cwd=root, check=True)
    results = root / 'resident6/suite/measure-launches.csv'
    summarize(results, root / 'summary.csv', extended=True)
    shutil.copyfile(results, root / 'launches.csv')


def main(args):
    lab = args.lab.resolve(strict=True)
    output = args.output.resolve()
    require(__debug__ and not os.environ.get('PYTHONOPTIMIZE'), 'Enable Python assertions')
    require(not set(str(output)) & set('":$`\\\n'), 'Use a simple output directory name')
    require(not output.exists(), 'Use a new output directory')
    if args.measure:
        require(os.environ.get('LD_PRELOAD') is None, 'Unset LD_PRELOAD')
        require((DRIVER / 'srcversion').read_text().strip() == 'EC5AE9753A89A370697274E', 'Driver drift')
        require((lab / 'soak6/overnight/passed').is_file(), 'Await the overnight pass marker')
        require((lab / 'soak6/exit-code').read_text().strip() == '0', 'Endurance did not pass')
        require((DRIVER / 'refcnt').read_text().strip() == '0', 'Driver busy')
        check_receive_limit()
        require(not (lab / 'STOP').exists(), 'STOP requested')
    jobs, road = prepare(lab, output)
    require(len({location(output, j) for j in jobs}) == len(jobs), 'Duplicate output')
    print(f'{len(jobs)} launches, {len(preflight(jobs))} configurations to warm and qualify', flush=True)
    if not args.measure:
        configure(output, output / 'dry-run')
        print('Offline validation only. No device or application was started.')
        return
    with tempfile.TemporaryDirectory(dir='/dev/shm', prefix='campaign-') as tmp:
        data = Path(tmp)
        require(sp.check_output(['stat', '-f', '-c', '%T', data]).strip() == b'tmpfs', data)
        require(shutil.disk_usage(data).free > 12 * 2**30, 'Insufficient tmpfs space')
        configure(output, data)
        attach_memory(output, data, road)
        (output / 'deadline').write_text(str(int(time.time() + 8 * 3600)))
        try:
            with stage(output, data):
                sp.run([sys.executable, 'focus6/guard.py', sys.executable, '-B', HERE / 'benchmark',
                        'campaign', '--lab', lab, '--output', output, '--worker', data],
                       check=True, cwd=output)
        finally:
            for folder in ('resident6', 'resident6-motion'):
                if (data / folder).exists():
                    shutil.copytree(data / folder, output / 'raw' / folder,
                                    ignore=shutil.ignore_patterns('*.mcap'))
    verify(lab)
    require((DRIVER / 'refcnt').read_text().strip() == '0', 'Driver still busy')
    (output / 'passed').touch(exist_ok=False)


def worker(args):
    root = args.output.resolve()
    require(Path.cwd() == root and (root / 'lock').samefile(args.lab / 'lock'), 'Campaign lock')
    require((args.lab / 'soak6/overnight/passed').exists(), 'Endurance pending')
    run_jobs(root, args.worker, read(root / 'resident6/suite/measure.json'))
