"""Run the local helper in a Lyrical userspace on Linux Docker Engine."""
import os
import sys
from pathlib import Path
import subprocess

HERE = Path(__file__).resolve().parent
IMAGE = 'rmw-agnocast-benchmark:lyrical'
DEVICE = Path("/dev/agnocast")
DRIVER = Path("/sys/module/agnocast")


def build(image):
    # Only send the recipe. Source trees, bags and host builds stay outside the image.
    with (HERE / 'Dockerfile').open('rb') as recipe:
        subprocess.run(['docker', 'build', '--tag', image, '-'], stdin=recipe, check=True)


def configure(parser):
    actions = parser.add_subparsers(dest='operation', required=True)
    for name, help_text in (
        ('build', 'Build a local benchmark image without copying the checkout.'),
        ('check', 'Verify the container and published data without launching nodes.'),
        ('shell', 'Open a regular user shell at the mounted checkout root.'),
    ):
        action = actions.add_parser(name, help=help_text)
        action.add_argument('--image', default=IMAGE)
        if name != 'build':
            action.add_argument('--with-driver', action='store_true',
                                help='pass the idle host device and disable external networking')
            action.add_argument('--data', type=Path, help='read-only Autoware data directory at /data')
            action.add_argument('--offline', action='store_true', help='use only loopback networking')


def command(args, root):
    if not (root / '.git').is_dir():
        raise ValueError('Use a full Git clone. Linked worktrees refer to Git metadata outside the mount.')
    options = ['docker', 'run', '--rm', '--init', '--user', f'{os.getuid()}:{os.getgid()}',
               '--mount', f'type=bind,src={root},dst=/pilot', '--workdir', '/pilot',
               '--env', 'HOME=/pilot/build/container-home', '--env', 'PYTHONDONTWRITEBYTECODE=1',
               '--env', 'OPENBLAS_NUM_THREADS=1', '--env', 'RMW_IMPLEMENTATION=rmw_cyclonedds_cpp',
               '--shm-size=4g', '--ulimit', 'memlock=536870912:536870912']
    if args.with_driver:
        if not DEVICE.is_char_device():
            raise ValueError('Missing /dev/agnocast. Follow the host driver steps in TUTORIAL.md.')
        if (DRIVER / 'refcnt').read_text().strip() != '0':
            raise ValueError('Agnocast driver is busy. Wait for existing users to finish.')
        options.extend(['--device', '/dev/agnocast', '--group-add', str(DEVICE.stat().st_gid)])
    if args.offline or args.with_driver or args.operation == 'check':
        options.extend(['--network', 'none'])
    if args.data:
        data = args.data.resolve(strict=True)
        if not data.is_dir():
            raise ValueError('--data must point to a directory')
        options.extend(['--mount', f'type=bind,src={data},dst=/data,readonly'])
    if args.operation == 'shell':
        options.append('-i')
        if sys.stdin.isatty():
            options.append('-t')
    return [*options, '--entrypoint', 'bash', args.image,
            'qualification/benchmark/tools/container.bash', args.operation,
            'device' if args.with_driver else 'no-device']


def run(args, root):
    if args.operation == 'build':
        return build(args.image)
    subprocess.run(command(args, root), check=True)
