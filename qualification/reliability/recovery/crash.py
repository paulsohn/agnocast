"""Exercise publisher teardown and peer death inside a disposable guest."""
import os
from pathlib import Path
import subprocess as sp
import tempfile
import time

probe = '/ws/install/v3_reliability/bin/reliability'
env = dict(os.environ, LD_PRELOAD=os.environ['AGNOCAST_HOOK'])


def wait(condition, name, children=()):
    deadline = time.monotonic() + 12
    while not condition():
        if time.monotonic() > deadline or any(p.poll() is not None for p in children):
            raise RuntimeError(f'{name} failed, exits={[p.poll() for p in children]}')
        time.sleep(.01)


def pair(case):
    print('Starting', case)
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        reader = sp.Popen([probe, 'missing' if case == 'missing' else 'reader'], cwd=tmp, env=env)
        writer = sp.Popen([probe, 'writer'], cwd=tmp, env=env)
        both = [reader, writer]
        pool = Path(f'/dev/shm/agnocast@{writer.pid}')
        hidden = pool.with_suffix('.hidden')
        try:
            for name in ('writer', 'reader'):
                wait((folder/name).exists, name, both)
            if case == 'missing':
                pool.rename(hidden)
            (folder/'send').touch()
            if case == 'missing':
                if reader.wait(12):
                    raise RuntimeError('missing pool was not rejected')
                hidden.rename(pool)
            else:
                wait((folder/'held').exists, 'held', both)
                victim = writer if case == 'owner' else reader
                victim.kill()
                if victim.wait(5) != -9:
                    raise RuntimeError('unexpected exit')
                # The mapped loan must remain readable after its owner dies.
                time.sleep(1.2)
            (folder/'finish').touch()
            for child in both:
                if child.poll() != -9 and child.wait(10):
                    raise RuntimeError(f'{case}: {child.args} failed')
        finally:
            for child in both:
                if child.poll() is None:
                    child.kill()
                    child.wait()
        wait(lambda: all(not Path(f'/dev/shm/agnocast@{p.pid}').exists() for p in both), 'unlink')
    print('Passed', case)


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as tmp:
        sp.run([probe, 'local'], env=env, cwd=tmp, timeout=150, check=True)
    for case in ('owner', 'reader', 'missing'):
        pair(case)
