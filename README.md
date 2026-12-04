# Backchannel

A sharded, Raft-replicated key-value store for chat. CS 6650 (Fall 2026) final project, Team 5: Rishiraj Dhar, Bhoomika Gupta.

## 1. Summary

Backchannel stores the messages of a chat app.

- Each chat channel is one key. `Append` adds one message to the channel's history. `Get` returns the full history.
- A hash splits the keys across shard groups. Each group has 3 servers.
- The 3 servers of a group replicate the data with Raft. There is no central master: a follower redirects a client to its leader.
- A client library routes each request to the key's group, follows leader hints and retries.

The system gives these guarantees:

- **Replication and failover.** A group serves requests while a majority of its servers is up.
- **Crash recovery.** A restarted server reads its log from disk and catches up. No acknowledged write is lost, even if all 3 servers of a group crash at the same time.
- **Exactly-once writes.** A retried `Append` takes effect one time only.
- **Linearizable operations.** A `Get` sees every `Append` that was acknowledged before the `Get` started.
- **Sharding.** Throughput increases with the number of groups.
- **Batching (optional).** With `--batch`, the leader sends many log entries in one message and writes them with one `fsync`.

The final report, `final-report.pdf`, describes the design, the implementation and the results. The project plan is `plan-report.pdf`.

## 2. File structure

| Path | Content |
|---|---|
| `src/protocol/` | Sockets, wire format and framing, Raft and fault-control messages, config parser, key hash |
| `src/client/` | Client library, chat message record, workload log format |
| `src/server/` | Server: RPC layer, request handler, Raft, persistent log, state machine, fault injection |
| `src/tools/` | `chat` (command-line client), `workload` (load generator), `fault` (fault injection tool) |
| `scripts/cluster.sh` | Starts, stops, crashes and restarts the servers of a cluster file, over ssh |
| `scripts/experiment.py` | Experiment driver: runs one experiment and keeps the files of each run |
| `scripts/analyze.py` | History checker and analysis: writes the CSV files of an experiment |
| `scripts/report.py` | Writes `summary.txt` and `report.pdf` of an experiment from its CSV files |
| `run-experiments.sh` | One command that checks, builds, runs, analyzes and reports the experiments |
| `requirements.txt` | Python packages for the graphs (matplotlib, installed by `run-experiments.sh`) |
| `experiments/` | Our results: one folder per experiment, and `hosts.conf` (the machines for a rerun) |
| `clusters/` | Example cluster files, for one machine (`local-*.txt`) and for Khoury (`khoury-*.txt`) |
| `final-report.pdf`, `final-report.typ`, `figures/` | Final report, its source and its graphs |
| `plan-report.pdf`, `plan-report.typ`, `refs.bib` | Project plan and its source |

Each experiment folder, for example `experiments/exp1/`, has:

| File | Content |
|---|---|
| `summary.txt` | The goal, the setup, the main numbers, the plan's success criterion and the result: `MET` or `NOT MET` |
| `report.pdf` | The same, with a graph and a caption for each result |
| `data/` | The numbers, in CSV files: one row per run (`runs.csv`) and one row per variant (`summary.csv`) |

## 3. Install and compile on the Khoury Linux cluster

You need a Khoury account. The Khoury machines already have everything that the project needs: g++ 8.5, make, bash, ssh and Python 3.6. The experiment script installs matplotlib itself (step 5.2).

1. Copy the zip file to Khoury, from your own computer:
   ```
   scp backchannel.zip <user>@login.khoury.northeastern.edu:
   ```
2. Log in to a Khoury Linux machine, for example linux-081:
   ```
   ssh <user>@login.khoury.northeastern.edu
   ssh linux-081.khoury.northeastern.edu
   ```
3. Unzip the project in your home folder:
   ```
   cd ~
   unzip backchannel.zip
   cd backchannel
   ```
4. Set up passwordless ssh between the Khoury machines. Do this one time. Your home folder is shared by all Khoury machines, so one key serves all of them. If you already have a key in `~/.ssh/id_ed25519`, do not make a new one; do only the second and third commands.
   ```
   ssh-keygen -t ed25519            # press Enter at each question: no passphrase
   cat ~/.ssh/id_ed25519.pub >> ~/.ssh/authorized_keys
   chmod 600 ~/.ssh/authorized_keys
   ```
   Make sure that it works. This command must print the name of the other machine and ask for no password:
   ```
   ssh linux-071.khoury.northeastern.edu hostname
   ```
5. Check the compiler. The version must be 8.5 or later:
   ```
   g++ --version
   ```
6. Compile:
   ```
   make
   ```
   This makes 4 programs in `build/bin/`: `server`, `chat`, `workload` and `fault`. Run `make` one time only: the home folder is shared, so every machine uses the same programs. `make clean` deletes them.

The code also compiles on other Linux machines and on macOS with a C++17 compiler.

## 4. Run the system

### 4.1 On one machine

A cluster file lists one server on each line, as `id:group:host:port`. `clusters/local-6.txt` has 2 groups of 3 servers, all on this machine (`127.0.0.1`, ports 17000–17005).

1. Start the 6 servers:
   ```
   scripts/cluster.sh start clusters/local-6.txt
   ```
2. Get the server list for the clients (in zsh, use `${=S}` instead of `$S`):
   ```
   S=$(scripts/cluster.sh args clusters/local-6.txt)
   ```
3. Post messages and load a channel:
   ```
   build/bin/chat $S post general alice "hello"
   build/bin/chat $S post general bob "hi alice"
   build/bin/chat $S load general
   ```
4. See failover. Start a loop of posts in a second terminal, then crash a server and restart it:
   ```
   build/bin/chat $S loop general alice 100                 # one post every 200 ms
   scripts/cluster.sh kill clusters/local-6.txt 0            # kill -9 server 0
   scripts/cluster.sh restart clusters/local-6.txt 0         # restart it from its log
   ```
   The loop continues. If server 0 was the leader, a few posts take longer while the group elects a new leader.
5. Stop all servers. Always do this: the servers continue to run after you close the terminal.
   ```
   scripts/cluster.sh stop clusters/local-6.txt
   ```

Other commands: `scripts/cluster.sh status <file>` shows each server, and `scripts/cluster.sh log <file> <id>` prints a server's log. The logs are in `logs/server-<id>.log`. Each server keeps its data in `/tmp/$USER/backchannel/server-<id>/`, on the local disk of its machine.

### 4.2 On several Khoury machines

The steps are the same. Use a cluster file with one server on each machine. `clusters/khoury-3.txt` (1 group), `khoury-6.txt` (2 groups) and `khoury-9.txt` (3 groups) use linux-071 to linux-080. If a machine is down or busy, replace it in the file. Run the commands on a machine that is not in the file.

```
scripts/cluster.sh start clusters/khoury-6.txt
S=$(scripts/cluster.sh args clusters/khoury-6.txt)
build/bin/chat $S post general alice "hello"
build/bin/chat $S load general
scripts/cluster.sh stop clusters/khoury-6.txt
```

## 5. Run the experiments

`run-experiments.sh` reruns the experiments of the final report on several Khoury machines. For each experiment, it starts the servers, runs the workload, injects the faults, checks the history, and writes `summary.txt` and `report.pdf`.

| Experiment | What it tests | Quick mode | Full mode |
|---|---|---|---|
| `exp1` | Replication and failover: a leader crash, a follower crash, a leader partition | about 2 min | about 10 min |
| `exp2` | Crash recovery: restart time for logs of 10^3, 10^4 and 10^5 entries; a whole-group crash | about 4 min | about 15 min |
| `exp3` | Exactly-once writes under 20% reply loss and leader crashes, with and without dedup | about 2.5 min | about 12 min |
| `exp4` | Linearizable operations under crashes and partitions, with and without the read check | about 2.5 min | about 12 min |
| `exp5` | Sharding: throughput with 1, 2 and 3 groups as the number of clients grows | about 15 min | about 70 min |
| `exp6` | Batching off and on, and Experiment 4 again with batching | about 4 min | about 20 min |
| `all` | All six | about 30 min | about 3 h |

We measured the quick-mode times on Khoury on 2026-12-04. The full-mode times are estimates from our own runs. A busy cluster is slower. The first run also builds the pre-filled data, which adds a few minutes.

### 5.1 Choose the machines

Open `experiments/hosts.conf`. It names 9 server machines (`SERVERS`) and 3 more client machines (`CLIENTS`).

- Experiments 1–4 and 6 use the first 3 servers. Experiment 5 uses all 9 servers, and 1 (quick mode) or 3 (full mode) client machines.
- Use machines that are up and that few other people use. Replace a machine that fails the check (step 5.2).
- Run the script on a machine that is not in `SERVERS` or `CLIENTS`, for example linux-081. This machine also runs clients.

### 5.2 Run

```
./run-experiments.sh all              # all experiments, quick mode
./run-experiments.sh exp1             # one experiment
./run-experiments.sh exp1 exp3        # some experiments
./run-experiments.sh --full exp5      # full mode: 5 runs of each, as in the report
./run-experiments.sh --out DIR all    # write the results to DIR, not to reruns/
```

**Quick mode** runs every experiment and every variant one time. **Full mode** (`--full`) runs each variant 5 times, and Experiment 5 at 1, 2, 4, …, 128 clients, as in the final report.

The script does these steps:

1. **Check.** It makes sure that ssh works to each machine without a password, that this machine is not a server, and that the server ports are free. If a check fails, it names the machine and stops.
2. **Build.** It runs `make`.
3. **Setup.** It writes the cluster files to `build/clusters/`. The first time, it installs matplotlib 3.3.4 into `.venv/` in the project folder (about 1 minute). It does not change your other Python packages.
4. **Run.** For each experiment: the driver, then the analysis, then the report. It prints each experiment's `summary.txt`.
5. **Summary.** It prints one line per experiment: `MET` or `NOT MET`.

Press Ctrl-C to stop. The script then stops all servers.

### 5.3 Read the results

The results go to `reruns/`, with the same layout as `experiments/`. A rerun never changes `experiments/`, which holds the data of our report.

- `reruns/summary.txt`: one line per experiment.
- `reruns/exp1/summary.txt`: the result of Experiment 1, as text. Read it with `cat` or `less`.
- `reruns/exp1/report.pdf`: the same, with graphs. The Khoury machines have no PDF viewer, so copy the reports to your own computer:
  ```
  scp -r <user>@login.khoury.northeastern.edu:backchannel/reruns .
  ```
- `reruns/exp1/data/`: the numbers, in CSV files.
- `reruns/exp1/runs/<variant>/run-<n>/`: the files of each run: the client operation log, the fault times (`events.log`), the server logs, and `driver.log`, every command that the driver ran.

Quick mode runs each variant one time, so its numbers vary more than the numbers in the final report. Compare them with `experiments/<exp>/summary.txt`.

Our results, from full mode:

```
exp1  Replication and failover    MET
exp2  Crash recovery              MET
exp3  Exactly-once writes         MET
exp4  Linearizable operations     MET
exp5  Sharding                    NOT MET  (3 groups reach 2.32x the 1-group peak; the goal is 2.5x)
exp6  Batching (stretch goal)     MET
```

The final report explains the Experiment 5 result.

### 5.4 Run one step alone

Each step of the pipeline can run alone. Each step reads only the output of the step before it.

```
scripts/experiment.py exp1 --cluster build/clusters/g1.txt --runs 1 --out reruns   # run
scripts/analyze.py exp1 --dir reruns/exp1                                         # analyze
scripts/report.py exp1 --dir reruns                                               # report
scripts/analyze.py check reruns/exp1/runs/leader-crash/run-1                      # check one history
```

`report.py` reads only the CSV files, so it also runs on a laptop with matplotlib: copy the experiment folders, then run `python3 scripts/report.py all --dir FOLDER`.

## 6. Troubleshooting

| Problem | What to do |
|---|---|
| `ssh <host>: FAILED` | Do step 3.4 again. If the machine is down, replace it in `experiments/hosts.conf`. |
| `port <host>:<port>: IN USE` | Servers of an earlier run may still run: `scripts/cluster.sh stop build/clusters/g3.txt`. If another user has the port, change `PORT_BASE` in `experiments/hosts.conf`. |
| `this machine is in SERVERS` | Log in to a machine that is not in `SERVERS` and run the script there. |
| `the venv setup failed` | The machine cannot download matplotlib. The experiments still run and write `summary.txt` and the CSV files. Make the PDFs on another computer (section 5.4). |
| A run says `failed: ...` | Read `driver.log` and the server logs in that run's folder. A busy machine can make a run fail; replace it and run the experiment again. |
| Servers still run after a crash of the script | `scripts/cluster.sh stop build/clusters/g3.txt` stops all 9 servers (use `g1.txt` if you have only 3). |
| Free the disk space on the servers | The servers keep their data in `/tmp/$USER/backchannel*` on each machine. `stop` deletes the data. The pre-filled backups stay in `/tmp/$USER/backchannel-backups/` for the next run. To delete them, run `ssh <host> rm -rf /tmp/$USER/backchannel-backups` for each server machine. |

## License

MIT. See `LICENSE`.
