#!/usr/bin/env python3
"""Tests for the history checker in analyze.py. Each history breaks one check."""

import gzip
import json
import os
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import analyze  # noqa: E402
from analyze import Op  # noqa: E402

P1, P2 = 'pre:1', 'pre:2'  # pre-fill messages: no Append in the log
A1, A2 = 'c1:1', 'c2:1'


def append(token, start, end, outcome='ok', channel='0'):
    return Op('A', token, channel, start, end, outcome, 1, 0, [])


def get(tokens, start, end, channel='0', outcome='ok'):
    return Op('G', 'r:{}'.format(start), channel, start, end, outcome, 1, len(tokens),
              list(tokens))


def checks(ops, finals):
    return sorted({v.check for v in analyze.check_history(ops, finals).violations})


# A1 runs [10, 20] and A2 runs [30, 40]; the final read comes at 100.
APPENDS = [append(A1, 10, 20), append(A2, 30, 40)]
FINAL = [get([P1, P2, A1, A2], 100, 101)]


class ParseTest(unittest.TestCase):
    def test_append(self):
        op = analyze.parse_op('A 00000000000000ab 7 3 100 250 ok 2\n')
        self.assertEqual((op.kind, op.token, op.channel, op.start, op.end, op.outcome, op.attempts),
                         ('A', '00000000000000ab:7', '3', 100, 250, 'ok', 2))

    def test_get_with_tokens(self):
        op = analyze.parse_op('G 00000000000000ab 8 3 100 250 ok 1 2 0000000000000001:1 '
                              '0000000000000002:5\n')
        self.assertEqual(op.length, 2)
        self.assertEqual(op.tokens, ['0000000000000001:1', '0000000000000002:5'])

    def test_get_without_tokens(self):
        op = analyze.parse_op('G 00000000000000ab 8 3 100 250 ok 1 40\n')
        self.assertEqual((op.length, op.tokens), (40, []))

    def test_malformed(self):
        for line in ['X 01 1 0 1 2 ok 1', 'A 01 1 0 1 2 ok', 'A 01 1 0 1 2 ok 1 extra',
                     'G 01 1 0 1 2 ok 1', 'G 01 1 0 1 2 ok 1 2 01:1', 'A 01 x 0 1 2 ok 1']:
            with self.assertRaises(ValueError, msg=line):
                analyze.parse_op(line)


class CheckerTest(unittest.TestCase):
    def test_clean_history(self):
        ops = APPENDS + [get([P1, P2], 5, 6), get([P1, P2, A1], 25, 26)]
        report = analyze.check_history(ops, FINAL)
        self.assertEqual(report.violations, [])
        self.assertEqual((report.channels, report.appends, report.acknowledged, report.reads),
                         (1, 2, 2, 3))

    def test_1_not_a_prefix(self):
        self.assertEqual(checks(APPENDS + [get([P2, P1], 5, 6)], FINAL), [1])

    def test_2_stale_read(self):
        self.assertEqual(checks(APPENDS + [get([P1, P2], 25, 26)], FINAL), [2])

    def test_3_read_goes_back(self):
        appends = [append(A1, 10, 20, 'unknown'), append(A2, 30, 40)]
        ops = appends + [get([P1, P2, A1], 21, 22), get([P1, P2], 23, 24)]
        self.assertEqual(checks(ops, FINAL), [3])

    def test_4_read_from_the_future(self):
        self.assertEqual(checks(APPENDS + [get([P1, P2, A1, A2], 12, 13)], FINAL), [4])

    def test_5_appends_out_of_order(self):
        self.assertEqual(checks(APPENDS, [get([P1, P2, A2, A1], 100, 101)]), [5])

    def test_6_duplicate(self):
        self.assertEqual(checks(APPENDS, [get([P1, P2, A1, A1, A2], 100, 101)]), [6])

    def test_6_lost(self):
        # The final read also misses an Append acknowledged before it started.
        self.assertEqual(checks(APPENDS, [get([P1, P2, A1], 100, 101)]), [2, 6])

    def test_6_no_final_read(self):
        self.assertEqual(checks(APPENDS + [get([P1, P2, A1, A2], 50, 51)], []), [6])

    def test_6_failed_append_appears(self):
        appends = [append(A1, 10, 20), append(A2, 30, 40, 'failed')]
        self.assertEqual(checks(appends, FINAL), [6])

    def test_6_prefill_after_the_run(self):
        self.assertEqual(checks(APPENDS, [get([P1, A1, P2, A2], 100, 101)]), [6])

    def test_unknown_append_may_be_missing_or_present(self):
        appends = [append(A1, 10, 20), append(A2, 30, 40, 'unknown')]
        self.assertEqual(checks(appends, [get([P1, P2, A1], 100, 101)]), [])
        self.assertEqual(checks(appends, FINAL), [])

    def test_failed_append_may_be_missing(self):
        appends = [append(A1, 10, 20), append(A2, 30, 40, 'failed')]
        self.assertEqual(checks(appends, [get([P1, P2, A1], 100, 101)]), [])

    def test_reads_without_tokens_are_not_checked(self):
        unlogged = Op('G', 'r:1', '0', 25, 26, 'ok', 1, 2, [])
        self.assertEqual(checks(APPENDS + [unlogged], FINAL), [])

    def test_failed_get_is_not_checked(self):
        self.assertEqual(checks(APPENDS + [get([P2], 25, 26, outcome='failed')], FINAL), [])

    def test_channels_are_separate(self):
        ops = APPENDS + [append('c3:1', 10, 20, channel='1')]
        finals = FINAL + [get(['pre:3', 'c3:1'], 100, 101, channel='1')]
        self.assertEqual(checks(ops, finals), [])
        self.assertEqual(checks(ops, FINAL), [6])  # channel 1 has no final read

    def test_concurrent_operations_may_go_either_way(self):
        appends = [append(A1, 10, 40), append(A2, 20, 50)]
        reads = [get([P1, P2, A2], 30, 60)]
        self.assertEqual(checks(appends + reads, [get([P1, P2, A2, A1], 100, 101)]), [])



def event(time, action, phase, **fields):
    return analyze.Event(time, action, phase, {k: str(v) for k, v in fields.items()})


class MetricsTest(unittest.TestCase):
    EVENTS = [event(0, 'workload', 'begin'),
              event(5, 'kill', 'begin', role='follower', server=1), event(6, 'kill', 'end'),
              event(10, 'restart', 'begin', server=1), event(11, 'restart', 'end'),
              event(25, 'kill', 'begin', role='group', server=0), event(26, 'kill', 'end'),
              event(26, 'kill', 'begin', role='group', server=1), event(27, 'kill', 'end'),
              event(30, 'restart', 'begin', server=0), event(31, 'restart', 'end'),
              event(45, 'workload', 'end')]

    def test_fault_spans(self):
        self.assertEqual(analyze.fault_spans(self.EVENTS, 'kill'), [(5, 6), (25, 27)])
        self.assertEqual(analyze.fault_spans(self.EVENTS, 'kill', 'follower'), [(5, 6)])
        self.assertEqual(analyze.fault_spans(self.EVENTS, 'kill', 'group'), [(25, 27)])
        self.assertEqual(analyze.fault_spans(self.EVENTS, 'partition'), [])

    def test_largest_gap_overlaps_the_fault(self):
        ends = [0, 1000000, 1100000, 3000000, 3050000, 9000000]
        self.assertEqual(analyze.largest_gap(ends, (1050000, 1060000)), 0.1)
        self.assertEqual(analyze.largest_gap(ends, (1200000, 1300000)), 1.9)
        self.assertEqual(analyze.largest_gap(ends, (1050000, 1200000)), 1.9)
        self.assertEqual(analyze.largest_gap(ends, (3010000, 3020000)), 0.05)
        self.assertIsNone(analyze.largest_gap(ends, (9500000, 9600000)))

    def test_percentile(self):
        self.assertEqual(analyze.percentile(list(range(1, 101)), 0.50), 50)
        self.assertEqual(analyze.percentile(list(range(1, 101)), 0.99), 99)
        self.assertEqual(analyze.percentile([7], 0.99), 7)
        self.assertIsNone(analyze.percentile([], 0.5))

    def test_this_run_drops_older_lines_and_the_stop(self):
        lines = [(1.0, 'opening the log in /d'), (1.1, 'started, term 0, log 0 entries'),
                 (50.0, 'opening the log in /d'), (50.1, 'started, term 1, log 1001 entries'),
                 (50.5, 'term 2: leader'), (90.0, 'faults: blocked none; reply loss 0.0%'),
                 (92.0, 'term 3: leader')]
        self.assertEqual(analyze.this_run(lines, 51.0), lines[2:5])

    def test_starts(self):
        lines = [(10.0, 'opening the log in /d'), (10.002, 'started, term 1, log 1001 entries'),
                 (10.3, 'term 2: leader'),
                 (20.0, 'opening the log in /d'), (20.08, 'started, term 2, log 100500 entries'),
                 (20.3, 'caught up to index 100950')]
        first, second = analyze.starts(lines)
        self.assertEqual((first.entries, first.leader_term, first.catchup_ms), (1001, 2, None))
        self.assertAlmostEqual(first.read_ms, 2, places=3)
        self.assertAlmostEqual(first.leader_ms, 298, places=3)
        self.assertEqual((second.entries, second.leader_term), (100500, None))
        self.assertAlmostEqual(second.read_ms, 80, places=3)
        self.assertAlmostEqual(second.catchup_ms, 220, places=3)

    def test_leader_changes(self):
        logs = {0: [(1.0, 'term 2: leader')], 1: [(5.0, 'term 3: candidate'), (5.1, 'term 3: leader')],
                2: [(9.0, 'term 4: leader')]}
        self.assertEqual(analyze.leader_changes(logs), 2)


class ProblemsTest(unittest.TestCase):
    @staticmethod
    def row(**fields):
        row = {'run': 1, 'status': 'ok', 'identical_logs': True, 'lost': 0, 'violations': 0,
               'extra_copies': 0, 'stale_reads': 0, 'window_s': 0.55, 'follower_catchup_ms': 220}
        row.update(fields)
        return row

    def test_a_good_run_passes(self):
        for name, variant in [('exp1', 'leader-crash'), ('exp2', 'log-1000'), ('exp3', 'dedup'),
                              ('exp4', 'safe')]:
            self.assertEqual(analyze.problems(name, variant, [self.row()]), [], variant)

    def test_failures(self):
        self.assertTrue(analyze.problems('exp1', 'leader-crash', [self.row(status='failed: x')]))
        self.assertTrue(analyze.problems('exp1', 'leader-crash', [self.row(identical_logs=False)]))
        self.assertTrue(analyze.problems('exp1', 'leader-crash', [self.row(lost=1)]))
        self.assertTrue(analyze.problems('exp1', 'leader-crash', [self.row(window_s=2.0)]))
        self.assertTrue(analyze.problems('exp2', 'log-1000', [self.row(follower_catchup_ms=None)]))
        self.assertTrue(analyze.problems('exp4', 'safe', [self.row(violations=3)]))
        self.assertTrue(analyze.problems('exp1', 'leader-crash', [self.row(error='KeyError')]))

    def test_follower_crash_has_no_window_limit(self):
        self.assertEqual(analyze.problems('exp1', 'follower-crash', [self.row(window_s=None)]), [])

    def test_controls_must_show_their_effect_in_every_run(self):
        self.assertEqual(analyze.problems('exp3', 'no-dedup',
                                          [self.row(extra_copies=5, violations=5)]), [])
        self.assertTrue(analyze.problems('exp3', 'no-dedup',
                                         [self.row(extra_copies=5), self.row(run=2)]))
        self.assertEqual(analyze.problems('exp4', 'unsafe-reads',
                                          [self.row(stale_reads=9, violations=12)]), [])
        self.assertTrue(analyze.problems('exp4', 'unsafe-reads', [self.row()]))
        self.assertTrue(analyze.problems('exp3', 'no-dedup', [self.row(extra_copies=5, lost=1)]))


class SweepTest(unittest.TestCase):
    @staticmethod
    def steps(groups, throughputs, cpu=0.3):
        return [{'groups': groups, 'clients': 2 ** i, 'ops_per_s_median': t,
                 'get_p50_ms_median': 1.0, 'client_cpu_max': cpu}
                for i, t in enumerate(throughputs)]

    def test_peak_is_the_first_step_the_next_beats_by_under_5_percent(self):
        steps = self.steps(1, [100, 190, 300, 310, 400]) + self.steps(3, [100, 280, 800, 830])
        g1, g3 = analyze.sweep_peaks(steps)
        self.assertEqual((g1['peak_clients'], g1['ops_per_s'], g1['reached']), (4, 300, True))
        self.assertEqual(g1['max_ops_per_s'], 400)
        self.assertEqual((g3['peak_clients'], g3['ops_per_s']), (4, 800))
        self.assertAlmostEqual(g3['speedup'], 800 / 300)

    def test_peak_not_reached_when_every_step_gains(self):
        peak, = analyze.sweep_peaks(self.steps(1, [100, 200, 400]))
        self.assertEqual((peak['peak_clients'], peak['reached']), (4, False))

    def test_problems(self):
        good = [{'groups': 1, 'clients': 1, 'run': 1, 'status': 'ok', 'failed': 0}]
        peaks = analyze.sweep_peaks(self.steps(1, [100, 300, 310]) + self.steps(3, [100, 800, 820]))
        self.assertEqual(analyze.sweep_problems(good, peaks), [])
        self.assertTrue(analyze.sweep_problems([dict(good[0], failed=2)], peaks))
        self.assertTrue(analyze.sweep_problems([dict(good[0], status='failed: x')], peaks))
        low = analyze.sweep_peaks(self.steps(1, [100, 300, 310]) + self.steps(3, [100, 700, 710]))
        self.assertTrue(analyze.sweep_problems(good, low))
        busy = analyze.sweep_peaks(self.steps(1, [100, 300, 310]) +
                                   self.steps(3, [100, 800, 820], cpu=0.95))
        self.assertTrue(analyze.sweep_problems(good, busy))
        self.assertTrue(analyze.sweep_problems(good, analyze.sweep_peaks(self.steps(1, [1, 2]))))

    def test_common_span_is_when_every_machine_runs(self):
        first = [get([P1], 100, 200), get([P1], 300, 900)]
        second = [get([P1], 150, 250), get([P1], 400, 1000)]
        self.assertEqual(analyze.common_span([first, second]), (150, 900))

    def test_sweep_row_reads_every_client_log(self):
        def line(start, end, outcome='ok'):
            return 'G 0000000000000001 1 7 {} {} {} 1 3\n'.format(start, end, outcome)

        with tempfile.TemporaryDirectory() as folder:
            def write(name, text, opener=open):
                with opener(os.path.join(folder, name), 'wt') as f:
                    f.write(text)

            write('run.json', json.dumps({'status': 'ok', 'duration_s': 10,
                                          'client_cpu_s': [4.0, 30.0], 'client_cpus': [4, 4]}))
            write('events.log', '0 workload begin\n13000000 workload end\n')
            write('workload.log', ''.join(line(t, t + 1000) for t in range(0, 12000000, 100000)))
            write('workload-1.log.gz', ''.join(line(t, t + 1000, 'failed' if t == 500000 else 'ok')
                                               for t in range(500000, 12500000, 100000)),
                  gzip.open)
            write('workload-10.log.gz', line(600000, 601000) + line(9000000, 9001000), gzip.open)
            self.assertEqual([os.path.basename(p) for p in analyze.client_logs(folder)],
                             ['workload.log', 'workload-1.log.gz', 'workload-10.log.gz'])
            row = analyze.sweep_row(folder)
        self.assertNotIn('error', row)
        self.assertEqual((row['client_machines'], row['failed'], row['client_cpu']), (3, 1, 0.75))
        # The common span is [600000, 9001000]; ops ending from 2.6 s to 9.001 s count.
        self.assertAlmostEqual(row['ops_per_s'], (65 + 65 + 1) / 6.401, places=3)


class BatchingTest(unittest.TestCase):
    @staticmethod
    def rows(setting, clients, throughputs):
        return [{'batching': setting, 'clients': clients, 'run': i + 1, 'status': 'ok',
                 'failed': 0, 'ops_per_s': t, 'append_p50_ms': 2.0, 'client_cpu': 0.2}
                for i, t in enumerate(throughputs)]

    def table(self, off, on):
        rows = self.rows('off', 1, [500, 510]) + self.rows('on', 1, [490, 505])
        rows += self.rows('off', 32, off) + self.rows('on', 32, on)
        return rows, analyze.batching_table(analyze.sweep_steps(rows, 'batching'))

    def test_table_puts_off_and_on_side_by_side(self):
        _, table = self.table([1000, 1100, 1050], [3000, 2900, 3100])
        self.assertEqual([t['clients'] for t in table], [1, 32])
        top = table[-1]
        self.assertEqual((top['off_ops_per_s'], top['on_ops_per_s']), (1050, 3000))
        self.assertAlmostEqual(top['gain'], 3000 / 1050)
        self.assertEqual((top['off_ops_per_s_max'], top['on_ops_per_s_min']), (1100, 2900))

    def test_slowest_on_run_must_beat_fastest_off_run(self):
        self.assertEqual(analyze.batching_problems(*self.table([1000, 1100], [1200, 1300])), [])
        self.assertTrue(analyze.batching_problems(*self.table([1000, 1250], [1200, 1300])))

    def test_failed_operations_and_missing_settings(self):
        rows, table = self.table([1000], [2000])
        rows[0]['failed'] = 3
        self.assertTrue(analyze.batching_problems(rows, table))
        only_off = self.rows('off', 32, [1000])
        self.assertTrue(analyze.batching_problems(
            only_off, analyze.batching_table(analyze.sweep_steps(only_off, 'batching'))))


if __name__ == '__main__':
    unittest.main()
