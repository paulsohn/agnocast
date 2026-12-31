"""Offline contract tests for the retained-overlay replay."""
from io import StringIO
import base64
import csv
import json
import shutil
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

            with patch.object(campaign, 'check_resident'), patch.object(campaign.host_guard, 'dispatch', dispatch):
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
            with (perf / 'history/combined.csv').open() as f, dst.open() as other:
                next(f)
                next(other)
                self.assertEqual(sorted(row[1:] for row in csv.reader(f)), sorted(csv.reader(other)))

    def test_busy_driver_blocks_campaign_independently_of_endurance(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            with patch.object(campaign, 'DRIVER', root), patch.dict(campaign.os.environ, {}, clear=True):
                (root / 'srcversion').write_text('EC5AE9753A89A370697274E')
                (root / 'refcnt').write_text('1')
                with self.assertRaisesRegex(ValueError, 'Driver busy'):
                    campaign.main(SimpleNamespace(lab=root, output=root / 'new', measure=True, resume_from=None))
                self.assertFalse((root / 'new').exists())

    def test_stage_network_none_config(self):
        from tools.io_guard import CONFIG_FILES
        from tools.residency import stage_config
        raw = b'untouched fixture contents'
        response = json.dumps({k: base64.b64encode(raw).decode() for k in CONFIG_FILES})
        with tempfile.TemporaryDirectory() as tmp:
            fs, manifest = Path(tmp), StringIO()
            with patch('tools.residency.subprocess.check_output', return_value=response) as docker:
                mounts = stage_config('fixture', fs, manifest)
            self.assertIn('--network none', ' '.join(docker.call_args.args[0]))
            self.assertNotIn(raw.decode(), manifest.getvalue())
            for name in CONFIG_FILES:
                self.assertEqual((fs / 'etc' / name).read_bytes(), raw)
                self.assertIn(f':/etc/{name}:ro', mounts)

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
                (dest / 'loopback').write_text('100')
                warm = kwargs['env']['P6_WARMUP'] == '1'
                attempts.append((job[4], warm))
                reads = 4096 if warm or len(attempts) == 3 else 0
                (dest / 'io.json').write_text(json.dumps(dict(GOOD, read_bytes=reads)))
                return SimpleNamespace(stdout=b'', returncode=0)

            with patch.object(campaign, 'check_resident'), patch.object(campaign.host_guard, 'dispatch', dispatch):
                campaign.warmup(root, root, jobs)
                self.assertEqual(campaign.qualify(root, root, jobs), [])
            self.assertEqual(attempts, [('B', True), ('U-ipc', True), ('B', False),
                                        ('U-ipc', False), ('B', True), ('B', False)])
            self.assertFalse((root / 'qualified').exists())
            self.assertFalse(any(campaign.location(root, j).exists() for j in jobs))

    def test_local_failure_then_resume(self):
        jobs = [['payload', n, stack, 'matrix', 'baseline', 'fresh']
                for n in (1, 2) for stack in ('zenoh', 'route')]
        with tempfile.TemporaryDirectory() as tmp:
            def output(name):
                root = Path(tmp) / name
                root.mkdir()
                (root / 'provenance.json').write_text('{"revision":"test"}')
                (root / 'runtime-files.jsonl').write_text('["src","/runtime/fixture","sha"]')
                return root

            first, second = output('first'), output('second')
            launched = []

            def attempt(root, data, job, index, phase):
                if root == first and job[2] == 'zenoh':
                    self.assertTrue(phase.startswith(('qualify', 'warmup')))
                    return phase.startswith('warmup')
                if phase == 'measure':
                    launched.append(index)
                    dest = campaign.location(root, job)
                    dest.mkdir(parents=True)
                    (dest / 'io.json').write_text(json.dumps(GOOD))
                    dest.with_suffix('.log').write_text('samples')
                return True

            with patch.object(campaign, 'attempt', attempt), patch.object(campaign, 'finish') as finish:
                campaign.run_jobs(first, first, jobs)
                self.assertEqual(launched, [2, 4])
                self.assertEqual(campaign.read(first / 'incomplete.json')['missing'], [1, 3])
                self.assertFalse((first / 'qualified').exists())
                finish.assert_not_called()
                shutil.copytree(first / 'resident6', first / 'raw/resident6')
                with self.assertRaisesRegex(ValueError, 'checkpoint'):
                    campaign.restore(second, jobs, first)
                (first / 'resumable').touch()
                campaign.run_jobs(second, second, jobs, first)
                self.assertEqual(launched, [2, 4, 1, 3])
                self.assertEqual(campaign.read(second / 'resumed.json')['indices'], [2, 4])
                finish.assert_called_once_with(second, jobs)
                self.assertTrue((second / 'qualified').exists())
                other = output('changed')
                (other / 'provenance.json').write_text('{}')
                with self.assertRaisesRegex(ValueError, 'provenance'):
                    campaign.restore(other, jobs, first)
                other = output('runtime')
                (other / 'runtime-files.jsonl').write_text('["src","/runtime/fixture","changed"]')
                with self.assertRaisesRegex(ValueError, 'Runtime'):
                    campaign.restore(other, jobs, first)
                campaign.location(first / 'raw', jobs[1]).with_suffix('.log').write_text('altered')
                with self.assertRaisesRegex(ValueError, 'Changed results'):
                    campaign.restore(output('tampered'), jobs, first)

    def test_deferred_control_rechecks_shm(self):
        jobs = [['graph', 1, stack, 'sync-nominal', 'baseline', 'fresh']
                for stack in ('zenoh', 'zenoh_shm')]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            launches = []

            def attempt(root, data, job, index, phase):
                if phase.startswith(('warmup', 'qualify')):
                    return index != 1 or 'recover' in phase or phase == 'warmup-retry'
                launches.append(index)
                dest = campaign.location(root, job)
                dest.mkdir(parents=True)
                (dest / 'loopback').write_text('100' if index == 1 else '40' if phase == 'measure' else '10')
                dest.with_suffix('.log').touch()
                return True

            with patch.object(campaign, 'attempt', attempt), patch.object(campaign, 'finish') as finish:
                campaign.run_jobs(root, root, jobs)
                self.assertEqual(launches, [2, 1, 2])
                finish.assert_called_once_with(root, jobs)

    def test_zenoh_payload_outage_on_full_schedule(self):
        jobs = campaign.read(campaign.HERE.parent / 'performance/matched/measure.json')
        self.assertEqual(len(jobs), 1323)
        self.assertEqual(len(campaign.preflight(jobs)), 148)
        blocked = [i for i, job in enumerate(jobs, 1) if job[0] == 'payload' and job[2] == 'zenoh']
        self.assertEqual(len(blocked), 6)
        measured = []

        def dispatch(root, data, job, index, phase):
            if phase == 'qualify-recover-retry':
                self.assertEqual(len(measured), 1317)
            if phase in ('measure', 'retry', 'retry-final'):
                measured.append(index)
            return not (phase in ('qualify', 'qualify-repeat', 'qualify-final')
                        and job[0] == 'payload' and job[2] == 'zenoh')

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            with patch.object(campaign, 'attempt', dispatch), patch.object(campaign, 'finish') as finish:
                campaign.run_jobs(root, root, jobs)
                self.assertEqual(campaign.read(root / 'deferred.json')['indices'], blocked)
                self.assertEqual(measured[-6:], blocked)
                self.assertEqual(sorted(measured), list(range(1, 1324)))
                finish.assert_called_once_with(root, jobs)

    def test_interrupted_checkpoint_and_resume(self):
        jobs = [['payload', i, 'route', 'matrix', 'baseline', 'fresh'] for i in range(1, 31)]
        with tempfile.TemporaryDirectory() as tmp:
            def setup(name):
                out = Path(tmp) / name
                out.mkdir()
                (out / 'runtime-files.jsonl').write_text('["source","/runtime/sample","hash"]')
                (out / 'provenance.json').write_text('{}')
                return out

            root = setup('first')
            rerun = setup('recovery')
            measured = []

            def attempt(out, data, job, index, phase):
                if phase != 'measure':
                    return True
                if index == 29 and out == root:
                    raise RuntimeError('STOP')
                measured.append(index)
                dest = campaign.location(out, job)
                dest.mkdir(parents=True)
                (dest / 'io.json').write_text(json.dumps(GOOD))
                dest.with_suffix('.log').write_text('samples')
                return True

            with patch.object(campaign, 'attempt', attempt), patch.object(campaign, 'finish') as finish:
                with self.assertRaisesRegex(RuntimeError, 'STOP'):
                    campaign.run_jobs(root, root, jobs, checkpoints=True)
                finish.assert_not_called()
                self.assertEqual(campaign.read(root / 'checkpoint/incomplete.json')['missing'], [27, 28, 29, 30])
                shutil.rmtree(root / 'resident6')
                (root / 'checkpoint/next.json').write_text('{')
                measured.clear()
                campaign.run_jobs(rerun, rerun, jobs, root, checkpoints=True)
                self.assertEqual(measured, [27, 28, 29, 30])
                finish.assert_called_once()
                campaign.location(root / 'checkpoint/raw', jobs[0]).with_suffix('.log').write_text('bad')
                with self.assertRaisesRegex(ValueError, 'Changed results'):
                    campaign.restore(setup('changed'), jobs, root)

    def test_timed_checkpoint(self):
        jobs = [['payload', i, 'route', 'matrix', 'baseline', 'fresh'] for i in (1, 2)]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / 'runtime-files.jsonl').touch()
            (root / 'provenance.json').write_text('{}')
            for job in jobs:
                dest = campaign.location(root, job)
                dest.mkdir(parents=True)
                (dest / 'io.json').write_text(json.dumps(GOOD))
            archive = campaign.Checkpoints(root, jobs)
            archive.save({2})
            archive.save(set())
            self.assertEqual(len(archive.saved), 1)
            archive.last -= 301
            archive.save(set())
            self.assertEqual(len(archive.saved), 2)

    def test_host_recovery_and_limits(self):
        guard = campaign.host_guard
        self.assertIsNone(guard.condition(8000, 18, 74, True, True))
        for bad in [(5000, 18, 74, True, True), (8000, 10, 74, True, True),
                    (8000, 18, 95, True, True), (8000, 18, 65, False, True),
                    (8000, 18, 65, True, False)]:
            self.assertTrue(guard.condition(*bad))
        for bad in [(4000, 18, 74), (8000, 4, 74), (8000, 18, 98)]:
            with self.assertRaises(RuntimeError):
                guard.condition(*bad, True, True)
        with patch.object(guard, 'readiness', side_effect=['AC', None, 'AC', None, None, None]), \
                patch.object(guard.time, 'sleep') as sleep:
            guard.wait_ready(Path('.'))
            self.assertEqual(sleep.call_count, 5)

    def test_transient_host_event_excludes_one_launch(self):
        guard = campaign.host_guard
        for observations, clocks in [([None, 'display off'], [0, 0]), ([None, None], [0, 1])]:
            with patch.object(guard, 'readiness', return_value=None), patch.object(guard, 'sample', side_effect=observations[1:]), \
                    patch.object(guard, 'suspend_time', side_effect=clocks):
                rc = guard.dispatch(['true'], cwd=Path('.'), env={})
                self.assertEqual(rc.returncode, 125)

    def test_dispatch_timeout_requires_cleanup(self):
        guard = campaign.host_guard
        with patch.object(guard, 'readiness', return_value=None), patch.object(guard, 'sample', return_value=None), \
                patch.object(guard.sp, 'check_output', return_value=b'') as docker:
            rc = guard.dispatch(['sleep', '2'], cwd=Path('.'), env={}, timeout=.03)
            self.assertEqual(rc.returncode, 124)
            self.assertEqual(docker.call_count, 2)
            self.assertIn('label=agnocast.launch=', docker.call_args.args[0][-1])
            docker.side_effect = [b'container', b'still-running']
            with patch.object(guard.sp, 'run'), self.assertRaisesRegex(RuntimeError, 'still present'):
                guard.dispatch(['sleep', '2'], cwd=Path('.'), env={}, timeout=.03)

    def test_global_failure_propagates(self):
        job = ['payload', 1, 'route', 'matrix', 'baseline', 'fresh']
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            with patch.object(campaign, 'check_resident', side_effect=ValueError('Input page missing')):
                with self.assertRaisesRegex(ValueError, 'Input page'):
                    campaign.run_jobs(root, root, [job])
            self.assertFalse((root / 'incomplete.json').exists())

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
        from tools.io_guard import CONFIG_FILES, verify_mounts
        paths = '/usr /etc/alternatives /etc/ld.so.cache /opt/ros/lyrical /guard.py /ws/install /tmp /logs /probe /libagnocast_heaphook.so /baseline'
        paths += ''.join(' /etc/' + name for name in CONFIG_FILES)
        lines = [f'1 2 3 / {p} ro - tmpfs shm ro' for p in paths.split()]
        verify_mounts(lines, False, True)
        for name in ('hosts', 'resolv.conf'):
            with self.assertRaisesRegex(ValueError, name):
                verify_mounts([line.replace('tmpfs', 'ext4') if f' /etc/{name} ' in line else line
                               for line in lines], False, True)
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
