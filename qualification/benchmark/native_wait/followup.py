"""Common retained-overlay safety checks for the four focused investigations."""
from contextlib import contextmanager
import fcntl
import json
import os
from pathlib import Path
import shutil
import tempfile
import time
from compare import c, HERE, REFERENCE, reference

BUILD = HERE.parents[2] / 'build'
EXPECTED = c.read(REFERENCE/'provenance.json')['candidate_rmw']['candidate']


@contextmanager
def session(lab, root, configure):
    assert __debug__ and not os.getenv('LD_PRELOAD') and not (lab/'STOP').exists()
    with (lab/'lock').open() as lock, tempfile.TemporaryDirectory(dir='/dev/shm') as tmp:
        fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
        assert (c.DRIVER/'refcnt').read_text().strip()=='0'
        assert shutil.disk_usage(tmp).free>12*2**30
        pilot=lab/'matched-dispatch/qualified-ws/install'/c.RMW
        assert c.digest(pilot)==EXPECTED
        _,road=c.prepare(lab,root,pilot)
        ref=reference()
        actual=c.read(root/'provenance.json')
        for k in ref.keys()-{'revision'}:
            assert actual[k]==ref[k],k
        configure(root)
        data=Path(tmp)
        c.configure(root,data)
        c.attach_memory(root,data,road)
        (root/'deadline').write_text(str(int(time.time()+7200)))
        with c.stage(root,data):
            yield data
        c.verify(lab)
        assert (c.DRIVER/'refcnt').read_text().strip()=='0'


def launch(root,data,job,phase,label):
    index=job[1]
    with (root/'schedule.jsonl').open('a') as f:
        print(json.dumps([index,label,phase,job]),file=f)
    print(label,flush=True)
    for attempt in range(3):
        key=f'{phase}-{attempt}'
        if c.attempt(root,data,job,index,key):
            if phase=='measure':
                return c.location(root,job)
            return root/'excluded'/f'{key}-{index}'/'output'
    return None
