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


if __name__ == '__main__':
    unittest.main()
