"""Compare automatic and hinted shared Images, retaining the first payload."""
import csv
import json
import os
from pathlib import Path
import shutil
import sys
from compare import HERE, policy_counts
from followup import BUILD,c,session,launch

ARMS=('adaptive','auto','hint')
MATRIX=('coupled','auto','events-auto','adaptive','hint','events-hint')


def config(root,fixture):
    suite=root/'resident6/suite'
    probe=suite/'probe'
    native=BUILD/'wait/build/agnocastlib/libagnocast.so'
    assert c.digest(native)==c.read(HERE/'results/experiment.json')['native']
    (probe/'adaptive').mkdir()
    shutil.copy2(native,probe/'adaptive')
    shutil.copy2(BUILD/fixture/'build/v3_payload/ros_image',probe/'ros_image')
    p=suite/'data'
    p.write_text(p.read_text().replace('docker run ','docker run -e IMAGE_ARM '))
    p=probe/'measure.py'
    s=p.read_text().split('if mode=="smoke" and arm in')[0]
    s=s.replace('    with tempfile.TemporaryDirectory()', '''    if native and os.environ['IMAGE_ARM']=='adaptive':
        child_env['LD_LIBRARY_PATH']='/probe/adaptive:'+child_env['LD_LIBRARY_PATH']
    elif not native:
        exe='/probe/ros_image'
        if os.environ['IMAGE_ARM'].endswith('hint'):
            child_env['BENCH_IMAGE_RESERVE']='1'
    with tempfile.TemporaryDirectory()''')
    s=s.replace('children.append(sp.Popen(args, env=child_env,', '''receiver=dict(child_env,BENCH_RECEIVER_WAIT='adaptive') if os.environ['IMAGE_ARM']=='adaptive' and stage==1 else child_env
                children.append(sp.Popen(args, env=receiver,''')
    s+='\nfor rate in (10,50):\n    run("image",4194304,rate,"" if native else "View")\n'
    compile(s,str(p),'exec')
    p.write_text(s)
    files=[p,native,probe/'ros_image',Path(__file__)]
    (root/'inputs.json').write_text(json.dumps({x.name:c.digest(x) for x in files},indent=2))


def main(lab,root,matrix=False):
    arms=MATRIX if matrix else ARMS
    k=0
    with session(lab,root,lambda path: config(path,'image-matrix' if matrix else 'image-hint')) as data:
        for n in range(-1,7):
            phase='warmup' if n<0 else 'qualify' if n==0 else 'measure'
            order=(0,1,5,2,4,3) if matrix else (0,1,2) if n<=3 else (0,2,1)
            for i in order:
                arm=arms[(max(0,n-1)+i)%len(arms)]
                k+=1
                os.environ['IMAGE_ARM']=arm
                stack='coupled' if arm in ('adaptive','coupled') else 'events' if arm.startswith('events') else 'route'
                job=['payload',k,stack,'matrix','baseline','fresh']
                dest=launch(root,data,job,phase,f'{n} {arm}')
                assert dest,(arm,n)
                if n<=0:
                    continue
                files=list(dest.glob('image*.csv'))
                assert len(files)==2,files
                for p in files:
                    with p.open() as f:
                        rows=list(csv.DictReader(f))
                    assert len(rows)==60 and all(int(r['same']) for r in rows[1:])
                    if not arm.endswith('auto'):
                        assert int(rows[0]['same']), (arm,p)
                    print(p.name,'first identity',rows[0]['same'])
                    if arm=='adaptive':
                        policy_counts(p.with_suffix('.log').read_text(),arm)
                shutil.copytree(dest,root/'accepted'/f'{n}-{arm}')
                shutil.rmtree(dest)
    (root/'passed').touch()


if __name__=='__main__':
    import argparse
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('lab',type=Path)
    parser.add_argument('root',type=Path)
    parser.add_argument('--matrix',action='store_true')
    args=parser.parse_args()
    main(args.lab.resolve(),args.root.resolve(),args.matrix)
