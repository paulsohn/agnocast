"""Analyze fanout in a Stage 5 run root. Pass the original raw roots after it."""
import csv
import json
import sys
from pathlib import Path

import numpy as np

root = Path(sys.argv[1]).resolve()
bench = root / 'bench'
orders = next(line for line in (bench/'matrix').read_text().splitlines()
              if line.startswith('orders=('))[8:-1].split()
isolated = '--cases fanout' in (bench/'work').read_text()
assert len(orders) == (16 if isolated else 8)
assert len(list(bench.glob('cie50-*.ok'))) == 4 * len(orders)
metrics = ['entry', 'access', 'ready', 'copy_only', 'complete']
hashes = {}
rows = []
skews = []


def read(base, arm, number, block=-1, reverse=False):
    path = base / arm / 'ws/out' / f'cie50-{number}' / 'fanout'
    if block >= 0:
        assert (path.parent / 'passed').exists()
        libs = json.loads((path / 'shared.json').read_text())
        loaded = {Path(k).name: v for k, v in libs.items()}
        assert ('libagnocast_client.so' in loaded) == (arm == 'B')
        assert 'libprobe.so' in loaded and 'libagnocast.so' in loaded
        assert hashes.setdefault(arm, loaded) == loaded

    def timestamps(name):
        with (path / (name + '.csv')).open() as f:
            data = list(csv.DictReader(f))
        assert [int(x['seq']) for x in data] == list(range(1, 61))
        keys = ['begin_ns', 'ready_ns'] + ([] if name == 'source' else ['copy_ns'])
        return np.array([[int(x[k]) for x in data[10:]] for k in keys])

    tx = timestamps('source')[1]
    readers = ['second', 'reader'] if reverse else ['reader', 'second']
    result, arrivals, finished = [], [], []
    for pos, name in enumerate(readers, 1):
        start, ready, end = timestamps(name)
        values = np.array([start-tx, ready-start, ready-tx, end-ready, end-tx]) / 1000.
        assert values.min() >= 0
        arrivals.append(values[0])
        finished.append(values[[2,4]])
        q = np.percentile(values, [50, 95], axis=1)
        result.append(q)
        rows.append([base.name, block, arm, number, pos, name, *q.flatten().round(5)])
    x, y = arrivals
    skews.append([base.name, block, arm, number, np.mean(y > x),
                  *[round(np.median(t), 5) for t in (np.minimum(x,y), np.maximum(x,y), abs(y-x))]])
    both = np.percentile(np.maximum(*finished), [50, 95], axis=1)
    skews[-1].extend(both.flatten().round(5))
    return result


for old in sys.argv[2:]:
    for arm in 'AB':
        for n in range(1, 9):
            read(Path(old).resolve(), arm, n)

blocks = []
for i, order in enumerate(orders):
    runs = [read(root, arm, 100+10*i+j, i, isolated and i%2) for j, arm in enumerate(order)]
    blocks.append([[runs[j] for j, label in enumerate(order) if label == arm] for arm in 'AB'])
data = np.array(blocks)


def save(name, columns, records):
    with (bench / name).open('w') as f:
        w = csv.writer(f, lineterminator='\n')
        w.writerow(columns)
        w.writerows(records)


save('runs.csv', 'root block arm run load_order name'.split() +
     [m+str(p) for p in [50, 95] for m in metrics], rows)
save('skew.csv', 'root block arm run later_fraction earliest latest gap ready50 complete50 ready95 complete95'.split(), skews)

# Resample whole blocks, retaining both registration orders in the isolated test.
rng = np.random.default_rng(19)
size = len(orders)
strata = 2 if isolated else 1
samples = rng.integers(size//strata, size=(20000, size))*strata + np.arange(size)%strata
summary = []
for pos in range(2):
    for j, percentile in enumerate((50, 95)):
        for k, metric in enumerate(metrics):
            a, b = data[:, :, :, pos, j, k].transpose(1, 0, 2)
            x, y = a.mean(axis=1), b.mean(axis=1)
            ratio = y/x
            ci = np.percentile(np.median(ratio[samples], axis=1), [2.5, 97.5])
            repeats = [t[:, 1]/t[:, 0] for t in (a, b)]
            values = [np.median(x), np.median(y), np.median(ratio), *ci,
                      np.median(ratio[::strata]), np.median(ratio[1::2]) if isolated else None,
                      sum(ratio>1.05)]
            values.extend(np.median(t) for t in repeats)
            values.extend(sum(np.maximum(t, 1/t)>1.05) for t in repeats)
            summary.append([pos+1, metric+str(percentile),
                            *[round(v, 4) if v is not None else '' for v in values]])
save('summary.csv', ('reader metric A_us B_us ratio lo95 hi95 normal reversed above105 '
                     'AA BB AA_outside BB_outside').split(), summary)
