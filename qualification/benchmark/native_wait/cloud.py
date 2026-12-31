"""Check native and ROS component ownership under fan-out and concurrent recording."""
from pathlib import Path
import os, json, sys, fcntl, shutil, tempfile, time
from compare import c, REFERENCE, HERE

BUILD=HERE.parents[2]/'build/cloud-probe'
ARMS=('native','ipc','record','loan','remote','nremote')
PROBE=Path('ws/install/composition_probe/lib/libprobe.so')
def adapt(graph):
    script=graph/'container'
    script.write_text(script.read_text().replace('docker run ', 'docker run -e CLOUD_ARM '))
    script=graph/'bench/work'
    script.write_text(script.read_text().replace('  args=()', '''  args=()
  case "$CLOUD_ARM" in
   record) export RECORDER_VIEW=1; args+=(--view);;
   loan|remote) export RECORDER_VIEW=1 ROS_DISABLE_LOANED_MESSAGES=0; args+=(--view --loan);;
  esac'''))
    path=graph/'bench/compose.py'
    s=path.read_text().replace('def verify(directory', '''remote=os.environ['CLOUD_ARM'] in ('remote','nremote')
use_ipc=os.environ['CLOUD_ARM'] in ('ipc','record')

def verify(directory''')
    s=s.replace("ipc = stack != 'native' and", "ipc = use_ipc and").replace("local = case !=", "local = not remote and case !=")
    s=s.replace("key = name if case", "key = name if remote or case").replace("ipc = key ==", "ipc = use_ipc and key ==")
    s=s.replace("and name != 'recorder' and not ipc and view:", "and not (local and ipc) and view:")
    s=s.replace("set(args.cases) <= {'off', 'separate'}","not use_ipc")
    compile(s,str(path),'exec')
    path.write_text(s)

def main(rounds=4, *, setup=None, arms=None, probe=None, native_extra=()):
    arms_list=arms or ARMS
    probe=probe or BUILD
    lab,root=map(lambda x:Path(x).resolve(),sys.argv[1:3])
    modes=sys.argv[3:]
    lock=(lab/'lock').open()
    fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
    assert __debug__ and not (lab/'STOP').exists() and not os.getenv('LD_PRELOAD')
    assert (c.DRIVER/'refcnt').read_text().strip()=='0'
    rmw=lab/'matched-dispatch/qualified-ws/install'/c.RMW
    expected=c.read(REFERENCE/'provenance.json')
    assert c.digest(rmw)==expected['candidate_rmw']['candidate']
    _,road=c.prepare(lab,root,rmw)
    graph=root/'resident6/suite/graph'
    proof=c.read(root/'provenance.json')
    for key in expected.keys()-{'revision'}:
        assert proof[key]==expected[key],key
    adapt(graph)
    extra=setup(graph) if setup else {}
    with tempfile.TemporaryDirectory(dir='/dev/shm') as tmp:
        data=Path(tmp)
        assert shutil.disk_usage(data).free>12*2**30
        c.configure(root,data)
        c.attach_memory(root,data,road)
        (root/'deadline').write_text(str(int(time.time()+7200)))
        with c.stage(root,data):
            hashes=dict(extra)
            for stack in ('new','coupled'):
                target=graph/stack/PROBE
                assert target.resolve().is_relative_to(data) and not target.is_symlink(),target
                target.unlink()
                shutil.copy2(probe/stack/'install/composition_probe/lib/libprobe.so',target)
                hashes[stack]=c.digest(target)
            assert c.digest(graph/'new/ws/install'/c.RMW)==c.digest(rmw)
            for f in (Path(__file__),probe/'src/probe.cpp',graph/'bench/work',graph/'bench/compose.py'):
                hashes[f.name]=c.digest(f)
            (root/'inputs.json').write_text(json.dumps(hashes,indent=2))
            i=0
            for mode in modes:
                offsets={2:(0,1),4:(0,1,3,2),6:(0,1,5,2,4,3),8:(0,1,7,2,6,3,5,4)}[len(arms_list)]
                for n in range(-1,rounds+1):
                    phase='warmup' if n<0 else 'qualify' if n==0 else 'measure'
                    order=arms_list if n<=0 else [arms_list[(j+n-1)%len(arms_list)] for j in offsets]
                    for arm in order:
                        i+=1
                        os.environ['CLOUD_ARM']=arm
                        stack='coupled' if arm in ('native','nremote','nativereuse','ntrace')+native_extra else 'p6'
                        job=['graph',i,stack,'cloud-'+mode+'-group','baseline','fresh']
                        print(n,mode,arm,flush=True)
                        for retry in range(3):
                            if c.attempt(root,data,job,i,f'{phase}-{retry}'):
                                break
                            if not setup and not (root/'excluded'/f'{phase}-{retry}-{i}'/'output/result.json').exists():
                                raise RuntimeError(job)
                        else: raise RuntimeError(job)
                        if phase=='measure':
                            dest=c.location(root,job)
                            shutil.copytree(dest,root/'accepted'/mode/f'{n}-{arm}',ignore=shutil.ignore_patterns('*.mcap'))
                            shutil.rmtree(dest)
    c.verify(lab)
    assert (c.DRIVER/'refcnt').read_text().strip()=='0'
    (root/'passed').touch()

if __name__=='__main__':
    main()
