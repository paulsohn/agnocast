"""Pin prepared inputs, excluding logs and links switched by the runner."""
from pathlib import Path as P
import hashlib, sys
suite=P('campaign/suite')
rmw='rmw_agnocast/lib/librmw_agnocast.so'
pilot=P('candidate-build/split/ws/install')
def digest(f):
    return hashlib.sha256(f.read_bytes()).hexdigest()
files=set()
def include(p):
    assert p.exists(),p
    files.update([p] if p.is_file() else [f for f in p.rglob('*') if f.is_file() and '__pycache__' not in f.parts])
for f in ('measure.json','smoke.json','data','img/data','img/probe','probe','recording/trial.py','recording/inside','env','image','img/env','img/image'):
    include(suite/f)
for name in ('check.py','motion.py','plan.py','run.py','seal.py','measure'):
    include(P('campaign')/name)
include(P('shared/guard.py'))
for d in (suite/'graph',suite/'apps',P('campaign-motion')):
    for f in ('container','image','rootfs','road-prefix','bench','graph.py','scripts'):
        include(d/f)
for p in [suite/key/'ws/install' for key in ('graph/old','graph/new','graph/coupled','graph/native','apps/native','pilot5','split','coupled','img/split')]:
    include(p)
for d in ('previous-crop','previous-sync','native-road/direct','application-road/p5','previous-build/split','candidate-build/split'):
    include(P(d)/'ws/install')
for p in (P('shared/motion.so'),P('startup-road/d1traffic-base-0/0-road-fine/native/road/plan')):
    include(p)
for v in 'UPLRVB':
    p=P('campaign-'+v)/'ws/install'
    assert digest(p/rmw)==digest(pilot/rmw),v
    assert digest(p/'road_edge/bin/edge')==digest(p/'road_edge/bin/source')
    include(p)
for p in (suite/'graph/new',suite/'split',suite/'img/split'):
    assert digest(p/'ws/install'/rmw)==digest(pilot/rmw)
assert digest(suite/'graph/old/ws/install'/rmw)==digest(suite/'pilot5/ws/install'/rmw)!=digest(pilot/rmw)
include(P(next(l.split('=',1)[1] for l in (suite/'env').read_text().splitlines() if l.startswith('export HOOK='))))
text=''.join(f'{digest(f)}  {f}\n' for f in sorted(files))
manifest=suite/'inputs.sha256'
if '--create' in sys.argv:manifest.write_text(text)
assert text==manifest.read_text(),'input drift'
print(len(files),'files',hashlib.sha256(text.encode()).hexdigest())
