"""Check the actual retained inputs and count positive application load observations."""
from collections import Counter
import json
from pathlib import Path
import subprocess
import sys
from compare import REFERENCE, c
from lane import LIB


def inventory(root):
    assert (root/'passed').exists()
    assert c.digest(root/'summary.csv')==c.digest(REFERENCE/'history/summary.csv')
    ref=c.read(REFERENCE/'provenance.json')['candidate_rmw']
    assert ref==c.read(root/'provenance.json')['candidate_rmw']
    symbols={}
    for overlay in ref['overlays']:
        install=root/'candidate'/overlay/'ws/install'
        assert c.digest(install/c.RMW)==ref['candidate']
        assert c.digest(install/c.TRANSPORT)==ref['transport']
        assert not list(install.rglob(LIB))
        for library in sorted(install.rglob('*__rosidl_storage_cpp.so')):
            sha=c.digest(library)
            if library.name in symbols:
                assert sha==symbols[library.name]['sha256']
                continue
            entries=subprocess.check_output(['nm','-D','--defined-only',library],text=True).splitlines()
            symbols[library.name]=dict(sha256=sha,types=sorted(
                x.split('rosidl_storage_v3__')[1] for x in entries if 'rosidl_storage_v3__' in x))
    for pkg,name in [('sensor_msgs','Imu'),('nav_msgs','Path'),('autoware_planning_msgs','Trajectory'),
                     ('nav_msgs','Odometry'),('autoware_perception_msgs','DetectedObjects'),
                     ('autoware_perception_msgs','TrackedObjects')]:
        assert name in symbols[f'lib{pkg}__rosidl_storage_cpp.so']['types']
    observations=Counter()
    for file in (root/'raw').rglob('usage.json'):
        hashes=c.read(file)['hashes']
        if ref['candidate'] not in hashes.values():
            continue
        loaded=[Path(k).name for k in hashes if k.endswith('__rosidl_storage_cpp.so')]
        for path,sha in hashes.items():
            if path.endswith('__rosidl_storage_cpp.so'):
                assert symbols[Path(path).name]['sha256']==sha
        observations[file.parent.parent.name.split('-')[1]+':'+','.join(sorted(loaded))]+=1
    return dict(overlays=ref['overlays'],companions=symbols,first_snapshot_counts=dict(sorted(observations.items())))


if __name__=='__main__':
    assert __debug__
    print(json.dumps(inventory(Path(sys.argv[1])),indent=2))
