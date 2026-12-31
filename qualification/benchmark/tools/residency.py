"""Stage the retained campaign's bind mounts before starting any ROS processes."""
import base64
from contextlib import ExitStack, contextmanager
import hashlib
import json
from pathlib import Path
import shutil
import stat
import subprocess

from tools.io_guard import CONFIG_FILES


def sha(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


class Snapshot:
    """Deduplicate immutable files only within the snapshot, never against the lab."""

    def __init__(self, manifest):
        self.manifest = manifest
        self.files = {}
        self.used = 0

    def copy(self, src, dest, *, mutable=False):
        src, dest = Path(src), Path(dest)
        info = src.stat()
        if not stat.S_ISREG(info.st_mode):
            raise ValueError(src)
        digest = sha(src)
        key = digest, stat.S_IMODE(info.st_mode)
        if not mutable and key in self.files:
            dest.hardlink_to(self.files[key])
        else:
            if self.used + info.st_size > 4 * 2**30:
                raise ValueError('Runtime exceeds 4 GiB budget')
            shutil.copy2(src, dest)
            if sha(dest) != digest:
                raise ValueError(f'Copy mismatch {src}')
            self.used += info.st_size
            if not mutable:
                self.files[key] = dest
        print(json.dumps([str(src), str(dest), digest]), file=self.manifest)

    def tree(self, src, dest, *, mutable=False, omit=()):
        def skip(folder, names):
            return [n for n in names if Path(folder) / n in omit or n.endswith('.a')]
        shutil.copytree(src, dest, symlinks=True, ignore=skip,
                        copy_function=lambda a, b: self.copy(a, b, mutable=mutable))


@contextmanager
def redirected(path, target):
    """Redirect a generated link or private motion directory and restore it on exit."""
    backup = path.with_name(path.name + '.original')
    path.rename(backup)
    try:
        path.symlink_to(target)
        try:
            yield
        finally:
            path.unlink()
    finally:
        backup.rename(path)


def stage_config(image, fs, manifest):
    """Freeze the original network-none configuration without persisting its contents."""
    reader = """import base64, json, sys
from pathlib import Path
print(json.dumps({name: base64.b64encode((Path('/etc') / name).read_bytes()).decode()
                  for name in sys.argv[1:]}))
"""
    raw = subprocess.check_output([
        'docker', 'run', '--rm', '--network', 'none', '--read-only', '--user', '65534:65534',
        '--entrypoint', 'python3', image, '-IB', '-c', reader, *CONFIG_FILES])
    config = json.loads(raw)
    mounts = []
    for name in CONFIG_FILES:
        path = fs / 'etc' / name
        path.parent.mkdir(parents=True, exist_ok=True)
        content = base64.b64decode(config[name], validate=True)
        with path.open('xb') as stream:
            stream.write(content)
        path.chmod(0o444)
        print(json.dumps([f'{image}:/etc/{name}', str(path), sha(path)]), file=manifest)
        mounts.append(f'-v "{path}:/etc/{name}:ro"')
    return ' '.join(mounts)


@contextmanager
def stage(root, data):
    """Keep the same in-container paths, including dynamic overlay selection."""
    suite = root / 'resident6/suite'
    motion = root / 'resident6-motion'
    graphs = (suite / 'graph', suite / 'apps', motion)
    fs = data / 'runtime'
    fs.mkdir()
    roots = {Path((folder / 'rootfs').read_text().strip()) for folder in graphs}
    hooks = set()
    for file in (suite / 'env', suite / 'img/env'):
        env = dict(line.removeprefix('export ').split('=', 1) for line in file.read_text().splitlines())
        roots.add(Path(env['LYRICAL_ROOT']))
        hooks.add(Path(env['HOOK']).resolve(strict=True))
    base, = roots
    hook, = hooks
    road = Path((graphs[0] / 'road-prefix').read_text().strip())
    with ExitStack() as stack:
        with (root / 'runtime-files.jsonl').open('x') as manifest:
            snap = Snapshot(manifest)
            image, = {(folder / 'image').read_text().strip()
                      for folder in (suite, suite / 'img', *graphs)}
            config = stage_config(image, fs, manifest)
            # Omit build tools and development files. Keep the runtime independent
            # of the set of files that happened to be opened during warmup.
            omit = {base / 'usr' / p for p in ('include', 'src', 'libexec/gcc', 'lib/gcc',
                                               'lib/jvm', 'share/doc')}
            for name in ('usr', 'opt/ros/lyrical', 'etc/alternatives'):
                snap.tree(base / name, fs / name, omit=omit)
            snap.copy(base / 'etc/ld.so.cache', fs / 'etc/ld.so.cache')
            snap.copy(hook, fs / 'hook')
            snap.copy(Path(__file__).with_name('io_guard.py'), fs / 'guard.py')
            snap.tree(road, fs / 'road', omit={road / 'build/road' / f for f in ('clouds.bin', 'index.json')})
            for name in ('clouds.bin', 'index.json'):
                (fs / 'road/build/road' / name).hardlink_to(data / name)
            arms = [suite / n for n in ('coupled', 'pilot5', 'split', 'img/split', 'apps/native',
                                        'graph/old', 'graph/new', 'graph/native', 'graph/coupled')]
            arms.extend(root / ('full6-' + v) for v in 'UPLRVB')
            for arm in arms:
                if not arm.is_symlink():
                    raise ValueError(arm)
                target = fs / arm.relative_to(root)
                snap.tree(arm / 'ws/install', target / 'ws/install')
                if (arm / 'built').is_file():
                    snap.copy(arm / 'built', target / 'built')
                stack.enter_context(redirected(arm, target))
            for name in ('native', 'p5'):
                path = motion / name / 'ws/install'
                target = fs / path.relative_to(root)
                snap.tree(path, target, mutable=True)
                stack.enter_context(redirected(path, target))
            for script in (suite / 'data', suite / 'img/data', *(p / 'container' for p in graphs)):
                text = script.read_text().replace('docker run ', f'docker run {config} ')
                for var in ('$root/', '$LYRICAL_ROOT/'):
                    text = text.replace('-v "' + var, f'-v "{fs}/')
                text = text.replace('$HOOK:/libagnocast', f'{fs}/hook:/libagnocast')
                text = text.replace('$(cat road-prefix):/road:', f'{fs}/road:/road:')
                text = text.replace(str(Path(__file__).with_name('io_guard.py')), str(fs / 'guard.py'))
                for name in ('bench', 'scripts', 'probe', 'recording'):
                    source = script.parent / name
                    if source.is_dir():
                        target = fs / source.relative_to(root)
                        snap.tree(source, target, omit={source / 'results'})
                        text = text.replace(f'$PWD/{name}:', f'{target}:')
                script.write_text(text)
                subprocess.run(['bash', '-n', script], check=True)
        print(f'Staged {snap.used} runtime bytes in tmpfs', flush=True)
        yield
