"""Build the current Pilot 6 tables from paired launches, without mixing runs."""
import argparse
import csv
import io
import json
from collections import defaultdict
from pathlib import Path
from statistics import median, quantiles

ROOT = Path(__file__).resolve().parent
ARCHIVE = ROOT / 'updated/history'
WAIT = ROOT.parent / 'benchmark/native_wait'
FOCUSED = WAIT / 'adopted-results'


def rows(path):
    with path.open() as stream:
        yield from csv.reader(stream)


def records(path):
    with path.open() as stream:
        yield from csv.DictReader(stream)


def require(ok, label):
    if not ok:
        raise ValueError(label)


def superseded(case):
    return case.startswith(('lane-', 'cloud-', 'imageView-'))


def verify_blocks(folder, count):
    attempts = [json.loads(x) for x in (folder / 'attempts.jsonl').read_text().splitlines()]
    require(len(attempts) == count, folder)
    for a in attempts:
        g = a['guard']
        require(a['passed'] and g['tmpfs'] and not any(g['udp'].values()) and
                g['read_bytes'] == g['write_bytes'] == g['exit'] == 0, a)


def focused():
    # A sample key includes the campaign, so a denominator cannot leak across runs.
    verify_blocks(FOCUSED / 'lane', 56)
    verify_blocks(FOCUSED / 'cloud', 192)
    verify_blocks(WAIT / 'results', 40)
    verify_blocks(FOCUSED / 'image', 48)
    for r in records(FOCUSED / 'image/launches.csv'):
        first = int(r['first_shared'])
        require(first in (0, 1) and int(r['shared']) == 59 + first, r)
        require(r['variant'] == 'view' or first == 1, r)
        yield ('image', r['case'], r['stack'], r['variant'], r['metric'],
               r['trial'], r['median'], r['p95'], r['first'])
    for r in records(FOCUSED / 'lane/launches.csv'):
        if r['arm'] in ('route', 'events', 'coupled', 'adaptive'):
            yield ('lane', r['case'], r['arm'], 'visitor' if r['arm'] in ('route','events')
                   else 'baseline', r['metric'], r['round'], r['median'], r['p95'], r['first'])
    for r in records(WAIT / 'results/rounds.csv'):
        if superseded(r['case']) or r['arm'] not in ('pilot6','adaptive'):
            continue
        stack = 'route' if r['arm'] == 'pilot6' else 'adaptive'
        yield ('waiting', r['case'], stack, 'baseline', 'delivery_steady_us',
               r['round'], r['median_us'], r['p95_us'], r['first_us'])
    for r in records(FOCUSED / 'cloud/completion.csv'):
        arm = r['arm']
        if arm not in ('loan','remote','native','adaptive','nremote','aremote'):
            continue
        stack = {'native':'coupled','nremote':'coupled','adaptive':'adaptive',
                 'aremote':'adaptive'}.get(arm, 'p6')
        layout = {'ipc':'one','fanout':'two','mixed':'mixed'}[r['layout']]
        placement = 'separate' if arm.endswith('remote') else 'container'
        case = f"cloud-{r['mode']}-{placement}-{layout}"
        for field in ('first_reader','ready','copy','end'):
            if field == 'first_reader' and layout == 'one':
                continue
            yield ('components', case, stack, 'reserved-view' if stack == 'p6' else 'baseline',
                   field + '_steady_us', r['trial'], r[field], r[field+'_p95'], r.get(field+'_first', ''))


def add_cpu(table):
    # Component launches report one CPU total across all three layouts.
    groups = defaultdict(dict)
    for r in records(FOCUSED / 'cloud/usage.csv'):
        arm = r['arm']
        if arm in ('ipc', 'record'):
            continue
        stack = {'native':'coupled', 'nremote':'coupled', 'adaptive':'adaptive',
                 'aremote':'adaptive', 'loan':'p6', 'remote':'p6'}[arm]
        placement = 'separate' if arm.endswith('remote') else 'container'
        case = f"cloud-{r['mode']}-{placement}-group"
        variant = 'reserved-view' if stack == 'p6' else 'baseline'
        groups['components', case, stack, variant][r['trial']] = float(r['cpu_s'])
    for r in records(FOCUSED / 'image/launches.csv'):
        if r['metric'] == 'delivery_us':
            groups['image', r['case'], r['stack'], r['variant']][r['trial']] = float(r['cpu_s'])
    for r in records(WAIT / 'results/rounds.csv'):
        if not superseded(r['case']) and r['arm'] in ('pilot6', 'adaptive'):
            stack = 'route' if r['arm'] == 'pilot6' else 'adaptive'
            groups['waiting', r['case'], stack, 'baseline'][r['round']] = float(r['cpu_s'])
    for (run, case, stack, variant), samples in sorted(groups.items()):
        n = {'components':4, 'image':6, 'waiting':8}[run]
        require(set(map(int, samples)) == set(range(1, n+1)), case)
        section = 'graph' if run == 'components' else 'payload'
        cpu = median(samples.values())
        table.append([section,case,'fresh',stack,variant,'cpu_s',n,cpu,cpu,'',run])


def check_attempts(path, count):
    accepted = set()
    for line in path.read_text().splitlines():
        a = json.loads(line)
        require(a['index'] not in accepted, a)
        if not a['passed']:
            continue
        accepted.add(a['index'])
        g = a['guard']
        require(g['tmpfs'] and not any(g['udp'].values()) and a['code'] == g['exit'] == 0, a)
        if not a['phase'].startswith('warmup'):
            require(g['read_bytes'] == g['write_bytes'] == 0, a)
    require(accepted == set(range(1, count+1)), path)


def applications(table, pairs):
    followup = WAIT / 'focused-results'
    check_attempts(followup / 'application-attempts.jsonl', 114)
    check_attempts(FOCUSED / 'crop/attempts.jsonl', 164)
    edges = list(records(FOCUSED / 'crop/identity.csv'))
    require(len(edges) == 20 and sum(r['arm'] == 'direct' for r in edges) == 5, 'crop audit')
    for edge in edges:
        if edge['arm'] == 'direct':
            require(edge['loans'] == '60' and edge['same'] == edge['views'] ==
                    ('120' if edge['edge'] == 'm' else '60'), edge)
    frames = {(r['case'],r['arm'],r['trial']):r for r in records(FOCUSED / 'crop/frames.csv')}
    require(len(frames) == 144, 'crop frame coverage')
    groups = defaultdict(dict)
    for run, file in [('crop', FOCUSED / 'crop/launches.csv'),
                      ('application', followup / 'application-runs.csv')]:
        for r in records(file):
            case, arm, metric = r['case'], r['arm'], r['metric']
            section = 'apps'
            start = 'traffic' if case.endswith('-traffic') else 'fresh'
            case = case.removesuffix('-traffic')
            if run == 'crop':
                if 'tap' not in metric:
                    f = frames[case,arm,r['trial']]
                    skip = {'cold_inclusive_us':0,'delivery_us':10,'after20_us':20}[metric]
                    times = [int(f[f'frame_{i}_ns'])/1000 for i in range(skip+1,61)]
                    require(int(r['frames']) == len(times) and float(r['first']) == times[0], r)
                    require(abs(float(r['p50']) - median(times)) < 1e-6 and
                            abs(float(r['p95']) - quantiles(times,n=100,method='inclusive')[94]) < 1e-6, r)
                if arm not in ('direct','native','adaptive'):
                    continue
            elif case.startswith('crop-'):
                continue
            elif case == 'sync-nominal':
                section = 'graph'
                metric += '_us'
            else:
                if not metric.startswith('matched_'):
                    continue
                if case == 'motion':
                    section, case = 'motion', 'road-fine'
                name = metric.removeprefix('matched_')
                metric = {'prep':'prepare','readable':'delivery','readable_total':'readable',
                          'private':'delivery_private','private_total':'private'}.get(name,name) + '_us'
                require(int(r['count']) == 120, r)
            stack = {'pilot':'p6','direct':'p6','adaptive':'adaptive-split','native':'native'}[arm]
            key = run, section, case, start, stack
            trial = int(r['trial'])
            samples = groups[key + (metric,)]
            require(trial not in samples, r)
            samples[trial] = float(r['p50']), float(r['p95']), float(r.get('first',0))
            cpu = float(r['cpu_s'])
            entry = (cpu, cpu, 0)
            require(groups[key + ('cpu_s',)].setdefault(trial,entry) == entry, r)
    # Four crop cases, one synchronizer and five replays, each with three stacks.
    require(len(groups) == 3 * (2*4 + 2*7 + 4 + 5*9), 'application coverage')
    values = {}
    for key, samples in sorted(groups.items()):
        run, section, case, start, stack, metric = key
        n = 6 if run == 'crop' else 3
        require(set(samples) == set(range(1,n+1)), key)
        x, y, first = (median(col) for col in zip(*samples.values()))
        variant = {'motion':'motion','graph':'baseline'}.get(section,'B' if stack == 'p6' else 'direct')
        table.append([section,case,start,stack,variant,metric,n,x,y,first or '',run])
        values[key] = x, y, variant, n
    for (run, section, case, start, stack, metric), (x,y,variant,n) in values.items():
        if stack != 'p6' or metric == 'cpu_s':
            continue
        for ref in ('native','adaptive-split'):
            u,v,control,nr = values[run,section,case,start,ref,metric]
            a,b = x/u,y/v
            misses = '+'.join(k for k,t in [('median',a),('p95',b)] if t > 1.2) or 'neither'
            pairs.append([section,case,start,stack,variant,metric,ref,case,control,
                          'same workload',n,nr,x,u,round(a,6),y,v,round(b,6),misses,run])


def build():
    summary = rows(ARCHIVE / 'summary.csv')
    ratios = rows(ARCHIVE / 'pilot6-native-latency.csv')
    table = [next(summary) + ['campaign']]
    pairs = [next(ratios) + ['campaign']]
    for source, dest in ((summary, table), (ratios, pairs)):
        for row in source:
            if row[1].startswith('crop-') and row[3] == 'p6' and row[4] in ('baseline', 'B'):
                continue
            if not superseded(row[1]) and row[3] not in ('oldroute','oldevents','p5','previous'):
                dest.append(row + ['full'])

    blocks = defaultdict(dict)
    for run, case, stack, variant, metric, trial, x, y, first in focused():
        key = run, case, stack, variant, metric
        require(trial not in blocks[key], key)
        blocks[key][trial] = (float(x), float(y), float(first) if first else 0)
    data = {}
    for key, samples in sorted(blocks.items()):
        run, case, stack, variant, metric = key
        n = {'waiting':8, 'lane':6, 'components':4, 'image':6}[run]
        require(set(map(int, samples)) == set(range(1, n+1)), key)
        x, y, first = (median(col) for col in zip(*samples.values()))
        data[key] = n, x, y
        section = 'graph' if run == 'components' else 'payload'
        table.append([section,case,'fresh',stack,variant,metric,n,x,y,first if run != 'components' else '',run])
    for key, (n,x,y) in data.items():
        run, case, stack, variant, metric = key
        if stack not in ('route','events','p6'):
            continue
        section = 'graph' if run == 'components' else 'payload'
        for ref in (('adaptive',) if run == 'waiting' else ('coupled','adaptive')):
            control = case.replace('imageView-', 'image-')
            nr, u, v = data[run,control,ref,'baseline',metric]
            a, b = x/u, y/v
            misses = '+'.join(k for k,t in [('median',a),('p95',b)] if t > 1.2) or 'neither'
            pairs.append([section,case,'fresh',stack,variant,metric,ref,control,'baseline',
                          'same workload',n,nr,x,u,round(a,6),y,v,round(b,6),misses,run])
    add_cpu(table)
    applications(table, pairs)
    require(len(blocks) == 48 - 2 + 26 + 216 + 48 + 72, 'incomplete focused matrix')
    return {ROOT/'combined.csv':table, ROOT/'updated/pilot6-native-latency.csv':pairs}


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--write', action='store_true')
    args = parser.parse_args()
    for path, table in build().items():
        buf = io.StringIO()
        csv.writer(buf, lineterminator='\n').writerows(table)
        if args.write:
            path.write_text(buf.getvalue())
        require(path.read_text() == buf.getvalue(), path)
        print(f'Verified {len(table)-1} rows in {path.name}')
