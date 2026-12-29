"""Sequential launches. Only the measure manifest can populate timed records."""
import sys,os,time,subprocess as sp,json,shutil,importlib.util
if not __debug__:raise RuntimeError("Python assertions must be enabled")
from pathlib import Path as P
lab=P.cwd()
suite=lab/'road-replay/suite'
mode=sys.argv[1]
assert mode in ('preflight','measure')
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
        sp.run([sys.executable,'road-replay/motion.py',mode,str(n),dict(previous='x',p6='y',native='n')[a],str(int(t=='traffic')),str(int(v=='motion'))],cwd=lab,check=True)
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
        assert g.digest(source)==g.digest(dest/rmw)
        edge=dest/'road_edge/bin'
        assert (edge/'source').exists()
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
import mmap,ctypes
path=lambda root:P((root/'road-prefix').read_text().strip())/'build/road/clouds.bin'
file=path(suite/'graph')
assert all(file.samefile(path(d)) for d in [suite/'apps',lab/'road-replay-motion'])
f=file.open('rb')
buf=mmap.mmap(f.fileno(),0,access=mmap.ACCESS_COPY)
assert len(buf)==975563456
addr=ctypes.c_void_p(ctypes.addressof(ctypes.c_char.from_buffer(buf)))
length=ctypes.c_size_t(len(buf))
libc=ctypes.CDLL(None,use_errno=True)
if libc.mlock(addr,length):raise OSError(ctypes.get_errno(),'mlock')
def check_lock():
    assert os.path.samestat(file.stat(),os.fstat(f.fileno()))
    pages=(ctypes.c_ubyte*((len(buf)+mmap.PAGESIZE-1)//mmap.PAGESIZE))()
    assert libc.mincore(addr,length,pages)==0 and all(x&1 for x in pages)
check_lock()
print('resident bytes',len(buf))
def folder(j):
    b,n,a,c,v,t=j
    arm='p5' if a in ('p6','previous') else a
    if b=='motion':
        k=dict(previous='x',p6='y',native='n')[a]
        return lab/'road-replay-motion'/mode/f"{n}-{k}-{int(v=='motion')}-{int(t=='traffic')}"/'0-road-fine'/arm
    return suite/b/mode/f'{a}-{v}-{t}'/f'{n}-{c}'/arm
journal=suite/(mode+'.jsonl')
def attempt(j,i,retry=False):
    d=folder(j)
    if retry and d.exists():
        d.rename(d.with_name(d.name+'-original'))
        log=d.with_suffix('.log')
        if log.exists():log.rename(d.with_name(d.name+'-original.log'))
    assert not d.exists(),d
    check_lock()
    print(time.strftime('%FT%T'),'retry' if retry else 'start',i,len(jobs),*j)
    err=''
    try:run(*j)
    except (AssertionError,sp.CalledProcessError,RuntimeError) as exc:err=repr(exc)
    check_lock()
    io=d/'road/physical_bytes'
    read=int(io.read_text()) if io.exists() else None
    udp=json.loads((d/'udp.json').read_text()) if (d/'udp.json').exists() else None
    if read!=0 or udp is None or any(udp[:3]):err+=f' read={read} udp={udp}'
    if not err and j[2]=='zenoh_shm':
        plain=folder([*j[:2],'zenoh',*j[3:]])/'loopback'
        if plain.exists() and not 0<int((d/'loopback').read_text())<.30*int(plain.read_text()):err='unverified SHM'
    with journal.open('a') as out:print(json.dumps(dict(index=i,job=j,retry=retry,physical_bytes=read,udp=udp,error=err)),file=out)
    if err:print('INVALID',i,err)
    return err
assert not journal.exists()
pending=[]
for i,j in enumerate(jobs,1):
    if attempt(j,i):pending.append(i)
    if mode=='preflight' and pending:break
for i,j in enumerate(jobs,1):
    if j[2]!='zenoh_shm' or i in pending:continue
    control=folder([*j[:2],'zenoh',*j[3:]])/'loopback'
    if control.exists() and not 0<int((folder(j)/'loopback').read_text())<.30*int(control.read_text()):
        print('UNVERIFIED',i)
        pending.append(i)
if mode=='measure':
    for i in sorted(pending,key=lambda k:jobs[k-1][2]=='zenoh_shm'):
        if attempt(jobs[i-1],i,True):failures.append(i)
else:failures=pending
print('invalid first attempts',pending,'unresolved',failures)
assert not failures
