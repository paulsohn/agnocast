"""Run matched Pilot 5 qualification blocks on the frozen Lyrical fixture."""
import os
import csv
import fcntl
import hashlib
import itertools
import json
import re
import shutil
import statistics as st
import subprocess
import sys
import time
from pathlib import Path



ARMS = ('coupled', 'p5', 'native', 'cyclone', 'zenoh', 'zenoh_shm')
# Balanced six-treatment order. Each stack occupies every position once.
ORDERS = [tuple(ARMS[(i+j) % 6] for j in (0, 1, 5, 2, 4, 3))
          for i in (0, 3, 1, 4, 2, 5)]
CASES = [
    'micro-scalar-10-8', 'micro-scalar-50-8', 'micro-path-50-64', 'micro-path-50-512',
    'micro-image-50-65536', 'micro-image-10-4194304',
    *[f'cloud-{executor}-{hz}-{mode}' for executor, hz, mode in
      itertools.product(('single', 'cie'), (10, 50), ('plain', 'group'))],
    'cloud-cie-10-view', 'cloud-cie-50-view', 'cloud-cie-10-loan', 'cloud-cie-50-loan',
    'crop-straight-10', 'crop-straight-50', 'crop-branched-10', 'crop-branched-50',
    'sync-nominal', 'sync-regions', 'sync-fast', 'sync-pressure', 'road-fine', 'road-coarse',
]
SMOKE = ['micro-path-50-64', 'cloud-cie-50-group', 'cloud-single-10-plain',
         'cloud-cie-50-loan', 'cloud-cie-10-view', 'crop-branched-50', 'sync-fast', 'sync-pressure', 'road-coarse', 'micro-scalar-10-8', 'micro-image-50-65536']


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def rows(path):
    with path.open() as f:
        return list(csv.DictReader(f))


def metrics(folder, arm, case, frames):
    usage = json.loads((folder / 'usage.json').read_text())
    traffic = usage['loopback_bytes']
    if arm in ('zenoh', 'zenoh_shm'):
        (folder / 'loopback').write_text(str(traffic))
        arm = 'zenoh'
    libs = usage['hashes']
    prefix = Path(arm if arm in ('coupled', 'p5', 'native', 'legacy') else 'p5') / 'ws'
    for path, sha in libs.items():
        if path.startswith('/ws/'):
            require(digest(prefix / path[4:]) == sha, path)
    required = {'coupled':'libagnocast.so','native': 'libagnocast_client.so', 'cyclone': 'librmw_cyclonedds_cpp.so',
                'zenoh': 'librmw_zenoh_cpp.so'}.get(arm, 'librmw_agnocast.so')
    names = {Path(path).name for path in libs}
    require(required in names, (folder, names))
    if arm in ('coupled', 'p5', 'native', 'legacy', 'cpu'):
        require({'libagnocast_heaphook.so', 'libagnocast.so'} <= names, (folder, names))
    if arm == 'coupled':
        require('libagnocast_client.so' not in names, names)
    if arm in ('p5','legacy','cpu'):
        require(not {'librmw_cyclonedds_cpp.so', 'librmw_zenoh_cpp.so'} & names, names)
    require('/ws/install/rclcpp/lib/librclcpp.so' in libs and '/ws/install/rcl/lib/librcl.so' in libs, names)
    if case.startswith('cloud'):
        require('libprobe.so' in names, names)
    if case.startswith('road'):
        require('/ws/install/universe_sync_benchmark/lib/libuniverse_sync.so' in libs, names)
        log = (folder/'road/graph.log').read_text()
        require('/ws/install/universe_crop_benchmark/lib/libuniverse_crop.so' in libs, names)
    result = {}
    def add(key, ns):
        require(ns and min(ns) >= 0, key)
        result[key] = [len(ns), st.median(ns)/1000, st.quantiles(ns, n=100, method='inclusive')[94]/1000]
    if case.startswith('cloud'):
        for layout in (['ipc','fanout','mixed'] if case.endswith('group') else ['separate']):
            root = folder / 'cloud' / layout
            source = rows(root / 'source.csv')
            require(len(source) == frames, root)
            hz = int(case.split('-')[2])
            if frames == 60:
                rate = 49e9 / (int(source[-1]['ready_ns']) - int(source[10]['ready_ns']))
                require(abs(rate/hz - 1) < .05, (folder, rate))
            readers = ['reader'] + {'fanout':['second'], 'mixed':['recorder']}.get(layout, [])
            for reader in readers:
                data = rows(root / (reader + '.csv'))
                require(len(data) == frames, root)
                for stamp in ('ready','copy'):
                    values = [int(r[stamp+'_ns'])-int(s['ready_ns']) for r,s in zip(data,source)]
                    add(f'{layout}/{reader}/{stamp}', values[10 if frames == 60 else 1:])
    elif case.startswith('micro'):
        path, = (folder / 'sweep').glob('*.csv')
        data = rows(path)
        require([int(r['frame']) for r in data] == list(range(60)), folder)
        if arm in ('coupled', 'p5') and 'image' not in case and 'view' not in case:
            expected = '1' if 'scalar' in case else '0'
            require(all(r['same_storage'] == expected for r in data), (case, expected))
        for field in ('delivery_ns','total_ns'):
            add(field, [int(r[field]) for r in data[10:]])
    elif case.startswith('road'):
        path = folder/'road'
        road = json.loads((path/'result.json').read_text())
        with (path/'edge-sent.csv').open() as f:
            source = {stamp:(int(start),int(prepared)) for stamp,start,prepared,_ in csv.reader(f)}
        with (path/'edge-received.csv').open() as f:
            received = {stamp:(int(view),int(copy)) for stamp,view,copy,_ in csv.reader(f)}
        require(source.keys()==received.keys(), 'unmatched handoff')
        for idx,name in enumerate(('readable','private')):
            add(name,[received[t][idx]-source[t][1] for t in source])
        sent = {t:s[0] for t,s in source.items()}
        require(len(sent) == len(road['frames']) == ((152 if os.getenv("STARTUP")=="traffic" else 120) if frames == 60 else 20), folder)
        for stage,column in [('cloud',0),('cluster',3),('tracker',5)]:
            add(stage, [row[column]-sent[t] for t,row in road['frames'].items()])
    elif case.startswith('crop'):
        for suffix in (['','-tap'] if 'branched' in case else ['']):
            with (folder / ('output'+suffix+'.csv')).open() as f:
                data = list(csv.reader(f))
            require([int(r[0]) for r in data] == list(range(60)), folder)
            add(suffix or 'delivery', [int(r[1]) for r in data[10:]])
    else:
        log = folder.with_suffix('.log').read_text()
        data = re.findall(r'\bsample,(\d+),(\w+),(\d+)', log)
        require([int(r[0]) for r in data] == list(range(24)) and
                'verified 24 synchronized clouds' in log, folder)
        if case == 'sync-pressure':
            require(int(data[-1][2]) > 300_000_000, 'missing slow sink backlog')
        for group in ('all','full','partial'):
            add(group, [int(v) for i,g,v in data if int(i)>=2 and group in ('all',g)])
    return dict(metrics=result, loopback_bytes=traffic, cpu_s=usage['cpu_s'], peak_child_kib=usage['peak_child_kib'])


import os
def guard():
    require(Path('/sys/module/agnocast/srcversion').read_text().strip()=='EC5AE9753A89A370697274E','driver change')
    require(Path('/sys/module/agnocast/refcnt').read_text().strip()=='0','busy driver')
    require(Path('/sys/class/power_supply/ACAD/online').read_text().strip()=='1','AC removed')
    mem=dict(re.findall(r'^(\w+):\s+(\d+)',Path('/proc/meminfo').read_text(),re.M))
    require(int(mem['MemAvailable'])>8388608 and int(mem['SwapTotal'])==0,'memory')
    require(shutil.disk_usage('.').free>10*1024**3,'low disk')
    return time.clock_gettime(time.CLOCK_BOOTTIME)-time.monotonic()

def launch(root,k,case,arm,frames):
    folder=root/f'{k}-{case}'
    folder.mkdir(parents=True,exist_ok=True)
    dest=folder/arm
    report=dest/'result.json'
    if report.exists():
        return True
    require(not (root/'STOP').exists(),'stopped')
    before=guard()
    if dest.exists():
        rename=arm+'-failed-'+str(time.time_ns())
        dest.rename(folder/rename)
        if dest.with_suffix('.log').exists():
            dest.with_suffix('.log').rename(folder/(rename+'.log'))
    print(time.strftime('%FT%T'),folder,arm,flush=True)
    with dest.with_suffix('.log').open('w') as log:
        result=subprocess.run(['bash','container',arm,case,str(dest),str(frames)],stdout=log,stderr=subprocess.STDOUT)
    require(abs(guard()-before)<.2,'suspend')
    try:
        require(result.returncode==0,log.name)
        data=metrics(dest,arm,case,frames)
    except Exception as e:
        print('FAILED',folder,arm,e,flush=True)
        return False
    # The fixture has already replayed the bag and verified every payload.
    bags=list(dest.rglob('*.mcap'))
    data['bags']={str(x):x.stat().st_size for x in bags}
    temp=report.with_suffix('.tmp')
    temp.write_text(json.dumps(data,indent=2))
    temp.rename(report)
    for bag in bags: bag.unlink()
    return True

def plan(smoke):
    full=[x for x in CASES if not x.startswith('micro')]
    checking=['cloud-single-50-plain','cloud-cie-50-group','cloud-cie-50-loan','cloud-cie-10-view','crop-branched-50','sync-fast','sync-pressure','road-coarse']
    for k,order in enumerate(ORDERS[:1] if smoke else ORDERS):
        for case in (checking if smoke else (full if k%2==0 else reversed(full))):
            for arm in order:
                if case.endswith(('view','loan')) and arm!='p5':continue
                yield (k,case,arm,6 if smoke else 60)

if __name__=='__main__':
    for smoke in (True,False):
        jobs=list(plan(smoke))
        require(len(jobs)==len(set(jobs))==(38 if smoke else 672),len(jobs))
        root=Path('smoke' if smoke else 'measure')
        if '--plan' in sys.argv:
            print(root,len(jobs));continue
        root.mkdir(exist_ok=True)
        (root/'plan.json').write_text(json.dumps(jobs))
        failed=[]
        for job in jobs:
            if not launch(root,*job):
                failed.append(job)
                if len(failed)>=5:break
        (root/'failures.json').write_text(json.dumps(failed))
        require(not failed,failed)
        (root/'status').write_text('passed\n')
        print(root,'passed',len(jobs),flush=True)
