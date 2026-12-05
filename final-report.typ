// Final report. Build: typst compile final-report.typ (from the repo root).
// The figures in figures/ were drawn from our results in experiments/.

#import "@preview/cetz:0.5.3"

#let title = "Backchannel: Sharded, Raft-Replicated Storage for Chat"
#let members = ("Rishiraj Dhar", "Bhoomika Gupta")
#let team = "5"


// One hue: shades of a single blue; elements differ by lightness and dash only.
#let accent = rgb("#1f5f9e")
#let redirect = accent
#let raft-ink = accent.lighten(55%)
#let group-fill = accent.lighten(94%)
#let group-ink = accent.lighten(60%)
#let server-fill = group-fill
#let server-ink = group-ink
// Circled step number; its box is cap-height tall so it never changes line spacing.
#let step(n) = box(width: 1.2em, height: 0.7em, place(center + horizon, circle(
  radius: 0.58em,
  inset: 0pt,
  stroke: 0.5pt + black,
  align(center + horizon, text(0.8em, str(n))),
)))
// Marks a part of the draft that is still to be written or checked.
#let todo(body) = text(fill: rgb("#b03030"))[*TODO:* #body]

#set document(title: title, author: members)
#set page(
  paper: "us-letter",
  margin: 1in,
  numbering: "1",
  header: {
    set text(size: 9pt)
    grid(
      columns: (1fr, auto, 1fr),
      align(left)[CS 6650 Fall 2026], [Final Report], align(right)[December 2026],
    )
  },
  footer: context align(center, text(size: 9pt)[
    Page #counter(page).display() of #counter(page).final().first()
  ]),
)
#set text(font: "New Computer Modern", size: 11pt)
#set par(leading: 0.65em, spacing: 1.2em, justify: true)
#set list(indent: 0.5em)
#set enum(indent: 0.5em)
#set heading(numbering: "1.1")
#show heading.where(level: 1): set block(above: 1.4em, below: 0.8em)
#show figure.caption: set text(size: 9.5pt)
#show figure.where(kind: table): set figure.caption(position: top)
#show table: set text(size: 9.5pt)
#show table: set par(justify: false)
#set table(stroke: none, inset: (x: 5pt, y: 3.5pt))
#show table.cell.where(y: 0): set text(weight: "bold")
// Terms lists render like the report's bullet lists: same indent and marker. Code-style terms
// stay regular weight; monospace already sets them apart.
#show terms: it => list(..it.children.map(i => {
  let term = if i.term.func() == raw { i.term } else { strong(i.term) }
  [#term: #i.description]
}))
#let rule = table.hline(stroke: 0.8pt)
#let midrule = table.hline(stroke: 0.4pt)

#align(center)[
  #text(size: 16pt, weight: "bold")[#title] \
  #v(0.3em)
  Team #team #sym.dot.c #members.join(", ")
]

= Overview

Backchannel is a sharded key-value store for a chat app: each channel's history is one key, and
each group of 3 servers replicates its keys with Raft @raft. We wrote it in C++17, using only the standard library and POSIX sockets, and tested it on the Khoury Linux cluster, with up to 9 servers in 3 groups. The test tools (experiment driver, history checker and analysis) are Python 3.6 and bash scripts outside the system, and we used matplotlib for visualization.

= Goals <sec-goals>

The chat app should use Backchannel as if it were one server that never fails: no acknowledged
message is lost, each message is stored once, reads return the latest history, and more groups
give more capacity. Batching was a stretch goal. @tab-achieve lists each goal's target and our
result.

= Design and implementation <sec-design>

== Architecture

@fig-arch shows the parts. The chat app's servers call the Backchannel client library. The library
hashes each channel's key to choose a shard group and sends the request to that group's leader.
The leader handles all requests for the group's keys and copies each write to the other two
servers, the followers. Servers reject keys of other groups. Every process reads the same server list from one cluster file, so there is no central coordinator.

#figure(
  cetz.canvas(length: 1mm, {
    import cetz.draw: *
    let fs = 9pt
    let ffs = 7pt
    let thin = 0.5pt
    let mid = 0.75pt
    let heavy = 1pt
    let label(pos, anchor, body, size: ffs) = content(pos, anchor: anchor, text(size, body))
    let arrow(..pts, paint: accent, dash: none, w: mid) = line(
      ..pts,
      mark: (end: ">", fill: paint, scale: 0.8),
      stroke: (paint: paint, thickness: w, dash: dash),
    )
    // A module: a white box with its name and its source files.
    let module(a, b, name, file, ink: accent) = {
      rect(a, b, stroke: thin + ink, fill: white)
      content(((a.at(0) + b.at(0)) / 2, (a.at(1) + b.at(1)) / 2), align(
        center,
        text(fs, name) + linebreak() + text(ffs, raw(file)),
      ))
    }

    // Shard group g, with a copy behind it for the other groups.
    let (gx0, gy0, gx1, gy1) = (48, -4, 163, -103)
    rect((gx0 + 2, gy0 - 2), (gx1 + 2, gy1 - 2), stroke: thin + group-ink, fill: group-fill)
    rect((gx0, gy0), (gx1, gy1), stroke: thin + group-ink, fill: group-fill)
    label((gx0, gy0 + 2), "base-west", [Shard group _g_ (one of _G_), 3 servers], size: fs)

    // The leader and its modules: a main column (55-98) and a side column (102-124).
    rect((51, -8), (128, -99), stroke: mid + accent, fill: white)
    label((54, -10), "north-west", [*Leader* #h(1mm) #text(ffs, raw("src/server/"))], size: fs)
    module((55, -15), (98, -31), [Connection threads], "server")
    module((102, -15), (124, -31), [Faults], "fault_injector")
    module((55, -36), (98, -46), [Request rules], "handler")
    rect((55, -51), (124, -66), stroke: thin + accent, fill: white)
    content((89.5, -58.5), align(
      center,
      text(fs)[Raft: election, replication, commit]
        + linebreak()
        + text(ffs)[ticker, peer, applier and flusher threads #h(1mm) #raw("raft")],
    ))
    module((55, -71), (98, -83), [State machine: store, dedup], "state_machine, store")
    module((102, -71), (124, -83), [Raft log], "raft_log")
    rect((102, -88), (124, -96), stroke: (paint: accent, thickness: thin, dash: "dashed"), fill: white)
    content((113, -92), text(ffs)[local disk])

    arrow((76.5, -31), (76.5, -36))
    arrow((98, -23), (102, -23))
    arrow((76.5, -46), (76.5, -51))
    label((78.5, -48.5), "west", [replicate, read round])
    arrow((76.5, -66), (76.5, -71))
    label((78.5, -68.5), "west", [apply])
    arrow((113, -66), (113, -71))
    arrow((113, -83), (113, -88))

    // The followers.
    for y in (-38, -66) {
      rect((134, y), (160, y - 14), stroke: thin + accent, fill: white)
      content((147, y - 7), align(center, text(fs)[Follower] + linebreak() + text(ffs)[same modules]))
      arrow((124, -58.5), (134, y - 7))
    }
    label((147, -59), "center", [Raft RPCs])

    // A chat server with the client library, and the fault tool.
    label((0, -9), "base-west", [Chat server], size: fs)
    rect((0, -11), (33, -47), stroke: thin + server-ink, fill: server-fill)
    rect((3, -14), (30, -44), stroke: thin + accent, fill: white)
    content((16.5, -29), align(
      center,
      text(fs)[Client library]
        + linebreak()
        + text(ffs, raw("src/client/"))
        + v(1.5mm)
        + text(ffs)[key hash \ leader cache \ retries \ sequence numbers],
    ))
    module((0, -60), (33, -70), [Fault tool], "src/tools/fault", ink: server-ink)

    arrow((30, -17), (55, -17), w: heavy)
    label((34, -16), "south-west", [`Append`, `Get`])
    arrow((55, -22), (30, -22), dash: "dashed", w: heavy)
    label((34, -23), "north-west", [`OK` or a hint])
    arrow((33, -65), (45, -65), (45, -29), (55, -29), w: heavy)
    label((35, -64), "south-west", [faults])

    // The shared protocol layer.
    rect((0, -109), (163, -117), stroke: thin + group-ink, fill: group-fill)
    content((81.5, -113), text(ffs)[#raw("src/protocol/"): sockets with timeouts, framing,
      message codecs, config parser, key hash. Every process uses it.])
  }),
  caption: [The implementation: a chat server, one shard group and the modules of a server.],
  placement: auto,
) <fig-arch>

== Client library <sec-client>

Each client sends one request at a time, with a sequence number; a retry reuses the number. The
client remembers each group's leader. If an attempt gets no reply within 1~s, the client tries
another server of the group. It waits 500~ms before it retries a server that just failed, and it gives up after 10~s, reporting
the write as `unknown`.

== Server

Each server runs one thread per connection, plus background threads for elections, replication
and applying writes. One mutex protects all shared state, so the threads cannot deadlock.

== Raft

We implemented Raft from the Raft paper @raft. A log entry is committed once 2 of the 3 servers store it, and applied once it is in the store. @fig-paths shows the write
and read paths.

#figure(
  cetz.canvas(length: 1cm, {
    import cetz.draw: *
    let fs = 8.5pt
    let ffs = 7pt
    let xs = (1.4, 5.6, 10.4, 15.0)
    let heads = (
      ([Client], "src/client/"),
      ([Connection thread], "server, handler"),
      ([Leader Raft], "raft, raft_log"),
      ([Followers (#sym.times;2)], "raft, raft_log"),
    )
    let bottom = -11.3
    for i in range(4) {
      rect((xs.at(i) - 1.35, 0.9), (xs.at(i) + 1.35, 0), stroke: 0.5pt + accent, fill: white)
      content((xs.at(i), 0.45), align(
        center,
        text(fs, heads.at(i).at(0)) + linebreak() + text(ffs, raw(heads.at(i).at(1))),
      ))
      line((xs.at(i), 0), (xs.at(i), bottom), stroke: (paint: group-ink, thickness: 0.5pt, dash: "dashed"))
    }
    let msg(y, a, b, body, dash: none) = {
      line(
        (xs.at(a), y),
        (xs.at(b), y),
        mark: (end: ">", fill: accent, scale: 0.7),
        stroke: (paint: accent, thickness: 0.75pt, dash: dash),
      )
      content(((xs.at(a) + xs.at(b)) / 2, y + 0.22), text(ffs, body))
    }
    let note(y, i, body) = content((xs.at(i), y), box(
      fill: group-fill,
      stroke: 0.5pt + group-ink,
      inset: (x: 3pt, y: 2.5pt),
      text(ffs, body),
    ))
    let section(y, body) = content((-0.2, y), anchor: "west", text(fs, weight: "bold", body))

    section(-0.55, [Write])
    msg(-1.0, 0, 1, [`Append(k, v)`, client id, seq])
    msg(-1.6, 1, 2, [checks pass, not a duplicate])
    note(-2.2, 2, [append to the log, `fsync`])
    msg(-2.8, 2, 3, [peer thread: `AppendEntries`])
    note(-3.4, 3, [append, `fsync`])
    msg(-4.0, 3, 2, [success, match index], dash: "dashed")
    note(-4.6, 2, [a majority stores it: commit, then apply])
    msg(-5.2, 2, 1, [applied, same term], dash: "dashed")
    msg(-5.8, 1, 0, [`OK`], dash: "dashed")

    section(-6.35, [Read])
    msg(-6.8, 0, 1, [`Get(k)`])
    msg(-7.4, 1, 2, [checks pass: read round])
    note(-8.0, 2, [note the commit index; start a new read round])
    msg(-8.6, 2, 3, [peer thread: `AppendEntries` (round)])
    msg(-9.2, 3, 2, [any reply in this term], dash: "dashed")
    note(-9.8, 2, [a majority confirmed; applied up to the noted index])
    msg(-10.4, 2, 1, [ok], dash: "dashed")
    msg(-11.0, 1, 0, [`OK`, the history from the store], dash: "dashed")
  }),
  caption: [Write and read paths through a leader's threads. Solid: requests or calls. Dashed: replies.],
  placement: auto,
) <fig-paths>

- *Election.* A follower that hears from no leader for a random 250--500~ms starts an election.
- *Replication.* The leader saves each write to its log and sends it to the followers. It commits
  the write once a majority has saved it. Servers apply only committed entries, in log order, so
  every server builds the same store.
- *Reply.* The leader replies after the write is applied. If it cannot commit within 900~ms, for
  example because a partition cuts it off, it closes the connection, and the client retries
  elsewhere.

== Storage on disk

Each server saves its log and Raft state on its local disk, and calls `fsync` before it
acknowledges anything. On restart, it drops a partly written last record and rebuilds its store
from the log.

== Exactly-once writes

Each log entry carries the client id and sequence number of its request. Each server records the
last sequence number that it applied for each client and skips any entry at or below it. So a
retried write is stored once (dedup, as in Ongaro's thesis @ongaro, Section 6.3).

== Linearizable reads

A leader that a partition has cut off may not know that a new leader exists, and could return old
data. So before each `Get`, the leader notes its commit index and sends a round of heartbeats (the
read round). When a majority confirms that it is still the leader, and it has applied up to the
noted index, it reads (thesis, Section 6.4). Many reads share one round.

== Batching

With batching on, the leader writes all pending entries to disk with one `fsync`, and sends each
follower all the entries that the follower lacks in one message, up to 1~MiB (thesis, Section
10.2.2). Batching is a server option, off by default.

== Faults and test tools

- *Fault tool.* It makes a server drop Raft messages to chosen peers (a partition) or skip a share
  of its client replies. The scripts crash servers with `kill -9` and restart them.
- *Workload client.* It runs N client threads. Each thread sends its next request when the last one
  completes, and logs each operation with its start and end times.
- *Experiment driver.* It restores the same starting data, runs the workload, injects faults on a
  schedule and collects the logs.
- *History checker.* It checks six rules on each run's logs: (1) the reads of a channel agree on
  one message order; (2) no read is stale; (3) no read returns less than an earlier read; (4) no
  read returns a later write; (5) messages appear in the order their writes were acknowledged;
  (6) no message is lost or stored twice.

= Assumptions and justifications <sec-assumptions>

- Servers fail by crashing and may restart. A group serves requests only while 2 of its 3 servers
  are up: we chose consistency over availability.
- The network can lose, delay or reorder messages, and can partition. We tested only partitions and
  lost replies, not delay or reordering.
- A server's local disk keeps its data across a crash. We avoid shared NFS, where `fsync` is slow.
- The server list is fixed: there are no membership changes and no resharding.
- A client sends one request at a time, so one sequence number per client is enough for dedup.
- Clocks are not synchronized, so reads use the read round, not leases.
- One thread per connection and one mutex is the simplest design to get right. We did not compare
  it with an event loop.
- The election timeout (250--500~ms, against 150--300~ms in the paper) leaves room for a disk
  flush. The server's 900~ms limit ends before the client's 1~s timeout.
- A `Get` returns the whole history. Our largest history (about 150~KB) is far below the 4~MiB
  message limit, but `Get` latency grows with the history.

= Achievements and underachievement <sec-achieve>

We ran each experiment 5 times on the Khoury cluster. In Experiments 1--4 and the batching rerun
of Experiment 4, every normal run passed the checker and ended with identical replicas, and every
control run showed the failure that it targets. We also ran every experiment once more with `run-experiments.sh`, with the same results.

#figure(
  table(
    columns: (auto, 1fr, 1fr, auto),
    align: (left, left, left, left),
    rule,
    table.header[Goal][Target][Result][Met],
    midrule,
    [Failover],
    [Writes resume within 2~s of a leader crash; no acknowledged message lost],
    [0.55~s after a crash, 0.95~s after a partition; none lost],

    [Yes],
    [Crash recovery],
    [A restarted follower catches up; none lost in a whole-group crash],
    [Caught up in every run; none lost],

    [Yes],
    [Exactly-once writes],
    [No duplicates under 20% reply loss],
    [0 duplicates; 168 extra copies
      per run without dedup],

    [Yes],
    [Linearizable reads],
    [No checker violation],
    [0 in about 6,800 checked reads per run; about
      325 stale reads per run without the read round],

    [Yes], [Sharding], [3 groups: at least 2.5#sym.times one group], [2.32#sym.times],
    [Partly],
    [Batching (stretch)],
    [More throughput, no violations],
    [3.77#sym.times at 32 clients; 0
      violations],

    [Yes], rule,
  ),
  caption: [Goals, targets and results.],
) <tab-achieve>

*Sharding fell short* mainly because each of several groups handles only about 80% of what one
group handles alone, for reasons we did not find. The uneven key spread costs little (2.96#sym.times).

*Limitations.* There are no snapshots, so restart time grows with the log. Throughput falls past
the peak, and we did not confirm the cause. The table of client sequence numbers never shrinks.

= Changes from the plan <sec-changes>

- *Unavailability window.* We measure the longest gap between successful writes around the fault,
  as the crash time is unknown (the kill runs over ssh). It also suits partitions.
- *New timers.* The client's 500~ms wait and the server's 900~ms limit.
- *Replica check.* We compare checksums of the logs, not the stores.
- *Load.* Experiments 1--4 use the same load (10 clients, at most 20 operations a second each).
  Each experiment uses its own number of channels instead of 1,000.
- *Experiment 4.* 2 of the 10 clients only read.
- *Experiment 5.* Up to 4 client machines instead of 2.
- *Experiment 6.* 3 client counts instead of a full sweep.

= Evaluation <sec-eval>

// The subsections of this section have no numbers.
#show heading.where(level: 2): set heading(numbering: none)

== Setup

Each server runs on its own Khoury machine. Each run starts from the same pre-filled data. Each
variant runs 5 times, and we report medians. The update-heavy mix is half `Get`s and half
`Append`s; the read-mostly mix is 95% `Get`s. Clients choose channels uniformly. Throughput leaves
out the first 2~s. In a control run, we turn off one mechanism to show that the checker catches
the failure that the mechanism prevents.

== Experiment 1: Failover <sec-exp1>

One group, update-heavy mix, 10 clients, 30~s. At 10~s, the driver kills the leader or a follower, or cuts the leader off for 10~s. The window is
the longest gap in successful writes around the fault.

#figure(
  image("figures/exp1-timeline.svg", width: 100%),
  caption: [Successful `Append`s per 100~ms in one run of each variant.],
) <fig-exp1>

#figure(
  table(
    columns: (auto, auto, auto, auto, auto),
    align: (left, right, right, right, right),
    rule,
    table.header[Variant][Window][Leader changes][Throughput][`Append` p50 / p99],
    midrule, [Leader crash], [0.552~s], [1], [197.4~ops/s],
    [1.48 / 5.13~ms], [Follower crash], [0.050~s], [0], [200.3~ops/s],
    [2.50 / 5.04~ms], [Leader partition], [0.950~s], [1], [194.5~ops/s],
    [1.76 / 4.53~ms], rule,
  ),
  caption: [Experiment 1, medians over 5 runs.],
) <tab-exp1>

- Every window after a leader fault is under the 2~s target, and no acknowledged message was
  lost. A follower crash causes no gap.
- The client timers set the windows, not the election (250--500~ms). After a crash, a follower
  still names the dead leader, and the client waits 500~ms before it tries that server again
  (0.55~s). After a partition, the client waits for the old leader's 900~ms limit (0.95~s).

== Experiment 2: Crash recovery <sec-exp2>

One group, update-heavy mix, 10 clients, 45~s, with logs of 10#super[3] to 10#super[5] entries.
The driver kills a follower for 5~s, then all 3 servers for 5~s.

- The follower caught up in every run, and the replicas ended identical. Nothing was lost in the
  whole-group crash, which stopped writes for about 6~s.
- Reading the log at restart takes about 0.8~#sym.mu\s per entry (77~ms for 10#super[5] entries,
  with a warm page cache). Catching up takes about 230~ms at every log size: it depends on the
  about 450 missed entries, not on the log size.

== Experiment 3: Exactly-once writes <sec-exp3>

One group, update-heavy mix, 10 clients, 60~s. The servers drop 20% of client replies, and the
driver kills the leader every 10~s.

- With dedup, no message was stored twice, although the clients retried about 139 writes per run.
  Without dedup, there were 168 extra copies per run.
- Each lost reply costs its client at least the 1~s timeout, so throughput is about 20~ops/s and
  p99 latency is 4.1--4.7~s.

== Experiment 4: Linearizable reads <sec-exp4>

One group, 10 clients on 3 channels, 60~s. The driver kills the leader 3 times and cuts it off
twice. The checker checks every `Get`. 2 of the 10 clients only read: a client that also writes
moves to the new leader once a write times out, so only a read-only client keeps reading from the
cut-off leader.

#figure(
  image("figures/exp4-reads.svg", width: 100%),
  caption: [Checker violations per run and `Get` latency (medians), with and without the read round.],
) <fig-exp4>

- 0 violations in about 6,800 checked reads per run. Without the read round, there were about 325
  stale reads (rule 2) and 320 backward reads (rule 3) per run, all from the cut-off leader.
- With the read round, the p50 `Get` latency is about 0.5~ms higher (1.14 against 0.64~ms).

== Experiment 5: Sharding <sec-exp5>

1, 2 and 3 groups, read-mostly mix, 3,000 channels, no faults. The client count doubles from 1 to
128, 20~s per step. The peak is the first step after which throughput rises by less than 5%.

#figure(
  image("figures/exp5-sharding.svg", width: 100%),
  caption: [Throughput against clients (medians, with min and max), and peak speedup against groups.],
) <fig-exp5>

#figure(
  table(
    columns: (auto, auto, auto, auto, auto, auto),
    align: (left, right, right, right, right, right),
    rule,
    table.header[Groups][Peak][Clients][`Get` p50 / p99][Speedup][Key split limit],
    midrule, [1], [21,655~ops/s], [32], [1.34 / 3.00~ms], [1.00#sym.times],
    [1.00#sym.times], [2], [35,207~ops/s], [64], [1.49 / 4.83~ms], [1.63#sym.times],
    [2.00#sym.times], [3], [50,215~ops/s], [64], [1.06 / 3.44~ms], [2.32#sym.times],
    [2.96#sym.times], rule,
  ),
  caption: [Experiment 5, the peak of each group count.],
) <tab-exp5>

- No operation failed in 120 runs. 3 groups reach 2.32#sym.times, under the 2.5#sym.times target.
- At the peak, each of 2 or 3 groups handles only 77--81% of what one group handles alone. The
  key spread matters less: 1,015, 990 and 995 of the 3,000 keys hash to the 3 groups, so the
  speedup is at most 2.96#sym.times.
- Past the peak, throughput falls (one group: 21,655~ops/s at 32 clients, 13,791 at 128). `Append`
  p50 rises from 2.3 to 104~ms while `Get` p50 stays under 4~ms. We suspect that the server wakes
  every waiting thread after each applied write, so about 70 waiting threads compete for the one
  mutex. We did not test this.

== Experiment 6: Batching <sec-exp6>

One group, update-heavy mix, 3,000 channels, 20~s, at 1, 8 and 32 clients, with batching off and
on.

#figure(
  image("figures/exp6-batching.svg", width: 100%),
  caption: [Throughput (medians, with min and max) and `Append` p50 latency, batching off and
    on.],
) <fig-exp6>

- At 32 clients, throughput with batching is 3.77#sym.times higher (3,139 to 11,847~ops/s), and
  `Append` p50 falls from 18.9 to 2.9~ms. At 1 client, both settings perform the same.
- Without batching, throughput stays near 1,600--1,900 `Append`s a second, one `fsync` each.
- In a rerun of Experiment 4 with batching on, all 5 runs had 0 violations.

= How to run <sec-run>

`README.md` gives every step. Log in to a Khoury Linux machine and go to the project folder, which
must be in your home folder (all Khoury machines share it).

+ *Set up* passwordless ssh between the Khoury machines (one time). The machines already have
  g++ 8.5, make and Python 3.6.
+ *Build* with `make`. It makes `build/bin/server`, `chat`, `workload` and `fault`.
+ *Run a cluster on one machine.* `clusters/local-6.txt` has 2 groups of 3 servers. To see
  failover, run `scripts/cluster.sh kill` and `restart` on a server while `chat ... loop` runs.
  ```
  scripts/cluster.sh start clusters/local-6.txt
  SERVER_ARGS=$(scripts/cluster.sh args clusters/local-6.txt)
  build/bin/chat $SERVER_ARGS post general alice "hello"
  build/bin/chat $SERVER_ARGS load general
  scripts/cluster.sh stop clusters/local-6.txt     # always stop the servers
  ```
+ *Rerun the experiments.* `experiments/hosts.conf` names 9 server machines and 3 more client
  machines. Run the script on a machine that is not in that file; it also runs clients.
  ```
  ./run-experiments.sh all              # each variant once, about 30 min
  ./run-experiments.sh --full all       # 5 runs each, as in this report, about 3 h
  ```
  The script checks the machines, builds, runs each experiment and writes `summary.txt` and
  `report.pdf` for each one to `reruns/`. Our own results are in `experiments/`.

= Individual contributions <sec-contrib>

We built the system together by pair programming, since Raft, exactly-once
writes and linearizable reads depend on each other too closely to build
separately. Both of us worked on every part, and one of us drove each of these:

- *Bhoomika Gupta:* the client library, Raft election, log replication,
  the persistent log, batching, and the experiment driver and runs.
- *Rishiraj Dhar:* the socket layer, the message codec, the server and KV
  store, exactly-once writes, and shard groups.

#heading(numbering: none)[References]

#bibliography("refs.bib", title: none, style: "ieee")
