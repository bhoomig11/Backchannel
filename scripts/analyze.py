#!/usr/bin/env python3
"""Checks and measures the runs that scripts/experiment.py keeps.

  scripts/analyze.py check RUN_FOLDER
  scripts/analyze.py exp1|exp2|exp3|exp4 [--dir FOLDER]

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
Exits 1 if there is a violation.

exp1..exp4 measure every run of an experiment (default folder: results/<exp>) and write
runs.csv (one row per run) and summary.csv (one row per variant: median, min and max of each
metric, and whether every run meets the plan's success criterion). Every time comes from one
clock: windows from the client log, restart and election times from one server's own log.
Exits 1 if a variant fails. Python 3.6, standard library only.
"""

import argparse
import bisect
import collections
import csv
import gzip
import json
import math
import os
import re
import statistics
import sys

INF = float('inf')
MAX_EXAMPLES = 5
RESULTS = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'results')
WARMUP_US = 2000000      # throughput leaves out the first 2 s of the workload
WINDOW_LIMIT_S = 2.0     # Experiment 1: a leader fault's window must be shorter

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
Event = collections.namedtuple('Event', 'time action phase fields')
Start = collections.namedtuple('Start', 'entries read_ms catchup_ms leader_term leader_ms')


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


def load_events(folder):
    events = []
    with open(os.path.join(folder, 'events.log')) as f:
        for line in f:
            w = line.split()
            events.append(Event(int(w[0]), w[1], w[2], dict(x.split('=', 1) for x in w[3:])))
    return events


def fault_spans(events, action, role=None):
    """(begin, end) of each fault, in client microseconds. Steps of one fault that follow
    each other with no other event between them, like the kills of a whole group, are one."""
    spans, current, open_step = [], None, False
    for e in events:
        if e.action == action and e.phase == 'begin' and role in (None, e.fields.get('role')):
            current = current or [e.time, e.time]
            open_step = True
        elif e.action == action and e.phase == 'end' and open_step:
            current[1] = e.time
            open_step = False
        else:
            if current:
                spans.append(tuple(current))
            current, open_step = None, False
    if current:
        spans.append(tuple(current))
    return spans


def largest_gap(ends, span):
    """The largest gap, in seconds, between two sorted Append end times that overlaps span."""
    begin, end = span
    gaps = [b - a for a, b in zip(ends, ends[1:]) if b > begin and a < end]
    return max(gaps) / 1e6 if gaps else None


def percentile(values, q):
    if not values:
        return None
    values = sorted(values)
    return values[max(0, math.ceil(q * len(values)) - 1)]


def this_run(lines, begin_s):
    """The lines from the server's last start before the workload began to its last heal.
    A log can still hold lines of a backup build or of an earlier run, because cluster.sh
    start deletes it on the driver machine, whose NFS cache can miss the file. Comparing a
    server time with begin_s crosses clocks, but the run's start comes about 1 s before the
    workload and an earlier one at least 10 s before it, far more than the clock offset."""
    opened = [i for i, (t, x) in enumerate(lines) if x.startswith('opening the log') and t < begin_s]
    lines = lines[opened[-1]:] if opened else lines
    heals = [i for i, (_, x) in enumerate(lines) if x.startswith('faults:')]
    return lines[:heals[-1]] if heals else lines


def load_server_logs(folder, begin_s):
    """server id -> [(wall seconds, text)] of this run, from the server's own clock."""
    logs = {}
    for name in os.listdir(folder):
        m = re.match(r'server-(\d+)\.log$', name)
        if not m:
            continue
        lines = []
        with open(os.path.join(folder, name)) as f:
            for line in f:
                timed = re.match(r'(\d+\.\d+) server \d+: (.*)', line)
                if timed:
                    lines.append((float(timed.group(1)), timed.group(2).rstrip()))
        logs[int(m.group(1))] = this_run(lines, begin_s)
    return logs


def starts(lines):
    """One Start for each time the server opened its log. Times in ms, from this log only."""
    sections = []
    for t, text in lines:
        if text.startswith('opening the log'):
            sections.append([(t, text)])
        elif sections:
            sections[-1].append((t, text))
    out = []
    for section in sections:
        opened = section[0][0]
        started = next(((t, x) for t, x in section if x.startswith('started')), None)
        if not started:
            out.append(Start(None, None, None, None, None))
            continue
        entries = int(re.search(r'log (\d+) entries', started[1]).group(1))
        caught = next((t for t, x in section if x.startswith('caught up')), None)
        won = next(((t, int(m.group(1))) for t, x in section
                    for m in [re.match(r'term (\d+): leader$', x)] if m), None)
        out.append(Start(entries, (started[0] - opened) * 1e3,
                         (caught - started[0]) * 1e3 if caught else None,
                         won[1] if won else None, (won[0] - started[0]) * 1e3 if won else None))
    return out


def leader_changes(logs):
    """Elections won in the run, minus the first leader. The logs end at the last heal, so
    an election during cluster.sh stop is left out."""
    return sum(1 for lines in logs.values() for _, x in lines
               if re.match(r'term \d+: leader$', x)) - 1


def common_metrics(ops, finals, report, events):
    begin = next(e.time for e in events if e.action == 'workload' and e.phase == 'begin')
    end = next((e.time for e in events if e.action == 'workload' and e.phase == 'end'),
               max(op.end for op in ops))
    done = [op for op in ops if op.outcome in ('ok', 'not_found')]
    counted = sum(1 for op in done if begin + WARMUP_US <= op.end <= end)
    held = collections.Counter(t for f in finals if is_checked_read(f) for t in f.tokens)
    acked = [op for op in ops if op.kind == 'A' and op.outcome == 'ok']

    def ms(kind):
        return [(op.end - op.start) / 1e3 for op in done if op.kind == kind]

    return collections.OrderedDict([
        ('ops_per_s', counted / ((end - begin - WARMUP_US) / 1e6)),
        ('append_p50_ms', percentile(ms('A'), 0.50)),
        ('append_p99_ms', percentile(ms('A'), 0.99)),
        ('get_p50_ms', percentile(ms('G'), 0.50)),
        ('get_p99_ms', percentile(ms('G'), 0.99)),
        ('appends_unknown', sum(1 for op in ops if op.kind == 'A' and op.outcome == 'unknown')),
        ('violations', len(report.violations)),
        ('lost', sum(1 for op in acked if op.token not in held)),
        ('duplicated', sum(1 for n in held.values() if n > 1)),
        ('extra_copies', sum(n - 1 for n in held.values() if n > 1)),
    ])


def exp1_metrics(ops, events, logs, report):
    ends = sorted(op.end for op in ops if op.kind == 'A' and op.outcome == 'ok')
    spans = fault_spans(events, 'kill') or fault_spans(events, 'partition')
    return collections.OrderedDict([
        ('window_s', largest_gap(ends, spans[0]) if spans else None),
        ('leader_changes', leader_changes(logs)),
    ])


def exp2_metrics(ops, events, logs, report):
    ends = sorted(op.end for op in ops if op.kind == 'A' and op.outcome == 'ok')
    follower = int(next(e.fields['server'] for e in events
                        if e.action == 'kill' and e.fields.get('role') == 'follower'))
    by_server = {s: starts(lines) for s, lines in logs.items()}
    back = by_server[follower][1] if len(by_server[follower]) >= 3 else Start(*[None] * 5)
    group = [st[-1] for st in by_server.values() if len(st) >= 2]
    leader = max((g for g in group if g.leader_term), key=lambda g: g.leader_term, default=None)

    def most(values):
        values = [v for v in values if v is not None]
        return max(values) if values else None

    follower_span = fault_spans(events, 'kill', 'follower')
    group_span = fault_spans(events, 'kill', 'group')
    return collections.OrderedDict([
        ('follower_entries', back.entries),
        ('follower_read_ms', back.read_ms),
        ('follower_catchup_ms', back.catchup_ms),
        ('follower_window_s', largest_gap(ends, follower_span[0]) if follower_span else None),
        ('group_entries', most(g.entries for g in group)),
        ('group_read_ms', most(g.read_ms for g in group)),
        ('group_catchup_ms', most(g.catchup_ms for g in group)),
        ('group_leader_ms', leader.leader_ms if leader else None),
        ('group_window_s', largest_gap(ends, group_span[0]) if group_span else None),
    ])


def exp3_metrics(ops, events, logs, report):
    return collections.OrderedDict([
        ('retried_appends', sum(1 for op in ops if op.kind == 'A' and op.attempts > 1)),
    ])


def exp4_metrics(ops, events, logs, report):
    counts = collections.Counter(v.check for v in report.violations)
    out = collections.OrderedDict(('check_{}'.format(c), counts[c]) for c in sorted(CHECKS))
    out['stale_reads'] = counts[2]
    return out


METRICS = {'exp1': exp1_metrics, 'exp2': exp2_metrics, 'exp3': exp3_metrics,
           'exp4': exp4_metrics}


def run_metrics(name, folder):
    """One run's row. A run whose files cannot be read gets its status and an error."""
    with open(os.path.join(folder, 'run.json')) as f:
        info = json.load(f)
    row = collections.OrderedDict([('status', info['status']),
                                   ('identical_logs', info.get('identical_logs'))])
    try:
        ops, finals = load_history(folder)
        report = check_history(ops, finals)
        events = load_events(folder)
        row.update(common_metrics(ops, finals, report, events))
        begin = next(e.time for e in events if e.action == 'workload' and e.phase == 'begin')
        logs = load_server_logs(folder, begin / 1e6)
        row.update(METRICS[name](ops, events, logs, report))
    except (OSError, ValueError, KeyError, StopIteration, IndexError) as error:
        row['error'] = '{}: {}'.format(type(error).__name__, error)
    return row


def problems(name, variant, rows):
    """Why the runs of a variant miss the plan's success criterion; empty if they meet it.
    A control (no-dedup, unsafe-reads) must show its effect in every run."""
    out = []
    for r in rows:
        run = 'run {}'.format(r['run'])
        if r['status'] != 'ok' or 'error' in r:
            out.append('{}: {}'.format(run, r.get('error', r['status'])))
            continue
        if r['identical_logs'] is not True:
            out.append(run + ': logs differ')
        if r['lost']:
            out.append('{}: {} acknowledged messages lost'.format(run, r['lost']))
        if variant == 'no-dedup':
            if not r['extra_copies']:
                out.append(run + ': no duplicates; the control shows nothing')
        elif variant == 'unsafe-reads':
            if not r['stale_reads']:
                out.append(run + ': no stale reads; the control shows nothing')
        elif r['violations']:
            out.append('{}: {} checker violations'.format(run, r['violations']))
        if name == 'exp1' and variant != 'follower-crash':
            if r['window_s'] is None or r['window_s'] >= WINDOW_LIMIT_S:
                out.append('{}: window {} s'.format(run, r['window_s']))
        if name == 'exp2' and r['follower_catchup_ms'] is None:
            out.append(run + ': the restarted follower did not catch up')
    return out


def is_number(value):
    return isinstance(value, (int, float)) and not isinstance(value, bool)


def summarize(name, rows):
    """One row per variant: runs, passed, problems, and median/min/max of each number."""
    out = []
    for variant in sorted({r['variant'] for r in rows}):
        mine = [r for r in rows if r['variant'] == variant]
        found = problems(name, variant, mine)
        row = collections.OrderedDict([('variant', variant), ('runs', len(mine)),
                                       ('passed', not found), ('problems', '; '.join(found))])
        for key in columns(mine):
            values = [r[key] for r in mine if is_number(r.get(key))]
            if values and key != 'run':
                row[key + '_median'] = statistics.median(values)
                row[key + '_min'] = min(values)
                row[key + '_max'] = max(values)
        out.append(row)
    return out


def columns(rows):
    keys = []
    for r in rows:
        keys += [k for k in r if k not in keys]
    return keys


def write_csv(path, rows):
    keys = columns(rows)
    with open(path, 'w', newline='') as f:
        writer = csv.writer(f, lineterminator='\n')
        writer.writerow(keys)
        for r in rows:
            writer.writerow(['' if r.get(k) is None else
                             round(r[k], 3) if isinstance(r[k], float) else r[k] for k in keys])


def run_folders(base):
    """(variant, run number, folder) for every run-<n> folder under base/<variant>/."""
    out = []
    for variant in os.listdir(base):
        if not os.path.isdir(os.path.join(base, variant)):
            continue
        for name in os.listdir(os.path.join(base, variant)):
            m = re.match(r'run-(\d+)$', name)
            if m:
                out.append((variant, int(m.group(1)), os.path.join(base, variant, name)))
    return sorted(out)


def analyze(name, base):
    if not os.path.isdir(base):
        sys.exit('no such folder: {}'.format(base))
    rows = []
    for variant, number, folder in run_folders(base):
        row = collections.OrderedDict([('variant', variant), ('run', number)])
        row.update(run_metrics(name, folder))
        rows.append(row)
    if not rows:
        sys.exit('no runs in {}'.format(base))
    summary = summarize(name, rows)
    write_csv(os.path.join(base, 'runs.csv'), rows)
    write_csv(os.path.join(base, 'summary.csv'), summary)
    for s in summary:
        print('{} ({} runs): {}'.format(s['variant'], s['runs'],
                                        'pass' if s['passed'] else 'FAIL: ' + s['problems']))
        for key in s:
            if key.endswith('_median'):
                metric = key[:-len('_median')]
                print('  {:20} {:>10.3f}  [{:.3f}, {:.3f}]'.format(
                    metric, s[key], s[metric + '_min'], s[metric + '_max']))
    print('wrote {} and {}'.format(os.path.join(base, 'runs.csv'),
                                   os.path.join(base, 'summary.csv')))
    return all(s['passed'] for s in summary)


def main():
    parser = argparse.ArgumentParser(description='Check and measure experiment runs.')
    commands = parser.add_subparsers(dest='command')
    commands.required = True
    check = commands.add_parser('check', help='run the history checker on one run folder')
    check.add_argument('run')
    for name in sorted(METRICS):
        exp = commands.add_parser(name, help='measure every run of ' + name)
        exp.add_argument('--dir', help='the experiment folder (default: results/{})'.format(name))
    args = parser.parse_args()

    if args.command != 'check':
        sys.exit(0 if analyze(args.command, args.dir or os.path.join(RESULTS, args.command))
                 else 1)
    try:
        report = check_history(*load_history(args.run))
    except (OSError, ValueError) as error:
        sys.exit('cannot read {}: {}'.format(args.run, error))
    print_report(report)
    sys.exit(1 if report.violations else 0)


if __name__ == '__main__':
    main()
