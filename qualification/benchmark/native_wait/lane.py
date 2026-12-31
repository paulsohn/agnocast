"""Correct only Lane payloads in private staging, keeping archived libraries intact."""
from pathlib import Path
import csv
import fcntl
import json
import os
import shutil
import sys
import tempfile
import time
import compare

c = compare.c
PKG = 'autoware_internal_planning_msgs'
LIB = f'lib{PKG}__rosidl_storage_cpp.so'
ARMS = ('coupled', 'route', 'events', 'adaptive', 'route-old', 'events-old')


def instrument(suite, audit, native):
    probe = suite / 'probe'
    shutil.copy2(audit / PKG / LIB, probe / LIB)
    shutil.copy2(audit / 'v3_payload/ros_lane', probe / 'repair')
    (probe / 'adaptive').mkdir()
    shutil.copy2(native, probe / 'adaptive/libagnocast.so')
    script = suite / 'data'
    script.write_text(script.read_text().replace('docker run ', 'docker run -e LANE_ARM -e LANE_TEST '))
    runner = probe / 'measure.py'
    text = runner.read_text().split('if mode=="smoke" and arm in')[0]
    text = text.replace('label, mode = sys.argv[1:]', '''label, mode = sys.argv[1:]
choice = os.environ['LANE_ARM']
repair = os.environ['LANE_TEST']=='repair'
audit = os.environ['LANE_TEST']=='audit'
if repair or audit:
    mode='smoke'
visitor = choice in ('route','events')''')
    text = text.replace('    with tempfile.TemporaryDirectory()', '''    if repair:
        exe='/probe/repair'
    if visitor:
        child_env['LD_LIBRARY_PATH']='/probe:'+child_env['LD_LIBRARY_PATH']
    if choice=='adaptive':
        child_env['LD_LIBRARY_PATH']='/probe/adaptive:'+child_env['LD_LIBRARY_PATH']
    with tempfile.TemporaryDirectory()''')
    text = text.replace('children.append(sp.Popen(args, env=child_env,', '''receiver = dict(child_env,BENCH_RECEIVER_WAIT='adaptive') if stage==1 and choice=='adaptive' else child_env
                children.append(sp.Popen(args, env=receiver,''')
    text = text.replace('            deadline =', '''            if mode!="smoke":
                time.sleep(.32)
                libs=Path(f'/proc/{children[1].pid}/maps').read_text()
                assert ('/probe/@LIB@' in libs)==visitor
                if native:
                    assert ("/probe/adaptive/libagnocast.so" in libs)==(choice=="adaptive")
                    assert ("/ws/install/agnocastlib/lib/libagnocast.so" in libs)==(choice=="coupled")
                print('visitor', visitor, file=log)
            deadline =''')
    text = text.replace("if j == 1 and kind in ('path', 'trajectory'):", """if j==1 and kind=='lane':
                            assert ('/probe/@LIB@' in libs)==visitor, libs
                        if j==1 and kind=='imu':
                            assert any('libsensor_msgs__rosidl_storage_cpp.so' in lib for lib in libs)
                        if j == 1 and kind in ('path', 'trajectory'):""")
    text = text.replace('                    if expected and extra=="Fault":','''                    if repair:
                        changed=[j for j,(a,b) in enumerate(zip(src,dst)) if a!=b]
                        if visitor:
                            changes={1:list(range(2,len(src))),2:[len(src)-1],3:[len(src)-1],4:list(range(2,len(src)))}
                            assert changed==changes.get(i%6,[]),(name,i,changed)
                        else:
                            assert (src[0]==dst[0])==(i%6 in (0,5)),(i,changed)
                    elif expected and extra=="Fault":''')
    text = text.replace('assert (src[0]==dst[0])==expected','assert repair or (src[0]==dst[0])==expected')
    text = text.replace('if planning and extra != "Fault"', 'if planning and not repair and extra != "Fault"')
    runner.write_text(text.replace('@LIB@', LIB)+'''
if audit:
    run('path',64,50,'Fault')
    run('path',512,50)
    run('trajectory',512,50)
    run('imu',0,50)
    run('image',65536,50)
    run('scalar',8,50)
for size in (128,512):
    run('lane',size,50)
''')
    compile(runner.read_text(),str(runner),'exec')


def launch(root, data, arm, phase, idx):
    stack = 'coupled' if arm=='adaptive' else arm.removesuffix('-old')
    os.environ.update(LANE_ARM=arm, LANE_TEST=phase)
    job=['payload',idx,stack,'matrix','baseline','fresh']
    for retry in range(3):
        if c.attempt(root,data,job,idx,f'{phase}-{retry}'):
            break
    else:
        raise RuntimeError((phase,arm))
    if phase in ('warmup','qualify'):
        return
    dest = c.location(root,job)
    if arm=='adaptive':
        for log in dest.glob('lane*.log'):
            compare.policy_counts(log.read_text(),arm)
    shutil.copytree(dest,root/'accepted'/f'{idx}-{arm}')
    shutil.rmtree(dest)


def main(lab, root, timing):
    assert __debug__
    build=compare.HERE.parents[2]/'build'
    audit=build/'audit/build'
    native=build/'wait/build/agnocastlib/libagnocast.so'
    ref=c.read(compare.REFERENCE/'provenance.json')
    candidate=lab/'matched-dispatch/qualified-ws/install'/c.RMW
    assert c.digest(native)==c.read(compare.HERE/'results/experiment.json')['native']
    assert c.digest(candidate)==ref['candidate_rmw']['candidate']
    with (lab/'lock').open() as lock, tempfile.TemporaryDirectory(dir='/dev/shm') as tmp:
        fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
        assert not os.getenv('LD_PRELOAD') and not (lab/'STOP').exists()
        assert (c.DRIVER/'refcnt').read_text().strip()=='0'
        data=Path(tmp)
        assert shutil.disk_usage(data).free>12*2**30
        _,road=c.prepare(lab,root,candidate)
        suite=root/'resident6/suite'
        assert not list((suite/'split/ws/install').rglob(LIB))
        instrument(suite,audit,native)
        files=[audit/PKG/LIB,audit/'v3_payload/ros_lane',native,suite/'probe/measure.py',Path(__file__)]
        (root/'inputs.json').write_text(json.dumps({p.name:c.digest(p) for p in files},indent=2))
        c.configure(root,data)
        c.attach_memory(root,data,road)
        (root/'deadline').write_text(str(int(time.time()+1800)))
        with c.stage(root,data):
            assert c.digest(suite/'split/ws/install'/c.RMW)==c.digest(candidate)
            assert c.digest(suite/'coupled/ws/install'/compare.NATIVE)==c.read(compare.HERE/'results/experiment.json')['original']
            idx=0
            for phase in ('audit','repair'):
                for arm in ('route','events','route-old','events-old'):
                    idx+=1
                    launch(root,data,arm,phase,idx)
            if timing:
                for phase in ('warmup','qualify','measure'):
                    for n in range(6 if phase=='measure' else 1):
                        for i in (0,1,5,2,4,3):
                            idx+=1
                            launch(root,data,ARMS[(i+n)%6],phase,idx)
    c.verify(lab)
    assert (c.DRIVER/'refcnt').read_text().strip()=='0'
    (root/'passed').touch(exist_ok=False)


if __name__=='__main__':
    assert len(sys.argv)==3 or sys.argv[3:]==['--time']
    main(Path(sys.argv[1]).resolve(),Path(sys.argv[2]).resolve(),len(sys.argv)==4)
