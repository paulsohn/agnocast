"""Audit matched component layouts and compare the same frames across stacks."""
import csv
import json
import re
import sys
from pathlib import Path
from statistics import median, quantiles
from adopted import ARMS, c
from cloud_report import summary, write


def check(folder, hashes, aliases=None):
    trial, arm = folder.name.split('-')
    if aliases:
        arm = aliases.get(arm, arm)
    mode = folder.parent.name
    cfg = c.read(folder / 'cloud/config.json')
    assert cfg['executor'] == mode.split('-')[0]
    pilot = c.read(folder.parents[2] / 'provenance.json')['candidate_rmw']
    native = arm in ('native','adaptive','nremote','aremote')
    adaptive = arm in ('adaptive','aremote')
    assert cfg['frames'] == 60 and cfg['srcversion'] == 'EC5AE9753A89A370697274E'
    assert cfg['loan'] == (arm in ('remote','loan'))
    assert cfg['view'] == (cfg['loan'] or arm == 'record')
    assert cfg['stack'] == ('native' if native else 'agnocast')
    assert c.read(folder / 'result.json')['bags']
    for layout in ('ipc','fanout','mixed'):
        d = folder / 'cloud' / layout
        for f in d.glob('*.json'):
            libs = c.read(f)
            def loaded(name):
                found = [h for p,h in libs.items() if Path(p).name == name]
                assert len(found) == 1, f
                return found[0]
            assert loaded('libprobe.so') == hashes['coupled' if native else 'new']
            if native:
                assert loaded('libagnocast.so') == hashes['adaptive' if adaptive else 'native']
            else:
                assert loaded('librmw_agnocast.so') == pilot['candidate']
                assert loaded('libagnocast.so') == pilot['transport']
        waits = []
        for f in d.glob('*.log'):
            waits.extend(re.findall(r'wait-policy adaptive (\d+) (\d+) (\d+)', f.read_text()))
        assert bool(waits) == adaptive, d
        arrivals = sum(int(x[1]) for x in waits)
        shortened = sum(int(x[2]) for x in waits)
        if adaptive:
            assert arrivals == (60 if layout == 'ipc' else 120), (d, waits)
            capped = mode.startswith('single') and arm == 'adaptive'
            assert sum(int(count) for timeout,count,_ in waits if timeout == '1') == (
                (60 if layout != 'fanout' else 120) if capped else 0)
            for timeout, count, short in waits:
                assert (int(short) > 0) == (timeout == '50'), (d, waits)
        with (d / 'source.csv').open() as stream:
            src = list(csv.DictReader(stream))
        def ready(r):
            return int(r['ready_ns'])
        hz = 49e9 / (ready(src[-1]) - ready(src[10]))
        assert abs(hz / int(mode.split('-')[1]) - 1) < .05
        readers = ['reader'] + {'fanout':['second'],'mixed':['recorder']}.get(layout,[])
        assert len(list(d.glob('*.json'))) == (1+len(readers) if arm.endswith('remote') else 1+int(layout=='mixed'))
        rows = []
        for name in readers:
            with (d / (name+'.csv')).open() as stream:
                rows.append(list(csv.DictReader(stream)))
            for s,r in zip(src,rows[-1],strict=True):
                local = arm in ('ipc','record') and name != 'recorder'
                view = cfg['loan'] or (arm == 'record' and name == 'recorder')
                assert (int(r['from_ipc']) == 1) == local
                assert (r['backend'] == 'agnocast') == view
                assert (r['payload'] == s['payload']) == (local or native or cfg['loan'])
                assert int(r['end_ns']) >= int(r['copy_ns']) >= ready(r)
        entry = dict(mode=mode,trial=trial,arm=arm,layout=layout,hz=round(hz,3),
                     arrivals=arrivals,shortened=shortened)
        if len(rows)>1:
            # Rank the earliest callback on each frame before taking quantiles.
            first=[(min(ready(r[i]) for r in rows)-ready(s))/1000 for i,s in enumerate(src)]
            entry.update(first_reader=median(first[10:]),
                         first_reader_p95=round(quantiles(first[10:],n=100,method='inclusive')[94],4))
        else:
            entry.update(first_reader='',first_reader_p95='')
        for key in ('ready','copy','end'):
            times = [(max(int(r[i][key + '_ns']) for r in rows)-ready(s))/1000 for i,s in enumerate(src)]
            entry[key+'_first'] = times[0]
            entry[key] = median(times[10:])
            entry[key+'_p95'] = round(quantiles(times[10:],n=100,method='inclusive')[94],4)
        yield entry


def report(root):
    assert __debug__ and (root/'passed').is_file()
    hashes = c.read(root/'inputs.json')
    blocks = sorted((root/'accepted').glob('*/*'))
    attempts = [json.loads(x) for x in (root/'attempts.jsonl').read_text().splitlines()]
    strict = [a for a in attempts if a['passed'] and not a['phase'].startswith('warmup')]
    assert all(c.clean(a['guard']) for a in strict)
    assert len(blocks) == sum(a['phase'].startswith('measure') for a in strict)
    assert len(blocks) == 4 * 4 * len(ARMS)
    assert {f.parent.name for f in blocks} == {'cie-50','single-50','cie-10','single-10'}
    write(root/'usage.csv', [dict(mode=f.parent.name,trial=f.name.split('-')[0],arm=f.name.split('-')[1],
                                  cpu_s=c.read(f/'usage.json')['cpu_s']) for f in blocks])
    stats = [row for block in blocks for row in check(block,hashes)]
    write(root/'completion.csv',stats)
    summary(root)
    with (root/'cloud-launches.csv').open() as stream:
        individual = list(csv.DictReader(stream))
    results = []
    for mode,layout in sorted({(x['mode'],x['layout']) for x in stats}):
        for role in ['all'] + (['reader','recorder'] if layout=='mixed' else []):
            def values(arm,metric):
                rows = stats if role=='all' else individual
                group = {int(x['trial']):float(x[metric]) for x in rows
                         if (x['mode'],x['layout'],x['arm'])==(mode,layout,arm) and x.get('reader','all')==role}
                assert set(group) == {1,2,3,4}
                return [group[i] for i in sorted(group)]
            for arm in ARMS:
                remote = arm.endswith('remote')
                controls = ('nremote','aremote') if remote else ('native','adaptive')
                row = dict(mode=mode,layout=layout,role=role,arm=arm)
                for suffix in ('','_p95'):
                    metric = ('ready' if role=='all' else 'ready_latency') + suffix
                    samples = values(arm,metric)
                    k = 'p95' if suffix else 'median'
                    row[k] = round(median(samples),3)
                    for name,ref in zip(('original','adaptive'),controls):
                        control = values(ref,metric)
                        row[k+'_vs_'+name] = round(median(samples)/median(control),4)
                        row[k+'_over_1.5_'+name] = sum(a>1.5*b for a,b in zip(samples,control))
                results.append(row)
    write(root/'ratios.csv',results)


if __name__ == '__main__':
    report(Path(sys.argv[1]))
