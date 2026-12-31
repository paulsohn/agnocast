"""Check payload identity from frame one and retain paired Image timings."""
from collections import Counter
import csv
from pathlib import Path
import shutil
import sys

from compare import policy_counts
from focused import pair, write
from focused_audit import audit
from image_hint import MATRIX


def collect(root):
    assert (root/'passed').is_file()
    audit(root)
    rows=[]
    for trial in range(1,7):
        for arm in MATRIX:
            folder=root/'accepted'/f'{trial}-{arm}'
            native=arm in ('coupled','adaptive')
            with (folder/'cpu.csv').open() as f:
                cpu={name:float(user)+float(system) for name,user,system in csv.reader(f)}
            for rate in (10,50):
                case=('image' if native else 'imageView')+f'-4194304-{rate}'
                with (folder/(case+'.csv')).open() as f:
                    seq=list(csv.DictReader(f))
                assert len(seq)==60
                shared=[int(x['same']) for x in seq]
                assert shared[0] in (0,1) and all(i==1 for i in shared[1:])
                assert arm.endswith('auto') or shared[0]==1
                log=(folder/(case+'.log')).read_text()
                if arm=='adaptive':
                    policy_counts(log,arm)
                else:
                    assert 'wait-policy adaptive' not in log
                stack=arm if native else 'events' if arm.startswith('events') else 'route'
                variant='baseline' if native else 'reserved-view' if arm.endswith('hint') else 'view'
                assert all(int(x['prepare'])+int(x['delivery'])==int(x['total']) for x in seq)
                for key in ('prepare','delivery','total'):
                    for skip in (0,10):
                        values=[int(r[key])/1000 for r in seq[skip:]]
                        n,a,b=pair(values)
                        rows.append(dict(case=case,stack=stack,variant=variant,trial=trial,
                                         metric=key+('_steady_us' if skip else '_us'),
                                         frames=n,median=round(a,6),p95=round(b,6),first=values[0],
                                         first_shared=shared[0],shared=sum(shared),cpu_s=cpu[case]))
    return rows


if __name__=='__main__':
    root=Path(sys.argv[1])
    rows=collect(root)
    out=Path(__file__).resolve().parent/'adopted-results/image'
    out.mkdir(exist_ok=True)
    write(out/'launches.csv',rows)
    for name in ('inputs.json','attempts.jsonl','schedule.jsonl'):
        shutil.copy2(root/name,out/name)
    print(Counter((r['stack'],r['variant'],r['shared']) for r in rows if r['metric']=='delivery_us'))
