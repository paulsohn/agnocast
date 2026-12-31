"""Recompute per-launch and median-of-launch statistics. Times in microseconds."""
from collections import defaultdict
import csv
import json
from pathlib import Path
from statistics import median, quantiles
import sys
from application import CASES, ARMS
from contrasts import write


def read(path):
    return json.loads(path.read_text())


def pair(samples):
    return [len(samples),median(samples),quantiles(samples,n=100,method='inclusive')[94]]


def stats(root):
    result=[]
    all_runs=[json.loads(x) for x in (root/'observed.jsonl').read_text().splitlines()]
    control=set()
    for record in all_runs:
        if record['phase']!='measure':
            continue
        case,arm,k,n=[record[t] for t in ('case','arm','index','trial')]
        assert bool(record['waits'])==(arm=='adaptive')
        if arm=='adaptive':
            assert any(int(s)>0 for _,_,s in record['waits'])
        folder=root/'accepted'/f'{k}-{arm}'
        metrics=record['metrics']
        if arm=='native':
            control.add(record['sha'])
        road=folder/'road'
        if road.exists():
            assert record['bags']
            with (road/'edge-sent.csv').open() as f:
                tx=[(t,int(a),int(b)) for t,a,b,_ in csv.reader(f)]
            with (road/'edge-received.csv').open() as f:
                rx={t:(int(a),int(b)) for t,a,b,_ in csv.reader(f)}
            frames=read(road/'result.json')['frames']
            assert len(tx)==len(rx)==len(frames)==(152 if case.endswith('traffic') else 120)
            metrics={}
            for segment,seq in [('all',tx),('matched',tx[-120:])]:
                for kind,value in [('prep',lambda t,a,b:b-a),('readable',lambda t,a,b:rx[t][0]-b),
                         ('readable_total',lambda t,a,b:rx[t][0]-a),
                         ('private',lambda t,a,b:rx[t][1]-b),('private_total',lambda t,a,b:rx[t][1]-a),
                         ('cloud',lambda t,a,b:frames[t][0]-a),('tracker',lambda t,a,b:frames[t][5]-a),
                         ('cluster',lambda t,a,b:frames[t][3]-a)]:
                    metrics[segment+'_'+kind]=pair([value(*r)/1000 for r in seq])
        for key,(count,p50,p95) in metrics.items():
            result.append(dict(case=case,trial=n,arm=arm,metric=key,count=count,
                               p50=round(p50,4),p95=round(p95,4),cpu_s=record['cpu']))
    assert len(control)==1,control
    assert len(result) and len(list((root/'accepted').iterdir()))==len(CASES)*len(ARMS)*3
    return result


def ratios(rows):
    grouped=defaultdict(dict)
    items=[]
    for r in rows:
        key=r['case'],r['metric'],r['arm']
        assert r['trial'] not in grouped[key]
        grouped[key][r['trial']]=r
    for (case,metric,arm),g in sorted(grouped.items()):
        base=grouped[case,metric,'adaptive']
        assert g.keys()==base.keys()
        item=dict(case=case,metric=metric,arm=arm,n=len(g))
        for stat in ('p50','p95'):
            x=median(v[stat] for v in g.values())
            b=median(v[stat] for v in base.values())
            item[stat]=round(x,4)
            item[stat+'_ratio']=round(x/b,4)
            item[stat+'_delta']=round(x-b,4)
            item[stat+'_misses']=sum(g[k][stat]>1.2*base[k][stat] for k in g)
        items.append(item)
    return items


if __name__=='__main__':
    mode=sys.argv[1]
    root=Path(sys.argv[2])
    assert (root/'passed').exists()
    assert mode=='application'
    rows=[r for r in stats(root) if not r['case'].startswith('crop-')]
    target=Path('focused-results')
    target.mkdir(exist_ok=True)
    write(target/(mode+'-runs.csv'),rows)
    write(target/(mode+'.csv'),ratios(rows))
