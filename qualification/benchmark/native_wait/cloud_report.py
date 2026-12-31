"""Per-launch PointCloud2 timing and identity evidence. Durations in microseconds."""
import csv,sys,json
from pathlib import Path
from statistics import median,quantiles
from collections import defaultdict
from contrasts import write

def read(d,name):
    with (d/(name+'.csv')).open() as f:
        rows=list(csv.DictReader(f))
    assert [int(x['seq']) for x in rows]==list(range(1,61))
    return rows[10:]

def summary(root):
    launches=[]
    by=defaultdict(list)
    for folder in sorted((root/'accepted').glob('*/*')):
        n,arm=folder.name.split('-')
        mode=folder.parent.name
        assert (folder/'cloud/passed').exists()
        for layout in ('ipc','fanout','mixed'):
            d=folder/'cloud'/layout
            src=read(d,'source')
            first=read(d,'reader')
            for name in ['reader']+{'fanout':['second'],'mixed':['recorder']}.get(layout,[]):
                reader=read(d,name)
                def diff(a,b,ka,kb):
                    return (int(a[ka+'_ns'])-int(b[kb+'_ns']))/1000
                vals=defaultdict(list)
                for s,r,f in zip(src,reader,first):
                    for key,row,k1,k2 in [('prepare',s,'ready','begin'),('send',s,'end','ready'),
                                         ('access',r,'ready','begin'),('copy',r,'copy','ready')]:
                        vals[key].append(diff(row,row,k1,k2))
                    for k in ('begin','ready','copy'):
                        vals[k+'_latency'].append(diff(r,s,k,'ready'))
                    vals['after_publish'].append(diff(r,s,'begin','end'))
                    vals['last'].append(max(diff(f,s,'ready','ready'),diff(r,s,'ready','ready')))
                    vals['skew'].append(abs(diff(r,f,'ready','ready')))
                    vals['post_first_copy'].append(diff(r,f,'begin','copy'))
                    if r.get('end_ns'):
                        vals['finish'].append(diff(r,s,'end','ready'))
                        vals['post_first_end'].append(diff(r,f,'begin','end'))
                    if r.get('faults'):
                        vals['faults'].append(int(r['faults']))
                row=dict(mode=mode,arm=arm,layout=layout,reader=name,trial=n,
                         payload=sum(s['payload']==r['payload'] for s,r in zip(src,reader)),
                         obj=sum(s['object']==r['object'] for s,r in zip(src,reader)),
                         ipc=sum(int(r['from_ipc'])==1 for r in reader),
                         views=sum(r['backend']=='agnocast' for r in reader))
                for k,v in vals.items():
                    row[k]=round(median(v),4)
                    row[k+'_p95']=round(quantiles(v,n=100,method='inclusive')[94],4)
                launches.append(row)
                by[mode,layout,name,arm].append(row)
    summaries=[]
    for (mode,layout,name,arm),g in sorted(by.items()):
        sample=g[0]
        s=dict(mode=mode,layout=layout,reader=name,arm=arm,n=len(g))
        for key in list(sample)[5:]:
            s[key]=round(median(x[key] for x in g),3)
        summaries.append(s)
        print(mode,layout,name,arm,len(g),*[round(s[k],1) for k in
            ('send','ready_latency','ready_latency_p95','copy','last','skew','post_first_copy','faults','finish','post_first_end') if k in s])
    if (root/'passed').exists():
        write(root/'cloud-launches.csv',launches)
        write(root/'cloud-summary.csv',summaries)

if __name__=='__main__':
    summary(Path(sys.argv[1]))
