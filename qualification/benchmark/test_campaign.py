"""Offline contract tests for the retained-overlay replay."""
from io import StringIO
import csv
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
from types import SimpleNamespace

from tools import campaign
from tools.io_guard import clean

GOOD = dict(tmpfs=True, exit=0, read_bytes=0, write_bytes=0, udp=dict(InErrors=0, RcvbufErrors=0, SndbufErrors=0))


class CampaignTest(unittest.TestCase):
    def test_workload_accounting(self):
        self.assertTrue(clean(dict(GOOD, bootstrap={'read_bytes': 8192})))
        for field in ('exit', 'read_bytes', 'write_bytes'):
            self.assertFalse(clean(dict(GOOD, **{field: 1})))
        for field in GOOD['udp']:
            self.assertFalse(clean(dict(GOOD, udp={**GOOD['udp'], field: 1})))
        self.assertFalse(clean(dict(GOOD, udp={})))

    def test_failed_launch_cannot_supply_retry(self):
        job = ['apps', 1, 'p6', 'road-fine', 'B', 'traffic']
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            dest = campaign.location(root, job)
            responses = iter([GOOD, dict(GOOD, read_bytes=8192), None, GOOD, GOOD])

            def dispatch(*args, **kwargs):
                dest.mkdir(parents=True)
                (dest / 'road').mkdir()
                (dest / 'road/physical_bytes').write_text('0')
                proof = next(responses)
                if proof:
                    (dest / 'io.json').write_text(json.dumps(proof))
                return SimpleNamespace(stdout=b'', returncode=0)

            with patch.object(campaign, 'check_resident'), patch.object(campaign.sp, 'run', dispatch):
                for phase, expected in [('warmup', True), ('measure', False), ('retry', False),
                                        ('retry-final', True)]:
                    self.assertEqual(campaign.attempt(root, root, job, 1, phase), expected)
                    self.assertEqual(dest.exists(), phase == 'retry-final')
                with self.assertRaises(ValueError):
                    campaign.attempt(root, root, job, 1, 'measure')
            self.assertEqual(len((root / 'attempts.jsonl').read_text().splitlines()), 4)

    def test_recompute_all_published_statistics(self):
        perf = campaign.HERE.parent / 'performance'
        with tempfile.TemporaryDirectory() as tmp:
            src, dst = Path(tmp) / 'launches.csv', Path(tmp) / 'summary.csv'
            with src.open('w') as out:
                for part in ('nonroad', 'road'):
                    with (perf / (part + '-launches.csv')).open() as f:
                        if part == 'road':
                            next(f)
                        out.writelines(f)
            campaign.summarize(src, dst)
            with (perf / 'combined.csv').open() as f, dst.open() as other:
                next(f)
                next(other)
                self.assertEqual(sorted(row[1:] for row in csv.reader(f)), sorted(csv.reader(other)))

    def test_endurance_interlock(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            with patch.object(campaign, 'DRIVER', root):
                (root / 'srcversion').write_text('EC5AE9753A89A370697274E')
                with self.assertRaisesRegex(ValueError, 'overnight'):
                    campaign.main(SimpleNamespace(lab=root, output=root / 'new', measure=True))
                self.assertFalse((root / 'new').exists())

    def test_only_reads_are_relaxed(self):
        self.assertTrue(clean(dict(GOOD, read_bytes=8192), warmup=True))
        for bad in (dict(exit=1), dict(write_bytes=4096), dict(udp={}), dict(read_bytes=-1)):
            self.assertFalse(clean(dict(GOOD, **bad), warmup=True))

    def test_all_warmups_precede_strict_qualification(self):
        jobs = [['apps', 1, 'zenoh', 'crop-straight-50', variant, 'fresh']
                for variant in ('B', 'U-ipc')]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            attempts = []

            def dispatch(command, **kwargs):
                job = json.loads(command[-1])
                dest = campaign.location(root, job)
                dest.mkdir(parents=True)
                warm = kwargs['env']['P6_WARMUP'] == '1'
                attempts.append((job[4], warm))
                reads = 4096 if warm or len(attempts) == 3 else 0
                (dest / 'io.json').write_text(json.dumps(dict(GOOD, read_bytes=reads)))
                return SimpleNamespace(stdout=b'', returncode=0)

            with patch.object(campaign, 'check_resident'), patch.object(campaign.sp, 'run', dispatch):
                campaign.warmup(root, root, jobs)
                campaign.qualify(root, root, jobs)
            self.assertEqual(attempts, [('B', True), ('U-ipc', True), ('B', False),
                                        ('B', True), ('B', False), ('U-ipc', False)])
            self.assertTrue((root / 'qualified').exists())
            self.assertFalse(any(campaign.location(root, j).exists() for j in jobs))

    def test_failed_qualification_prevents_measurement(self):
        jobs = [['payload', 1, 'route', 'matrix', 'baseline', 'fresh']]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            with patch.object(campaign, 'attempt', side_effect=[True, False] * 3) as launch:
                with self.assertRaisesRegex(ValueError, 'qualification'):
                    campaign.run_jobs(root, root, jobs)
                self.assertEqual(launch.call_count, 6)
                self.assertFalse((root / 'qualified').exists())

    def test_receive_buffer_preserves_discovery_and_rejects_drift(self):
        with tempfile.TemporaryDirectory() as tmp:
            script = Path(tmp) / 'inside'
            peers = '<Discovery><Peers><Peer Address="127.0.0.1"/></Peers></Discovery>'
            script.write_text("export CYCLONEDDS_URI='<CycloneDDS><Domain><General></General>"
                              + peers + "</Domain></CycloneDDS>'\n")
            campaign.configure_cyclone(script)
            campaign.configure_cyclone(script)
            self.assertEqual(script.read_text().count('<SocketReceiveBufferSize min="16MB"/>'), 1)
            self.assertIn(peers, script.read_text())
            script.write_text(script.read_text().replace('16MB', '4MB'))
            with self.assertRaises(ValueError):
                campaign.configure_cyclone(script)

    def test_stage_deduplicates_only_readonly_inputs(self):
        from tools.residency import Snapshot, redirected
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            file = root / 'original'
            file.write_bytes(b'x')
            snap = Snapshot(StringIO())
            for name in ('a', 'b', 'mutable'):
                snap.copy(file, root / name, mutable=name == 'mutable')
            self.assertTrue((root / 'a').samefile(root / 'b'))
            self.assertFalse(file.samefile(root / 'a'))
            with self.assertRaises(ValueError):
                with redirected(file, root / 'mutable'):
                    file.write_bytes(b'y')
                    raise ValueError()
            self.assertEqual(file.read_bytes(), b'x')
            self.assertEqual((root / 'a').read_bytes(), b'x')

    def test_mount_guard(self):
        from tools.io_guard import verify_mounts
        paths = '/usr /etc/alternatives /etc/ld.so.cache /opt/ros/lyrical /guard.py /ws/install /tmp /logs /probe /libagnocast_heaphook.so /baseline'
        lines = [f'1 2 3 / {p} ro - tmpfs shm ro' for p in paths.split()]
        verify_mounts(lines, False, True)
        with self.assertRaises(ValueError):
            verify_mounts([lines[0].replace('tmpfs', 'ext4'), *lines[1:]], False, True)
        with self.assertRaises(ValueError):
            verify_mounts(lines, True, False)

    def test_warm_separate_crop_processes(self):
        jobs = [['graph', 1, 'p6', 'sync-' + case, 'baseline', 'fresh']
                for case in ('nominal', 'regions')]
        self.assertEqual(campaign.preflight(jobs), jobs)

    def test_executor_pairs(self):
        jobs = [['graph', n, 'p6', 'cloud-cie-50-loan', 'baseline', 'fresh'] for n in (1, 2)]
        pairs = campaign.extend_plan(jobs)
        self.assertEqual([job[3] for job in pairs], ['cloud-cie-50-loan', 'cloud-single-50-loan',
                                                     'cloud-single-50-loan', 'cloud-cie-50-loan'])
        self.assertEqual(len(campaign.preflight(pairs)), 2)
        for stack in ('coupled', 'native', 'zenoh', 'cyclone'):
            self.assertIsNone(campaign.single_counterpart(['graph', 1, stack, 'cloud-cie-50-view']))
        with tempfile.TemporaryDirectory() as tmp:
            script = Path(tmp) / 'compose.py'
            script.write_text((campaign.HERE / 'runner/application/bench/compose.py').read_text())
            campaign.match_native_timeout(script)
            self.assertIn("'get_next_timeout_ms:=1'] if args.stack == 'native' else []", script.read_text())
            with self.assertRaises(ValueError):
                campaign.match_native_timeout(script)
