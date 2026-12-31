"""Keep distributions per launch, then give each complete round equal weight."""
import csv
from collections import defaultdict
import json
import math
from statistics import median
import sys


def percentile(values, p):
    ordered = sorted(values)
    i = (len(ordered) - 1) * p
    lo = int(i)
    return ordered[lo] + (i - lo) * (ordered[math.ceil(i)] - ordered[lo])


def local(folder):
    plan = json.loads((folder / 'plan.json').read_text())
    buckets = defaultdict(list)
    if not plan['jobs'] or len({job['id'] for job in plan['jobs']}) != len(plan['jobs']):
        raise ValueError('Empty or duplicate job list')
    for job in plan['jobs']:
        file = folder / job['id'] / 'result.json'
        if not file.exists():
            raise ValueError(f'Incomplete comparison. Missing {file}')
        record = json.loads(file.read_text())
        if (record['job'] != job or record['status'] != 'accepted' or not record['ns']
                or not {'read_bytes', 'write_bytes'} <= record['io'].keys() or any(record['io'].values())):
            raise ValueError(f'Invalid launch. Inspect {file}')
        for metric, samples in record['ns'].items():
            if len(samples) != job['frames'] or any(v < 0 for v in samples):
                raise ValueError(f'Invalid samples in {file}')
            for window, skip in [('all', 0), ('warm', job['skip'])]:
                data = samples[skip:]
                key = (job['case'], metric, window, job['middleware'], job['variant'])
                buckets[key].append((samples[0], median(data), percentile(data, .95)))
    for key, rows in sorted(buckets.items()):
        if len(rows) != plan['rounds']:
            raise ValueError(f'Incomplete rounds for {key}')
        yield (*key, len(rows), *(median(col) / 1000 for col in zip(*rows)))


def report(folder, published):
    writer = csv.writer(sys.stdout, lineterminator='\n')
    if folder is None:
        with published.open() as stream:
            data = list(csv.reader(stream))
        writer.writerows(data)
        return
    rows = list(local(folder))
    writer.writerow(['case', 'metric', 'window', 'middleware', 'variant', 'rounds',
                     'first_us', 'median_us', 'p95_us', 'median_vs_coupled', 'p95_vs_coupled'])
    baseline = {row[:3]: row[-2:] for row in rows if row[3] == 'coupled'}
    for row in rows:
        ref = baseline.get(row[:3])
        ratios = [round(x / y, 4) if y else '' for x, y in zip(row[-2:], ref)] if ref else ['', '']
        writer.writerow([*row[:-3], *(round(v, 4) for v in row[-3:]), *ratios])
