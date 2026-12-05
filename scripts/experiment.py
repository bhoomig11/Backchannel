#!/usr/bin/env python3
"""Runs Experiments 1-6 on a cluster and keeps the files of each run.

  scripts/experiment.py exp1|exp2|exp3|exp4 --cluster FILE [--runs 5] [--only VARIANT]
                        [--out ROOT] [--overwrite]
  scripts/experiment.py exp5 --cluster FILE [--clients 1,2,4,...,128] [--client-hosts H1,H2,...]
                        [--runs 5] ...
  scripts/experiment.py exp6 --cluster FILE [--clients 1,8,32] [--runs 5] ...

A run starts the cluster from a backup with pre-filled channels, runs the workload while
the experiment's timeline injects faults, heals, takes a final read and stops the cluster.
Its files go to ROOT/<exp>/runs/<variant>/run-<n>/, where ROOT is experiments/ unless --out
names another folder:

  run.json         parameters and outcome
  events.log       one line per fault step: <wall_us> <action> begin|end [key=value ...]
  workload.log.gz  one line per operation (src/client/op_log.h); workload.out, its summary
                   (and workload-<i>.log.gz, workload-<i>.out from client machine i, if any)
  final.log        the final read of every channel
  checksums.txt    each server's raft.log checksum after the final read
  driver.log       every command the driver ran, and its output
  server-<id>.log  each server's log

Experiment 5 runs once for each cluster file (1, 2 or 3 groups). Each step of its sweep is a
variant, clients-<K>, in runs/g<groups>/. It has no faults and no final read.
A machine runs at most 32 clients: this one first, then the --client-hosts, over ssh.
Experiment 6 runs the same steps on one group with the update-heavy mix, with batching off
and on (runs/batch-off|batch-on/clients-<K>/), then Experiment 4's safe variant with
batching on (runs/exp4-batch/safe/).

Run it on a client machine, not on a server's machine: the workload and the fault times
then share one clock. It stops any servers of the cluster file that are running.
Python 3.6, standard library only.
"""

import argparse
import collections
import gzip
import json
import os
import re
import shlex
import shutil
import socket
import subprocess
import sys
import time

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CLUSTER_SH = os.path.join(REPO, 'scripts', 'cluster.sh')
WORKLOAD = os.path.join(REPO, 'build', 'bin', 'workload')
FAULT = os.path.join(REPO, 'build', 'bin', 'fault')
EXPERIMENTS = os.path.join(REPO, 'experiments')
# The local disk of the client machine. The workload logs every operation, and a slow
# NFS write would stall its threads and distort the latencies.
SCRATCH = os.path.join('/tmp', os.environ.get('USER', 'backchannel'), 'backchannel-run')

CLIENTS = 10
RATE = 20               # operations per second, per client
CLIENTS_PER_HOST = 32   # more threads on a 4-CPU client machine slow every client down
PREFILL_CLIENTS = 32
SSH = ['ssh', '-o', 'BatchMode=yes', '-o', 'ConnectTimeout=5', '-o',
       'StrictHostKeyChecking=accept-new']
CPU_LINE = re.compile(r'cpu: ([0-9.]+) s on ([0-9]+) CPUs')
LEADER_WAIT_S = 10
IDENTICAL_WAIT_S = 10
CATCH_UP_S = 1          # after the heal, before the final read


class RunError(Exception):
    pass


Variant = collections.namedtuple('Variant', 'name flags messages timeline')
Step = collections.namedtuple('Step', 'variant load final')
Experiment = collections.namedtuple('Experiment', 'channels duration log_reads readers variants')
Load = collections.namedtuple('Load', 'clients rate mix channels duration readers log_reads')


def wall_us():
    return int(time.time() * 1000000)


def is_local(host):
    return host in ('localhost', '127.0.0.1', socket.gethostname(),
                    socket.gethostname().split('.')[0])


def on_host(host, command):
    """argv that runs a shell command on host: over ssh, or here if host is this machine."""
    return ['bash', '-c', command] if is_local(host) else SSH + [host, command]


def split_clients(clients, hosts):
    """The client count of each machine: this one, then hosts, at most CLIENTS_PER_HOST each."""
    machines = -(-clients // CLIENTS_PER_HOST)
    if machines > 1 + len(hosts):
        raise ValueError('{} clients need {} client machines: this one and {} more with '
                         '--client-hosts'.format(clients, machines, machines - 1))
    return [clients // machines + (i < clients % machines) for i in range(machines)]


class Cluster:
    def __init__(self, path):
        self.path = path
        self.name = re.sub(r'[^A-Za-z0-9_-]', '_', os.path.splitext(os.path.basename(path))[0])
        self.groups = collections.defaultdict(list)
        with open(path) as f:
            for line in f:
                line = line.split('#')[0].strip()
                if line:
                    server_id, group = line.split(':')[:2]
                    self.groups[int(group)].append(int(server_id))
        self.args = subprocess.check_output([CLUSTER_SH, 'args', path],
                                            universal_newlines=True).split()


class Run:
    """One run: the commands it sends, the faults it injects, and their times."""

    def __init__(self, cluster, folder, flags):
        self.cluster = cluster
        self.folder = folder
        self.group = cluster.groups[0]
        self.down = set()
        self.start = time.time()  # reset when the workload starts; the timeline counts from it
        self.flags = flags
        self.events = open(os.path.join(folder, 'events.log'), 'w')
        self.log = open(os.path.join(folder, 'driver.log'), 'w')

    def close(self):
        self.events.close()
        self.log.close()

    def command(self, argv, check=True, flags=None, stdout=None):
        """Runs argv and logs it. Its output goes to driver.log, or to stdout if given.
        cluster.sh starts servers with flags, or with the run's flags if flags is None."""
        env = dict(os.environ, SERVER_FLAGS=' '.join(self.flags if flags is None else flags))
        self.log.write('$ ' + ' '.join(argv) + '\n')
        self.log.flush()
        if stdout:
            result = subprocess.run(argv, stdout=stdout, stderr=self.log, env=env)
        else:
            result = subprocess.run(argv, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                    universal_newlines=True, env=env)
            self.log.write(result.stdout)
        self.log.flush()
        if check and result.returncode != 0:
            raise RunError('{} {} exited with {}'.format(os.path.basename(argv[0]), argv[1],
                                                        result.returncode))
        return result

    def cluster_sh(self, action, *args, check=True, flags=None):
        return self.command([CLUSTER_SH, action, self.cluster.path] + list(args), check, flags)

    def fault(self, *args, check=True):
        return self.command([FAULT] + self.cluster.args + list(args), check)

    def workload(self, *args, check=True):
        return self.command([WORKLOAD] + self.cluster.args + list(args), check)

    def event(self, action, phase, **fields):
        extra = ''.join(' {}={}'.format(k, v) for k, v in sorted(fields.items()))
        self.events.write('{} {} {}{}\n'.format(wall_us(), action, phase, extra))
        self.events.flush()

    def wait_until(self, offset_s):
        time.sleep(max(0.0, self.start + offset_s - time.time()))

    def leader(self, group=0):
        deadline = time.time() + LEADER_WAIT_S
        while time.time() < deadline:
            result = self.fault('leader', str(group), check=False)
            if result.returncode == 0:
                return int(result.stdout.split()[0])
            time.sleep(0.1)
        raise RunError('no leader in group {} after {} s'.format(group, LEADER_WAIT_S))

    def leaders(self):
        for group in sorted(self.cluster.groups):
            self.leader(group)

    def follower(self):
        leader = self.leader()
        return min(s for s in self.group if s != leader and s not in self.down)

    def kill(self, server, role):
        self.event('kill', 'begin', server=server, role=role)
        self.cluster_sh('kill', str(server))
        self.down.add(server)
        self.event('kill', 'end', server=server)

    def restart(self, server):
        self.event('restart', 'begin', server=server)
        self.cluster_sh('restart', str(server))
        self.down.discard(server)
        self.event('restart', 'end', server=server)

    def partition(self, server):
        others = ','.join(str(s) for s in self.group if s != server)
        self.event('partition', 'begin', server=server, blocked=others)
        self.fault('set', str(server), '--block', others)
        self.event('partition', 'end', server=server)

    def heal(self):
        self.event('heal', 'begin')
        self.fault('heal', 'all')
        self.event('heal', 'end')


# Timelines. Each runs while the workload runs, with times in seconds from its start.

def crash_leader(run, at, down_s=5):
    """Kills the leader at the given time and restarts it down_s seconds later."""
    run.wait_until(at)
    leader = run.leader()
    run.kill(leader, 'leader')
    run.wait_until(at + down_s)
    run.restart(leader)


def partition_leader(run, at, cut_s):
    """Cuts the leader off from its followers at the given time and heals cut_s seconds later."""
    run.wait_until(at)
    run.partition(run.leader())
    run.wait_until(at + cut_s)
    run.heal()


def leader_crash(run):
    run.wait_until(10)
    run.kill(run.leader(), 'leader')


def follower_crash(run):
    run.wait_until(10)
    run.kill(run.follower(), 'follower')


def leader_partition(run):
    partition_leader(run, 10, 10)


def crash_recovery(run):
    run.wait_until(5)
    follower = run.follower()
    run.kill(follower, 'follower')
    run.wait_until(10)
    run.restart(follower)
    run.wait_until(25)
    for server in run.group:
        run.kill(server, 'group')
    run.wait_until(30)
    for server in run.group:
        run.restart(server)


def leader_crashes(run):
    for t in (10, 20, 30, 40, 50):
        crash_leader(run, t)


def no_faults(run):
    pass


def crashes_and_partitions(run):
    for i, t in enumerate((10, 20, 30, 40, 50)):
        if i % 2 == 0:
            crash_leader(run, t)
        else:
            partition_leader(run, t, 5)


# Experiment 3 drops 20% of client replies with a server flag, so the loss is a property of
# the network for the whole run and survives each restart, as a real lossy network would.
LOSSY = ['--reply-loss', '0.2']

# Experiment 4: clients that only Get stay on a partitioned old leader, as an Append would
# time out there and move the client to the new leader. Without them no stale read can occur.
READERS = 2

# Experiment 2 builds its log of N entries with the pre-fill: N / 100 messages on each of
# 100 channels, so each Get stays near 85 KB even for 10^5 entries.
EXPERIMENTS = {
    'exp1': Experiment(10, 30, False, 0, [
        Variant('leader-crash', [], 100, leader_crash),
        Variant('follower-crash', [], 100, follower_crash),
        Variant('partition', [], 100, leader_partition),
    ]),
    'exp2': Experiment(100, 45, False, 0, [
        Variant('log-{}'.format(n), [], n // 100, crash_recovery) for n in (1000, 10000, 100000)
    ]),
    'exp3': Experiment(10, 60, False, 0, [
        Variant('dedup', LOSSY, 100, leader_crashes),
        Variant('no-dedup', LOSSY + ['--no-dedup'], 100, leader_crashes),
    ]),
    'exp4': Experiment(3, 60, True, READERS, [
        Variant('safe', [], 100, crashes_and_partitions),
        Variant('unsafe-reads', ['--unsafe-reads'], 100, crashes_and_partitions),
    ]),
}

# Experiment 5: a sweep of the client count, with no faults and no rate limit. Each step
# restores the backup, so every step starts with histories of the same length. With 3000
# channels a history grows by about 20% in a run at the highest load, and the busiest of
# 3 groups gets 33.8% of the keys.
SWEEP_CLIENTS = [1, 2, 4, 8, 16, 32, 64, 128]
SWEEP_CHANNELS = 3000
SWEEP_DURATION = 20
SWEEP_MESSAGES = 100

# Experiment 6: batching off and on, at low, middle and high load. Half the operations are
# Appends, the only ones that batching changes. 32 clients fit on one client machine.
BATCH_CLIENTS = [1, 8, 32]
BATCH_SETTINGS = [('batch-off', []), ('batch-on', ['--batch'])]


def start_from_backup(run, channels, messages):
    """Restores the pre-filled backup, building it first if it is missing or broken."""
    name = '{}-c{}-m{}'.format(run.cluster.name, channels, messages)
    run.cluster_sh('stop')
    if run.cluster_sh('restore', name, check=False).returncode == 0:
        return
    print('  building backup {}: {} messages on each of {} channels'.format(
        name, messages, channels), flush=True)
    # Without the run's flags: a --no-dedup pre-fill could store a retried message twice.
    run.cluster_sh('stop', flags=[])
    run.cluster_sh('start', flags=[])
    run.leaders()
    run.workload('prefill', '--clients', str(PREFILL_CLIENTS), '--channels', str(channels),
                 '--messages', str(messages), '--log', os.path.join(SCRATCH, 'prefill.log'))
    run.cluster_sh('backup', name)
    run.cluster_sh('restore', name)


def finish(run, channels):
    """Ends the faults, reads every channel, and reports whether all logs are identical."""
    for server in sorted(run.down):
        run.restart(server)
    run.heal()
    run.leader()
    time.sleep(CATCH_UP_S)
    run.workload('final-read', '--clients', '4', '--channels', str(channels), '--log',
                 os.path.join(run.folder, 'final.log'))
    deadline = time.time() + IDENTICAL_WAIT_S
    while True:
        out = run.cluster_sh('checksum').stdout
        sums = [line.split(None, 2)[2] for line in out.splitlines() if line.startswith('server ')]
        identical = len(set(sums)) == 1 and 'missing' not in sums
        if identical or time.time() > deadline:
            with open(os.path.join(run.folder, 'checksums.txt'), 'w') as f:
                f.write(out)
            return identical
        time.sleep(0.5)


def fetch_server_logs(run):
    """Copies each server's log into the run folder. Returns the servers with no log."""
    missing = []
    for server in sorted(s for servers in run.cluster.groups.values() for s in servers):
        path = os.path.join(run.folder, 'server-{}.log'.format(server))
        with open(path, 'w') as out:
            result = run.command([CLUSTER_SH, 'log', run.cluster.path, str(server)],
                                 check=False, stdout=out)
        if result.returncode != 0 or os.path.getsize(path) == 0:
            os.remove(path)
            missing.append(server)
    return missing


def collect(run, folder):
    """Moves the run's files from the local disk to the experiment folder."""
    log = os.path.join(run.folder, 'workload.log')
    if os.path.exists(log):
        with open(log, 'rb') as src, gzip.open(log + '.gz', 'wb', compresslevel=1) as dst:
            shutil.copyfileobj(src, dst)
        os.remove(log)
    shutil.rmtree(folder, ignore_errors=True)
    os.makedirs(os.path.dirname(folder), exist_ok=True)
    shutil.move(run.folder, folder)


def start_workloads(run, load, counts, hosts):
    """Starts the workload on each client machine. Returns (process, summary path) for each."""
    started = []
    for i, clients in enumerate(counts):
        args = run.cluster.args + [
            'run', '--clients', str(clients), '--mix', load.mix,
            '--channels', str(load.channels), '--duration', str(load.duration),
            '--readers', str(load.readers if i == 0 else 0)]
        if load.rate:
            args += ['--rate', str(load.rate)]
        if load.log_reads:
            args.append('--log-reads')
        if i == 0:
            argv = [WORKLOAD] + args + ['--log', os.path.join(run.folder, 'workload.log')]
            out_path = os.path.join(run.folder, 'workload.out')
        else:
            log = os.path.join(SCRATCH, 'client-{}.log'.format(i))
            argv = on_host(hosts[i - 1], 'mkdir -p {} && exec {} {}'.format(
                shlex.quote(SCRATCH), shlex.quote(WORKLOAD),
                ' '.join(shlex.quote(a) for a in args + ['--log', log])))
            out_path = os.path.join(run.folder, 'workload-{}.out'.format(i))
        run.log.write('$ ' + ' '.join(argv) + '\n')
        with open(out_path, 'w') as out:
            started.append((subprocess.Popen(argv, stdout=out, stderr=subprocess.STDOUT),
                            out_path))
    run.log.flush()
    return started


def fetch_client_logs(run, hosts):
    """Copies the log of each other client machine into the run folder, compressed there."""
    for i, host in enumerate(hosts, 1):
        log = os.path.join(SCRATCH, 'client-{}.log'.format(i))
        with open(os.path.join(run.folder, 'workload-{}.log.gz'.format(i)), 'wb') as out:
            run.command(on_host(host, 'gzip -1 -c {0} && rm -f {0}'.format(shlex.quote(log))),
                        stdout=out)


def client_cpu(started):
    """The CPU seconds and CPU count of each client machine, from the workload summaries."""
    seconds, cpus = [], []
    for _, out_path in started:
        with open(out_path) as f:
            m = CPU_LINE.search(f.read())
        if not m:
            raise RunError('no cpu line in {}; run make on every machine'.format(
                os.path.basename(out_path)))
        seconds.append(float(m.group(1)))
        cpus.append(int(m.group(2)))
    return seconds, cpus


def do_run(name, variant, load, final, number, cluster, folder, client_hosts):
    scratch = os.path.join(SCRATCH, 'run')
    shutil.rmtree(scratch, ignore_errors=True)
    os.makedirs(scratch)
    flags = variant.flags
    run = Run(cluster, scratch, flags)
    info = {
        'experiment': name, 'variant': variant.name, 'run': number,
        'cluster': os.path.relpath(cluster.path, REPO), 'groups': len(cluster.groups),
        'server_flags': flags, 'clients': load.clients, 'rate': load.rate or None,
        'mix': load.mix, 'channels': load.channels, 'prefill_messages': variant.messages,
        'duration_s': load.duration, 'log_reads': load.log_reads, 'readers': load.readers,
        'driver_host': socket.gethostname(), 'version': git_version(),
        'start_us': wall_us(), 'status': 'interrupted',
    }
    counts = split_clients(load.clients, client_hosts)
    hosts = client_hosts[:len(counts) - 1]
    info['client_hosts'] = [socket.gethostname()] + hosts
    info['clients_per_host'] = counts
    started = []
    try:
        start_from_backup(run, load.channels, variant.messages)
        run.leaders()
        info['driver_load_before'] = os.getloadavg()[0]
        run.event('workload', 'begin')
        started = start_workloads(run, load, counts, hosts)
        run.start = time.time()
        variant.timeline(run)
        codes = [process.wait() for process, _ in started]
        run.event('workload', 'end')
        if any(codes):
            raise RunError('workload exited with {}'.format(', '.join(map(str, codes))))
        fetch_client_logs(run, hosts)
        info['client_cpu_s'], info['client_cpus'] = client_cpu(started)
        if final:
            info['identical_logs'] = finish(run, load.channels)
        info['status'] = 'ok'
    except RunError as error:
        info['status'] = 'failed: {}'.format(error)
    finally:
        # Killing ssh leaves a remote workload running, but it stops at the end of its duration.
        for process, _ in started:
            if process.poll() is None:
                process.kill()
                process.wait()
        run.cluster_sh('stop', check=False)
        missing = fetch_server_logs(run)
        if missing and info['status'] == 'ok':
            info['status'] = 'failed: no log for server {}'.format(
                ', '.join(str(s) for s in missing))
        run.close()
        info['end_us'] = wall_us()
        with open(os.path.join(scratch, 'run.json'), 'w') as f:
            json.dump(info, f, indent=2)
        collect(run, folder)
    return info


def git_version():
    """The commit of REPO, or '' if REPO is not its own git repository (an unzipped copy)."""
    def git(*args):
        try:
            done = subprocess.run(['git', '-C', REPO] + list(args), stdout=subprocess.PIPE,
                                  stderr=subprocess.DEVNULL, universal_newlines=True)
        except OSError:
            return None
        return done.stdout.strip() if done.returncode == 0 else None
    top = git('rev-parse', '--show-toplevel')
    commit = git('rev-parse', '--short', 'HEAD')
    if not top or not commit or os.path.realpath(top) != os.path.realpath(REPO):
        return ''
    dirty = git('status', '--porcelain', '--untracked-files=no')
    return commit + ('-dirty' if dirty else '')


def client_counts(text):
    counts = [int(c) for c in text.split(',')]
    if not counts or min(counts) < 1:
        raise argparse.ArgumentTypeError('a list of client counts such as 1,2,4')
    return counts


def exp_load(exp):
    """The load of Experiments 1-4: 10 rate-limited clients with the update-heavy mix."""
    return Load(CLIENTS, RATE, 'update', exp.channels, exp.duration, exp.readers, exp.log_reads)


def main():
    parser = argparse.ArgumentParser(description='Run Experiments 1-6 (plan-report.typ).')
    parser.add_argument('experiment', choices=sorted(EXPERIMENTS) + ['exp5', 'exp6'])
    parser.add_argument('--cluster', required=True,
                        help='a cluster file: one group for Experiments 1-4')
    parser.add_argument('--runs', type=int, default=5)
    parser.add_argument('--only', help='run only this variant')
    parser.add_argument('--clients', type=client_counts,
                        help='Experiments 5 and 6: the client counts of the steps')
    parser.add_argument('--client-hosts', default='',
                        help='more client machines, comma-separated, used after this one')
    parser.add_argument('--out', default=EXPERIMENTS,
                        help='the folder of all experiments (default: experiments/)')
    parser.add_argument('--overwrite', action='store_true', help='replace existing runs')
    args = parser.parse_args()

    for binary in (WORKLOAD, FAULT, os.path.join(REPO, 'build', 'bin', 'server')):
        if not os.access(binary, os.X_OK):
            sys.exit('{} not found; run make'.format(binary))
    cluster = Cluster(args.cluster)
    base = os.path.join(os.path.abspath(args.out), args.experiment, 'runs')
    one_group = len(cluster.groups) == 1 and 0 in cluster.groups
    if args.experiment == 'exp5':
        load = Load(None, 0, 'read', SWEEP_CHANNELS, SWEEP_DURATION, 0, False)
        steps = [Step(Variant('clients-{}'.format(k), [], SWEEP_MESSAGES, no_faults),
                      load._replace(clients=k), False) for k in args.clients or SWEEP_CLIENTS]
        base = os.path.join(base, 'g{}'.format(len(cluster.groups)))
    elif args.experiment == 'exp6':
        if not one_group:
            sys.exit('Experiment 6 uses one group: use a cluster file with group 0 only')
        load = Load(None, 0, 'update', SWEEP_CHANNELS, SWEEP_DURATION, 0, False)
        steps = [Step(Variant('{}/clients-{}'.format(setting, k), flags, SWEEP_MESSAGES,
                              no_faults), load._replace(clients=k), False)
                 for setting, flags in BATCH_SETTINGS for k in args.clients or BATCH_CLIENTS]
        safe = EXPERIMENTS['exp4'].variants[0]
        steps.append(Step(safe._replace(name='exp4-batch/' + safe.name,
                                        flags=safe.flags + ['--batch']),
                          exp_load(EXPERIMENTS['exp4']), True))
    else:
        if not one_group:
            sys.exit('Experiments 1-4 use one group: use a cluster file with group 0 only')
        exp = EXPERIMENTS[args.experiment]
        steps = [Step(v, exp_load(exp), True) for v in exp.variants]
    chosen = [s for s in steps if args.only in (None, s.variant.name)]
    if not chosen:
        sys.exit('no variant {}; choose from {}'.format(
            args.only, ', '.join(s.variant.name for s in steps)))
    client_hosts = [h for h in args.client_hosts.split(',') if h]
    try:
        for s in chosen:
            split_clients(s.load.clients, client_hosts)
    except ValueError as error:
        sys.exit(str(error))

    plan = [(s, n, os.path.join(base, s.variant.name, 'run-{}'.format(n)))
            for s in chosen for n in range(1, args.runs + 1)]
    existing = [folder for _, _, folder in plan if os.path.exists(folder)]
    if existing and not args.overwrite:
        sys.exit('{} runs exist already, for example {}; use --overwrite to replace them'.format(
            len(existing), existing[0]))

    failed = 0
    for step, number, folder in plan:
        print('{} {} run {}/{} ...'.format(args.experiment, step.variant.name, number, args.runs),
              flush=True)
        info = do_run(args.experiment, step.variant, step.load, step.final, number, cluster,
                      folder, client_hosts)
        seconds = (info['end_us'] - info['start_us']) / 1e6
        print('  {} in {:.0f} s; identical logs: {}; {}'.format(
            info['status'], seconds, info.get('identical_logs', '-'), folder), flush=True)
        failed += info['status'] != 'ok'
    sys.exit(1 if failed else 0)


if __name__ == '__main__':
    main()
