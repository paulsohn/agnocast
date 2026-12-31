"""Isolate endpoint and filter ownership on the retained two- and three-edge graphs."""
from collections import Counter
import json
import os
from pathlib import Path
import re
import shutil
import sys

from application import CLIENT, LIB, capture
from followup import BUILD, c, launch, session

ARM=('native','pilot','endpoints','adaptive','filter','direct')
CASES=('crop-straight-50','crop-branched-50','crop-straight-10','crop-branched-10')
BIN=BUILD/'crop-edges/build/universe_crop_benchmark'
PKG=Path('universe_crop_benchmark/lib')
ENDPOINT=PKG/'libuniverse_endpoint.so'
FILTER=PKG/'libuniverse_crop.so'


def config(root):
    graph=root/'resident6/suite/graph'
    container=graph/'container'
    container.write_text(container.read_text().replace('docker run ', 'docker run -e BENCH_RECEIVER_WAIT -e CROP_ARM -e CROP_CHECK '))
    # The road filter has no synthetic crop_input counter. Qualify that exact
    # library by cross-process addresses before timing its uninstrumented runs.
    verifier=graph/'graph.py'
    old="    if arm=='p5' and case.startswith(('crop','sync')):"
    assert old in verifier.read_text()
    verifier.write_text(verifier.read_text().replace(old, """    if case.startswith('crop'):
        require({'libuniverse_crop.so', 'libuniverse_endpoint.so'} <= names, names)
    if arm=='p5' and case.startswith('crop') and os.getenv("CROP_ARM") in ("direct","filter"):
        require(libs['/ws/install/universe_crop_benchmark/lib/libuniverse_crop.so']=='aed44e697a13683099b42d0abe4ff1f546599edc1192aba10f37e5653735bd61', 'Unexpected filter')
    elif arm=='p5' and case.startswith(('crop','sync')):"""))
    bench=graph/'bench'
    # rclcpp may load the RMW before loading the component plugin. Wait for
    # the plugin before caching that process's library hashes.
    monitor=bench/'measure.py'
    marker='            libs = {'
    assert monitor.read_text().count(marker)==1
    monitor.write_text(monitor.read_text().replace(marker, """            if case.startswith("crop-") and not any(
                    name in maps for name in ("/libuniverse_crop.so", "/libuniverse_endpoint.so")):
                continue
""" + marker))
    shutil.copy2(BIN/'libcrop_check.so',bench)
    script=bench/'work'
    script.write_text(script.read_text().replace(' crop)\n  args=()', ''' crop)
  args=()
  case "$CROP_ARM" in
    endpoints|direct) export BENCH_CROP_DIRECT=1 ROS_DISABLE_LOANED_MESSAGES=0;;
    filter) export ROS_DISABLE_LOANED_MESSAGES=0;;
  esac'''))
    script=bench/'run_case.py'
    s=script.read_text().replace('    env["LD_PRELOAD"] = str(hook)', '''    env["LD_PRELOAD"] = str(hook)
    if os.getenv("CROP_CHECK"):
        env["LD_PRELOAD"] += ":/bench/libcrop_check.so"''')
    compile(s,str(script),'exec')
    script.write_text(s)


def audit(log,arm,case):
    result={}
    lines=re.findall(r'EDGE ([imo]) ([PLR]) (\d+) (\d+) (\d+) (0x[0-9a-f]+) ([01])',log)
    assert lines,(arm,case,log[-250:])
    for edge in ('imo' if 'branched' in case else 'io'):
        events=[r for r in lines if r[0]==edge]
        loan=arm in (('endpoints','direct') if edge=='i' else ('filter','direct'))
        sends={r[2]:r for r in events if r[1]!='R'}
        rx=[r for r in events if r[1]=='R']
        readers=2 if edge=='m' else 1
        assert len(sends)==60 and len(events)==60*(1+readers),(arm,edge,Counter(r[1] for r in events))
        assert all(r[1]==('L' if loan else 'P') for r in sends.values()),(edge,arm)
        assert Counter(r[2] for r in rx)==Counter({k:readers for k in sends}),edge
        views=sum(int(r[6]) for r in rx)
        same=sum(r[5]==sends[r[2]][5] for r in rx)
        if arm=='direct':
            assert same==views==len(rx),(edge,same,views)
        result[edge]=[60*int(loan),len(rx),views,same]
    return result


def main(lab,root,first=1):
    assert 1<=first<=6
    assert c.digest(LIB)==(BUILD/'application-wait/native.sha256').read_text().split()[0]
    optimized=lab/'full6-B/ws/install'/FILTER
    assert c.digest(optimized)=='aed44e697a13683099b42d0abe4ff1f546599edc1192aba10f37e5653735bd61'
    k=0
    with session(lab,root,config) as data:
        graph=root/'resident6/suite/graph'
        originals={}
        for key,stack in [(CLIENT,'native'),(ENDPOINT,'new'),(FILTER,'new')]:
            target=graph/stack/'ws/install'/key
            assert target.resolve().is_relative_to(data) and not target.is_symlink(),target
            originals[key]=data/key.name
            shutil.copy2(target,originals[key])
        for n in range(-2,7):
            if 0<n<first:
                k+=len(CASES)*len(ARM)
                continue
            trace=n==-2
            phase='warmup' if n<0 else 'qualify' if n==0 else 'measure'
            cases=CASES[:2] if trace else CASES[:1] if n<=0 else CASES
            for case in cases:
                for i in (0,1,5,2,4,3):
                    arm=ARM[(i+max(n-1,0))%6]
                    native=arm in ('native','adaptive')
                    if trace and native:
                        continue
                    os.environ['CROP_ARM']=arm
                    for key in ('CROP_CHECK','BENCH_RECEIVER_WAIT'):
                        os.environ.pop(key,None)
                    if trace:
                        os.environ['CROP_CHECK']='1'
                    selected=dict(originals)
                    if arm=='adaptive':
                        os.environ['BENCH_RECEIVER_WAIT']='adaptive'
                        selected[CLIENT]=LIB
                    if arm in ('filter','direct'):
                        selected[FILTER]=optimized
                    if arm in ('endpoints','direct'):
                        selected[ENDPOINT]=BIN/ENDPOINT.name
                    expect={}
                    for key in ([CLIENT] if native else [ENDPOINT,FILTER]):
                        target=graph/('native' if native else 'new')/'ws/install'/key
                        assert target.resolve().is_relative_to(data) and not target.is_symlink()
                        target.unlink()
                        shutil.copy2(selected[key],target)
                        expect['/ws/install/'+str(key)]=c.digest(target)
                    k+=1
                    job=['graph',k,'native' if native else 'p6',case,'baseline','fresh']
                    dest=launch(root,data,job,phase,f'{n} {case} {arm}')
                    assert dest,(case,arm)
                    hashes=c.read(dest/'usage.json')['hashes']
                    assert expect.items()<=hashes.items(),(arm,expect,hashes)
                    row=capture(dest,arm if native else 'pilot',case,n,phase,k)
                    assert bool(row['waits'])==(arm=='adaptive')
                    row.update(arm=arm,inputs=expect)
                    log=(dest.with_suffix('.log') if n>0 else dest.parent/'launch.log').read_text()
                    if trace:
                        row['edges']=audit(log,arm,case)
                        print(row['edges'])
                    else:
                        assert 'EDGE ' not in log
                    with (root/'observed.jsonl').open('a') as f:
                        print(json.dumps(row),file=f)
                    if n>0:
                        out=root/'accepted'/f'{k}-{arm}'
                        shutil.copytree(dest,out)
                        shutil.copy2(dest.with_suffix('.log'),out/'launch.log')
                        shutil.rmtree(dest)
    (root/'passed').touch()


if __name__=='__main__':
    main(Path(sys.argv[1]).resolve(),Path(sys.argv[2]).resolve(),int(sys.argv[3]) if len(sys.argv)>3 else 1)
