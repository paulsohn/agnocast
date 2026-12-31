"""Check the default report, paired denominators and disclosure scope offline."""
import csv
from pathlib import Path
import subprocess
import unittest

HERE = Path(__file__).resolve().parent
PERF = HERE.parent / 'performance'


class PublicationTest(unittest.TestCase):
    def test_default_report(self):
        output = subprocess.check_output([HERE / 'benchmark', 'report'])
        self.assertEqual(output, (PERF / 'combined.csv').read_bytes())

    def test_current_rows(self):
        with (PERF / 'combined.csv').open() as stream:
            data = list(csv.DictReader(stream))
        table = {}
        for r in data:
            self.assertNotIn(r['stack'], ('oldroute','oldevents','p5','previous'))
            if r['case'].startswith('lane-'):
                self.assertEqual(r['campaign'], 'lane')
                if r['stack'] in ('route', 'events'):
                    self.assertEqual(r['variant'], 'visitor')
            if r['case'].startswith('cloud-'):
                self.assertEqual(r['campaign'], 'components')
                if r['stack'] == 'p6':
                    self.assertEqual(r['variant'], 'reserved-view')
            key = tuple(r[k] for k in ('campaign','section','case','start','stack','variant','metric'))
            self.assertNotIn(key, table)
            table[key] = r
        with (PERF / 'updated/pilot6-native-latency.csv').open() as stream:
            pairs = list(csv.DictReader(stream))
        for r in pairs:
            def lookup(prefix, section):
                return table[r['campaign'],section,r[prefix+'case'],r['start'],
                             r[prefix+'stack'],r[prefix+'variant'],r['metric']]
            pilot = lookup('', r['section'])
            native = lookup('native_', 'payload' if r['section']=='image' else r['section'])
            for k in ('median','p95'):
                self.assertEqual(float(r[k+'_us']), float(pilot[k]))
                self.assertEqual(float(r['native_'+k+'_us']), float(native[k]))
                self.assertAlmostEqual(float(r[k+'_ratio']), float(pilot[k])/float(native[k]), places=5)
        for control, hits in [('coupled',12),('adaptive',2)]:
            payload = [r for r in pairs if r['section']=='payload' and r['stack']=='route'
                       and r['metric']=='delivery_steady_us' and r['native_stack']==control
                       and not r['case'].startswith('image-')]
            views = [(r['case'], r['variant']) for r in payload if r['campaign']=='image']
            self.assertCountEqual(views, [(f'imageView-4194304-{hz}', variant)
                                          for hz in (10, 50) for variant in ('reserved-view', 'view')])
            # One representative per workload in the assessment. Keep both in the CSV.
            payload = [r for r in payload if r['variant'] != 'view']
            self.assertEqual(len({r['case'] for r in payload}), 13)
            self.assertEqual(len(payload), 13)
            self.assertEqual(sum(r['exceeds_1.20']=='neither' for r in payload), hits)
            cloud = [r for r in pairs if r['campaign']=='components'
                     and r['native_stack']==control and r['metric']=='ready_steady_us']
            self.assertEqual(len(cloud), 24)
            self.assertEqual([sum(float(r[k+'_ratio']) > 1.5 for r in cloud)
                              for k in ('median','p95')], [4,6] if control=='coupled' else [5,7])


if __name__ == '__main__':
    unittest.main()
