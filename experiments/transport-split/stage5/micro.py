"""Use fresh processes per case, checking the receiver against the publisher's sequence."""
import csv
import os
from pathlib import Path
import resource
import subprocess
import sys
import tempfile
import time
import traceback

base = Path('/ws/out')
arm, trial = sys.argv[1:]
shared = arm in ('native','cpp')
env = os.environ.copy()
if shared:
    env['LD_PRELOAD']='/libagnocast_heaphook.so'
env['ROS_DISABLE_LOANED_MESSAGES']='0' if shared else '1'
cases = [('scalar',8,edges,rate) for edges in [1,3] for rate in [50,10]]
cases += [('twist',48,1,50),('imu',0,1,50)]
cases += [('path',n,1,50) for n in (1,64,512)]
cases += [('image',n,1,10 if n>=4194304 else 50) for n in (64,4096,65536,524288,4194304,16777216)]
if arm=='cpp':
    cases += [('view',n,h,hz) for k,n,h,hz in cases if k=='image']
if int(trial)%2==0:
    cases.reverse()
if int(trial)==0:
    cases=cases[:1]+cases[-1:]
def cpu():
    r=resource.getrusage(resource.RUSAGE_CHILDREN)
    return r.ru_utime+r.ru_stime

def run(kind,size,hops,hz):
    label=f'{arm}-{kind}-{size}-{hops}-{hz}-{trial}'
    print(label,flush=True)
    path=base/'sweep'/label
    if path.with_suffix('.csv').exists():
        return
    mode='native' if arm=='native' else 'ros'
    exe=Path('/ws/install/payload_matrix/bin')/(mode+'_'+('image' if kind=='view' else kind))
    if arm=='native' and kind=='image':
        exe=Path('/ws/install/payload_matrix/bin/native_image')
    childenv=env.copy()
    if kind=='view':
        childenv['PAYLOAD_VIEW']='1'
    with tempfile.TemporaryDirectory() as d, path.with_suffix('.log').open('w') as log:
        processes=[]
        start=cpu()
        try:
            for stage in range(hops,-1,-1):
                proc=subprocess.Popen([exe,str(stage),str(hops),str(size),str(hz),env['RMW_IMPLEMENTATION']],
                                      cwd=d,env=childenv,stdout=log,stderr=log)
                processes.append(proc)
            deadline=time.monotonic()+24
            pending=set(processes)
            mapped=set()
            while pending:
                if time.monotonic()>deadline:
                    raise TimeoutError(label)
                for p in list(pending):
                    if p not in mapped:
                        maps=Path(f'/proc/{p.pid}/maps').read_text()
                        if all(f in maps for f in os.environ['EXPECTED'].split(':')):
                            mapped.add(p)
                    if p.poll() is not None:
                        if p.returncode:
                            raise RuntimeError(f'{p.args}: exit {p.returncode}')
                        pending.remove(p)
                time.sleep(.03)
            assert len(mapped)==hops+1,label
        finally:
            for p in processes:
                if p.poll() is None:
                    p.kill()
                p.wait()
        elapsed=cpu()-start
        rows=[[list(map(int,x.split())) for x in (Path(d)/f'bench_{j}').read_text().splitlines()] for j in range(hops+1)]
        assert all(len(x)==60 for x in rows)
        rate=59e9/(rows[0][-1][2]-rows[0][0][2])
        assert abs(rate/hz-1)<.05,rate
        samples=[]
        for i in range(60):
            first,last=rows[0][i],rows[-1][i]
            for j in range(hops):
                tx,rx=rows[j][i],rows[j+1][i]
                assert tx[1]<=tx[2]<rx[0]
                if shared and kind not in ('image','view'):
                    assert tx[4]==rx[3] and tx[6]==rx[5]
                if arm=='native':
                    assert tx[6]==rx[5]
                if kind=='view':
                    # Writer::reservation_budget limits speculative loan storage.
                    expected = i>0 and size<=8*1024*1024
                    assert (tx[6]==rx[5])==expected, (label,i,expected)
            samples.append((i,first[2]-first[1],last[0]-first[2],last[0]-first[1],
                            int(first[6]==last[5]) if shared and hops==1 else '',round(rate,3),round(elapsed,5)))
        with path.with_suffix('.csv').open('x') as f:
            writer=csv.writer(f,lineterminator='\n')
            writer.writerow('frame prep_ns delivery_ns total_ns same_storage hz cpu_s'.split())
            writer.writerows(samples)
for case in cases:
    run(*case)
