"""Summarize matched launches, retaining the pairing by round and payload."""
from collections import defaultdict
import csv
from pathlib import Path
from statistics import median
import sys

def write(dest, rows):
    with dest.open('w') as f:
        out=csv.DictWriter(f,fieldnames=list(rows[0]),lineterminator='\n')
        out.writeheader()
        out.writerows(rows)

def analyze(root):
    with (root/'launches.csv').open() as f:
        launches=list(csv.DictReader(f))
    with (root/'frames.csv').open() as f:
        frames=list(csv.DictReader(f))
    pairs=defaultdict(dict)
    for x in launches:
        pairs[x['case'],x['trial']][x['arm']]=x
    placed='pinned' in next(iter(pairs.values()))
    arms=['adaptive','control']
    if placed:
        arms.extend(['nativepin','pinned'])
    summary=[]
    for case in ['all']+sorted(set(k for k,n in pairs)):
        rows=[v for (k,n),v in pairs.items() if case in ('all',k)]
        for stat in ['median','p95']:
            def val(a):
                return [float(r[a][stat]) for r in rows]
            def diff(a,b):
                return [x-y for x,y in zip(val(a),val(b))]
            row=dict(case=case,stat=stat,n=len(rows))
            row.update({a:round(median(val(a)),3) for a in arms})
            row['gap']=round(median(diff('control','adaptive')),3)
            if placed:
                row['pin_gap']=round(median(diff('pinned','nativepin')),3)
                for name,pin,free in [('native','nativepin','adaptive'),('pilot','pinned','control'),('probe','lightpin','light')]:
                    d=diff(pin,free)
                    row[name+'_change']=round(median(d),3)
                    row[name+'_wins']=sum(x<0 for x in d)
                z=[p-q for p,q in zip(diff('pinned','nativepin'),diff('control','adaptive'))]
                row['gap_change']=round(median(z),3)
                row['narrower']=sum(x<0 for x in z)
            summary.append(row)
    write(root/'contrasts.csv',summary)
    stats=[]
    groups=defaultdict(list)
    for f in frames:
        for moved in ['all',f['moved']]:
            groups[f['arm'],f['owner'] or 'all',moved,f['slow']].append(f)
    for (arm,owner,moved,slow),rows in sorted(groups.items()):
        row=dict(arm=arm,owner=owner,moved=moved,slow=slow,n=len(rows))
        for key in ('delivery','before','dispatch','admit','queue','unwind','select','take','callback','wait_take_cpu','wait_take_residual','select_residual'):
            vals=[float(r[key]) for r in rows if r.get(key)]
            row[key]=round(median(vals),3) if vals else ''
        stats.append(row)
    write(root/'groups.csv',stats)

if __name__=='__main__':
    analyze(Path(sys.argv[1]))
