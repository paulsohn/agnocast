"""Sequential launches. Only the measure manifest can populate timed records."""
import sys,os,time,subprocess as sp,json,shutil,importlib.util
if not __debug__:raise RuntimeError("Python assertions must be enabled")
from pathlib import Path as P
lab=P.cwd()
suite=lab/'campaign/suite'
mode=sys.argv[1]
assert mode in ('smoke','measure')
test=mode=='smoke'
jobs=json.loads((suite/f'{mode}.json').read_text())
failures=[]
def run(b,n,a,c,v,t):
    os.chdir(suite)
    if b in ('payload','record'):
        sp.run(['bash','data',str(0 if test else n),a,b],check=True)
        return
    if b=='image':
        sp.run(['bash','data',str(0 if test else n),v,'payload'],cwd='img',check=True)
        return
    if b=='motion':
        assert (lab/"campaign-native/direct.so").is_file()
        sp.run([sys.executable,'campaign/motion.py',mode,str(n),dict(previous='x',p6='y',native='n')[a],str(int(t=='traffic')),str(int(v=='motion'))],cwd=lab,check=True)
        return
    os.chdir(b)
    spec=importlib.util.spec_from_file_location('graph','graph.py')
    g=importlib.util.module_from_spec(spec)
    sys.path.insert(0,os.getcwd())
    spec.loader.exec_module(g)
    sys.path.pop(0)
    for name in ('CPU_ONLY','APP_IPC','NO_LOAN','P6_EVENTS','CONVERT','SYNC_AUDIT'):
        os.environ.pop(name,None)
    os.environ.update(STARTUP=t,P6_CACHE='0',P6_VIEWS=str(int(b=='graph' and a in ('p5','p6'))))
    prefix=P('new' if a=='p6' else 'old')
    if b=='graph':
        if test:os.environ['SYNC_AUDIT']='1'
    elif a!='native':
        key=v.split('-')[0]
        if key in 'UPLR':os.environ['CPU_ONLY']='1'
        if v.endswith('-ipc'):os.environ['APP_IPC']='1'
        prefix=lab/('campaign-'+key)
        assert (prefix/'built').exists()
        dest=prefix/'ws/install'
        rmw='rmw_agnocast/lib/librmw_agnocast.so'
        source=lab/('instrumented-build' if test and a=='p6' else 'candidate-build')/'split/ws/install'/rmw
        if g.digest(source)!=g.digest(dest/rmw):shutil.copyfile(source,dest/rmw)
        edge=dest/'road_edge/bin'
        if not (edge/'source').exists():shutil.copy2(edge/'edge',edge/'source')
    if a!='native':
        P('p5').unlink(missing_ok=True)
        P('p5').symlink_to(prefix)
    root=P(mode)/f'{a}-{v}-{t}'
    arm='p5' if a=='p6' else a
    assert g.launch(root,n,c,arm,6 if test and t!='traffic' else 60), (root,c)
    d=root/f'{n}-{c}'/arm
    if c.startswith("road"):assert "lidar_stage," not in (d/"road/graph.log").read_text()
    if b=='apps' and c.startswith('road'):
        direct=int(a=='native' or (a=='p6' and v[0] in 'LRVB'))
        assert f'source_direct={direct}' in (d/'road/road_lidar.log').read_text(),d
    if not test:assert not list(d.glob("audit-*"))
for i,job in enumerate(jobs,1):
    if len(sys.argv)>2 and job[0] not in sys.argv[2:]:continue
    print(time.strftime('%T'),i,len(jobs),*job,flush=True)
    try:run(*job)
    except (AssertionError,sp.CalledProcessError) as e:
        print("ERROR",job,e,flush=True)
        failures.append(job)
        (suite/(mode+'.failed')).write_text(json.dumps(failures))
        if job[2] not in ("cyclone","coupled","native","zenoh","zenoh_shm"):raise
assert not failures,failures
(suite/(mode+'.failed')).unlink(missing_ok=True)
