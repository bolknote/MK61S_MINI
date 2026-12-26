import csv
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import report


class UpdateGaps(unittest.TestCase):
    def setUp(self):
        directory = TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.path = Path(directory.name) / 'gaps.csv'

    def test_idle_step_is_part_of_the_next_gap(self):
        runs = report.read_trace(Path(__file__).with_name('lab.csv.gz'))
        self.assertEqual(report.update_gaps(self.path, runs), 2096)
        with self.path.open(newline='') as f:
            rows = list(csv.DictReader(f))
        self.assertFalse(any('1935' in (r['from'], r['to']) for r in rows))
        gap = next(r for r in rows if r['to'] == '1936')
        self.assertEqual((gap['from'], gap['target_us']), ('1934', '120000'))
        self.assertEqual([int(gap[col]) for col in ('A1_us', 'B1_us', 'B2_us', 'A2_us')],
                         [142891, 148133, 148302, 142492])
        for i, mode in enumerate(('A1', 'B1', 'B2', 'A2')):
            for gap in rows:
                first, last = int(gap['from']), int(gap['to'])
                steps = runs[i][first+1:last+1]
                self.assertEqual(sum(r['stamp_dt'] for r in steps), int(gap[mode + '_us']))
                self.assertEqual(sum(r['target'] for r in steps), int(gap['target_us']))

    def test_different_endpoints_do_not_produce_false_gaps(self):
        def make_run(middle):
            return [dict(frame=n, due=40*n, stamp=40*n+1, marker=marker)
                    for n, marker in enumerate(('show', middle, 'last', 'wait'))]

        a, b = make_run('last'), make_run('wait')
        self.assertEqual(report.update_gaps(self.path, [a, b, b, a]), 3)
        with self.path.open(newline='') as f:
            self.assertEqual(list(csv.reader(f))[1:], [
                ['0', '1', '40', '40', '', '', '40'],
                ['0', '2', '80', '', '80', '80', ''],
                ['1', '2', '40', '40', '', '', '40'],
            ])
        a[1]['stamp'] = 1
        with self.assertRaises(ValueError):
            report.update_gaps(self.path, [a, b, b, a])

    def test_ranking_only_compares_matching_display_endpoints(self):
        def block(middle, stamps):
            events = ('show', middle, 'show', 'last', 'last')
            return [dict(frame=n, due=40*n, stamp=t, marker=m)
                    for n, (t, m) in enumerate(zip(stamps, events))]

        a = block('last', (0, 40, 80, 120, 160))
        b1 = block('wait', (0, 41, 88, 140, 182))
        b2 = block('wait', (0, 40, 86, 136, 181))
        self.assertEqual(report.update_gaps(self.path, [a, b1, b2, a], 2), 2)
        with self.path.open(newline='') as f:
            self.assertEqual(list(csv.reader(f))[1:], [
                ['2', '3', '40', '40', '52', '50', '40', '10'],
                ['0', '2', '80', '', '88', '86', '', '6'],
            ])
        b2[1]['marker'] = 'last'
        self.assertEqual(report.update_gaps(self.path, [a, b1, b2, a], 2), 1)

    def test_section_includes_first_transition_and_counts_both_directions(self):
        def row(delta, begin_delta, phase, front, back):
            return dict(target=40000, stamp_dt=40000+delta, stamp_err=delta,
                        begin_err=begin_delta, phase=phase, front=front, back=back)

        block = [{}, row(11000, 2000, 13000, 32, 0), row(-11000, -2000, 2000, 0, 64)]
        self.assertEqual(report.interval_summary(block, 1, 2),
                         [80000, 80000, 0, 2, 22000, 4000, 13000, 96])
        self.assertEqual(report.interval_summary(block, 2, 2),
                         [40000, 29000, 0, 1, 11000, 2000, 2000, 64])
        for first, last in ((0, 2), (2, 1), (2, 3)):
            with self.assertRaises(ValueError):
                report.interval_summary(block, first, last)

    def test_deferred_marker_does_not_double_count_vm_work(self):
        run = [dict(stamp=100, returned=80),
               dict(ready=114, begin=130, stamp=146, returned=153, wait=-1,
                    target=40, stamp_err=6, stamp_dt=46, front=84, back=0, marker='last'),
               dict(ready=160, begin=191, stamp=191, returned=200, wait=198,
                    target=40, stamp_err=5, stamp_dt=45, front=20, back=0, marker='last')]
        self.assertEqual(report.phases(self.path, [run]*4, 4), 2)
        with self.path.open(newline='') as f:
            rows = list(csv.reader(f))[1:]
        self.assertEqual(rows[1][:10], ['1', 'B1', '40', '46', '0', '14', '16', '16', '20', ''])
        self.assertEqual(rows[6][:10], ['2', 'B2', '40', '45', '7', '7', '31', '0', '0', '7'])
        self.assertEqual(report.phases(self.path, [run]*4, 5), 1)
        run[1]['ready'] = 99
        with self.assertRaises(ValueError):
            report.phases(self.path, [run]*4, 0)

    def test_stalls_and_phases_use_the_same_two_replicates(self):
        runs = report.read_trace(Path(__file__).with_name('snap.csv.gz'))
        count = report.stalls(self.path, runs, report.LIMIT)
        with self.path.open(newline='') as f:
            frames = [row['frame'] for row in csv.DictReader(f)]
        self.assertEqual(report.phases(self.path, runs, report.LIMIT), count)
        with self.path.open(newline='') as f:
            rows = list(csv.DictReader(f))
        self.assertEqual([r['frame'] for r in rows], [n for n in frames for _ in range(4)])
        for r in rows:
            self.assertEqual(int(r['interval_us']), sum(int(r[k]) for k in (
                'prev_tail_us', 'to_ready_us', 'ready_to_begin_us', 'begin_to_stamp_us')))


if __name__ == '__main__':
    unittest.main()
