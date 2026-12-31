"""Archive measurement guards and check replay equivalence across launches."""
from collections import Counter
from pathlib import Path
import json
import shutil
import sys
from focused import write,read


def road(root):
    signatures={}
    checks=[]
    for item in map(json.loads,(root/'observed.jsonl').read_text().splitlines()):
        if item['phase']!='measure':
            continue
        arm=item['arm']
        row=dict(index=item['index'],case=item['case'],arm=arm,library=item['sha'],
                 arrivals=sum(int(v[1]) for v in item['waits']),
                 shortened=sum(int(v[2]) for v in item['waits']))
        checks.append(row)
        if not item['bags']:
            continue
        path=root/'accepted'/f"{item['index']}-{arm}"
        d=path/'road'
        assert 'source_direct=1' in (d/'road_lidar.log').read_text()
        assert 'MCAP ' in (path/'launch.log').read_text()
        result=read(d/'result.json')
        # The fixture verifies each CRC against permutations of three LiDAR
        # blocks. Preserve its ordering freedom and compare widths by frame.
        key=item['case'].removesuffix('-traffic')
        sig=((d/'plan').read_text().splitlines()[-120:],
             [v[1] for _,v in sorted(result['frames'].items())][-120:])
        assert signatures.setdefault(key,sig)==sig,(key,arm)
    assert len(signatures)==3
    return checks


def audit(root):
    attempts=list(map(json.loads,(root/'attempts.jsonl').read_text().splitlines()))
    counts=Counter()
    for r in attempts:
        phase=r['phase'].split('-')[0]
        g=r['guard']
        counts[phase]+=1
        assert g['tmpfs'] and r['passed'] and r['code']==g['exit']==0,r
        assert not any(g['udp'].values()),r
        if phase!='warmup':
            assert g['read_bytes']==g['write_bytes']==0,r
    mem=min(int(x.split()[1]) for x in (root/'health').read_text().splitlines())
    print(root.name,counts,mem)
    return mem


if __name__=='__main__':
    out=Path('focused-results')
    root=Path(sys.argv[1])
    assert (root/'passed').exists()
    (out/'application-memory-mib').write_text(str(audit(root))+'\n')
    shutil.copy2(root/'attempts.jsonl',out/'application-attempts.jsonl')
    write(out/'application-inputs.csv',road(root))
