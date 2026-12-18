"""Summarize paired trials. Ordering split is descriptive, not a significance test."""
import csv
from collections import defaultdict
from pathlib import Path
import re
import numpy as np

p=Path(__file__).resolve().parent
def group(name):
    if name.startswith(('single','cie')):
        return 'composition-'+name.split('-')[-1]
    if name.startswith(('scalar','image','path','twist','imu')):
        return 'payload-'+name.split('-')[-1]
    if name.startswith(('straight','branched')):return 'crop'
    if name.startswith(('export','import')):return 'topic-bridge'
    if name in ('bridge','service'):return 'service'
    return 'sync-'+name.split('-')[-1]

grouped=defaultdict(list)
for row in csv.DictReader((p/'comparison.csv').open()):
    grouped[group(row['case'])].append([float(row[k]) for k in ('paired50','paired95','pass')])
with (p/'groups.csv').open('w') as f:
    w=csv.writer(f)
    w.writerow('group cases pass median50 median95 worst50 worst95'.split())
    for label,g in sorted(grouped.items()):
        a=np.array(g)
        w.writerow([label,len(g),int(sum(a[:,2])),*np.median(a[:,:2],axis=0).round(4),*a[:,:2].max(axis=0)])
def paired(table):
    for k,t in sorted(table.items()):
        yield k, {i:r['B']/r['A'] for i,r in t.items() if len(r)==2}
times=defaultdict(lambda:defaultdict(dict))
for row in csv.DictReader((p/'launch.csv').open()):
    times[row['case']][int(row['round'])][row['arm']]=np.array([float(row[k]) for k in ('median_us','p95_us')])
with (p/'order.csv').open('w') as f:
    w=csv.writer(f)
    w.writerow('case AB50 AB95 BA50 BA95 over105_50 over105_95'.split())
    for key,rs in paired(times):
        w.writerow([key,*[x for parity in [1,0] for x in np.median([v for i,v in rs.items() if i%2==parity],axis=0).round(4)],*(np.array(list(rs.values()))>1.05).sum(axis=0)])
cpu=defaultdict(lambda:defaultdict(dict))
for ok in sorted(p.glob('*-*-?.ok')):
    k,n,a=ok.stem.split('-')
    if n=='0' or k=='preflight':continue
    log=ok.with_suffix('.log').read_text(errors='replace')
    usage=re.findall(r'^child_cpu ([0-9.]+) ([0-9.]+)',log,re.M)
    if usage:cpu[k][n][a]=sum(map(float,usage[-1]))
with (p/'cpu.csv').open('w') as f:
    w=csv.writer(f)
    w.writerow('group pairs A_seconds B_seconds paired_ratio'.split())
    for k,rs in paired(cpu):
        w.writerow([k,len(rs),*[round(float(np.median([cpu[k][n][a] for n in rs])),4) for a in 'AB'],round(float(np.median(list(rs.values()))),4)])
