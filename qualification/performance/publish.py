"""Build the current Pilot 6 tables from paired launches, without mixing runs."""
import argparse
import csv
import io
import json
from collections import defaultdict
from pathlib import Path
from statistics import median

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
    return case.startswith(('lane-', 'cloud-'))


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
    for r in records(FOCUSED / 'lane/launches.csv'):
        if r['arm'] in ('route', 'events', 'coupled', 'adaptive'):
            yield ('lane', r['case'], r['arm'], 'visitor' if r['arm'] in ('route','events')
                   else 'baseline', r['metric'], r['round'], r['median'], r['p95'], r['first'])
    for r in records(WAIT / 'results/rounds.csv'):
        if r['case'].startswith('lane-') or r['arm'] not in ('pilot6','adaptive'):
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
        for field in ('ready','copy','end'):
            yield ('components', case, stack, 'reserved-view' if stack == 'p6' else 'baseline',
                   field + '_steady_us', r['trial'], r[field], r[field+'_p95'], r[field+'_first'])


def build():
    summary = rows(ARCHIVE / 'summary.csv')
    ratios = rows(ARCHIVE / 'pilot6-native-latency.csv')
    table = [next(summary) + ['campaign']]
    pairs = [next(ratios) + ['campaign']]
    for source, dest in ((summary, table), (ratios, pairs)):
        for row in source:
            if not superseded(row[1]) and row[3] not in ('oldroute','oldevents','p5','previous'):
                dest.append(row + ['full'])

    blocks = defaultdict(dict)
    for run, case, stack, variant, metric, trial, x, y, first in focused():
        key = run, case, stack, variant, metric
        require(trial not in blocks[key], key)
        blocks[key][trial] = tuple(map(float, (x, y, first)))
    data = {}
    for key, samples in sorted(blocks.items()):
        run, case, stack, variant, metric = key
        n = {'waiting':8, 'lane':6, 'components':4}[run]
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
    require(len(blocks) == 48 + 26 + 216, 'incomplete focused matrix')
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
