#!/usr/bin/env python3
"""Checks and measures the runs that scripts/experiment.py keeps.

  scripts/analyze.py check RUN_FOLDER

check runs the history checker on one run: workload.log.gz and final.log, one line per
operation (src/client/op_log.h). Every message is a token, <client_id hex>:<seq>. For each
channel, the order is the longest read, and the checker verifies:

  1. Every read is a prefix of the longest read.
  2. A read includes every Append acknowledged before it started.
  3. A read that started after another read ended returns at least as much.
  4. A read has no message whose Append started after the read ended.
  5. An Append acknowledged before another Append started comes first in the order.
  6. Every message appears at most once, and the final read holds every acknowledged one.

Only Gets logged with their tokens (--log-reads, and the final read) are checked as reads.
A token with no Append in the log is a pre-fill message: it may appear at most once, before
every message of the run. A failed Append must not appear; an unknown one may.
Exits 1 if there is a violation. Python 3.6, standard library only.
"""

import argparse
import bisect
import collections
import gzip
import os
import sys

INF = float('inf')
MAX_EXAMPLES = 5

CHECKS = {
    1: 'a read is not a prefix of the longest read',
    2: 'a read misses an Append acknowledged before it started',
    3: 'a read returns less than a read that ended before it started',
    4: 'a read has a message whose Append started after the read ended',
    5: 'an Append acknowledged before another Append started comes after it',
    6: 'a message is duplicated, lost, or has no valid Append',
}

Op = collections.namedtuple('Op', 'kind token channel start end outcome attempts length tokens')
Violation = collections.namedtuple('Violation', 'check channel detail')
Report = collections.namedtuple('Report', 'violations channels appends acknowledged reads')


def parse_op(line):
    """One workload log line as an Op. For an Append, token is its message."""
    f = line.split()
    if len(f) < 8 or f[0] not in ('A', 'G'):
        raise ValueError('not an operation')
    int(f[1], 16), int(f[2])
    token = sys.intern(f[1] + ':' + f[2])
    start, end, attempts = int(f[4]), int(f[5]), int(f[7])
    if f[0] == 'A':
        if len(f) != 8:
            raise ValueError('an Append has 8 fields')
        return Op('A', token, f[3], start, end, f[6], attempts, 0, [])
    if len(f) < 9:
        raise ValueError('a Get has a length')
    length = int(f[8])
    tokens = [sys.intern(t) for t in f[9:]]
    if tokens and len(tokens) != length:
        raise ValueError('{} tokens for length {}'.format(len(tokens), length))
    return Op('G', token, f[3], start, end, f[6], attempts, length, tokens)


def read_ops(path):
    opener = gzip.open if path.endswith('.gz') else open
    with opener(path, 'rt') as f:
        for number, line in enumerate(f, 1):
            try:
                yield parse_op(line)
            except ValueError as error:
                raise ValueError('{}:{}: {}'.format(path, number, error))


def load_history(folder):
    """The run's operations, and its final reads."""
    log = os.path.join(folder, 'workload.log.gz')
    if not os.path.exists(log):
        log = os.path.join(folder, 'workload.log')
    return list(read_ops(log)), list(read_ops(os.path.join(folder, 'final.log')))


def is_checked_read(op):
    return op.kind == 'G' and op.outcome in ('ok', 'not_found') and (op.tokens or op.length == 0)


def describe(op):
    return 'Get {} [{}, {}] of {} messages'.format(op.token, op.start, op.end, len(op.tokens))


def running_max(values):
    out, best = [], -INF
    for v in values:
        best = max(best, v)
        out.append(best)
    return out


def check_channel(channel, appends, reads, final):
    out = []

    def flag(check, detail):
        out.append(Violation(check, channel, detail))

    by_token = {a.token: a for a in appends}
    acked = [a for a in appends if a.outcome == 'ok']
    order = max(reads, key=lambda r: len(r.tokens)).tokens if reads else []
    pos = {}
    for i, t in enumerate(order):
        pos.setdefault(t, i)

    is_prefix = {}
    for r in reads:
        is_prefix[id(r)] = r.tokens == order[:len(r.tokens)]
        if not is_prefix[id(r)]:
            flag(1, describe(r) + ' is not a prefix of the longest read')

    acked_by_end = sorted(acked, key=lambda a: a.end)
    ack_ends = [a.end for a in acked_by_end]
    reach = running_max(pos.get(a.token, INF) for a in acked_by_end)
    for r in reads:
        k = bisect.bisect_left(ack_ends, r.start)
        if not k or (is_prefix[id(r)] and reach[k - 1] < len(r.tokens)):
            continue
        seen = set(r.tokens)
        missing = sum(1 for a in acked_by_end[:k] if a.token not in seen)
        if missing:
            flag(2, '{} misses {} acknowledged messages'.format(describe(r), missing))

    reads_by_end = sorted(reads, key=lambda r: r.end)
    read_ends = [r.end for r in reads_by_end]
    most = running_max(len(r.tokens) for r in reads_by_end)
    for r in reads:
        k = bisect.bisect_left(read_ends, r.start)
        if k and most[k - 1] > len(r.tokens):
            flag(3, '{}, but an earlier read returned {}'.format(describe(r), most[k - 1]))

    def started(t):
        return by_token[t].start if t in by_token else -INF

    latest = running_max(started(t) for t in order)
    for r in reads:
        if not r.tokens:
            continue
        n = len(r.tokens)
        first = latest[n - 1] if is_prefix[id(r)] else max(started(t) for t in r.tokens)
        if first > r.end:
            flag(4, '{} has a message whose Append started at {}'.format(describe(r), first))

    earliest_ack = [INF] * (len(order) + 1)
    for i in range(len(order) - 1, -1, -1):
        a = by_token.get(order[i])
        end = a.end if a and a.outcome == 'ok' and pos[order[i]] == i else INF
        earliest_ack[i] = min(earliest_ack[i + 1], end)
    for i, t in enumerate(order):
        b = by_token.get(t)
        if b and pos[t] == i and earliest_ack[i + 1] < b.start:
            flag(5, 'Append {} at position {} comes after an Append acknowledged at {}, '
                    'before it started at {}'.format(t, i, earliest_ack[i + 1], b.start))

    if final is None:
        flag(6, 'no final read')
    else:
        held = set(final.tokens)
        for t, n in collections.Counter(final.tokens).items():
            if n > 1:
                flag(6, 'message {} appears {} times in the final read'.format(t, n))
        for a in acked:
            if a.token not in held:
                flag(6, 'acknowledged message {} is not in the final read'.format(a.token))
    for a in appends:
        if a.outcome == 'failed' and a.token in pos:
            flag(6, 'failed Append {} appears'.format(a.token))
    prefill = [i for t, i in pos.items() if t not in by_token]
    run = [i for t, i in pos.items() if t in by_token]
    if prefill and run and max(prefill) > min(run):
        flag(6, 'a message with no Append, at position {}, comes after a message of this run'
             .format(max(prefill)))
    return out


def check_history(ops, finals):
    appends = collections.defaultdict(list)
    reads = collections.defaultdict(list)
    final = {}
    for op in ops:
        if op.kind == 'A':
            appends[op.channel].append(op)
        elif is_checked_read(op):
            reads[op.channel].append(op)
    for op in finals:
        if is_checked_read(op):
            reads[op.channel].append(op)
            if op.channel not in final or op.end > final[op.channel].end:
                final[op.channel] = op
    channels = sorted(set(appends) | set(reads), key=lambda c: (len(c), c))
    violations = []
    for c in channels:
        violations += check_channel(c, appends[c], reads[c], final.get(c))
    return Report(violations, len(channels), sum(len(a) for a in appends.values()),
                  sum(1 for a in appends.values() for op in a if op.outcome == 'ok'),
                  sum(len(r) for r in reads.values()))


def print_report(report):
    print('{} channels, {} Appends ({} acknowledged), {} reads checked'.format(
        report.channels, report.appends, report.acknowledged, report.reads))
    by_check = collections.defaultdict(list)
    for v in report.violations:
        by_check[v.check].append(v)
    for check in sorted(CHECKS):
        found = by_check.get(check, [])
        print('  check {}: {} violations{}'.format(
            check, len(found), '' if not found else ' ({})'.format(CHECKS[check])))
        for v in found[:MAX_EXAMPLES]:
            print('    channel {}: {}'.format(v.channel, v.detail))
        if len(found) > MAX_EXAMPLES:
            print('    ...')


def main():
    parser = argparse.ArgumentParser(description='Check and measure experiment runs.')
    commands = parser.add_subparsers(dest='command')
    commands.required = True
    check = commands.add_parser('check', help='run the history checker on one run folder')
    check.add_argument('run')
    args = parser.parse_args()

    try:
        report = check_history(*load_history(args.run))
    except (OSError, ValueError) as error:
        sys.exit('cannot read {}: {}'.format(args.run, error))
    print_report(report)
    sys.exit(1 if report.violations else 0)


if __name__ == '__main__':
    main()
