"""Summarize Lane correction blocks separately from the frozen campaign."""
from pathlib import Path
import csv
import json
import statistics as st
import sys
from lane import ARMS, LIB, c


def write(path, rows):
    with path.open('w') as f:
        out=csv.DictWriter(f, list(rows[0]), lineterminator='\n')
        out.writeheader()
        out.writerows(rows)


def report(root, dest):
    assert __debug__ and (root/'passed').exists()
    dest.mkdir(exist_ok=True)
    attempts=[json.loads(line) for line in (root/'attempts.jsonl').read_text().splitlines()]
    accepted=[a for a in attempts if a['passed']]
    assert len(accepted)==56 and all(c.clean(a['guard']) for a in accepted)
    rows=[]
    checks=[]
    for path in sorted((root/'accepted').iterdir()):
        index,arm=path.name.split('-',1)
        assert (path/'passed').exists()
        if int(index)<=8:
            for f in sorted(path.glob('*.1.libs')):
                libs=[Path(x).name for x in f.read_text().splitlines() if '__rosidl_storage_cpp.so' in x]
                if f.name.startswith('lane'):
                    assert (LIB in libs)==(not arm.endswith('-old'))
                checks.append(dict(phase='repair' if int(index)>4 else 'audit',arm=arm,
                                   case=f.name[:-7],publisher_visitors=' '.join(libs)))
            continue
        n=(int(index)-21)//6+1
        for size in [128,512]:
            case=f'lane-{size}-50'
            frames=list(csv.DictReader((path/(case+'.csv')).open()))
            assert len(frames)==60 and all(x['same']=='1' for x in frames)
            for key in ('prepare','delivery','total'):
                for skip in (0,10):
                    data=[int(x[key])/1000 for x in frames[skip:]]
                    rows.append(dict(round=n,index=int(index),arm=arm,case=case,
                                     metric=key+('_steady' if skip else '')+'_us',
                                     first=data[0],median=st.median(data),
                                     p95=st.quantiles(data,n=100,method='inclusive')[94]))
    assert len(rows)==432 and len(checks)==40
    write(dest/'launches.csv',rows)
    write(dest/'libraries.csv',checks)
    summary=[]
    for case,metric in sorted(set((r['case'],r['metric']) for r in rows)):
        def series(arm,k):
            block={r['round']:r[k] for r in rows if (r['case'],r['metric'],r['arm'])==(case,metric,arm)}
            return [block[n] for n in range(1,7)]
        for arm in ARMS:
            row=dict(case=case,metric=metric,arm=arm,first=st.median(series(arm,'first')))
            for key in ['median','p95']:
                vals=series(arm,key)
                row[key]=round(st.median(vals),5)
                for control in ['coupled','adaptive']:
                    row[key+'_vs_'+control]=round(st.median(vals)/st.median(series(control,key)),5)
                row[key+'_wins_vs_old']=sum(a<b for a,b in zip(vals,series(arm+'-old',key))) if arm in ('route','events') else ''
            summary.append(row)
            if metric=='delivery_steady_us':
                print(*row.values())
    write(dest/'summary.csv',summary)


if __name__=='__main__':
    report(*[Path(p) for p in sys.argv[1:]])
