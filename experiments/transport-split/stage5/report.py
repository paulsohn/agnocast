"""Compare adjacent launches. Keep the per-launch summaries for review."""
from pathlib import Path
import csv, re, statistics
from collections import defaultdict
import numpy as np
root=Path(__file__).resolve().parent
pairs=defaultdict(lambda:defaultdict(dict))
rows=[]
def add(case,data,skip=10):
    assert len(data)>skip, (case,len(data))
    d=np.asarray(data[skip:])/1000.
    q=np.percentile(d,[50,95])
    pairs[case][n][a]=q
    rows.append([case,n,a,len(d),*q,d.max()])
for path in sorted(root.glob('*-*-?.ok')):
    kind,n,a=path.stem.split('-')
    if n=='0' or kind=='preflight':continue
    out=root.parent/a/'ws/out'
    log=path.with_suffix('.log').read_text(errors='replace')
    if kind=="micro":
        files=list((out/'sweep').glob(f'native-*-{n}.csv'))
        assert len(files)==15
        for f in files:
            data=list(csv.DictReader(f.open()))
            assert len(data)==60
            for field in ['delivery_ns','total_ns']:
                add(f.stem.rsplit('-',1)[0][7:]+'-'+field[:-3],[int(r[field]) for r in data])
    elif kind.startswith(('single','cie')):
        dest=out/f'{kind}-{n}'
        assert (dest/'passed').exists()
        for f in dest.glob('*/source.csv'):
            tx=list(csv.DictReader(f.open()))
            for reader in f.parent.glob('*.csv'):
                if reader==f: continue
                rx=list(csv.DictReader(reader.open()))
                for col in ['ready_ns','copy_ns']:
                    add('-'.join([kind,f.parent.name,reader.stem,col[:-3]]),
                        [int(y[col])-int(x['ready_ns']) for x,y in zip(tx,rx,strict=True)])
    elif kind.startswith(('straight','branched')):
        for suffix in (['','-tap'] if kind.startswith('branched') else ['']):
            v=[int(x[1]) for x in csv.reader((out/f'{kind}-{n}{suffix}.csv').open())]
            assert len(v)==60
            add(kind+suffix,v)
    elif kind.startswith(('export','import','service','bridge')):
        add(kind,[int(x) for x in re.findall(r'(?:delivery|rtt),\d+,(\d+)',log)],20)
    else:
        samples=re.findall(r'\bsample,(\d+),(\w+),(\d+)',log)
        for group in ['full','partial','all']:
            v=[int(x) for i,k,x in samples if (group=='all' or k==group) and int(i)>=2]
            if v:add(kind+'-'+group,v,0)
with (root/'launch.csv').open('w') as f:
    w=csv.writer(f)
    w.writerow('case round arm samples median_us p95_us max_us'.split())
    w.writerows(sorted(rows))
with (root/'comparison.csv').open('w') as f:
    w=csv.writer(f)
    w.writerow('case pairs A50_us B50_us A95_us B95_us paired50 paired95 wins50 wins95 pass'.split())
    for case,rounds in sorted(pairs.items()):
        matched=[(r['A'],r['B']) for r in rounds.values() if len(r)==2]
        if not matched:continue
        d=np.array(matched)
        ratios=d[:,1]/d[:,0]
        ratio=np.median(ratios,axis=0)
        w.writerow([case,len(d),*np.median(d,axis=0).T.flatten().round(3),*ratio.round(4),*(ratios<=1).sum(axis=0),int(max(ratio)<=1.05)])
