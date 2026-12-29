"""Offline checks for the public runner. No ROS, driver or benchmark traffic required."""
import csv
import io
import json
import os
from contextlib import redirect_stdout
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest.mock import call, patch
import runpy

from tools import container
from tools.execute import check_shm_logs
from tools.matrix import STACKS, plan
from tools.report import report
from tools.road import check_loan, edges, group_summary, stage


def options(**kwargs):
    defaults = dict(layer='middleware', action='run', middleware=','.join(STACKS),
                    rounds=3, variants='U,P,L,B', cases=None, full_road=False)
    return SimpleNamespace(**(defaults | kwargs))


class HelperTests(unittest.TestCase):
    def test_container_is_device_free_by_default(self):
        with TemporaryDirectory() as temp:
            root = Path(temp)
            args = options(operation='check', image='test', with_driver=False, offline=False, data=root)
            with self.assertRaisesRegex(ValueError, 'full Git clone'):
                container.command(args, root)
            (root / '.git').mkdir()
            cmd = container.command(args, root)
            self.assertNotIn('--device', cmd)
            self.assertNotIn('--privileged', cmd)
            self.assertNotIn('--ipc', cmd)
            self.assertIn('--shm-size=4g', cmd)
            self.assertIn('memlock=536870912:536870912', cmd)
            self.assertIn(f'type=bind,src={root},dst=/data,readonly', cmd)
            self.assertEqual(cmd[cmd.index('--network') + 1], 'none')
            args.operation = 'shell'
            self.assertNotIn('--network', container.command(args, root))
            args.offline = True
            self.assertIn('none', container.command(args, root))

    def test_container_device_requires_idle_driver(self):
        with TemporaryDirectory() as temp:
            root = Path(temp)
            (root / '.git').mkdir()
            args = options(operation='shell', image='test', with_driver=True, offline=False, data=None)
            with patch.object(container, 'DRIVER', root), patch.object(container, 'DEVICE') as device:
                device.is_char_device.return_value = False
                with self.assertRaisesRegex(ValueError, 'Missing'):
                    container.command(args, root)
                device.is_char_device.return_value = True
                device.stat.return_value.st_gid = 123
                (root / 'refcnt').write_text('1')
                with self.assertRaisesRegex(ValueError, 'busy'):
                    container.command(args, root)
                (root / 'refcnt').write_text('0')
                cmd = container.command(args, root)
                self.assertEqual(cmd[cmd.index('--network') + 1], 'none')
                self.assertEqual(cmd[cmd.index('--device') + 1], '/dev/agnocast')
                self.assertEqual(cmd[cmd.index('--group-add') + 1], '123')

    def test_hook_exports_only_the_preload_library(self):
        here = Path(__file__).resolve().parent
        entry = runpy.run_path(str(here / 'benchmark'))['main']

        def cargo(*args, cwd):
            self.assertEqual(args, ('cargo', 'build', '--release', '--locked',
                                    '--target-dir', 'target', '--offline'))
            self.assertEqual((cwd / 'Cargo.lock').read_bytes(),
                             (here / 'tools/heaphook/Cargo.lock').read_bytes())
            self.assertFalse((cwd / '.cargo').exists())
            release = cwd / 'target/release'
            release.mkdir(parents=True)
            (release / 'libagnocast.so').write_bytes(b'stub')
            (release / 'libagnocast_heaphook.so').write_bytes(b'hook')

        with TemporaryDirectory() as temp, patch.dict('os.environ', {}, clear=True), \
                patch('sys.argv', ['benchmark', 'build-heaphook', '--offline', '--output', temp]), \
                patch.dict(entry.__globals__, run=cargo), redirect_stdout(io.StringIO()) as log:
            entry()
            hook = Path(temp) / 'libagnocast_heaphook.so'
            self.assertEqual(list(Path(temp).iterdir()), [hook])
            self.assertEqual(hook.read_bytes(), b'hook')
            self.assertIn('SHA-256', log.getvalue())
            with self.assertRaisesRegex(SystemExit, 'overwrite'):
                entry()

    def test_driver_build_only(self):
        here = Path(__file__).resolve().parent
        entry = runpy.run_path(str(here / 'benchmark'))['main']
        with TemporaryDirectory() as temp:
            root = Path(temp)
            headers = root / 'headers'
            headers.mkdir()
            (headers / 'Makefile').touch()
            output = root / 'out'
            def make(*args):
                self.assertEqual(args[:3], ('make', '-C', headers))
                self.assertEqual(args[4:], ('modules',))
                stage = Path(args[3].removeprefix('M='))
                abi = stage / 'agnocast_ioctl_abi.h'
                self.assertFalse(abi.is_symlink())
                self.assertIn('AGNOCAST_HAS_DEFERRED_HISTORY_CMD', abi.read_text())
                (stage / 'agnocast.ko').write_bytes(b'test')

            def field(cmd, text):
                self.assertEqual(cmd[:2], ['modinfo', '-F'])
                return {'version': '3.0.0', 'srcversion': 'ABC', 'vermagic': os.uname().release}[cmd[2]]

            with patch.dict('os.environ', {}, clear=True), \
                    patch('sys.argv', ['benchmark', 'build-driver', '--output', str(output)]), \
                    patch.dict(entry.__globals__, run=make, HEADERS=headers, DRIVER=root / 'inactive'), \
                    patch('subprocess.check_output', side_effect=field), redirect_stdout(io.StringIO()) as log:
                entry()
                self.assertIn('sudo insmod', log.getvalue())
                self.assertIn('--driver-id ABC', log.getvalue())
                with self.assertRaisesRegex(SystemExit, 'overwrite'):
                    entry()
                self.assertEqual((output / 'agnocast.ko').read_bytes(), b'test')
                (root / 'inactive').mkdir()
                (root / 'inactive/srcversion').write_text('ABC')
                (output / 'agnocast.ko').unlink()
                with redirect_stdout(io.StringIO()) as active:
                    entry()
                self.assertNotIn('sudo', active.getvalue())
                self.assertIn('matches', active.getvalue())

    def test_build_arguments(self):
        here = Path(__file__).resolve().parent
        entry = runpy.run_path(str(here / 'benchmark'))['main']
        info = dict(arms=['coupled', 'split'], variants=['B', 'graph-native', 'native'],
                    full_road=True, logger_source=True)
        ws = here / 'workspace'
        with patch.dict('os.environ', {'ROS_DISTRO': 'lyrical'}, clear=True), \
                patch('sys.argv', ['benchmark', 'build', '--workspace', str(ws)]), \
                patch.dict(entry.__globals__, manifest=lambda _: info, verify_source=lambda _: None), \
                patch('subprocess.run') as run:
            entry()
        self.assertEqual(run.call_args_list, [
            call(('bash', here / 'tools/build.bash', ws, *info['arms']), check=True),
            call(('bash', here / 'tools/apps.bash', ws, 'full-road', *info['variants']), check=True),
            call(('bash', here / 'tools/downstream.bash', ws), check=True),
        ])

    def test_native_controls_are_not_repeated_for_each_variant(self):
        jobs = plan(options(layer='application', cases='sync', rounds=1))['jobs']
        self.assertEqual(len(jobs), 18)
        self.assertEqual([(j['middleware'], j['variant']) for j in jobs[:2]],
                         [('coupled', 'graph-native'), ('split', 'native')])

    def test_replay(self):
        jobs = plan(options(layer='replay', full_road=True, cases='fine-traffic'))['jobs']
        self.assertEqual(len(jobs), 54)
        self.assertTrue(all(j['frames'] - j['skip'] == 120 for j in jobs))
        with TemporaryDirectory() as temp:
            root = Path(temp)
            stage(root)
            for script in root.glob('*.py'):
                compile(script.read_text(), str(script), 'exec')
            self.assertNotIn('/edge/bin/source', (root / 'drive.py').read_text())
            source, handoff = edges(root / 'native/overlay/install', 'native')
            self.assertEqual(source, root / 'native/producer/install/road_edge/bin/edge')
            self.assertNotEqual(source, handoff)

    def test_duplicate_or_unknown_cases(self):
        for cases in ('fake', 'path-50,path-50'):
            with self.assertRaises(ValueError):
                plan(options(cases=cases))

    def test_handoff_diagnostics(self):
        with TemporaryDirectory() as temp:
            root = Path(temp)
            self.assertEqual(group_summary(root), '')
            (root / 'edge-sent.csv').write_text('100,0\n200,0\n300,0\n')
            (root / 'edge-received.csv').write_text('100,0\n100,0\n300,0\n400,0\n')
            self.assertIn('missing=[1] repeated=[0] unknown=1', group_summary(root))

    def test_loan_evidence(self):
        with TemporaryDirectory() as temp:
            log = Path(temp) / 'producer.log'
            log.write_text('source_direct=0\n')
            job = dict(middleware='rmw_agnocast', variant='U')
            check_loan(job, log)
            with self.assertRaises(ValueError):
                check_loan(job | dict(variant='B'), log)
            log.write_text('source_direct=1\n')
            check_loan(job | dict(variant='L'), log)
            check_loan(dict(middleware='split', variant='native'), log)
            with self.assertRaises(ValueError):
                check_loan(dict(middleware='zenoh_shm', variant='B'), log)

    def test_zenoh_provider_failure_invalidates_delivery(self):
        with TemporaryDirectory() as temp:
            root = Path(temp)
            (root / 'road').mkdir()
            (root / 'launch.log').write_text('20 frames delivered')
            check_shm_logs(root)
            (root / 'road/cluster.log').write_text('Error creating lazy ShmProvider')
            with self.assertRaisesRegex(ValueError, 'cluster.log'):
                check_shm_logs(root)

    def test_report(self):
        schedule = plan(options(middleware='coupled,rmw_agnocast', cases='path-50', rounds=2))
        with TemporaryDirectory() as temp:
            root = Path(temp)
            (root / 'plan.json').write_text(json.dumps(schedule))
            for job in schedule['jobs']:
                folder = root / job['id']
                folder.mkdir()
                scale = 1000 if job['middleware'] == 'coupled' else 1200
                record = dict(job=job, status='accepted', io=dict(read_bytes=0, write_bytes=0),
                              ns=dict(delivery=[100 * scale] * 10 + [scale] * 50))
                file = folder / 'result.json'
                file.write_text(json.dumps(record))
            output = io.StringIO()
            with redirect_stdout(output):
                report(root, None)
            rows = list(csv.DictReader(io.StringIO(output.getvalue())))
            self.assertEqual(len(rows), 4)
            self.assertEqual(float(rows[-1]['median_vs_coupled']), 1.2)
            self.assertEqual(float(rows[-1]['p95_us']), 1.2)
            self.assertEqual(float(rows[-1]['first_us']), 120)
            record['io']['read_bytes'] = 8192
            file.write_text(json.dumps(record))
            with self.assertRaises(ValueError):
                report(root, None)
            file.unlink()
            with self.assertRaises(ValueError):
                report(root, None)


if __name__ == '__main__':
    unittest.main()
