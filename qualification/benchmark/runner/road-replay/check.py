"""Validate the matrix and keep per-launch estimates, including cold frames."""
import csv, json, sys, hashlib
from collections import Counter
from pathlib import Path as P
from statistics import median,quantiles

if not __debug__:raise RuntimeError("Python assertions must be enabled")
mode=sys.argv[1]
smoke=mode=='smoke'
s=P('road-replay/suite')
def load(f):
    return json.loads(f.read_text())
def table(f):
    with f.open() as h:return list(csv.reader(h))
def digest(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()
def save(name,rows):
    with (s/(mode+'-'+name+'.csv')).open('w') as f:
        csv.writer(f,lineterminator='\n').writerows(rows)
jobs=load(s/(mode+'.json'))
assert not (s/(mode+'.failed')).exists()
observed=set()
traffic={}
paths=[['variant','edge','ordinary','loan','hint','move','copy','view','materialize']]
metrics=[['section','round','stack','case','app','start','metric','n','first','median','p95']]
def metric(name,values):
    assert values and min(values)>=0
    metrics.append([*job,name,len(values),values[0],median(values),
                    quantiles(values,n=100,method='inclusive')[94] if len(values)>1 else values[0]])
def check_paths(d,v):
    counts=Counter()
    for f in d.glob('audit-*'):
        for line in f.read_text().splitlines():
            r=line.split('\t')
            if len(r)==6 and r[5]=='sensor_msgs/msg/PointCloud2':counts[r[4],r[1]]+=1
    if c.startswith('crop'):
        for topic in ('/input','/output'):
            row=[counts[topic,e] for e in paths[0][2:]]
            paths.append([v+'-crop',topic,*row])
            ordinary,loans,hints,moves,copies,views,cpu=row
            view=topic=='/input' and v in 'VB'
            loan=topic=='/output' and v in 'LRVB'
            assert (ordinary,loans)==(60*(not loan),60*loan),(v,topic,row)
            assert (views,cpu)==(60*view,60*(not view)),(v,topic,row)
            if loan and v in 'RB':assert hints==moves==60,(v,topic,row)
        return
    for topic in [f'/{q}/{i}' for q in ('raw','sync') for i in ('left','right','top')]+['/output']:
        ipc=v.endswith('-ipc')
        loan=v[0] in 'LRVB' and (not ipc or topic.startswith('/raw/'))
        size=0 if ipc and topic.startswith('/sync/') else (152 if t=='traffic' else 20)
        view=v[0] in 'VB'
        row=[counts[topic,e] for e in paths[0][2:]]
        paths.append([v+"-"+t,topic,*row])
        ordinary,loans,hints,moves,copies,views,cpu=row
        assert (ordinary,loans)==(size*(not loan),size*loan),(v,topic,row)
        assert (views,cpu)==(size*view,size*(not view)),(v,topic,row)
        if loan and v[0] in 'RB':assert hints==moves==size,(v,topic,row)
        if v[0] in 'UPL':assert hints==0,(v,topic,row)

for job in jobs:
    b,n,a,c,v,t=job
    if len(sys.argv)>2 and b not in sys.argv[2:]:continue
    arm='p5' if a in ('p6','previous') else a
    if b=='image':
        d=s/'img/payload'/f'{0 if smoke else n}-{v}'
        assert (d/'passed').exists()
        for app in v:
            for rate in [10,50]:
                case=f'image{app}-4194304-{rate}'
                job=[b,n,a,case,app,t]
                observed.add(tuple(job))
                header,*rows=table(d/(case+'.csv'))
                assert len(rows)==(12 if smoke else 60)
                if app=='B':assert all(row[-1]=='1' for row in rows),case
                for name in ('prepare','delivery','total'):
                    values=[int(r[header.index(name)])/1000 for r in rows]
                    metric(name+'_us',values)
                    if not smoke:metric(name+'_steady_us',values[10:])
        continue
    if b in ('record','payload'):
        d=s/('payload' if b=='payload' else 'recording/results')/f'{0 if smoke else n}-{a}'
        assert (d/'passed').exists(),d
        if b=='payload':
            cpu={r[0]:float(r[1])+float(r[2]) for r in table(d/'cpu.csv') if 'Fault' not in r[0]}
            cases=list(cpu)
            assert len(set(cases))==(16 if a.endswith(('route','events')) else 14)
            for case in cases:
                observed.add((b,n,a,case))
                header,*rows=table(d/(case+'.csv'))
                assert len(rows)==(12 if smoke else 60)
                job=[b,n,a,case,v,t]
                metric('cpu_s',[cpu[case]])
                for name in ('prepare','delivery','total'):
                    values=[int(r[header.index(name)])/1000 for r in rows]
                    metric(name+'_us',values)
                    if not smoke:metric(name+'_steady_us',values[10:])
            continue
        assert load(d/'verified.json')['count']==(12 if smoke else 60)
        metric('cpu_s',[load(d/'verified.json')['cpu_s']])
        for key in ('observer','bag'):
            if key=='bag' and a=='off':continue
            metric(key+'_us',[int(r[2])/1000 for r in table(d/(key+'.csv'))])
    else:
        if b=='motion':
            d=P('road-replay-motion')/mode/f"{n}-{dict(previous='x',p6='y',native='n')[a]}-{int(v=='motion')}-{int(t=='traffic')}"/'0-road-fine'/arm
        else:d=s/b/mode/f'{a}-{v}-{t}'/f'{n}-{c}'/arm
        result=load(d/'result.json')
        if a in ('zenoh','zenoh_shm'):traffic[b,n,c,v,t,a]=result['loopback_bytes']
        if a in ('p6','p5'):
            lib='rmw_agnocast/lib/librmw_agnocast.so'
            ref='base' if a=='p5' else 'instrumented-build' if smoke and b=='apps' else 'candidate-build'
            assert load(d/'usage.json')['hashes']['/ws/install/'+lib]==digest(P(ref)/'split/ws/install'/lib),d
        if not smoke:assert not list(d.glob('audit-*'))
        metric('cpu_s',[result['cpu_s']])
        if smoke and b=='apps' and a=='p6':check_paths(d,v)
        if c.startswith('road'):
            root=d/'road'
            assert 'lidar_stage,' not in (root/'graph.log').read_text(),d
            data=load(root/'result.json')
            sent=table(root/'edge-sent.csv')
            got={r[0]:[int(x) for x in r[1:]] for r in table(root/'edge-received.csv')}
            count=20 if smoke and b!='motion' and t!='traffic' else 120
            assert len(sent)==len(got)==count+32*int(t=='traffic'),d
            if b in ('motion','apps'):
                plan=(root/'plan').read_text().splitlines()
                ref=P('startup-road/d1traffic-base-0/0-road-fine/native/road/plan').read_text().splitlines()
                assert plan[-count:]==ref[32:32+count],d
            series={k:[] for k in ('prepare','delivery','readable','private','cluster','tracker')}
            for stamp,start,ready,_ in sent[-count:]:
                view,copy,_=got[stamp]
                x,y=int(start),int(ready)
                frame=data['frames'][stamp]
                for name,val in zip(series,(y-x,view-y,view-x,copy-x,frame[3]-x,frame[5]-x)):
                    series[name].append(val/1000)
            for name,values in series.items():
                metric(name+'_us',values)
                if not smoke:metric(name+'_after32_us',values[32:])
            metric('peak_MiB',[data['peak_bytes']/2**20])
        else:
            if c.startswith('crop'):
                for suffix in (['','-tap'] if 'branched' in c else ['']):
                    metric('cold_inclusive'+suffix+'_us',[int(r[1])/1000 for r in table(d/('output'+suffix+'.csv'))])
            if c.startswith('cloud'):
                for name in result['metrics']:
                    layout,reader,stamp=name.split('/')
                    root=d/'cloud'/layout
                    with (root/'source.csv').open() as f:tx=list(csv.DictReader(f))
                    with (root/(reader+'.csv')).open() as f:rx=list(csv.DictReader(f))
                    metric(name+'_inclusive_us',[(int(y[stamp+'_ns'])-int(x['ready_ns']))/1000 for x,y in zip(tx,rx)])
            if c.startswith('sync'):
                import re
                rows=re.findall(r'\bsample,(\d+),(\w+),(\d+)',d.with_suffix('.log').read_text())
                metric('cold_inclusive_us',[int(r[2])/1000 for r in rows])
            for key,(samples,p50,p95) in result['metrics'].items():
                metrics.append([*job,key+'_us',samples,'',p50,p95])
    observed.add((b,n,a,c,v,t))
for (b,n,c,v,t,a),val in traffic.items():
    if a!='zenoh_shm':continue
    control=traffic[b,n,c,v,t,'zenoh']
    limit=.5 if smoke and c.startswith('cloud') else .30
    assert 0<val<limit*control,(b,n,c,v,t,val,control)
assert len(observed)==len(jobs)
save('launches',metrics)
print('verified',mode,len(observed))
