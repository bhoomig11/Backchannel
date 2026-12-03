#!/usr/bin/env python3
"""Tests for the history checker in analyze.py. Each history breaks one check."""

import os
import sys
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


if __name__ == '__main__':
    unittest.main()
