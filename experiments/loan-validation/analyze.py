"""Summarize two or more complete matrix runs by paired block."""
from pathlib import Path
from itertools import permutations
from statistics import median
import csv
import sys

rows = {}
for run in sys.argv[1:]:
    base = Path(run)
    assert (base / 'status').read_text().strip() == 'passed'
    for order in map(''.join, permutations('SDV')):
        for mode in order:
            samples = {}
            for row in csv.reader((base / 'logs' / f'{order}.{mode}').open()):
                if row and row[0] == 'result':
                    samples[row[1]] = list(map(int, row[2:]))
            assert len(samples) == 12
            rows.setdefault((base, order), {})[mode] = samples

print('case,metric,stock_ns,disabled_ns,enabled_ns,off_minus_stock_ns,on_minus_off_ns,on_off_ratio,positive_blocks,blocks')
for name in samples:
    for i, metric in enumerate(('publish50', 'publish95', 'total50', 'total95')):
        s,d,v = [[block[m][name][i] for block in rows.values()] for m in 'SDV']
        print(name,metric,*map(median,(s,d,v)),median(a-b for a,b in zip(d,s)),
              median(a-b for a,b in zip(v,d)),round(median(a/b for a,b in zip(v,d)),3),
              sum(a>b for a,b in zip(v,d)),len(v),sep=',')
