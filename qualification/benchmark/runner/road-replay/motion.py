"""Three-way comparison, balanced within each geometry and startup state."""
import collections, hashlib, json, os, shutil, sys
from pathlib import Path
os.chdir("road-replay-motion")
sys.path.insert(0,os.getcwd())
import graph
P=Path
os.environ.update(P6_CACHE="0",P6_VIEWS="1",P6_POLICY="normal,normal",
                  P6_LOCATION="local",P6_IDLE="0",SOURCE_LOAN="1",APP_CASE="C")
topics = [f"/{a}/{b}" for a in ("raw","sync") for b in ("left","right","top")]+["/output"]
def armrun(k,key,motion,warm):
    trace=not k
    clean=key=="y"
    native=key=="n"
    arm="native" if native else "p5"
    os.environ["STARTUP"]="traffic" if warm else "fresh"
    for env,enabled in dict(APP_MOTION=motion,CLEAN_APP=clean,P6_MATCH=not native,
        CROP_LOAN=not native,USE_HINT=not native,SYNC_AUDIT=False).items():
        os.environ.pop(env,None)
        if enabled:os.environ[env]="1"
    dest=P(arm)/"ws/install"
    libs={}
    def put(lib,src):
        target=dest/lib
        shutil.copyfile(src,target)
        libs["/ws/install/"+lib]=graph.digest(src)
    if not native:
        mode=("instrumented-build" if trace else "candidate-build") if clean else "previous-build"
        lib="rmw_agnocast/lib/librmw_agnocast.so"
        put(lib,P("..")/mode/"split/ws/install"/lib)
        for pkg,old in (("crop","previous-crop"),("sync","previous-sync")):
            lib=f"universe_{pkg}_benchmark/lib/libuniverse_{pkg}.so"
            src=P("../application-road/p5" if clean else "../"+old)/"ws/install"/lib
            if clean and motion and pkg=="sync":src=P("../shared/motion.so")
            put(lib,src)
        lib="road_edge/bin/source"
        shutil.copyfile(P("../application-road/p5/ws/install")/lib,dest/lib)
    else:
        for lib in ["agnocast_transport/lib/libagnocast.so","agnocastlib/lib/libagnocast_client.so"]:
            put(lib,P("../native-road/direct/ws/install")/lib)
    name=f"{k}-{key}-{motion}-{warm}"
    root=P(sys.argv[1])/name
    for attempt in range(1):
        if graph.launch(root,0,'road-fine',arm,60): break
    else: raise RuntimeError(name)
    d=root/'0-road-fine'/arm
    log=d.with_suffix('.log').read_text()
    assert 'source_direct=1' in (d/'road/road_lidar.log').read_text()
    assert 'startup '+os.environ["STARTUP"] in log
    assert 'wait_policy=' not in (d/'road/graph.log').read_text()
    for role,begin in [('native_crop_container' if native else 'component_container',0),
                       ('concatenate_and_time_sync_node' if native else 'sync_standalone_cie',4),('reader',12)]:
        assert log.count(f'mask {role} {begin} ')==2,(name,role)
    usage=json.loads((d/'usage.json').read_text())
    for path,h in libs.items():assert usage['hashes'][path]==h
    plan=(d/'road/plan').read_text().splitlines()
    reference=P('../startup-road/d1traffic-base-0/0-road-fine/native/road/plan').read_text().splitlines()
    assert plan==reference[0 if warm else 32:]
    if trace:
        counts=collections.Counter()
        for f in d.glob('audit-*'):
            for line in f.read_text().splitlines():
                row=line.split('\t')
                if len(row)==6 and row[4] in topics:counts[row[4],row[1]]+=1
        for t in topics:
            for event in ('move','hint','loan','view'):
                assert counts[t,event]==len(plan),(t,event,counts[t,event])
        print('all moves and views',7*len(plan),flush=True)
    else:assert not list(d.glob('audit-*'))
    print('accepted',name,flush=True)

armrun(int(sys.argv[2]),sys.argv[3],int(sys.argv[5]) if len(sys.argv)>5 else 1,int(sys.argv[4]))
