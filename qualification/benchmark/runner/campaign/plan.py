"""Produce physical launches and preserve the previous matrix as a subset."""
import json,collections
from pathlib import Path
old=json.loads(Path('previous.json').read_text())
assert len(old)==672
def plan(smoke=False):
    for k in range(1 if smoke else 6):
        n=k+1
        def order(keys):
            i=k//2 % len(keys)
            return (keys[i:]+keys[:i])[::1 if k%2==0 else -1]
        for stack in order(['route','coupled','native','cyclone','events','zenoh','zenoh_shm','oldroute','oldevents']):
            yield 'payload',n,stack,'matrix','baseline','fresh'
        yield 'image',n,'p6','4MiB',''.join(order(list('ULRVB'))),'fresh'
        for stack in order(['off' ,'local','cyclone','zenoh','zenoh_shm']):
            yield 'record',n,stack,'1MiB-20Hz','baseline','fresh'
        for r,case,stack,frames in old:
            if r!=k: continue
            if smoke and case not in ('cloud-cie-50-group','cloud-cie-10-loan','crop-branched-50','sync-fast','road-fine'):continue
            for key in (order(['p5','p6']) if stack=='p5' else [stack]):
                yield 'graph',n,key,case,'baseline','fresh'
        ros=['p6','cyclone','zenoh','zenoh_shm']
        variants=[(a,v) for a in ros for v in ('U','B')]
        if k<3:variants+=[(a,v) for a in ros for v in ('P','L')]+[('p6','R'),('p6','V')]
        for state in order(['fresh','traffic']):
            if smoke and state=='traffic': continue
            for a,v in order(variants+[('native','direct')]):
                yield 'apps',n,a,'road-fine',v,state
        if k<3:
            for a,v in order([(a,v) for a in ros for v in 'UB']+[('native','direct')]):
                if not smoke:yield 'apps',n,a,'road-coarse',v,'fresh'
            for a,v in order([(a,v) for a in ros for v in 'UB']):
                if not smoke or v=='B':yield 'apps',n,a,'road-fine',v+'-ipc','fresh'
            for a,v in order([('p6','B'),('native','direct')]):
                if not smoke:yield 'apps',n,a,'road-fine',v,'idle'
            for case in ('crop-straight-50','crop-branched-10'):
                for a,v in order(variants):
                    if smoke and (case.endswith('10') or (a!='p6' and v!='B')):continue
                    yield 'apps',n,a,case,v,'fresh'
        if smoke:
            for state in ("idle","traffic"):
                yield "apps",n,"p6","road-fine","B",state
        for warm in order(['fresh','traffic']):
            if smoke and warm=='traffic':continue
            for geometry in (['aligned','motion'] if k<3 else ['motion']):
                for stack in order(['p6','previous','native'] if k<3 else ['p6','native']):
                    yield 'motion',n,stack,'road-fine',geometry,warm
if __name__=='__main__':
    for mode in ['smoke','measure']:
        jobs=list(plan(mode=='smoke'))
        assert len(jobs)==len(set(jobs))
        counts=collections.Counter(j[0] for j in jobs)
        if mode=='measure':
            assert counts['graph']==804
            assert {(n-1,c,s,60) for b,n,s,c,v,t in jobs if b=='graph' and s!='p6'}==set(map(tuple,old))
        print(mode,len(jobs),counts)
        Path(mode+'.json').write_text(json.dumps(jobs,indent=1)+'\n')
