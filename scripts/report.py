#!/usr/bin/env python3
"""Writes the result of each experiment from the CSV files of scripts/analyze.py.

  scripts/report.py exp1|exp2|exp3|exp4|exp5|exp6|all [--dir ROOT]

ROOT is experiments/ unless --dir names another folder. For each experiment, it reads only
ROOT/<exp>/data/*.csv and writes:

  ROOT/<exp>/summary.txt   the goal, the setup, the main numbers, the plan's expected and
                           success lines, and "met" or "not met"
  ROOT/<exp>/report.pdf    the same, typeset, with a graph and a caption for each result

and then ROOT/summary.txt, one line per experiment. The PDF needs matplotlib. Without it, the
script writes only the text files and says how to make the PDFs on another machine.
Python 3.6, standard library and matplotlib 3.3 or later.
"""

import argparse
import collections
import csv
import os
import re
import textwrap

ROOT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'experiments')
WIDTH = 88

DARK = '#1f5f9e'
MID = '#5e8fc0'
LIGHT = '#a9c3de'
GRAY = '#777777'
RED = '#b03030'

# Experiment 5 keys are the channel numbers "0" ... "2999" (scripts/experiment.py).
SWEEP_CHANNELS = 3000
SPEEDUP_GOAL = 2.5
WINDOW_LIMIT_S = 2.0

Info = collections.namedtuple('Info', 'title goal setup expected success')

INFO = {
    'exp1': Info(
        'Experiment 1: Replication and failover',
        'Each group keeps serving while a majority of its 3 replicas is up, and a leader '
        'failure pauses its clients for about one request timeout.',
        '1 group, 10 clients at most 20 ops/s each, update-heavy mix, 10 channels, 30 s. At '
        '10 s: kill the leader, kill a follower, or partition the leader for 10 s.',
        'A leader crash leaves about 1 s, the request timeout, since the election finishes '
        'within it, and a follower crash none. A partitioned leader commits nothing.',
        'Each leader-crash window is under 2 s, the partitioned leader acknowledges no write, '
        'and no acknowledged message is lost.'),
    'exp2': Info(
        'Experiment 2: Crash recovery',
        'A crashed server restarts from its persisted log and catches up with its group, and '
        'no acknowledged write is lost, even if all 3 replicas crash at once.',
        '1 group, 10 clients at most 20 ops/s each, update-heavy mix, 100 channels, 45 s, logs '
        'of about 10^3, 10^4 and 10^5 entries. Kill a follower at 5 s and restart it at 10 s; '
        'kill all 3 servers at 25 s and restart them at 30 s.',
        'Restart time grows linearly with the log, because there are no snapshots.',
        'The restarted follower catches up, all replicas end with identical logs, and after '
        'the whole-group crash no acknowledged message is lost.'),
    'exp3': Info(
        'Experiment 3: Exactly-once writes',
        'A request retried after a timeout takes effect only once, even if the server applied '
        'it and only the reply was lost.',
        '1 group, 10 clients at most 20 ops/s each, update-heavy mix, 10 channels, 60 s, 20% of '
        'client replies dropped, a leader crash every 10 s (restarted 5 s later). The control '
        'turns off the dedup check (--no-dedup).',
        'With the dedup check off, duplicates appear in every control run.',
        'The checker finds no message twice. The control shows duplicates in every run.'),
    'exp4': Info(
        'Experiment 4: Linearizable operations',
        'Every operation acts as if run one at a time on a single copy, even across leader '
        'changes.',
        '1 group, 8 update-heavy clients and 2 read-only clients, at most 20 ops/s each, 3 '
        'channels, 60 s. A leader crash at 10, 30 and 50 s, and a 5 s leader partition at 20 '
        'and 40 s. Every Get is checked. The control skips the read\'s heartbeat round '
        '(--unsafe-reads).',
        'Without the heartbeat round, a partitioned old leader returns stale reads.',
        'No violations in any run. The control shows stale reads in every run.'),
    'exp5': Info(
        'Experiment 5: Sharding',
        'Throughput grows with the number of shard groups.',
        '1, 2 and 3 groups, read-mostly mix (95% Gets), 3,000 channels with 100 messages each, '
        'closed-loop clients with no rate limit, 20 s per step, no faults. The peak is the '
        'first step that the next step beats by less than 5%.',
        'Near-linear scaling, as groups share nothing and each is bound by its own leader.',
        '3 groups reach at least 2.5x the 1-group throughput, every reply from the key\'s '
        'group.'),
    'exp6': Info(
        'Experiment 6: Batching (stretch goal)',
        'The leader sends several log entries per replication round and disk write.',
        '1 group, update-heavy mix, 3,000 channels with 100 messages each, closed-loop clients '
        'with no rate limit, 20 s per run, batching off and on. Then Experiment 4 (safe reads) '
        'again with batching on.',
        'Higher peak throughput with batching, and roughly unchanged latency at low load.',
        'Batching raises throughput beyond the spread across its runs, and the rerun of '
        'Experiment 4 finds no violations.'),
}

NAMES = sorted(INFO)

# A report is a list of blocks, written as text (summary.txt) or typeset (report.pdf).
Para = collections.namedtuple('Para', 'text')
Table = collections.namedtuple('Table', 'title header rows')
Graph = collections.namedtuple('Graph', 'caption ncols ratios height draw')


# CSV files ---------------------------------------------------------------------------------

def value(text):
    if text in ('', None):
        return None
    if text in ('True', 'False'):
        return text == 'True'
    try:
        return float(text)
    except ValueError:
        return text


def read_csv(data, name):
    path = os.path.join(data, name)
    if not os.path.exists(path):
        return None
    with open(path) as f:
        return [{k: value(v) for k, v in row.items()} for row in csv.DictReader(f)]


def by_key(rows, key):
    return collections.OrderedDict((r[key], r) for r in rows)


def load(base):
    data = os.path.join(base, 'data')
    out = {}
    if os.path.isdir(data):
        for name in os.listdir(data):
            if name.endswith('.csv'):
                out[name] = read_csv(data, name)
    return out


def verdict(name, d):
    """(passed, problems) from the passed and problems columns of the summary files."""
    rows = [('', r) for r in d['summary.csv']]
    if name == 'exp6':
        rerun = d.get('exp4-batch-summary.csv')
        if not rerun:
            return False, ['no rerun of Experiment 4 with batching']
        rows += [('Experiment 4 with batching, ', r) for r in rerun]
    problems = []
    for prefix, r in rows:
        if not r['passed']:
            label = r.get('variant') or ''
            text = str(r.get('problems') or 'failed')
            for p in text.split('; '):
                p = prefix + (label + ': ' + p if label and not p.startswith(label) else p)
                if p not in problems:
                    problems.append(p)
    return not problems, problems


# Numbers -----------------------------------------------------------------------------------

def num(v, digits=0, unit=''):
    if v is None:
        return '-'
    return '{:,.{}f}'.format(v, digits) + unit


def spread(row, key, digits=0, unit=''):
    """median [min, max] of a summary row; the median alone if all runs agree."""
    m = row.get(key + '_median')
    if m is None:
        return '-'
    lo, hi = row.get(key + '_min'), row.get(key + '_max')
    if lo == hi:
        return num(m, digits, unit)
    return '{} [{}, {}]'.format(num(m, digits, unit), num(lo, digits), num(hi, digits))


def pair(row, a, b, digits=2):
    return '{} / {}'.format(num(row.get(a), digits), num(row.get(b), digits))


def runs_note(rows):
    counts = sorted({int(r['runs']) for r in rows if r.get('runs') is not None})
    if not counts:
        return []
    n = str(counts[0]) if len(counts) == 1 else '{}-{}'.format(counts[0], counts[-1])
    return [Para('{} run{} of each. A value is the median [min, max] over the runs.'.format(
        n, '' if n == '1' else 's'))]


def err(row, key, scale=1.0):
    m = row[key + '_median'] / scale
    return m, m - row[key + '_min'] / scale, row[key + '_max'] / scale - m


# Key split of Experiment 5 (the same hash as src/protocol/shard.h) -------------------------

def group_for_key(key, groups):
    h = 0xcbf29ce484222325
    for b in key.encode():
        h = ((h ^ b) * 0x100000001b3) & 0xffffffffffffffff
    h ^= h >> 32
    return h % groups


def split_limit(groups):
    """The best speedup the key split allows: all keys over the keys of the busiest group."""
    # The client library stores channel N under the key channel/N/msgs.
    counts = collections.Counter(group_for_key('channel/%d/msgs' % k, groups)
                                 for k in range(SWEEP_CHANNELS))
    return SWEEP_CHANNELS / max(counts.values())


# Graphs: each draw function gets the axes of one graph -------------------------------------

def bars_with_spread(ax, xs, vals, width, color, label):
    ax.bar(xs, [m for m, _, _ in vals], width, color=color, label=label,
           yerr=[[lo for _, lo, _ in vals], [hi for _, _, hi in vals]],
           error_kw=dict(lw=0.6, capsize=2, ecolor=GRAY))


def exp1_timeline(d, axes):
    bins, faults = d['timeline.csv'], d.get('faults.csv') or []
    top = max(b['appends'] for b in bins) * 1.15
    for ax, v in zip(axes, by_key(bins, 'variant')):
        mine = [f for f in faults if f['variant'] == v]
        part = [f for f in mine if f['action'] == 'partition']
        kill = [f for f in mine if f['action'] == 'kill']
        heal = [f for f in mine if f['action'] == 'heal']
        if part:
            end = heal[0]['begin_s'] if heal else part[0]['end_s']
            lo, hi = part[0]['begin_s'] - 2, end + 3
            ax.axvspan(part[0]['begin_s'], end, color=LIGHT, alpha=0.45, lw=0)
        elif kill:
            lo, hi = kill[0]['begin_s'] - 2, kill[0]['begin_s'] + 4
            ax.axvline(kill[0]['end_s'], color=GRAY, lw=0.8, ls='--')
        else:
            lo, hi = 0, max(b['t_s'] for b in bins if b['variant'] == v)
        pts = [b for b in bins if b['variant'] == v and lo <= b['t_s'] <= hi]
        ax.step([b['t_s'] for b in pts], [b['appends'] for b in pts], where='post', color=DARK,
                lw=0.8)
        ax.set_xlim(lo, hi)
        ax.set_ylim(0, top)
        ax.set_title(v)
        ax.set_xlabel('Time (s)')
    axes[0].set_ylabel('Appends per 100 ms')


def exp1_window(d, axes):
    ax, s = axes[0], d['summary.csv']
    xs = list(range(len(s)))
    bars_with_spread(ax, xs, [err(r, 'window_s') for r in s], 0.5, DARK, None)
    ax.axhline(WINDOW_LIMIT_S, color=GRAY, ls='--', lw=0.8)
    ax.set_xticks(xs)
    ax.set_xticklabels([r['variant'] for r in s])
    ax.set_ylabel('Window (s)')
    ax.set_ylim(0, WINDOW_LIMIT_S * 1.1)


def exp2_restart(d, axes):
    ax, s = axes[0], d['summary.csv']
    ys = list(range(len(s)))
    read = [r['follower_read_ms_median'] or 0 for r in s]
    catch = [r['follower_catchup_ms_median'] or 0 for r in s]
    ax.barh(ys, read, color=DARK, height=0.55, label='Read the log')
    ax.barh(ys, catch, left=read, color=LIGHT, height=0.55, label='Catch up')
    for y, r, c in zip(ys, read, catch):
        ax.text(r + c, y, '  {:.0f} + {:.0f} ms'.format(r, c), va='center', fontsize=8)
    ax.set_yticks(ys)
    ax.set_yticklabels(['{:,.0f} entries'.format(r['follower_entries_median'] or 0) for r in s])
    ax.set_xlabel('Restart time (ms)')
    ax.set_xlim(0, max(r + c for r, c in zip(read, catch)) * 1.35)
    ax.legend(loc='lower right')


def exp3_dedup(d, axes):
    ax, s = axes[0], by_key(d['summary.csv'], 'variant')
    metrics = [('retried_appends', 'Retried Appends'), ('duplicated', 'Duplicated messages'),
               ('extra_copies', 'Extra copies')]
    width = 0.36
    for i, (v, color) in enumerate([('dedup', DARK), ('no-dedup', LIGHT)]):
        if v in s:
            xs = [j + (i - 0.5) * width for j in range(len(metrics))]
            bars_with_spread(ax, xs, [err(s[v], m) for m, _ in metrics], width, color, v)
    ax.set_xticks(range(len(metrics)))
    ax.set_xticklabels([label for _, label in metrics])
    ax.set_ylabel('Count per run')
    ax.legend(loc='upper left')


def exp4_reads(d, axes, summary='summary.csv'):
    (a1, a2), s = axes, by_key(d[summary], 'variant')
    width = 0.38
    for i, (v, color) in enumerate([('safe', DARK), ('unsafe-reads', LIGHT)]):
        if v not in s:
            continue
        xs = [c + (i - 0.5) * width for c in range(1, 7)]
        a1.bar(xs, [s[v]['check_{}_median'.format(c)] for c in range(1, 7)], width, color=color,
               label=v)
        xs = [j + (i - 0.5) * width for j in range(2)]
        a2.bar(xs, [s[v]['get_p50_ms_median'], s[v]['get_p99_ms_median']], width, color=color)
    a1.set_xticks(range(1, 7))
    a1.set_xlabel('Checker check')
    a1.set_ylabel('Violations per run')
    a1.set_ylim(bottom=0)
    a1.legend(loc='upper right')
    a2.set_xticks([0, 1])
    a2.set_xticklabels(['Get p50', 'Get p99'])
    a2.set_ylabel('Latency (ms)')


GROUP_COLORS = [LIGHT, MID, DARK]


def exp5_throughput(d, axes):
    ax, steps = axes[0], d['summary.csv']
    peaks = by_key(d['peaks.csv'], 'groups')
    for i, g in enumerate(sorted({int(r['groups']) for r in steps})):
        mine = sorted([r for r in steps if int(r['groups']) == g], key=lambda r: r['clients'])
        vals = [err(r, 'ops_per_s', 1000) for r in mine]
        color = GROUP_COLORS[min(i, 2)]
        ax.errorbar([r['clients'] for r in mine], [m for m, _, _ in vals],
                    yerr=[[lo for _, lo, _ in vals], [hi for _, _, hi in vals]], color=color,
                    marker='o', ms=3, lw=1.1, capsize=2, elinewidth=0.6,
                    label='{} group{}'.format(g, '' if g == 1 else 's'))
        p = peaks.get(float(g))
        if p:
            ax.plot([p['peak_clients']], [p['ops_per_s'] / 1000], marker='*', ms=11, color=color,
                    mec=DARK, mew=0.5, ls='none')
    clients = sorted({int(r['clients']) for r in steps})
    ax.set_xscale('log', base=2)
    ax.set_xticks(clients)
    ax.set_xticklabels([str(c) for c in clients])
    ax.minorticks_off()
    ax.set_xlabel('Closed-loop clients')
    ax.set_ylabel('Throughput (1,000 ops/s)')
    ax.legend(loc='upper left')


def exp5_speedup(d, axes):
    ax, peaks = axes[0], by_key(d['peaks.csv'], 'groups')
    gs = sorted(int(g) for g in peaks)
    sp = [peaks[float(g)]['speedup'] for g in gs]
    ax.bar(gs, sp, 0.55, color=[GROUP_COLORS[min(i, 2)] for i in range(len(gs))])
    for g, v in zip(gs, sp):
        ax.text(g, v - 0.08, '{:.2f}x'.format(v), ha='center', va='top', fontsize=8.5,
                color='black' if g == gs[0] else 'white')
    ax.plot(gs, gs, color=GRAY, lw=0.8, ls=':', label='Linear')
    ax.plot(gs, [split_limit(g) for g in gs], color=GRAY, lw=0.8, ls='--',
            label='Key split limit')
    if 3 in gs:
        ax.plot([2.65, 3.35], [SPEEDUP_GOAL] * 2, color='black', lw=1.0, label='Goal (2.5x)')
    ax.set_xticks(gs)
    ax.set_xlabel('Shard groups')
    ax.set_ylabel('Peak speedup')
    ax.set_ylim(0, max(gs) + 0.4)
    ax.legend(loc='upper left')


def exp6_batching(d, axes):
    (a1, a2), s = axes, d['summary.csv']
    labels = []
    for setting, color in (('off', LIGHT), ('on', DARK)):
        mine = sorted([r for r in s if r['batching'] == setting], key=lambda r: r['clients'])
        xs = list(range(len(mine)))
        vals = [err(r, 'ops_per_s', 1000) for r in mine]
        a1.errorbar(xs, [m for m, _, _ in vals],
                    yerr=[[lo for _, lo, _ in vals], [hi for _, _, hi in vals]], color=color,
                    marker='o', ms=3, lw=1.1, capsize=2, elinewidth=0.6,
                    label='batching ' + setting)
        a2.plot(xs, [r['append_p50_ms_median'] for r in mine], color=color, marker='o', ms=3,
                label='batching ' + setting)
        labels = ['{:.0f}'.format(r['clients']) for r in mine]
    for ax in (a1, a2):
        ax.set_xticks(range(len(labels)))
        ax.set_xticklabels(labels)
        ax.set_xlabel('Closed-loop clients')
    a1.set_ylim(bottom=0)
    a1.set_ylabel('Throughput (1,000 ops/s)')
    a1.legend(loc='upper left')
    a2.set_yscale('log')
    a2.set_ylabel('Append p50 latency (ms)')


# The blocks of each experiment -------------------------------------------------------------

def exp1_blocks(d):
    s = d['summary.csv']
    rows = [[r['variant'], int(r['runs']), spread(r, 'window_s', 3, ' s'),
             spread(r, 'leader_changes'), spread(r, 'ops_per_s', 1),
             pair(r, 'append_p50_ms_median', 'append_p99_ms_median'), spread(r, 'lost'),
             spread(r, 'violations')] for r in s]
    out = runs_note(s) + [
        Table('Results', ['Variant', 'Runs', 'Window', 'Leader changes', 'Ops/s',
                          'Append p50 / p99 ms', 'Lost', 'Violations'], rows),
        Para('Window: the largest gap between two successful Appends, over all clients, that '
             'overlaps the fault. It uses only the client clock.')]
    if d.get('timeline.csv'):
        variants = list(by_key(d['timeline.csv'], 'variant'))
        ratios = [1.6 if v == 'partition' else 1 for v in variants]
        out.append(Graph('Successful Appends per 100 ms in the first run of each variant, '
                         'around the fault (dashed line: the kill; shaded: the partition). A '
                         'leader fault stops the writes until the clients reach the new leader. '
                         'A follower crash does not stop them.', len(variants), ratios, 2.3,
                         lambda axes: exp1_timeline(d, axes)))
    out.append(Graph('The window of each variant (median, with min and max) against the 2 s '
                     'limit for a leader fault (dashed line).', 1, None, 2.2,
                     lambda axes: exp1_window(d, axes)))
    return out


def exp2_blocks(d):
    s = d['summary.csv']
    rows = [[r['variant'], int(r['runs']), spread(r, 'follower_entries'),
             spread(r, 'follower_read_ms', 0, ' ms'), spread(r, 'follower_catchup_ms', 0, ' ms'),
             spread(r, 'group_window_s', 2, ' s'), spread(r, 'lost'), spread(r, 'violations')]
            for r in s]
    return runs_note(s) + [
        Table('Results', ['Variant', 'Runs', 'Log entries', 'Read the log', 'Catch up',
                          'Group window', 'Lost', 'Violations'], rows),
        Para('Read the log and Catch up: the restarted follower, from its own log. Group '
             'window: the gap in writes after the whole-group crash.'),
        Graph('The restart time of the crashed follower, split into reading its log and '
              'catching up with the leader (medians). Reading grows with the log. Catching up '
              'depends on the entries the follower missed while it was down.', 1, None, 2.2,
              lambda axes: exp2_restart(d, axes))]


def exp3_blocks(d):
    s = d['summary.csv']
    rows = [[r['variant'], int(r['runs']), spread(r, 'retried_appends'), spread(r, 'duplicated'),
             spread(r, 'extra_copies'), spread(r, 'lost'), spread(r, 'ops_per_s', 1)] for r in s]
    return runs_note(s) + [
        Table('Results', ['Variant', 'Runs', 'Retried Appends', 'Duplicated', 'Extra copies',
                          'Lost', 'Ops/s'], rows),
        Graph('Retries and duplicates per run (median, with min and max). With the dedup '
              'check, a retried Append takes effect once. Without it (the control), almost '
              'every retry becomes a duplicate.', 1, None, 2.4,
              lambda axes: exp3_dedup(d, axes))]


def exp4_table(s, title):
    rows = [[r['variant'], int(r['runs'])] +
            [num(r.get('check_{}_median'.format(c))) for c in range(1, 7)] +
            [pair(r, 'get_p50_ms_median', 'get_p99_ms_median'), spread(r, 'lost')] for r in s]
    return Table(title, ['Variant', 'Runs', 'Check 1', '2', '3', '4', '5', '6',
                         'Get p50 / p99 ms', 'Lost'], rows)


def exp4_blocks(d):
    s = d['summary.csv']
    return runs_note(s) + [
        exp4_table(s, 'Checker violations per run'),
        Para('Check 2 counts stale reads: reads that miss an Append acknowledged before they '
             'started. Check 3 counts reads that return less than an earlier read.'),
        Graph('Left: violations of each checker check per run (medians). Safe reads have none. '
              'Without the heartbeat round (the control), a partitioned old leader returns '
              'stale reads. Right: Get latency; the heartbeat round is the difference.',
              2, [1.6, 1], 2.4, lambda axes: exp4_reads(d, axes))]


def exp5_blocks(d):
    steps, peaks = d['summary.csv'], d['peaks.csv']
    clients = sorted({int(r['clients']) for r in steps})
    groups = sorted({int(r['groups']) for r in steps})
    cell = {(int(r['groups']), int(r['clients'])): r for r in steps}
    rows = [['{} group{}'.format(g, '' if g == 1 else 's')] +
            [num(cell[(g, c)].get('ops_per_s_median')) if (g, c) in cell else '-'
             for c in clients] for g in groups]
    peak_rows = [[int(p['groups']), int(p['peak_clients']), num(p['ops_per_s']),
                  pair(p, 'get_p50_ms', 'get_p99_ms'), '{:.2f}x'.format(p['speedup']),
                  '{:.2f}x'.format(split_limit(int(p['groups']))),
                  '{:.0%}'.format(p['client_cpu'])] for p in peaks]
    failed = sum(r.get('failed_max') or 0 for r in steps)
    return runs_note(steps) + [
        Table('Throughput (ops/s) at each client count', ['Clients'] + [str(c) for c in clients],
              rows),
        Table('Peak of each group count', ['Groups', 'Clients', 'Peak ops/s', 'Get p50 / p99 ms',
                                           'Speedup', 'Key split limit', 'Client CPU'],
              peak_rows),
        Para('Failed operations in the worst run: {:.0f}. A reply from the wrong group counts '
             'as failed. Key split limit: the best speedup that the split of the 3,000 keys '
             'over the groups allows. Client CPU: the busiest client machine.'.format(failed)),
        Graph('Throughput at each client count (median, with min and max), one line per group '
              'count. The star marks the peak: the first step that the next step beats by less '
              'than 5%.', 1, None, 2.6, lambda axes: exp5_throughput(d, axes)),
        Graph('The peak of each group count over the 1-group peak, with linear scaling '
              '(dotted), the limit of the key split (dashed) and the plan\'s goal for 3 groups '
              '(black).', 1, None, 2.4, lambda axes: exp5_speedup(d, axes))]


def exp6_blocks(d):
    rows = [[int(t['clients']), num(t['off_ops_per_s']), num(t['on_ops_per_s']),
             '{:.2f}x'.format(t['gain']),
             '{} -> {}'.format(num(t['off_append_p50_ms'], 2), num(t['on_append_p50_ms'], 2)),
             '{} -> {}'.format(num(t['off_append_p99_ms'], 2), num(t['on_append_p99_ms'], 2))]
            for t in d['batching.csv']]
    out = runs_note(d['summary.csv']) + [
        Table('Batching off and on (medians)', ['Clients', 'Off ops/s', 'On ops/s', 'Gain',
                                                'Append p50 ms', 'Append p99 ms'], rows),
        Graph('Left: throughput (median, with min and max). Right: Append p50 latency, on a '
              'log scale. One client has one entry in flight, so there is nothing to batch. '
              'With more clients, the waiting entries share one fsync and one AppendEntries.',
              2, None, 2.4, lambda axes: exp6_batching(d, axes))]
    rerun = d.get('exp4-batch-summary.csv')
    if rerun:
        out += [exp4_table(rerun, 'Experiment 4 (safe reads) with batching on: checker '
                                  'violations per run')]
    return out


BLOCKS = {'exp1': exp1_blocks, 'exp2': exp2_blocks, 'exp3': exp3_blocks, 'exp4': exp4_blocks,
          'exp5': exp5_blocks, 'exp6': exp6_blocks}


# summary.txt -------------------------------------------------------------------------------

def text_table(header, rows):
    widths = [max(len(str(c)) for c in col) for col in zip(header, *rows)]
    line = lambda cells: '  '.join(str(c).ljust(w) for c, w in zip(cells, widths)).rstrip()
    return [line(header), line(['-' * w for w in widths])] + [line(r) for r in rows]


def wrapped(label, text):
    return textwrap.wrap(text, WIDTH, initial_indent=label, subsequent_indent=' ' * len(label))


def summary_text(name, blocks, passed, problems):
    info = INFO[name]
    lines = [info.title, '=' * len(info.title), '']
    lines += wrapped('Goal:     ', info.goal) + wrapped('Setup:    ', info.setup)
    for b in blocks:
        if isinstance(b, Para):
            lines += [''] + textwrap.wrap(b.text, WIDTH)
        elif isinstance(b, Table):
            lines += ['', b.title + ':', ''] + text_table(b.header, b.rows)
    lines += ['']
    lines += wrapped('Expected: ', info.expected) + wrapped('Success:  ', info.success)
    lines += ['', 'Result:   ' + ('MET' if passed else 'NOT MET')]
    for problem in problems:
        lines += wrapped('          - ', problem)
    return '\n'.join(lines) + '\n'


# report.pdf: letter pages, filled from the top -------------------------------------------

class Document:
    PAGE_W, PAGE_H = 8.5, 11.0
    LEFT, RIGHT, TOP, BOTTOM = 0.9, 0.9, 0.9, 0.8
    FONT = 'STIXGeneral'

    def __init__(self, plt, title):
        self.plt = plt
        self.title = title
        self.pages = []
        self.figures = 0
        self.width = self.PAGE_W - self.LEFT - self.RIGHT
        self.new_page()

    def new_page(self):
        self.fig = self.plt.figure(figsize=(self.PAGE_W, self.PAGE_H))
        self.pages.append(self.fig)
        self.y = self.PAGE_H - self.TOP
        self.fig.text(0.5, 0.4 / self.PAGE_H, '{} \u2013 page {}'.format(
            self.title, len(self.pages)), ha='center', fontsize=8, color=GRAY, family=self.FONT)

    def room(self, height):
        if self.y - height < self.BOTTOM:
            self.new_page()

    def text(self, x, y, s, size, bold=False, **kw):
        s = re.sub(r'10\^(\d+)', r'$10^{\1}$', s.replace('->', '\u2192'))
        self.fig.text(x / self.PAGE_W, y / self.PAGE_H, s, fontsize=size, va='top',
                      family=self.FONT, weight='bold' if bold else 'normal', **kw)

    def chars(self, width, size):
        return max(20, int(width * 72 / (size * 0.43)))

    def line(self, y, x0=None, x1=None, lw=0.6):
        from matplotlib.lines import Line2D
        x0 = self.LEFT if x0 is None else x0
        x1 = self.LEFT + self.width if x1 is None else x1
        self.fig.add_artist(Line2D([x0 / self.PAGE_W, x1 / self.PAGE_W],
                                   [y / self.PAGE_H] * 2, lw=lw, color='black'))

    def heading(self, s, size=16):
        self.room(0.5)
        self.text(self.LEFT, self.y, s, size, bold=True)
        self.y -= size / 72 * 1.6

    def paragraph(self, s, size=10, label=None, color='black', gap=0.08):
        indent = 0.95 if label else 0
        lines = textwrap.wrap(s, self.chars(self.width - indent, size))
        step = size / 72 * 1.35
        self.room(step * max(1, len(lines)))
        if label:
            self.text(self.LEFT, self.y, label, size, bold=True)
        for line in lines:
            self.text(self.LEFT + indent, self.y, line, size, color=color)
            self.y -= step
        self.y -= gap

    def table(self, title, header, rows, size=9):
        cw = size * 0.46 / 72
        widths = [max(len(str(c)) for c in col) * cw + 0.16 for col in zip(header, *rows)]
        scale = min(1.0, self.width / sum(widths))
        size, widths = size * scale, [w * scale for w in widths]
        step = size / 72 * 1.65
        self.room(step * (len(rows) + 3))
        self.text(self.LEFT, self.y, title, size + 1, bold=True)
        self.y -= step * 1.2
        self.line(self.y + 0.03, lw=0.8)
        x = self.LEFT
        for h, w in zip(header, widths):
            self.text(x, self.y - 0.04, h, size, bold=True)
            x += w
        self.y -= step
        self.line(self.y + 0.01, lw=0.4)
        for row in rows:
            x = self.LEFT
            for c, w in zip(row, widths):
                self.text(x, self.y - 0.04, str(c), size)
                x += w
            self.y -= step
        self.line(self.y + 0.01, lw=0.8)
        self.y -= 0.25

    def graph(self, g):
        lines = textwrap.wrap(g.caption, self.chars(self.width, 9))
        need = g.height + 0.55 + len(lines) * 0.17
        self.room(need)
        bottom = self.y - g.height - 0.1
        grid = self.fig.add_gridspec(1, g.ncols, left=(self.LEFT + 0.45) / self.PAGE_W,
                                     right=(self.LEFT + self.width) / self.PAGE_W,
                                     top=(self.y - 0.2) / self.PAGE_H,
                                     bottom=bottom / self.PAGE_H, wspace=0.35,
                                     width_ratios=g.ratios)
        axes = [self.fig.add_subplot(grid[0, i]) for i in range(g.ncols)]
        g.draw(axes)
        self.y = bottom - 0.45
        self.figures += 1
        for i, line in enumerate(lines):
            text = ('Figure {}. '.format(self.figures) if i == 0 else '') + line
            self.text(self.LEFT, self.y, text, 9)
            self.y -= 0.17
        self.y -= 0.2

    def save(self, path):
        from matplotlib.backends.backend_pdf import PdfPages
        with PdfPages(path) as pdf:
            for fig in self.pages:
                pdf.savefig(fig)
                self.plt.close(fig)


def write_pdf(plt, path, name, blocks, passed, problems):
    info = INFO[name]
    doc = Document(plt, info.title.split(':')[0])
    doc.heading(info.title)
    doc.line(doc.y + 0.12, lw=0.8)
    doc.y -= 0.1
    doc.paragraph(info.goal, label='Goal')
    doc.paragraph(info.setup, label='Setup')
    doc.y -= 0.1
    for b in blocks:
        if isinstance(b, Para):
            doc.paragraph(b.text, size=9, gap=0.15)
        elif isinstance(b, Table):
            doc.table(b.title, b.header, b.rows)
        else:
            doc.graph(b)
    doc.room(1.4)
    doc.heading('Result', 13)
    doc.paragraph(info.expected, label='Expected')
    doc.paragraph(info.success, label='Success')
    doc.paragraph('MET' if passed else 'NOT MET', size=11, label='Result',
                  color=DARK if passed else RED)
    for problem in problems:
        doc.paragraph('- ' + problem, size=9.5, label=' ', gap=0.02)
    doc.save(path)


# Main --------------------------------------------------------------------------------------

def setup_matplotlib():
    try:
        import matplotlib
    except ImportError:
        return None
    matplotlib.use('Agg')
    import matplotlib.pyplot as plt
    plt.rcParams.update({
        'font.family': 'serif',
        'font.serif': ['STIXGeneral', 'DejaVu Serif'],
        'mathtext.fontset': 'stix',
        'font.size': 9,
        'axes.titlesize': 9.5,
        'legend.fontsize': 8,
        'xtick.labelsize': 8,
        'ytick.labelsize': 8,
        'axes.spines.top': False,
        'axes.spines.right': False,
        'axes.linewidth': 0.6,
        'legend.frameon': False,
    })
    return plt


def report(name, root, plt):
    base = os.path.join(root, name)
    d = load(base)
    if not d.get('summary.csv'):
        print('{}: no data in {}; run scripts/analyze.py {} first'.format(
            name, os.path.join(base, 'data'), name))
        return None
    passed, problems = verdict(name, d)
    blocks = BLOCKS[name](d)
    with open(os.path.join(base, 'summary.txt'), 'w') as f:
        f.write(summary_text(name, blocks, passed, problems))
    written = ['summary.txt']
    if plt:
        write_pdf(plt, os.path.join(base, 'report.pdf'), name, blocks, passed, problems)
        written.append('report.pdf')
    print('{}: wrote {} in {}'.format(name, ' and '.join(written), base))
    return passed


def write_index(root):
    lines = ['Backchannel experiments', '=======================', '']
    for name in NAMES:
        d = load(os.path.join(root, name))
        if not d.get('summary.csv'):
            continue
        passed, _ = verdict(name, d)
        pdf = os.path.join(name, 'report.pdf')
        lines.append('{}  {:42} {:8} {}'.format(
            name, INFO[name].title.split(': ', 1)[1], 'MET' if passed else 'NOT MET',
            pdf if os.path.exists(os.path.join(root, pdf)) else os.path.join(name, 'summary.txt')))
    lines += ['', 'Each experiment folder has summary.txt (text) and report.pdf (with graphs).']
    text = '\n'.join(lines) + '\n'
    with open(os.path.join(root, 'summary.txt'), 'w') as f:
        f.write(text)
    return text


def main():
    parser = argparse.ArgumentParser(description='Write summary.txt and report.pdf for each '
                                                 'experiment from its CSV files.')
    parser.add_argument('experiment', choices=NAMES + ['all'])
    parser.add_argument('--dir', default=ROOT,
                        help='the folder of all experiments (default: experiments/)')
    args = parser.parse_args()
    plt = setup_matplotlib()
    if not plt:
        print('matplotlib is not installed: writing summary.txt only. To make the PDFs, copy '
              'the experiment folders to a machine with matplotlib and run '
              'scripts/report.py all --dir FOLDER there.')
    for name in NAMES if args.experiment == 'all' else [args.experiment]:
        report(name, args.dir, plt)
    print()
    print(write_index(args.dir), end='')


if __name__ == '__main__':
    main()
