"""Summarize launch-level crop timings and verify the disjoint address audit."""
import csv
import json
from pathlib import Path
import re
import shutil
from statistics import median
import sys

from crop_direct import ARM, CASES, audit
from focused import pair, write, read

def guards(root):
    attempts=list(map(json.loads,(root/'attempts.jsonl').read_text().splitlines()))
    accepted={}
    for a in attempts:
        i=a['index']
        g=a['guard']
        assert i not in accepted and g['tmpfs'] and not any(g['udp'].values()),a
        if not a['passed']:
            print('Excluded',a['phase'],i)
            continue
        assert a['code']==g['exit']==0
        if not a['phase'].startswith('warmup'):
            assert g['read_bytes']==g['write_bytes']==0,a
        accepted[i]=a
    assert set(accepted)==set(range(1,165))
    return accepted


def trace(root,record):
    case,arm=record['case'],record['arm']
    i=record['index']
    log=(root/'excluded'/f'warmup-0-{i}'/'launch.log').read_text()
    assert audit(log,arm,case)==record['edges']
    for edge,values in record['edges'].items():
        yield dict(case=case,arm=arm,edge=edge,loans=values[0],deliveries=values[1],
                   views=values[2],same=values[3])


def stages(root, record):
    # Only the straight graph has a single reader per topic. Interval
    # boundaries are absolute realtime timestamps, shared across processes.
    if 'straight' not in record['case']:
        return
    log=(root/'excluded'/f"warmup-0-{record['index']}"/'launch.log').read_text()
    events={}
    for edge,op,t,begin,end in re.findall(r'EDGE ([io]) ([LPR]) (\d+) (\d+) (\d+)',log):
        events.setdefault(int(t),{})[edge+('r' if op=='R' else 's')]=(int(begin),int(end))
    assert len(events)==60
    samples={}
    for stamp,frame in sorted(events.items())[10:]:
        for edge in 'io':
            start,sent=frame[edge+'s']
            received,taken=frame[edge+'r']
            for name,value in [('publish',sent-start),('take',taken-received),
                               ('publish_to_take_end',taken-start)]:
                samples.setdefault(edge+'_'+name,[]).append(value/1000)
        samples.setdefault('filter_between_calls',[]).append((frame['os'][0]-frame['ir'][1])/1000)
    for stage,values in samples.items():
        n,x,y=pair(values)
        yield dict(arm=record['arm'],stage=stage,frames=n,p50_us=round(x,4),p95_us=round(y,4))


def rows(root,record):
    case,arm=record['case'],record['arm']
    folder=root/'accepted'/f"{record['index']}-{arm}"
    hashes=read(folder/'usage.json')['hashes']
    assert record['inputs'].items()<=hashes.items()
    assert record['sha'] in hashes.values()
    assert not any('libcrop_check' in k for k in hashes)
    assert 'EDGE ' not in (folder/'launch.log').read_text()
    r=read(folder/'result.json')
    expected={'delivery','-tap'} if 'branched' in case else {'delivery'}
    assert set(r['metrics'])==expected
    assert record['metrics']==r['metrics']
    for metric,summary in r['metrics'].items():
        suffix='' if metric=='delivery' else '-tap'
        with (folder/('output'+suffix+'.csv')).open() as f:
            rows=list(csv.reader(f))
        assert [int(x[0]) for x in rows]==list(range(60))
        delays=[int(x[1])/1000 for x in rows]
        assert all(abs(a-b)<1e-6 for a,b in zip(pair(delays[10:]),summary))
        for skip,label in [(0,'cold_inclusive'+suffix),(10,metric),(20,'after20'+suffix)]:
            n,x,y=pair(delays[skip:])
            yield dict(case=case,trial=record['trial'],arm=arm,
                       metric=label+'_us',
                       frames=n,p50=round(x,6),p95=round(y,6),first=delays[skip],cpu_s=r['cpu_s'])


def main(root, joined=False):
    assert joined or (root/'passed').exists()
    accepted=guards(root)
    records=list(map(json.loads,(root/'observed.jsonl').read_text().splitlines()))
    assert [r['index'] for r in records]==list(range(1,165))
    for r in records:
        a=accepted[r['index']]
        assert r['case']==a['job'][3] and a['phase'].startswith(r['phase'])
    edges=[v for r in records if 'edges' in r for v in trace(root,r)]
    measured=[x for x in records if x['phase']=='measure']
    assert len(edges)==20 and len(measured)==144
    assert {(r['case'],r['arm'],r['trial']) for r in measured}=={
        (case,arm,n) for case in CASES for arm in ARM for n in range(1,7)}
    # Preserve frame order so that the ten-frame cutoff can be audited.
    frames=[]
    for r in measured:
        folder=root/'accepted'/f"{r['index']}-{r['arm']}"
        with (folder/'output.csv').open() as stream:
            delays=[int(x[1]) for x in csv.reader(stream)]
        rates=re.findall(r'source_rate_hz=([\d.]+)',(folder/'launch.log').read_text())
        assert len(rates)==1 and abs(float(rates[0])/int(r['case'].split('-')[-1])-1)<.05
        frames.append(dict(case=r['case'],trial=r['trial'],arm=r['arm'],hz=rates[0],
                           **{f'frame_{i+1}_ns':v for i,v in enumerate(delays)}))
    results=[v for record in measured for v in rows(root,record)]
    dest=Path(__file__).resolve().parent/'adopted-results/crop'
    dest.mkdir(exist_ok=True)
    write(dest/'launches.csv',results)
    write(dest/'frames.csv',frames)
    write(dest/'identity.csv',edges)
    write(dest/'diagnostic.csv',[v for r in records if 'edges' in r for v in stages(root,r)])
    for name in ('attempts.jsonl','schedule.jsonl'):
        shutil.copy2(root/name,dest/name)
    inputs={}
    for r in measured:
        libs=read(root/'accepted'/f"{r['index']}-{r['arm']}"/'usage.json')['hashes']
        hashes={k:v for k,v in libs.items() if k.endswith(('/libuniverse_endpoint.so',
                '/libuniverse_crop.so','/libagnocast.so','/libagnocast_heaphook.so',
                '/librcl.so','/librclcpp.so'))}
        hashes.update(r['inputs'],runtime=r['sha'])
        assert inputs.setdefault(r['arm'],hashes)==hashes
    (dest/'inputs.json').write_text(json.dumps(inputs,indent=2)+'\n')
    for case in CASES:
        for arm in ARM:
            g=[r for r in results if (r['case'],r['arm'],r['metric'])==(case,arm,'delivery_us')]
            print(case,arm,*[round(median(x[k] for x in g),3) for k in ('p50','p95','cpu_s')])


def complete_rotations(original, resumed):
    """Use complete rounds before an interruption and repeat the entire partial round."""
    from tempfile import TemporaryDirectory
    assert (resumed/'passed').is_file()
    assert read(original/'provenance.json')['candidate_rmw']==read(resumed/'provenance.json')['candidate_rmw']
    def records(path):
        return list(map(json.loads,(path/'observed.jsonl').read_text().splitlines()))
    restart=min(r['index'] for r in records(resumed) if r['phase']=='measure')
    assert (restart-21)%(len(ARM)*len(CASES))==0
    def identity(path):
        return [row for r in records(path) if 'edges' in r for row in trace(path,r)]
    assert identity(original)==identity(resumed)
    dest=Path(__file__).resolve().parent/'adopted-results/crop'
    with TemporaryDirectory() as temp:
        joint=Path(temp)
        (joint/'excluded').symlink_to(original/'excluded')
        (joint/'accepted').mkdir()
        for name in ('attempts.jsonl','schedule.jsonl','observed.jsonl'):
            with (joint/name).open('w') as out:
                for path in (original,resumed):
                    for line in (path/name).read_text().splitlines():
                        item=json.loads(line)
                        i=item[0] if name=='schedule.jsonl' else item['index']
                        if (i<restart)==(path==original):
                            print(line,file=out)
        for r in records(joint):
            if r['phase']=='measure':
                base=original if r['index']<restart else resumed
                folder=base/'accepted'/f"{r['index']}-{r['arm']}"
                (joint/'accepted'/folder.name).symlink_to(folder)
        main(joint, joined=True)
    for label,base in [('original',original),('resumed',resumed)]:
        shutil.copy2(base/'attempts.jsonl',dest/(label+'-attempts.jsonl'))


if __name__=='__main__':
    roots=[Path(arg).resolve() for arg in sys.argv[1:]]
    if len(roots)==2:
        complete_rotations(*roots)
    else:
        main(*roots)
