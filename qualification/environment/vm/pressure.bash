#!/usr/bin/env bash
# Bounded load inside a disposable 3 GiB guest. Do not infer fragmentation from RSS.
set -eo pipefail
source /opt/ros/lyrical/setup.bash
source install/local_setup.bash
export AGNOCAST_HOOK=/libagnocast_heaphook.so
export OPENBLAS_NUM_THREADS=1 AGNOCAST_NO_DISCOVERY_AGENT=1 AGNOCAST_BRIDGE_MODE=off
test -f /driver.id
python3 -u - <<'PY'
import os
from pathlib import Path
import subprocess as sp

def available():
    return int(next(line.split()[1] for line in Path('/proc/meminfo').read_text().splitlines()
                    if line.startswith('MemAvailable:')))

size = min(1536, available() // 1024 - 1024)
assert size > 0
pages = bytearray(size * 1024 * 1024)
print('Reserved MiB', size, 'remaining KiB', available())
local = dict(os.environ, LD_PRELOAD=os.environ['AGNOCAST_HOOK'], RMW_IMPLEMENTATION='rmw_agnocast')
for i in range(3):
    sp.run(['/ws/install/v3_reliability/bin/reliability', 'local'], cwd='/tmp', env=local,
           timeout=120, check=True)
    sp.run(['install/native_lifetime/bin/lifetime', 'fixed'],
           env=dict(os.environ, LD_PRELOAD=os.environ['AGNOCAST_HOOK'] + ':', ENABLE_AGNOCAST='1'),
           timeout=60, check=True)
    print('Completed pair', i + 1, 'remaining KiB', available())
PY
