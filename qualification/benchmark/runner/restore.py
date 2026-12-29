"""Expand the archived runners and check every file before writing a new directory."""
from argparse import ArgumentParser
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
PROVENANCE = HERE.parent / 'provenance'


def patch(folder, changes):
    subprocess.run(['git', 'apply', '--whitespace=nowarn', HERE / changes],
                   cwd=folder, check=True)


def expand(root):
    paths = json.loads((PROVENANCE / 'paths.json').read_text())
    original = {alias: name for name, alias in paths.items()}
    for group in ('shared', 'campaign', 'road-replay'):
        target = root / original[group]
        target.mkdir()
        for src in (HERE / group).iterdir():
            if src.suffix in ('.patch', '.json'):
                continue
            text = src.read_text()
            for alias, name in original.items():
                text = text.replace(alias, name)
            (target / src.name).write_text(text)

    for group in ('campaign', 'road-replay'):
        shutil.copyfile(PROVENANCE / (group + '.sha256'), root / (original[group] + '.sha256'))

    campaign = root / original['campaign'] / 'suite'
    replay = root / original['road-replay'] / 'suite'
    motion = root / (original['road-replay'] + '-motion')
    shutil.copytree(HERE / 'application', replay / 'apps')
    for name, target in [('graph', replay / 'graph'), ('motion', motion)]:
        shutil.copytree(replay / 'apps', target)
        (target / 'scripts/native.py').unlink()
        shutil.copyfile(HERE / name / 'road.launch.py', target / 'scripts/road.launch.py')
        patch(target, name + '/changes.patch')

    # Only the rerun supplied the accepted road timings. Recreate the original
    # launch environment separately for the non-road workloads.
    for name, folder in [('application', 'apps'), ('graph', 'graph')]:
        shutil.copytree(replay / folder, campaign / folder)
        patch(campaign / folder, 'campaign/' + name + '.patch')
    shutil.copytree(HERE / 'payload', campaign, dirs_exist_ok=True)
    shutil.copytree(HERE / 'payload', campaign / 'img')
    patch(campaign / 'img', 'image.patch')
    shutil.copytree(HERE / 'recording', campaign / 'recording')
    shutil.copyfile(HERE / 'campaign/previous.json', campaign / 'previous.json')
    shutil.copyfile(HERE / 'road-replay/measure.json', replay / 'measure.json')


def verify(root):
    paths = json.loads((PROVENANCE / 'paths.json').read_text())
    expected = {name + '.sha256' for name, alias in paths.items()
                if alias in ('campaign', 'road-replay')}
    for group in ('campaign', 'road-replay', 'additional'):
        for line in (PROVENANCE / (group + '.sha256')).read_text().splitlines():
            digest, name = line.split('  ', 1)
            if hashlib.sha256((root / name).read_bytes()).hexdigest() != digest:
                raise SystemExit(f'Runner mismatch in {name}')
            expected.add(name)
    actual = {str(p.relative_to(root)) for p in root.rglob('*') if p.is_file()}
    if actual != expected:
        raise SystemExit(f'Unexpected runner files: {sorted(actual ^ expected)}')
    print(f'Verified {len(expected)} archived runner files.')


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path, nargs='?', help='optional new directory')
    args = parser.parse_args()
    if args.output and args.output.exists():
        parser.error('choose a new output directory')
    with TemporaryDirectory() as tmp:
        root = Path(tmp)
        expand(root)
        verify(root)
        if args.output:
            shutil.copytree(root, args.output)
