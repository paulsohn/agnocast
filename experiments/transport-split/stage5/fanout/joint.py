"""Compare time to both views and both copies regardless of callback order."""
import csv
import sys
from pathlib import Path
import numpy as np

for name in sys.argv[1:]:
    with Path(name).open() as f:
        rows = list(csv.DictReader(f))
    for root in dict.fromkeys(r['root'] for r in rows):
        values = [r for r in rows if r['root']==root]
        repeats = 1 if values[0]['block']=='-1' else 2
        columns = ['ready50','ready95','complete50','complete95','gap']
        a,b = [np.array([[float(r[c]) for c in columns] for r in values
                         if r['arm']==arm]).reshape(-1,repeats,len(columns)).mean(axis=1)
               for arm in 'AB']
        print(root, *columns)
        print('B/A', *np.median(b/a,axis=0).round(4))
        print('B-A us', *np.median(b-a,axis=0).round(3))
