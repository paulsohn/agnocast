"""Unmodified split native, adaptive split native and frozen Pilot 6."""
from pathlib import Path
import json
import os
import re
import shutil
import sys
from followup import BUILD, EXPECTED, c, session, launch

CLIENT = Path('agnocastlib/lib/libagnocast_client.so')
LIB = BUILD/'application-wait/build/agnocastlib/libagnocast_client.so'
ARMS = ('adaptive','native','pilot')
CASES = ('crop-straight-50','crop-branched-50','crop-straight-10','crop-branched-10',
         'sync-nominal','road-fine','road-coarse','road-fine-traffic','motion','motion-traffic')


def config(root):
    for folder in ('resident6/suite/apps','resident6/suite/graph','resident6-motion'):
        base=root/folder
        container=base/'container'
        container.write_text(container.read_text().replace('docker run ', 'docker run -e BENCH_RECEIVER_WAIT '))
        for fn in ('work','road'):
            p=base/'bench'/fn
            s=p.read_text()
            lines=[]
            for line in s.splitlines():
                lines.append(line)
                if 'export ' in line and 'SYNC_SHORT_WAIT=1' in line:
                    lines.append('if [[ ${BENCH_RECEIVER_WAIT:-} == adaptive ]];then unset SYNC_SHORT_WAIT;fi')
            p.write_text('\n'.join(lines)+'\n')
    p=root/'resident6/motion.py'
    text=p.read_text().replace('put(lib,P("../direct6-road/direct/ws/install")/lib)',
        '''src=P("../direct6-road/direct/ws/install")/lib
            if os.getenv('BENCH_RECEIVER_WAIT')=='adaptive' and lib.endswith('/libagnocast_client.so'):
                src=P(os.environ['SPLIT_LIBRARY'])
            put(lib,src)''')
    assert 'SPLIT_LIBRARY' in text
    p.write_text(text)


def job_for(k,case,arm):
    pilot=arm=='pilot'
    stack='p6' if pilot else 'native'
    traffic=case.endswith('-traffic')
    kind=case.removesuffix('-traffic')
    if kind.startswith(('crop','sync')):
        return ['graph',k,stack,kind,'baseline','fresh']
    motion=kind=='motion'
    return ['motion' if motion else 'apps',k,stack,'road-fine' if motion else kind,
            'motion' if motion else ('B' if pilot else 'direct'),'traffic' if traffic else 'fresh']


def capture(dest,arm,case,run,phase,k):
    usage=c.read(dest/'usage.json')
    libs=usage['hashes']
    got={v for p,v in libs.items() if p.endswith('/'+('librmw_agnocast.so' if arm=='pilot' else CLIENT.name))}
    assert len(got)==1,(case,arm,got)
    digest=got.pop()
    if arm!='native':
        assert digest==(EXPECTED if arm=='pilot' else c.digest(LIB)),digest
    logs=list(dest.glob('road/*.log'))+[dest.with_suffix('.log') if phase=='measure' else dest.parent/'launch.log']
    waits=[]
    for path in logs:
        if path.is_file():
            waits.extend(re.findall(r'wait-policy adaptive ([-0-9]+) (\d+) (\d+)',path.read_text(errors='replace')))
    result=c.read(dest/'result.json')
    if (dest/'road').exists():
        assert result['bags']
    return dict(index=k,phase=phase,trial=run,case=case,arm=arm,sha=digest,waits=waits,
                metrics=result['metrics'],cpu=result['cpu_s'],bags=len(result['bags']))


def main(lab,root,cases):
    assert c.digest(LIB)==(BUILD/'application-wait/native.sha256').read_text().split()[0]
    arms=ARMS
    failed=set()
    k=0
    with session(lab,root,config) as data:
        suite=root/'resident6/suite'
        adaptive=data/CLIENT.name
        shutil.copy2(LIB,adaptive)
        os.environ['SPLIT_LIBRARY']=str(adaptive)
        targets={}
        for section in ('apps','graph'):
            target=suite/section/'native/ws/install'/CLIENT
            assert target.resolve().is_relative_to(data) and not target.is_symlink()
            original=data/(section+'.so')
            shutil.copy2(target,original)
            targets[section]=target,original
        for run in range(-1,4):
            phase='warmup' if run<0 else 'qualify' if not run else 'measure'
            seen=set()
            for case in cases:
                for i in range(3):
                    arm=arms[(i+max(0,run-1))%3]
                    job=job_for(k+1,case,arm)
                    key=arm,c.configuration(job)
                    if key in failed or (run<=0 and key in seen):
                        continue
                    seen.add(key)
                    k+=1
                    os.environ.pop('BENCH_RECEIVER_WAIT',None)
                    if arm=='adaptive':
                        os.environ['BENCH_RECEIVER_WAIT']='adaptive'
                    if job[0] in targets:
                        target,orig=targets[job[0]]
                        target.unlink()
                        shutil.copy2(adaptive if arm=='adaptive' else orig,target)
                    dest=launch(root,data,job,phase,case+' '+arm)
                    if dest is None:
                        failed.add(key)
                        print('INCOMPLETE',key,flush=True)
                        continue
                    item=capture(dest,arm,case,run,phase,k)
                    print('waits',item['waits'][:8],flush=True)
                    with (root/'observed.jsonl').open('a') as f:
                        print(json.dumps(item),file=f)
                    if phase=='measure':
                        out=root/'accepted'/f'{k}-{arm}'
                        shutil.copytree(dest,out,ignore=shutil.ignore_patterns('*.mcap'))
                        shutil.copy2(dest.with_suffix('.log'),out/'launch.log')
                        shutil.rmtree(dest)
    if failed:
        raise RuntimeError(failed)
    (root/'passed').touch()


if __name__=='__main__':
    main(Path(sys.argv[1]).resolve(),Path(sys.argv[2]).resolve(),sys.argv[3:] or CASES)
