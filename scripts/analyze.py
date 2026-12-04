#!/usr/bin/env python3
"""Checks and measures the runs that scripts/experiment.py keeps.

  scripts/analyze.py check RUN_FOLDER
  scripts/analyze.py exp1|exp2|exp3|exp4|exp5|exp6 [--dir FOLDER]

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

Each experiment has one folder, experiments/<exp>/ by default (--dir to change): the runs
in runs/, and the CSV files that this script writes in data/. Every row of summary.csv says
whether it meets the plan's success criterion (passed), and if not, why (problems).

exp1..exp4 measure every run in runs/<variant>/run-<n>/ and write runs.csv (one row per run)
and summary.csv (one row per variant: median, min and max of each metric, and whether every
run meets the plan's success criterion). Every time comes from one clock: windows from the
client log, restart and election times from one server's own log. exp1 also writes
timeline.csv (successful Appends per 100 ms in the first run of each variant) and faults.csv
(the fault spans of those runs), in seconds from the start of the workload.
Exits 1 if a variant fails.

exp5 reads the sweep in runs/g<groups>/clients-<K>/run-<n>/ and writes runs.csv,
summary.csv (one row per group count and client count) and peaks.csv (one row per group
count). The peak is the first step that the next step beats by less than 5%. It passes if
every run is ok with no failed operation, every group count reaches its peak without a busy
client machine, and 3 groups reach 2.5 times the 1-group peak throughput. A run with several
client machines has one log for each; throughput counts only the time when all of them run.

exp6 reads runs/batch-off|batch-on/clients-<K>/run-<n>/ and writes runs.csv, summary.csv and
batching.csv (one row per client count: off and on side by side). It passes if every run is
ok with no failed operation and no busy client machine, and at the highest client count the
slowest batch-on run beats the fastest batch-off run. It also measures the rerun of
Experiment 4 with batching, runs/exp4-batch/safe/run-<n>/, with the Experiment 4 rules:
exp4-batch-runs.csv and exp4-batch-summary.csv.
Python 3.6, standard library only.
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
EXPERIMENTS = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                           'experiments')
WARMUP_US = 2000000      # throughput leaves out the first 2 s of the workload
TIMELINE_BIN_US = 100000 # timeline.csv: successful Appends per 100 ms
WINDOW_LIMIT_S = 2.0     # Experiment 1: a leader fault's window must be shorter
SWEEP_GAIN = 1.05        # Experiment 5: the peak is the first step the next one beats by less
SPEEDUP_GOAL = 2.5       # Experiment 5: 3 groups must reach this times the 1-group peak
CLIENT_CPU_LIMIT = 0.6   # Experiment 5: a client machine above this share of its CPUs is busy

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


def workload_log(folder):
    log = os.path.join(folder, 'workload.log.gz')
    return log if os.path.exists(log) else os.path.join(folder, 'workload.log')


def load_history(folder):
    """The run's operations, and its final reads."""
    return (list(read_ops(workload_log(folder))),
            list(read_ops(os.path.join(folder, 'final.log'))))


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


def load_metrics(ops, events, span=None):
    """Throughput and latency of the completed operations. span (begin, end) replaces the
    workload's begin and end in events."""
    begin = next(e.time for e in events if e.action == 'workload' and e.phase == 'begin')
    end = next((e.time for e in events if e.action == 'workload' and e.phase == 'end'),
               max(op.end for op in ops))
    if span:
        begin, end = span
    done = [op for op in ops if op.outcome in ('ok', 'not_found')]
    counted = sum(1 for op in done if begin + WARMUP_US <= op.end <= end)

    def ms(kind):
        return [(op.end - op.start) / 1e3 for op in done if op.kind == kind]

    return collections.OrderedDict([
        ('ops_per_s', counted / ((end - begin - WARMUP_US) / 1e6)),
        ('append_p50_ms', percentile(ms('A'), 0.50)),
        ('append_p99_ms', percentile(ms('A'), 0.99)),
        ('get_p50_ms', percentile(ms('G'), 0.50)),
        ('get_p99_ms', percentile(ms('G'), 0.99)),
        ('appends_unknown', sum(1 for op in ops if op.kind == 'A' and op.outcome == 'unknown')),
    ])


def common_metrics(ops, finals, report, events):
    held = collections.Counter(t for f in finals if is_checked_read(f) for t in f.tokens)
    acked = [op for op in ops if op.kind == 'A' and op.outcome == 'ok']
    out = load_metrics(ops, events)
    out.update([
        ('violations', len(report.violations)),
        ('lost', sum(1 for op in acked if op.token not in held)),
        ('duplicated', sum(1 for n in held.values() if n > 1)),
        ('extra_copies', sum(n - 1 for n in held.values() if n > 1)),
    ])
    return out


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


def spread(rows, skip=('run',)):
    """The median, min and max of each number in rows."""
    out = collections.OrderedDict()
    for key in columns(rows):
        values = [r[key] for r in rows if is_number(r.get(key))]
        if values and key not in skip:
            out[key + '_median'] = statistics.median(values)
            out[key + '_min'] = min(values)
            out[key + '_max'] = max(values)
    return out


def summarize(name, rows):
    """One row per variant: runs, passed, problems, and median/min/max of each number."""
    out = []
    for variant in sorted({r['variant'] for r in rows}):
        mine = [r for r in rows if r['variant'] == variant]
        found = problems(name, variant, mine)
        row = collections.OrderedDict([('variant', variant), ('runs', len(mine)),
                                       ('passed', not found), ('problems', '; '.join(found))])
        row.update(spread(mine))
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


def timeline(runs):
    """Successful Appends per 100 ms, and the fault spans, in the first run of each variant.
    Times are seconds from the start of the workload, from the client clock."""
    bins, faults = [], []
    first = {}
    for variant, number, folder in run_folders(runs):
        first.setdefault(variant, folder)
    for variant, folder in sorted(first.items()):
        events = load_events(folder)
        begin = next(e.time for e in events if e.action == 'workload' and e.phase == 'begin')
        end = next((e.time for e in events if e.action == 'workload' and e.phase == 'end'), None)
        counts = collections.Counter(
            (op.end - begin) // TIMELINE_BIN_US for op in read_ops(workload_log(folder))
            if op.kind == 'A' and op.outcome == 'ok' and op.end >= begin)
        last = (end - begin) // TIMELINE_BIN_US if end else max(counts, default=0)
        for b in range(last):
            bins.append(collections.OrderedDict([('variant', variant),
                                                 ('t_s', b * TIMELINE_BIN_US / 1e6),
                                                 ('appends', counts[b])]))
        for action in ('kill', 'partition'):
            for span in fault_spans(events, action):
                faults.append(collections.OrderedDict([
                    ('variant', variant), ('action', action),
                    ('begin_s', (span[0] - begin) / 1e6), ('end_s', (span[1] - begin) / 1e6)]))
        heal = [e.time for e in events if e.action == 'heal' and e.phase == 'begin']
        if any(f['action'] == 'partition' for f in faults if f['variant'] == variant) and heal:
            faults.append(collections.OrderedDict([
                ('variant', variant), ('action', 'heal'),
                ('begin_s', (heal[0] - begin) / 1e6), ('end_s', (heal[0] - begin) / 1e6)]))
    return bins, faults


def analyze(name, base, runs=None, prefix=''):
    """Measures runs/<variant>/run-<n>/ under base (or the given runs folder) and writes the
    CSV files, with prefix, to base/data/."""
    runs = runs or os.path.join(base, 'runs')
    if not os.path.isdir(runs):
        sys.exit('no such folder: {}'.format(runs))
    rows = []
    for variant, number, folder in run_folders(runs):
        row = collections.OrderedDict([('variant', variant), ('run', number)])
        row.update(run_metrics(name, folder))
        rows.append(row)
    if not rows:
        sys.exit('no runs in {}'.format(runs))
    summary = summarize(name, rows)
    data = os.path.join(base, 'data')
    os.makedirs(data, exist_ok=True)
    written = [prefix + 'runs.csv', prefix + 'summary.csv']
    write_csv(os.path.join(data, written[0]), rows)
    write_csv(os.path.join(data, written[1]), summary)
    if name == 'exp1':
        bins, faults = timeline(runs)
        write_csv(os.path.join(data, 'timeline.csv'), bins)
        write_csv(os.path.join(data, 'faults.csv'), faults)
        written += ['timeline.csv', 'faults.csv']
    for s in summary:
        print('{} ({} runs): {}'.format(s['variant'], s['runs'],
                                        'pass' if s['passed'] else 'FAIL: ' + s['problems']))
        for key in s:
            if key.endswith('_median'):
                metric = key[:-len('_median')]
                print('  {:20} {:>10.3f}  [{:.3f}, {:.3f}]'.format(
                    metric, s[key], s[metric + '_min'], s[metric + '_max']))
    print('wrote {} in {}'.format(', '.join(written), data))
    return all(s['passed'] for s in summary)


def client_logs(folder):
    """The workload log of each client machine: workload.log(.gz), then workload-<i>.log.gz."""
    others = sorted((int(m.group(1)), name) for name in os.listdir(folder)
                    for m in [re.match(r'workload-(\d+)\.log\.gz$', name)] if m)
    return [workload_log(folder)] + [os.path.join(folder, name) for _, name in others]


def common_span(logs):
    """From the latest first start to the earliest last end: the time all machines run."""
    return (max(min(op.start for op in ops) for ops in logs),
            min(max(op.end for op in ops) for ops in logs))


def sweep_row(folder):
    """One Experiment 5 run: load metrics, failed operations and the busiest client machine."""
    with open(os.path.join(folder, 'run.json')) as f:
        info = json.load(f)
    row = collections.OrderedDict([('status', info['status'])])
    try:
        logs = [list(read_ops(path)) for path in client_logs(folder)]
        ops = [op for log in logs for op in log]
        row.update(load_metrics(ops, load_events(folder), common_span(logs)))
        row['failed'] = sum(1 for op in ops if op.outcome == 'failed')
        row['client_machines'] = len(logs)
        seconds, cpus = info['client_cpu_s'], info.get('client_cpus')
        if cpus is None:  # one client machine, before client_cpus (results/exp5-300-channels)
            seconds, cpus = [seconds], [info['driver_cpus']]
        row['client_cpu'] = max(s / info['duration_s'] / n for s, n in zip(seconds, cpus))
    except (OSError, ValueError, KeyError, StopIteration, ZeroDivisionError, TypeError) as error:
        row['error'] = '{}: {}'.format(type(error).__name__, error)
    return row


def sweep_rows(base, folder_pattern, key):
    """A row for each run in base/<folder>/clients-<K>/run-<n>/. The folder's name, matched by
    folder_pattern, gives the value of key: the group count, or the batching setting."""
    if not os.path.isdir(base):
        sys.exit('no such folder: {}'.format(base))
    rows = []
    for name in sorted(os.listdir(base)):
        m = re.match(folder_pattern, name)
        if not m or not os.path.isdir(os.path.join(base, name)):
            continue
        value = int(m.group(1)) if m.group(1).isdigit() else m.group(1)
        for variant, number, folder in run_folders(os.path.join(base, name)):
            c = re.match(r'clients-(\d+)$', variant)
            if c:
                row = collections.OrderedDict([(key, value), ('clients', int(c.group(1))),
                                               ('run', number)])
                row.update(sweep_row(folder))
                rows.append(row)
    if not rows:
        sys.exit('no runs in {}'.format(base))
    rows.sort(key=lambda r: (r[key], r['clients'], r['run']))
    return rows


def with_verdict(steps, key, owned):
    """steps with passed and problems after runs. owned is a list of (step, problem): the step
    is (key value, clients), or None for a problem of the whole experiment."""
    mine = collections.defaultdict(list)
    for step, problem in owned:
        mine[step].append(problem)
    out = []
    for step in steps:
        problems = mine[(step[key], step['clients'])] + mine[None]
        row = collections.OrderedDict()
        for k, v in step.items():
            row[k] = v
            if k == 'runs':
                row['passed'] = not problems
                row['problems'] = '; '.join(problems)
        out.append(row)
    return out


def sweep_steps(rows, key='groups'):
    """One row per key value (group count, or batching) and client count, with the median,
    min and max."""
    out = []
    for value, clients in sorted({(r[key], r['clients']) for r in rows}):
        mine = [r for r in rows if (r[key], r['clients']) == (value, clients)]
        row = collections.OrderedDict([(key, value), ('clients', clients), ('runs', len(mine))])
        row.update(spread(mine, skip=('run', key, 'clients')))
        out.append(row)
    return out


def run_problems(rows, label):
    """A failed run, an error, or a failed operation, for each run."""
    out = []
    for r in rows:
        run = '{} clients-{} run {}'.format(label(r), r['clients'], r['run'])
        if r['status'] != 'ok' or 'error' in r:
            out.append('{}: {}'.format(run, r.get('error', r['status'])))
        elif r['failed']:
            out.append('{}: {} failed operations'.format(run, r['failed']))
    return out


def sweep_peaks(steps):
    """One row per group count: the first step that the next step beats by less than 5%."""
    out = []
    for groups in sorted({s['groups'] for s in steps}):
        mine = [s for s in steps if s['groups'] == groups and 'ops_per_s_median' in s]
        if not mine:
            continue
        for i, step in enumerate(mine):
            after = mine[i + 1] if i + 1 < len(mine) else None
            if after is None or after['ops_per_s_median'] < SWEEP_GAIN * step['ops_per_s_median']:
                break
        row = collections.OrderedDict([('groups', groups), ('peak_clients', step['clients']),
                                       ('reached', after is not None)])
        for key in ('ops_per_s', 'get_p50_ms', 'get_p99_ms', 'append_p50_ms', 'append_p99_ms'):
            row[key] = step.get(key + '_median')
        row['client_cpu'] = max(s.get('client_cpu_max', 0) for s in (step, after) if s)
        row['max_ops_per_s'] = max(s['ops_per_s_median'] for s in mine)
        out.append(row)
    base = next((p['ops_per_s'] for p in out if p['groups'] == 1), None)
    for p in out:
        p['speedup'] = p['ops_per_s'] / base if base else None
    return out


def sweep_problems(rows, peaks):
    """Why the sweep misses the plan's success criterion; empty if it meets it."""
    out = run_problems(rows, lambda r: 'g{}'.format(r['groups']))
    for p in peaks:
        if not p['reached']:
            out.append('g{}: still gains 5% at {} clients; add steps with --clients'.format(
                p['groups'], p['peak_clients']))
        if p['client_cpu'] >= CLIENT_CPU_LIMIT:
            out.append('g{}: a client machine is at {:.0%} CPU at the peak'.format(
                p['groups'], p['client_cpu']))
    by_groups = {p['groups']: p for p in peaks}
    if 1 not in by_groups or 3 not in by_groups:
        out.append('the sweep needs g1 and g3')
    elif by_groups[3]['speedup'] < SPEEDUP_GOAL:
        out.append('3 groups reach {:.2f}x the 1-group peak, under {}x'.format(
            by_groups[3]['speedup'], SPEEDUP_GOAL))
    return out


def write_data(base, tables):
    data = os.path.join(base, 'data')
    os.makedirs(data, exist_ok=True)
    for name, table in tables:
        write_csv(os.path.join(data, name), table)
    return data


def analyze_sweep(base):
    rows = sweep_rows(os.path.join(base, 'runs'), r'g(\d+)$', 'groups')
    steps = sweep_steps(rows)
    peaks = sweep_peaks(steps)
    found = sweep_problems(rows, peaks)
    peak_of = {p['groups']: p['peak_clients'] for p in peaks}

    def owner(problem):
        m = re.match(r'g(\d+) clients-(\d+) run', problem)
        if m:
            return int(m.group(1)), int(m.group(2))
        m = re.match(r'g(\d+): still gains 5% at (\d+) clients', problem)
        if m:
            return int(m.group(1)), int(m.group(2))
        m = re.match(r'g(\d+): ', problem) or re.match(r'(\d+) groups reach', problem)
        if m and int(m.group(1)) in peak_of:
            return int(m.group(1)), peak_of[int(m.group(1))]
        return None

    data = write_data(base, (('runs.csv', rows),
                             ('summary.csv', with_verdict(steps, 'groups',
                                                          [(owner(p), p) for p in found])),
                             ('peaks.csv', peaks)))

    print('groups clients      ops/s [min, max]       get p50/p99 ms  append p50/p99 ms  '
          'failed  client cpu')
    for s in steps:
        if 'ops_per_s_median' not in s:
            print('{:>6} {:>7}  no data'.format(s['groups'], s['clients']))
            continue
        print('{:>6} {:>7} {:>9.0f} [{:.0f}, {:.0f}] {:>7.2f} / {:<7.2f} {:>7.2f} / {:<7.2f} '
              '{:>6} {:>8.0%}'.format(
                  s['groups'], s['clients'], s['ops_per_s_median'], s['ops_per_s_min'],
                  s['ops_per_s_max'], s.get('get_p50_ms_median', 0), s.get('get_p99_ms_median', 0),
                  s.get('append_p50_ms_median', 0), s.get('append_p99_ms_median', 0),
                  s.get('failed_max', 0), s.get('client_cpu_max', 0)))
    for p in peaks:
        print('g{}: peak {:.0f} ops/s at {} clients{}; get p50 {:.2f} ms, p99 {:.2f} ms; '
              'speedup {}'.format(p['groups'], p['ops_per_s'], p['peak_clients'],
                                  '' if p['reached'] else ' (not reached)', p['get_p50_ms'] or 0,
                                  p['get_p99_ms'] or 0,
                                  '-' if p['speedup'] is None else '{:.2f}x'.format(p['speedup'])))
    print('pass' if not found else 'FAIL: ' + '; '.join(found))
    print('wrote runs.csv, summary.csv and peaks.csv in {}'.format(data))
    return not found


def batching_table(steps):
    """One row per client count with both settings: off and on side by side, and the gain."""
    out = []
    for clients in sorted({s['clients'] for s in steps}):
        by = {s['batching']: s for s in steps
              if s['clients'] == clients and 'ops_per_s_median' in s}
        if set(by) != {'off', 'on'}:
            continue
        off, on = by['off'], by['on']
        row = collections.OrderedDict([
            ('clients', clients), ('off_ops_per_s', off['ops_per_s_median']),
            ('on_ops_per_s', on['ops_per_s_median']),
            ('gain', on['ops_per_s_median'] / off['ops_per_s_median']),
            ('off_ops_per_s_max', off['ops_per_s_max']), ('on_ops_per_s_min', on['ops_per_s_min'])])
        for key in ('append_p50_ms', 'append_p99_ms', 'get_p50_ms', 'get_p99_ms'):
            row['off_' + key] = off.get(key + '_median')
            row['on_' + key] = on.get(key + '_median')
        row['client_cpu'] = max(off.get('client_cpu_max', 0), on.get('client_cpu_max', 0))
        out.append(row)
    return out


def batching_problems(rows, table):
    """Why Experiment 6 misses its success criterion; empty if it meets it."""
    out = run_problems(rows, lambda r: 'batch-' + r['batching'])
    for t in table:
        if t['client_cpu'] >= CLIENT_CPU_LIMIT:
            out.append('{} clients: a client machine is at {:.0%} CPU'.format(
                t['clients'], t['client_cpu']))
    if not table:
        out.append('no client count has runs with batching both off and on')
    elif table[-1]['on_ops_per_s_min'] <= table[-1]['off_ops_per_s_max']:
        top = table[-1]
        out.append('at {} clients the slowest batch-on run ({:.0f} ops/s) does not beat the '
                   'fastest batch-off run ({:.0f} ops/s)'.format(
                       top['clients'], top['on_ops_per_s_min'], top['off_ops_per_s_max']))
    return out


def analyze_batching(base):
    rows = sweep_rows(os.path.join(base, 'runs'), r'batch-(off|on)$', 'batching')
    steps = sweep_steps(rows, 'batching')
    table = batching_table(steps)
    found = batching_problems(rows, table)

    def owners(problem):
        m = re.match(r'batch-(off|on) clients-(\d+) run', problem)
        if m:
            return [(m.group(1), int(m.group(2)))]
        m = re.match(r'(\d+) clients: ', problem)
        if m:
            return [('off', int(m.group(1))), ('on', int(m.group(1)))]
        m = re.match(r'at (\d+) clients the slowest', problem)
        if m:
            return [('on', int(m.group(1)))]
        return [None]

    steps = with_verdict(steps, 'batching', [(o, p) for p in found for o in owners(p)])
    data = write_data(base, (('runs.csv', rows), ('summary.csv', steps), ('batching.csv', table)))

    print('clients   ops/s off -> on      gain   append p50 ms off -> on   '
          'append p99 ms off -> on')
    for t in table:
        line = '{:>7} {:>9.0f} -> {:<9.0f} {:>5.2f}x {:>10.2f} -> {:<10.2f} {:>9.2f} -> {:<.2f}'
        print(line.format(t['clients'], t['off_ops_per_s'], t['on_ops_per_s'], t['gain'],
                          t['off_append_p50_ms'], t['on_append_p50_ms'], t['off_append_p99_ms'],
                          t['on_append_p99_ms']))
    print('pass' if not found else 'FAIL: ' + '; '.join(found))
    print('wrote runs.csv, summary.csv and batching.csv in {}'.format(data))
    rerun = os.path.join(base, 'runs', 'exp4-batch')
    if not os.path.isdir(rerun):
        print('FAIL: no rerun of Experiment 4 with batching in {}'.format(rerun))
        return False
    print('Experiment 4 with batching:')
    return analyze('exp4', base, rerun, 'exp4-batch-') and not found


def main():
    parser = argparse.ArgumentParser(description='Check and measure experiment runs.')
    commands = parser.add_subparsers(dest='command')
    commands.required = True
    check = commands.add_parser('check', help='run the history checker on one run folder')
    check.add_argument('run')
    helps = dict({name: 'measure every run of ' + name for name in METRICS},
                 exp5='measure the Experiment 5 sweep',
                 exp6='measure Experiment 6, batching off and on')
    for name in sorted(helps):
        exp = commands.add_parser(name, help=helps[name])
        exp.add_argument('--dir', help='the experiment folder, with runs/ (default: '
                                       'experiments/{})'.format(name))
    args = parser.parse_args()

    if args.command != 'check':
        base = args.dir or os.path.join(EXPERIMENTS, args.command)
        if args.command == 'exp5':
            ok = analyze_sweep(base)
        elif args.command == 'exp6':
            ok = analyze_batching(base)
        else:
            ok = analyze(args.command, base)
        sys.exit(0 if ok else 1)
    try:
        report = check_history(*load_history(args.run))
    except (OSError, ValueError) as error:
        sys.exit('cannot read {}: {}'.format(args.run, error))
    print_report(report)
    sys.exit(1 if report.violations else 0)


if __name__ == '__main__':
    main()
