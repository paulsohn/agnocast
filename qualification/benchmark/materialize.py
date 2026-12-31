"""Reconstruct the measured application sources without modifying the input repository."""
from argparse import ArgumentParser
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
REV = '62a5739d4d5a34f27f6aa15702c8ff59fa4d862c'
PACKAGE = Path('sensing/autoware_pointcloud_preprocessor')
PORTABLE = ['portable-processing']
LOANS = PORTABLE + ['publisher-loans']
BUFFER = LOANS + ['buffer-aware']
LAYERS = {
    'U': [], 'P': PORTABLE, 'L': LOANS, 'B': BUFFER + ['crop-endpoints'],
    'R': LOANS + ['reservation-only'], 'V': LOANS + ['views-only'],
    'motion': BUFFER + ['motion-stimulus'],
    'native': [], 'graph': [], 'graph-native': [],
}


def configure(root, variant):
    """Replay the source preparation from the benchmark CMake projects."""
    package = root / PACKAGE
    fixture = root / 'fixture'
    shutil.copytree(HERE / 'graph', fixture, dirs_exist_ok=True)
    if variant != 'graph':
        shutil.copytree(HERE / 'native/universe_crop_benchmark',
                        fixture / 'universe_crop_benchmark', dirs_exist_ok=True)
    if variant == 'native':
        shutil.copytree(HERE / 'native/universe_sync_benchmark',
                        fixture / 'universe_sync_benchmark', dirs_exist_ok=True)
        shutil.copytree(HERE / 'native/edge', root / 'source', dirs_exist_ok=True)

    crop = root / 'crop'
    crop.mkdir()
    shutil.copy(package / 'src/filter.cpp', crop)
    shutil.copy(package / 'src/crop_box_filter/crop_box_filter_node.cpp', crop / 'crop.cpp')
    apply = ['patch', '--batch', '--forward', '--no-backup-if-mismatch', '-p1', '-i']
    for name in (['region-stall', 'crop'] if variant == 'graph' else ['region-stall']):
        subprocess.run([*apply, fixture / 'universe_crop_benchmark' / (name + '.patch')],
                       cwd=crop, check=True)

    scripts = fixture / 'universe_sync_benchmark'
    dest = root / 'loan-input'
    headers = Path('autoware/pointcloud_preprocessor/concatenate_data')
    shutil.copytree(package / 'include' / headers, dest / headers)
    for name in ('concatenate_and_time_sync_node.cpp', 'combine_cloud_handler.cpp'):
        shutil.copy(package / 'src/concatenate_data' / name, dest)
    output = ['loan-output', 'stage-trace'] if variant == 'graph' else ['native']
    for name in ['inplace', 'loan-input', *output]:
        subprocess.run([*apply, scripts / (name + '.patch')], cwd=dest, check=True)
    if variant == 'native':
        subprocess.run([sys.executable, scripts / 'edit.py', dest, 'ON'], check=True)
        subprocess.run([sys.executable, scripts / 'direct.py', dest], check=True)


def main():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('universe', type=Path, help='Git clone containing Universe 0.53.2')
    parser.add_argument('variant', choices=LAYERS)
    parser.add_argument('output', type=Path, help='new directory')
    args = parser.parse_args()
    if args.output.exists():
        parser.error('choose a new output directory')
    with TemporaryDirectory() as tmp:
        root = Path(tmp)
        archive = root / 'input.tar'
        subprocess.run(['git', '-C', args.universe, 'archive', '-o', archive, REV, PACKAGE], check=True)
        subprocess.run(['tar', 'xf', archive], cwd=root, check=True)
        archive.unlink()
        shutil.copytree(HERE / 'fixture', root / 'fixture', ignore=shutil.ignore_patterns('host_cloud_view.hpp'))
        # The archived crop header includes this path relative to its fixture package.
        helper = root / 'experiments/rmw-agnocast/standalone/road/host_cloud_view.hpp'
        helper.parent.mkdir(parents=True)
        shutil.copyfile(HERE / 'fixture/host_cloud_view.hpp', helper)
        for name in ['universe-baseline', *LAYERS[args.variant]]:
            subprocess.run(['git', 'apply', '--whitespace=nowarn', HERE / 'patches' / (name + '.patch')],
                           cwd=root, check=True)
        if args.variant in ('native', 'graph', 'graph-native'):
            configure(root, args.variant)
        variants = json.loads((HERE / 'provenance/sources.json').read_text())
        inputs = {**variants['U'], **variants[args.variant]}
        for path, expected in inputs.items():
            if hashlib.sha256((root / path).read_bytes()).hexdigest() != expected:
                sys.exit(f'Source mismatch in {path}')
        shutil.copytree(root, args.output)
        print(f'{args.variant}: verified {len(inputs)} source files in {args.output}')


if __name__ == '__main__':
    main()
