"""No Docker, ROS, or live driver required."""
from collections import Counter
import csv
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import compare as exp


class TestWait(unittest.TestCase):
    def test_balanced_order(self):
        positions, pairs = Counter(), Counter()
        for n in range(1, exp.ROUNDS + 1):
            arms = [arm for index, arm in exp.schedule() if index == n]
            self.assertEqual(set(arms), set(exp.ARMS))
            positions.update(enumerate(arms))
            pairs.update(zip(arms, arms[1:]))
        self.assertEqual(len(positions), 16)
        self.assertEqual(len(pairs), 12)
        self.assertEqual(set(positions.values()) | set(pairs.values()), {2})

    def test_wrong_receiver_or_inactive_policy_rejected(self):
        for arm, short in [('default', 0), ('fixed', 1000), ('adaptive', 850)]:
            self.assertEqual(exp.policy_counts(f'wait-policy {arm} 50 60 {short}', arm), short)
        for line in ('', 'default 50 60 0', 'adaptive 1 60 90', 'adaptive 50 59 99',
                     'adaptive 50 60 0'):
            with self.assertRaises(ValueError):
                exp.policy_counts('wait-policy ' + line, 'adaptive')

    def test_report_and_recovery(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            attempts = []

            def attempt(root, data, job, index, phase):
                arm = exp.os.environ['WAIT_ARM']
                attempts.append(arm)
                if len(attempts) == 1:
                    return False
                dest = exp.c.location(root, job)
                dest.mkdir(parents=True)
                (dest / 'passed').touch()
                (dest / 'io.json').write_text(json.dumps(dict(tmpfs=True, exit=0, read_bytes=0,
                    write_bytes=0, udp=dict(InErrors=0, RcvbufErrors=0, SndbufErrors=0))))
                with (exp.REFERENCE / 'history/summary.csv').open() as stream:
                    cases = {row['case'] for row in csv.DictReader(stream)
                             if row['section'] == 'payload' and row['stack'] == job[2]}
                with (dest / 'cpu.csv').open('w') as f:
                    for case in cases:
                        print(case, '1,2,3,4', sep=',', file=f)
                        ns = 1000 * (1 + exp.ARMS.index(arm))
                        (dest / (case + '.csv')).write_text('delivery,total\n99000,99000\n' +
                                                            f'{ns},{2*ns}\n' * 59)
                        short = int(arm != 'default')
                        (dest / (case + '.log')).write_text(f'wait-policy {arm} 50 60 {short}')
                return True

            with patch.object(exp.c, 'attempt', attempt), patch.dict(exp.os.environ):
                exp.trials(root, root, [(n, a, 'measure') for n, a in exp.schedule()])
            self.assertEqual(attempts.count('default'), 9)
            exp.report(root)
            with (root / 'comparison.csv').open() as f:
                rows = list(csv.DictReader(f))
            self.assertEqual(len(rows), 16 * 4)
            for row in rows:
                self.assertEqual(float(row['first_us']), 99)
                if row['arm'] == 'fixed':
                    self.assertEqual(float(row['pilot_over_arm_p95']), 2)
                    self.assertEqual(int(row['pilot_faster_median_rounds']), 0)
                if row['case'].startswith('imageView'):
                    self.assertTrue(row['native_case'].startswith('image-'))


if __name__ == '__main__':
    unittest.main()
