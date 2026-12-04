#!/usr/bin/env python3
"""Writes the result of each experiment from the CSV files of scripts/analyze.py.

  scripts/report.py exp1|exp2|exp3|exp4|exp5|exp6|all [--dir ROOT]

ROOT is experiments/ unless --dir names another folder. For each experiment, it reads only
ROOT/<exp>/data/*.csv and writes:

  ROOT/<exp>/summary.txt   the main numbers, the plan's expected and success lines, and
                           "met" or "not met"
  ROOT/<exp>/report.pdf    page 1: the same summary; then one graph per page

and then ROOT/summary.txt, one line per experiment. The PDF needs matplotlib. Without it, the
script writes only the text files and says how to make the PDFs on another machine.
Python 3.6, standard library and matplotlib 3.3 or later.
"""

import argparse
import collections
import csv
import os
import sys
import textwrap

ROOT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'experiments')
WIDTH = 88

DARK = '#1f5f9e'
MID = '#5e8fc0'
LIGHT = '#a9c3de'
GRAY = '#777777'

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


# Text --------------------------------------------------------------------------------------

def num(v, digits=0, unit=''):
    if v is None:
        return '-'
    text = '{:,.{}f}'.format(v, digits)
    return text + unit


def spread(row, key, digits=0, unit=''):
    """median [min, max] of a summary row."""
    m = row.get(key + '_median')
    if m is None:
        return '-'
    lo, hi = row.get(key + '_min'), row.get(key + '_max')
    if lo == hi:
        return num(m, digits, unit)
    return '{} [{}, {}]'.format(num(m, digits, unit), num(lo, digits), num(hi, digits))


def table(header, rows):
    widths = [max(len(str(c)) for c in col) for col in zip(header, *rows)]
    line = lambda cells: '  '.join(str(c).ljust(w) for c, w in zip(cells, widths)).rstrip()
    return [line(header), line(['-' * w for w in widths])] + [line(r) for r in rows]


def wrapped(label, text):
    return textwrap.wrap(text, WIDTH, initial_indent=label,
                         subsequent_indent=' ' * len(label))


def runs_note(rows):
    counts = sorted({int(r['runs']) for r in rows if r.get('runs') is not None})
    if not counts:
        return []
    n = '{}'.format(counts[0]) if len(counts) == 1 else '{}-{}'.format(counts[0], counts[-1])
    return ['Runs: {} of each. Each value is the median [min, max] over the runs.'.format(n)]


def exp1_lines(d):
    s = d['summary.csv']
    rows = [[r['variant'], int(r['runs']), spread(r, 'window_s', 3, ' s'),
             spread(r, 'leader_changes'), spread(r, 'ops_per_s', 1),
             '{} / {}'.format(num(r.get('append_p50_ms_median'), 2),
                              num(r.get('append_p99_ms_median'), 2)),
             spread(r, 'lost'), spread(r, 'violations')] for r in s]
    return runs_note(s) + [''] + table(
        ['Variant', 'Runs', 'Window', 'Leader changes', 'Ops/s', 'Append p50/p99 ms', 'Lost',
         'Violations'], rows) + ['', 'Window: the largest gap between two successful Appends '
                                 'that overlaps the fault.']


def exp2_lines(d):
    s = d['summary.csv']
    rows = [[r['variant'], int(r['runs']), spread(r, 'follower_entries'),
             spread(r, 'follower_read_ms', 0, ' ms'), spread(r, 'follower_catchup_ms', 0, ' ms'),
             spread(r, 'group_window_s', 2, ' s'), spread(r, 'lost'), spread(r, 'violations')]
            for r in s]
    return runs_note(s) + [''] + table(
        ['Variant', 'Runs', 'Log entries', 'Read the log', 'Catch up', 'Group window', 'Lost',
         'Violations'], rows) + ['', 'Read the log and Catch up: the restarted follower, from '
                                 'its own log.']


def exp3_lines(d):
    s = d['summary.csv']
    rows = [[r['variant'], int(r['runs']), spread(r, 'retried_appends'), spread(r, 'duplicated'),
             spread(r, 'extra_copies'), spread(r, 'lost'), spread(r, 'ops_per_s', 1)] for r in s]
    return runs_note(s) + [''] + table(
        ['Variant', 'Runs', 'Retried Appends', 'Duplicated', 'Extra copies', 'Lost', 'Ops/s'],
        rows)


def exp4_lines(d, s=None):
    s = s or d['summary.csv']
    rows = [[r['variant'], int(r['runs'])] +
            [num(r.get('check_{}_median'.format(c))) for c in range(1, 7)] +
            ['{} / {}'.format(num(r.get('get_p50_ms_median'), 2),
                              num(r.get('get_p99_ms_median'), 2)), spread(r, 'lost')]
            for r in s]
    return runs_note(s) + [''] + table(
        ['Variant', 'Runs', 'Check 1', '2', '3', '4', '5', '6', 'Get p50/p99 ms', 'Lost'], rows) + [
        '', 'Check 2 counts stale reads: reads that miss an Append acknowledged before they '
        'started.']


def exp5_lines(d):
    steps, peaks = d['summary.csv'], d['peaks.csv']
    clients = sorted({int(r['clients']) for r in steps})
    groups = sorted({int(r['groups']) for r in steps})
    cell = {(int(r['groups']), int(r['clients'])): r for r in steps}
    rows = [['{} group{}'.format(g, '' if g == 1 else 's')] +
            [num(cell[(g, c)].get('ops_per_s_median')) if (g, c) in cell else '-'
             for c in clients] for g in groups]
    lines = runs_note(steps) + ['', 'Throughput (ops/s) at each client count:', '']
    lines += table(['Clients'] + [str(c) for c in clients], rows)
    rows = [[int(p['groups']), int(p['peak_clients']), num(p['ops_per_s']),
             '{} / {}'.format(num(p['get_p50_ms'], 2), num(p['get_p99_ms'], 2)),
             '{:.2f}x'.format(p['speedup']), '{:.2f}x'.format(split_limit(int(p['groups']))),
             '{:.0%}'.format(p['client_cpu'])] for p in peaks]
    lines += ['', 'Peak of each group count:', ''] + table(
        ['Groups', 'Clients', 'Peak ops/s', 'Get p50/p99 ms', 'Speedup', 'Key split limit',
         'Client CPU'], rows)
    failed = sum(r.get('failed_max') or 0 for r in steps)
    lines += ['', 'Failed operations in the worst run: {:.0f}. A reply from the wrong group '
              'counts as failed.'.format(failed)]
    return lines


def exp6_lines(d):
    table_rows = d['batching.csv']
    rows = [[int(t['clients']), num(t['off_ops_per_s']), num(t['on_ops_per_s']),
             '{:.2f}x'.format(t['gain']),
             '{} -> {}'.format(num(t['off_append_p50_ms'], 2), num(t['on_append_p50_ms'], 2)),
             '{} -> {}'.format(num(t['off_append_p99_ms'], 2), num(t['on_append_p99_ms'], 2))]
            for t in table_rows]
    lines = runs_note(d['summary.csv']) + ['', 'Batching off and on:', ''] + table(
        ['Clients', 'Off ops/s', 'On ops/s', 'Gain', 'Append p50 ms', 'Append p99 ms'], rows)
    rerun = d.get('exp4-batch-summary.csv')
    if rerun:
        lines += ['', 'Experiment 4 (safe reads) with batching on:', '']
        lines += exp4_lines(d, rerun)[2:]
    return lines


LINES = {'exp1': exp1_lines, 'exp2': exp2_lines, 'exp3': exp3_lines, 'exp4': exp4_lines,
         'exp5': exp5_lines, 'exp6': exp6_lines}


def summary_text(name, d):
    info = INFO[name]
    verdict = d['verdict.csv'][0]
    lines = [info.title, '=' * len(info.title), '']
    lines += wrapped('Goal:     ', info.goal)
    lines += wrapped('Setup:    ', info.setup)
    lines += ['']
    lines += LINES[name](d)
    lines += ['']
    lines += wrapped('Expected: ', info.expected)
    lines += wrapped('Success:  ', info.success)
    lines += ['', 'Result:   ' + ('MET' if verdict['passed'] else 'NOT MET')]
    if verdict.get('problems'):
        for problem in str(verdict['problems']).split('; '):
            lines += wrapped('          - ', problem)
    return '\n'.join(lines) + '\n'


# Key split of Experiment 5 (the same hash as src/protocol/shard.h) -------------------------

def group_for_key(key, groups):
    h = 0xcbf29ce484222325
    for b in key.encode():
        h = ((h ^ b) * 0x100000001b3) & 0xffffffffffffffff
    h ^= h >> 32
    return h % groups


def split_limit(groups):
    """The best speedup the key split allows: all keys over the keys of the busiest group."""
    counts = collections.Counter(group_for_key(str(k), groups) for k in range(SWEEP_CHANNELS))
    return SWEEP_CHANNELS / max(counts.values())


# Graphs ------------------------------------------------------------------------------------

def setup_matplotlib():
    try:
        import matplotlib
    except ImportError:
        return None
    matplotlib.use('Agg')
    import matplotlib.pyplot as plt
    plt.rcParams.update({
        'font.family': 'serif',
        'font.serif': ['cmr10', 'DejaVu Serif'],
        'mathtext.fontset': 'cm',
        'axes.formatter.use_mathtext': True,
        'font.size': 9,
        'axes.titlesize': 10,
        'legend.fontsize': 8,
        'xtick.labelsize': 8,
        'ytick.labelsize': 8,
        'axes.spines.top': False,
        'axes.spines.right': False,
        'axes.linewidth': 0.6,
        'legend.frameon': False,
    })
    return plt


def page(plt, title, caption, ncols=1, ratios=None):
    """A letter page with a title, a row of ncols graphs and a caption under them."""
    fig = plt.figure(figsize=(8.5, 11))
    fig.text(0.08, 0.94, title, fontsize=14)
    grid = fig.add_gridspec(1, ncols, left=0.1, right=0.92, top=0.9, bottom=0.6, wspace=0.3,
                            width_ratios=ratios)
    axes = [fig.add_subplot(grid[0, i]) for i in range(ncols)]
    fig.text(0.08, 0.55, '\n'.join(textwrap.wrap(caption, 95)), fontsize=9.5, va='top')
    return fig, axes


def text_page(plt, text):
    fig = plt.figure(figsize=(8.5, 11))
    fig.text(0.06, 0.95, text, family='monospace', fontsize=7.4, va='top')
    return fig


def err(row, key, scale=1.0):
    m = row[key + '_median'] / scale
    return m, m - row[key + '_min'] / scale, row[key + '_max'] / scale - m


def bars_with_spread(ax, xs, vals, width, color, label):
    ax.bar(xs, [m for m, _, _ in vals], width, color=color, label=label,
           yerr=[[lo for _, lo, _ in vals], [hi for _, _, hi in vals]],
           error_kw=dict(lw=0.6, capsize=2, ecolor=GRAY))


def exp1_pages(plt, d):
    bins, faults = d.get('timeline.csv'), d.get('faults.csv') or []
    pages = []
    if bins:
        variants = list(by_key(bins, 'variant'))
        ratios = [1.6 if any(f['variant'] == v and f['action'] == 'partition' for f in faults)
                  else 1 for v in variants]
        top = max(b['appends'] for b in bins) * 1.1
        fig, axes = page(plt, 'Successful Appends over time',
                         'Successful Appends per 100 ms in the first run of each variant, around '
                         'the fault. A leader fault stops the writes until the clients reach the '
                         'new leader. A follower crash does not stop them.',
                         len(variants), ratios)
        for ax, v in zip(axes, variants):
            mine = [f for f in faults if f['variant'] == v]
            part = [f for f in mine if f['action'] == 'partition']
            kill = [f for f in mine if f['action'] == 'kill']
            heal = [f for f in mine if f['action'] == 'heal']
            if part:
                lo = part[0]['begin_s'] - 2
                hi = (heal[0]['begin_s'] if heal else part[0]['end_s']) + 3
                ax.axvspan(part[0]['begin_s'], hi - 3, color=LIGHT, alpha=0.45, lw=0)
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
        pages.append(fig)
    s = d['summary.csv']
    fig, (ax,) = page(plt, 'Unavailability window',
                      'The window of each variant (median, with min and max): the largest gap '
                      'between two successful Appends that overlaps the fault. The dashed line '
                      'is the 2 s limit for a leader fault.')
    xs = list(range(len(s)))
    bars_with_spread(ax, xs, [err(r, 'window_s') for r in s], 0.55, DARK, None)
    ax.axhline(WINDOW_LIMIT_S, color=GRAY, ls='--', lw=0.8)
    ax.set_xticks(xs)
    ax.set_xticklabels([r['variant'] for r in s])
    ax.set_ylabel('Window (s)')
    pages.append(fig)
    return pages


def exp2_pages(plt, d):
    s = d['summary.csv']
    fig, (ax,) = page(plt, 'Follower restart time',
                      'The restart time of the crashed follower, split into reading its log '
                      'and catching up with the leader (medians). Reading grows with the log. '
                      'Catching up depends on the entries the follower missed.')
    ys = list(range(len(s)))
    read = [r['follower_read_ms_median'] for r in s]
    catch = [r['follower_catchup_ms_median'] or 0 for r in s]
    ax.barh(ys, read, color=DARK, height=0.55, label='Read the log')
    ax.barh(ys, catch, left=read, color=LIGHT, height=0.55, label='Catch up')
    for y, r, c in zip(ys, read, catch):
        ax.text(r + c, y, '  {:.0f} + {:.0f} ms'.format(r, c), va='center', fontsize=8)
    ax.set_yticks(ys)
    ax.set_yticklabels(['{:,.0f} entries'.format(r['follower_entries_median']) for r in s])
    ax.set_xlabel('Restart time (ms)')
    ax.set_xlim(0, max(r + c for r, c in zip(read, catch)) * 1.3)
    ax.legend(loc='lower right')
    return [fig]


def exp3_pages(plt, d):
    s = by_key(d['summary.csv'], 'variant')
    metrics = [('retried_appends', 'Retried Appends'), ('duplicated', 'Duplicated messages'),
               ('extra_copies', 'Extra copies')]
    fig, (ax,) = page(plt, 'Retries and duplicates',
                      'Per run (median, with min and max). With the dedup check, a retried '
                      'Append takes effect once. Without it (the control), almost every retry '
                      'becomes a duplicate.')
    width = 0.36
    for i, (v, color) in enumerate([('dedup', DARK), ('no-dedup', LIGHT)]):
        if v not in s:
            continue
        xs = [j + (i - 0.5) * width for j in range(len(metrics))]
        bars_with_spread(ax, xs, [err(s[v], m) for m, _ in metrics], width, color, v)
    ax.set_xticks(range(len(metrics)))
    ax.set_xticklabels([label for _, label in metrics])
    ax.set_ylabel('Count per run')
    ax.legend(loc='upper left')
    return [fig]


def exp4_pages(plt, d):
    s = by_key(d['summary.csv'], 'variant')
    fig, (a1, a2) = page(plt, 'Checker violations and read latency',
                         'Left: violations of each checker check per run (medians). Safe reads '
                         'have none. Without the heartbeat round (the control), a partitioned '
                         'old leader returns stale reads (checks 2 and 3). Right: the Get '
                         'latency; the heartbeat round is the difference.', 2, [1.6, 1])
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
    a1.legend(loc='upper right')
    a2.set_xticks([0, 1])
    a2.set_xticklabels(['Get p50', 'Get p99'])
    a2.set_ylabel('Latency (ms)')
    return [fig]


def exp5_pages(plt, d):
    steps, peaks = d['summary.csv'], by_key(d['peaks.csv'], 'groups')
    colors = [LIGHT, MID, DARK]
    fig, (ax,) = page(plt, 'Throughput against clients',
                      'Throughput at each client count (median, with min and max), one line per '
                      'group count. The star marks the peak: the first step that the next step '
                      'beats by less than 5%.')
    for i, g in enumerate(sorted({int(r['groups']) for r in steps})):
        mine = sorted([r for r in steps if int(r['groups']) == g], key=lambda r: r['clients'])
        vals = [err(r, 'ops_per_s', 1000) for r in mine]
        color = colors[min(i, 2)]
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
    pages = [fig]

    fig, (ax,) = page(plt, 'Peak speedup against groups',
                      'The peak throughput of each group count over the 1-group peak. The '
                      'dashed line is the best speedup that the split of the 3,000 keys over '
                      'the groups allows. The black line is the plan\'s goal for 3 groups.')
    gs = sorted(int(g) for g in peaks)
    sp = [peaks[float(g)]['speedup'] for g in gs]
    ax.bar(gs, sp, 0.55, color=[colors[min(i, 2)] for i in range(len(gs))])
    for g, v in zip(gs, sp):
        ax.text(g, v, '{:.2f}x'.format(v), ha='center', va='bottom', fontsize=8.5)
    ax.plot(gs, gs, color=GRAY, lw=0.8, ls=':', label='Linear')
    ax.plot(gs, [split_limit(g) for g in gs], color=GRAY, lw=0.8, ls='--',
            label='Key split limit')
    ax.plot([2.65, 3.35], [SPEEDUP_GOAL] * 2, color='black', lw=1.0, label='Goal (2.5x)')
    ax.set_xticks(gs)
    ax.set_xlabel('Shard groups')
    ax.set_ylabel('Peak speedup')
    ax.set_ylim(0, max(gs) + 0.4)
    ax.legend(loc='upper left')
    pages.append(fig)

    return pages


def exp6_pages(plt, d):
    s = d['summary.csv']
    fig, (a1, a2) = page(plt, 'Batching off and on',
                         'Left: throughput (median, with min and max). Right: Append p50 latency, '
                         'on a log scale. One client has one entry in flight, so there is '
                         'nothing to batch. With more clients, batching shares one fsync and one '
                         'AppendEntries among the waiting entries.', 2)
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
    return [fig]


PAGES = {'exp1': exp1_pages, 'exp2': exp2_pages, 'exp3': exp3_pages, 'exp4': exp4_pages,
         'exp5': exp5_pages, 'exp6': exp6_pages}


def write_pdf(plt, path, text, pages):
    from matplotlib.backends.backend_pdf import PdfPages
    with PdfPages(path) as pdf:
        for fig in [text_page(plt, text)] + pages:
            pdf.savefig(fig)
            plt.close(fig)


# Main --------------------------------------------------------------------------------------

def load(base):
    data = os.path.join(base, 'data')
    out = {}
    if os.path.isdir(data):
        for name in os.listdir(data):
            if name.endswith('.csv'):
                out[name] = read_csv(data, name)
    return out


def report(name, root, plt):
    base = os.path.join(root, name)
    d = load(base)
    if not d.get('verdict.csv'):
        print('{}: no data in {}; run scripts/analyze.py {} first'.format(
            name, os.path.join(base, 'data'), name))
        return None
    text = summary_text(name, d)
    with open(os.path.join(base, 'summary.txt'), 'w') as f:
        f.write(text)
    written = ['summary.txt']
    if plt:
        write_pdf(plt, os.path.join(base, 'report.pdf'), text, PAGES[name](plt, d))
        written.append('report.pdf')
    print('{}: wrote {} in {}'.format(name, ' and '.join(written), base))
    return d['verdict.csv'][0]['passed']


def write_index(root):
    lines = ['Backchannel experiments', '=======================', '']
    for name in NAMES:
        verdict = read_csv(os.path.join(root, name, 'data'), 'verdict.csv')
        if not verdict:
            continue
        pdf = os.path.join(name, 'report.pdf')
        lines.append('{}  {:42} {:8} {}'.format(
            name, INFO[name].title.split(': ', 1)[1], 'MET' if verdict[0]['passed'] else
            'NOT MET', pdf if os.path.exists(os.path.join(root, pdf)) else
            os.path.join(name, 'summary.txt')))
    lines += ['', 'Each experiment folder has summary.txt (text) and report.pdf (graphs).']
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
