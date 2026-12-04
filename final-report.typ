// Final report. Build: typst compile final-report.typ (from the repo root).
// The figures in figures/ come from results/ (see the TODO in "Evaluation").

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
#let step(n) = box(width: 1.2em, height: 0.7em, place(center + horizon,
  circle(radius: 0.58em, inset: 0pt, stroke: 0.5pt + black,
    align(center + horizon, text(0.8em, str(n))))))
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

The robot business runs every factory around the clock, and the crews coordinate over an
in-house chat app. All of the app's messages lived on a single storage server, which could not
keep up at shift handover and took every production line's chat down when it crashed.
Backchannel replaces it: a key-value store, sharded across groups of servers, each group
replicated with Raft @raft.

- Each chat channel is one key. `Append` adds one message to the channel's history, and `Get`
  returns the whole history.
- Keys are spread across a fixed set of shard groups by a hash. Each group has 3 servers.
- Each group runs its own Raft instance. There is no central master: a follower redirects a
  request to its leader.
- A client library, linked into each chat server, hides the shard layout, numbers requests and
  retries them.

We built the whole system in C++17 (about 4,000 lines in `src/`), plus a workload client, a fault
tool, an experiment driver and a history checker. All six planned experiments ran on the Khoury
Linux cluster, 5 times each. Every correctness goal is met. Sharding scales, but 3 groups reach
2.32#sym.times the throughput of one group, under the 2.5#sym.times target
(@sec-exp5).

= Goals <sec-goals>

#todo[Check these goals against the plan and adjust the wording if needed.]

The primary goals let the chat app use Backchannel as if it were one storage server, without
that server's limits. @sec-eval tests each goal with one experiment, in the same order.

- *Replication and failover.* Each group keeps serving while a majority of its 3 replicas is
  up, and a leader failure pauses its clients for about one request timeout.
- *Crash recovery.* A crashed server restarts from its persisted log and catches up with its
  group, and no acknowledged write is lost, even if all 3 replicas crash at once.
- *Exactly-once writes.* A request retried after a timeout takes effect only once, even if the
  server applied it and only the reply was lost.
- *Linearizable operations.* Every operation acts as if run one at a time on a single copy, even
  across leader changes.
- *Sharding.* Throughput grows with the number of shard groups.
- *Batching (stretch goal).* The leader sends several log entries per replication round and
  disk write. It must raise throughput and keep histories linearizable.

Out of scope, as planned: snapshots and log compaction, cross-shard transactions, resharding and
membership changes, and pipelined replication.

= Design and implementation <sec-design>

== Architecture

Keys are split across independent Raft groups with no central master, as @fig-topology shows.
Every process, server or client, gets the same list of servers (`id:group:host:port`) on its
command line, from one cluster file. So every process computes the same key-to-group map.

#figure(
  cetz.canvas(length: 1mm, {
    import cetz.draw: *
    // Spacing ladder (mm): every gap, padding and margin is one of these.
    let sp(n) = { assert(n in (1, 2, 3, 4, 6, 8, 12, 16, 20, 24, 32, 48, 64)); n }
    let fs = 10.5pt
    let lfs = 9.5pt
    let lr = 2.5
    let cap = fs * 0.7 / 1mm
    let thin = 0.5pt
    let mid = 0.75pt
    let heavy = 1pt
    let r = 3
    let node(pos, leader, rad: r, size: fs) = {
      circle(pos, radius: rad, stroke: mid + accent, fill: if leader { accent } else { white })
      content(pos, text(size, fill: if leader { white } else { accent }, if leader [L] else [F]))
    }
    let label(pos, anchor, body, size: fs) = content(pos, anchor: anchor, text(size, body))
    let arrow(a, b, paint, dash: none) = line(a, b, mark: (end: ">", fill: paint, scale: 0.9),
      stroke: (paint: paint, thickness: heavy, dash: dash))

    // Shard groups: three replicas each, a vertical edge facing the chat server.
    let pad = sp(3)
    let padx = sp(4)
    let edge = sp(20)
    let reach = 17
    let pw = 2 * padx + 2 * r + reach
    let ph = 2 * pad + 2 * r + edge
    let srv-right = pw
    let lib = (padx, pw - padx)
    let px = srv-right + sp(64)
    let stride = ph + sp(2) + cap + sp(3)
    let top(g) = -g * stride
    let pts(g) = {
      let y = top(g) - pad - r
      ((px + padx + r, y), (px + padx + r, y - edge), (px + padx + r + reach, y - edge / 2))
    }
    let leaders = (2, 1, 0)
    for g in range(3) {
      rect((px, top(g)), (px + pw, top(g) - ph), stroke: thin + group-ink, fill: group-fill)
      label((px, top(g) + sp(2)), "base-west", [Shard group #g])
      let p = pts(g)
      for (i, j) in ((0, 1), (1, 2), (2, 0)) { line(p.at(i), p.at(j), stroke: thin + raft-ink) }
      for i in range(3) { node(p.at(i), i == leaders.at(g)) }
    }

    // Chat servers (a stacked copy behind), each layer the size of a shard group panel,
    // with a client library module inside.
    let (f, l, _) = pts(1)
    let srv = (0, srv-right, top(1), top(1) - ph)
    let lib-top = srv.at(2) - pad
    let lib-bot = srv.at(3) + pad
    rect((srv.at(0) + sp(2), srv.at(2) - sp(2)), (srv.at(1) + sp(2), srv.at(3) - sp(2)),
      stroke: thin + server-ink, fill: server-fill)
    rect((srv.at(0), srv.at(2)), (srv.at(1), srv.at(3)), stroke: thin + server-ink, fill: server-fill)
    rect((lib.at(0), lib-top), (lib.at(1), lib-bot), stroke: thin + server-ink, fill: white, name: "lib")
    content("lib", align(center, text(fs)[Client \ library]))
    label((srv.at(0), srv.at(2) + sp(2)), "base-west", [Chat server])

    // Routing exchange with group 1: request to a follower and its redirect, then the retry at
    // the leader and its reply. Requests are labelled above their arrows, replies below.
    let off = sp(2)
    let hit = calc.sqrt(r * r - off * off)
    let tx = srv.at(1) + sp(2) + sp(4)
    arrow((lib.at(1), f.at(1) + off), (f.at(0) - hit, f.at(1) + off), accent)
    label((tx, f.at(1) + off + sp(2)), "south-west", [#step(1) `Append(k, v)`])
    arrow((f.at(0) - hit, f.at(1) - off), (lib.at(1), f.at(1) - off), redirect, dash: "dashed")
    label((tx, f.at(1) - off - sp(2)), "north-west", [#step(2) `NOT_LEADER`, hint])
    arrow((lib.at(1), l.at(1) + off), (l.at(0) - hit, l.at(1) + off), accent)
    label((tx, l.at(1) + off + sp(2)), "south-west", [#step(3) retry at leader])
    arrow((l.at(0) - hit, l.at(1) - off), (lib.at(1), l.at(1) - off), redirect, dash: "dashed")
    label((tx, l.at(1) - off - sp(2)), "north-west", [#step(4) `OK`])

    // Legend, beside group 0.
    let row = sp(8)
    let ly = top(0) - ph / 2 + row
    let lx = (0, 40)
    let key(x, y, sym, body) = { sym; label((x + 8 + sp(2), y), "west", body, size: lfs) }
    key(lx.at(0), ly, node((lx.at(0) + 4, ly), true, rad: lr, size: lfs), [Leader])
    key(lx.at(0), ly - row, node((lx.at(0) + 4, ly - row), false, rad: lr, size: lfs), [Follower])
    key(lx.at(0), ly - 2 * row, line((lx.at(0), ly - 2 * row), (lx.at(0) + 8, ly - 2 * row),
      stroke: thin + raft-ink), [Raft traffic])
    key(lx.at(1), ly, arrow((lx.at(1), ly), (lx.at(1) + 8, ly), accent), [Request])
    key(lx.at(1), ly - row, arrow((lx.at(1) + 8, ly - row), (lx.at(1), ly - row), redirect,
      dash: "dashed"), [Reply])

    // Walkthrough of the numbered steps, in the free space beside group 2.
    content((0, top(2) - sp(3)), anchor: "north-west", box(width: (px - sp(8)) * 1mm, {
      set text(fs)
      set enum(numbering: n => step(n), spacing: 0.9em)
      set par(justify: false)
      enum(
        [The library sends `Append(k, v)` to group 1.],
        [A follower replies `NOT_LEADER` with a hint.],
        [The library retries at the leader.],
        [The leader serves it and replies `OK`.],
      )
    }))
  }),
  caption: [Backchannel topology, with the routing of one request.],
) <fig-topology>

== Code structure

#figure(
  table(
    columns: (auto, 1fr),
    align: (left, left),
    rule,
    table.header[Part][Files and role],
    midrule,
    [Protocol], [`src/protocol/`: sockets with timeouts, framing, the client and Raft message
      codecs, the fault-control messages, the config parser and the key hash],
    [Client library], [`src/client/`: routing, leader cache, retries, sequence numbers; the
      chat message record format],
    [Server], [`src/server/`: the RPC layer (`server`), the request rules (`handler`), Raft
      (`raft`), the persistent log (`raft_log`), the state machine (`state_machine`, `store`)
      and fault injection (`fault_injector`)],
    [Tools], [`src/tools/`: the chat CLI (`chat`), the workload client (`workload`) and the
      fault tool (`fault`)],
    [Scripts], [`scripts/cluster.sh` (start, stop, crash and restart servers over ssh),
      `scripts/experiment.py` (the experiment driver), `scripts/analyze.py` (the history checker
      and the analysis)],
    [Tests], [18 C++ test suites (plain `main()` programs with `assert`) and the Python checker
      tests. Most suites start real server processes on local ports.],
    rule,
  ),
  caption: [Code structure.],
) <tab-code>

== Wire protocol

- *Framing.* Every message is a big-endian 32-bit length, then the payload, at most 4~MiB.
  The first payload byte is the message type: client request, client response, the four Raft
  messages, or fault control. A longer frame is treated as corrupt, and the receiver closes the
  connection.
- *Encoding.* All integers are big-endian, written byte by byte. Strings are a 32-bit length,
  then the bytes. The decoders are strict: they reject an unknown type or enum value, a
  truncated field and trailing bytes.
- *Request:* client id, sequence number, operation, key, value. *Response:* client id, sequence
  number, status, the replying server's id and group id, an optional hint (a server id), and the
  value.
- *Statuses:* `OK`, `NOT_FOUND`, `TOO_LARGE`, `NOT_LEADER` (with a hint if the leader is known),
  `WRONG_GROUP`, and `HISTORY_TOO_LARGE` (a history that does not fit in one frame).
- *Message record.* A chat message is stored as a self-delimiting record: sender length, text
  length, client id, sequence number, sender, text. The header is 19 bytes, and a record is at
  most 256 bytes. A history is records back to back. The server never parses records.
- *Key hash.* FNV-1a-64 over the key bytes, then `h ^= h >> 32`, then modulo the number of
  groups. The fold matters: the lowest bit of FNV-1a depends only on the lowest bits of the
  bytes, so without it, `mod 2` sent all of 1,000 test keys to one group.

== Client library

- Each client has a random 64-bit id and at most one outstanding request. The sequence number
  starts at 1 and grows only for a new request. A retry reuses it.
- The client sends a request to the last leader it saw in the key's group, or else to any server
  of the group. It keeps one connection to each server and reuses it.
- *Retries.* Each attempt waits at most 1~s. On a timeout or a closed connection, the client
  tries the next server of the group. On `NOT_LEADER` with a hint, it goes to the hint at once.
- *No retry storms.* Before it goes back to a server that failed since its last wait, the client
  waits 500~ms, one election timeout. Without this, a follower that still named a dead leader
  made one test client open 45,300 connections in 1.9~s.
- After 10~s of retries, the library reports `unknown`: the request may or may not have taken
  effect.
- A reply from another group, or `WRONG_GROUP`, fails the request at once.

== Server

Each server is one process. It listens on one port for clients, peers and the fault tool, and
dispatches each frame by its type byte. @tab-threads lists its threads.

#figure(
  table(
    columns: (auto, 1fr),
    align: (left, left),
    rule,
    table.header[Thread][Role],
    midrule,
    [Connection (one per socket)], [Reads a frame, runs the request rules, waits for the
      commit or read, writes the reply. Also handles incoming Raft RPCs.],
    [Ticker], [Every 10~ms, starts an election if the randomized 250--500~ms timeout has
      passed.],
    [Peer (one per peer)], [Owns the connection to one peer. Sends `RequestVote` as a candidate,
      and `AppendEntries` as the leader: at once for new entries or a read round, else every
      50~ms as a heartbeat.],
    [Applier], [Applies committed entries in log order to the state machine and wakes the
      waiting connection threads.],
    [Flusher (`--batch` only)], [Writes all pending client entries to the leader's log with one
      `fsync`.],
    rule,
  ),
  caption: [Server threads.],
) <tab-threads>

- *One mutex* guards the Raft state, the store and the dedup table. With one lock there is no
  lock order, so Raft and the store cannot deadlock. No thread holds it during network I/O.
- *Request rules* (`Handler`), in order: the key's group (else `WRONG_GROUP`), the value size
  (else `TOO_LARGE`), leadership (else `NOT_LEADER` and a hint), then the operation.
- *Timeouts.* Every accepted socket has a 30~s idle timeout, and every client socket a 1~s
  timeout. Peer connections use 100~ms for connect and for each RPC, well under the election
  timeout. No socket can block forever.

== Raft

The implementation follows Figure 2 of the Raft paper @raft. @fig-paths shows the write and read
paths in one group.

#figure(
  cetz.canvas(length: 1cm, {
    import cetz.draw: *
    let xs = (0, 5, 10)
    let names = ([Client], [Leader], [Followers (#sym.times;2)])
    for i in range(3) {
      content((xs.at(i), 0.4), text(9pt, weight: "bold", names.at(i)))
      line((xs.at(i), 0), (xs.at(i), -10.4), stroke: (paint: gray, dash: "dashed"))
    }
    let arr = (end: ">", fill: black)
    let msg(y, a, b, label) = {
      line((xs.at(a), y), (xs.at(b), y), mark: arr)
      content(((xs.at(a) + xs.at(b)) / 2, y + 0.27), text(8.5pt, label))
    }
    let note(y, i, body) = content((xs.at(i), y),
      box(fill: white, inset: 2pt, outset: (x: 1pt, y: 3pt), text(8.5pt, body)))
    let section(y, body) = content((-0.9, y), anchor: "east", text(9pt, style: "italic", body))

    section(-0.6, [Write])
    msg(-0.6, 0, 1, [`Append(k, v)`, client id, seq])
    note(-1.3, 1, [append to log, persist])
    msg(-2.0, 1, 2, [`AppendEntries`])
    note(-2.6, 2, [append, persist])
    msg(-3.2, 2, 1, [ack])
    note(-3.9, 1, [majority: commit, apply (dedup check)])
    msg(-4.6, 1, 0, [`OK`])

    section(-5.8, [Read])
    msg(-5.8, 0, 1, [`Get(k)`])
    note(-6.5, 1, [readIndex #sym.arrow.l commitIndex])
    msg(-7.2, 1, 2, [heartbeat])
    msg(-7.9, 2, 1, [ack])
    note(-8.6, 1, [still leader; wait until applied #sym.gt.eq readIndex])
    msg(-9.3, 1, 0, [`OK`, value])
  }),
  caption: [Write and read paths in one shard group.],
) <fig-paths>

- *Election.* Randomized 250--500~ms timeouts and 50~ms heartbeats. A vote needs a log at least
  as up-to-date as the voter's (Section 5.4.1). A leader that steps down resets its election
  timer, so a deposed leader does not disrupt the new one at once.
- *Replication.* The leader appends a client's `Append` to its log (with `fsync`) and wakes the
  peer threads. A follower stores new entries (with `fsync`) before it replies. On a mismatch,
  its reply carries a conflict hint (its log length, or the conflicting term and its first
  index), so the leader backs up by a term at a time, not an entry at a time.
- *Commit.* The leader commits the highest index that a majority stores, counting only entries
  of its own term (Section 5.4.2). A new leader appends a no-op entry, so entries of earlier
  terms commit without waiting for a client write.
- *Apply.* Only the applier thread writes the store, and only committed entries, in log order.
  An uncommitted entry can still be removed by a new leader, and the store has no undo.
- *Commit wait.* The connection thread waits up to 900~ms, under the client's 1~s attempt
  timeout. If the entry at its index is applied and still has its term, the reply is `OK`. If
  leadership changed, the reply is `NOT_LEADER`. On a timeout, the server closes the connection
  without a reply, and the client retries with the same sequence number.

== Persistence

- *Where.* Each server keeps its data on the local disk of its own machine
  (`/tmp/$USER/backchannel/server-<id>/`), never on the NFS home folder.
- *`raft.log`* is append-only. Each record is a length, a CRC32 and the entry. The whole log is
  also in memory. On a conflict, the file is truncated at the record's offset.
- *`raft.state`* holds the current term and vote. It is written to a temporary file, synced,
  renamed over the old file, and the folder is synced. So a log truncation can never lose the
  term or the vote.
- *`fsync`* runs before a reply to a client, before a follower acknowledges entries, and before
  a vote or a new term is acknowledged, as Figure 2 requires.
- *Recovery.* On restart, the server reads records until the first bad one (a short header, a
  bad length, a short body or a wrong CRC) and truncates the file there, which removes a torn
  last write. It does not apply the log at once: the applier rebuilds the store and the dedup
  table as the leader's commit index covers the entries.
- *Fail-stop.* A failed write or `fsync` stops the server, because its disk state is then
  unknown.

== Exactly-once writes

- Log entries carry the request's (client id, sequence number). The state machine keeps a dedup
  table, `client id -> last applied sequence number`.
- *Check at apply time.* A client has one request outstanding, and a retry keeps its sequence
  number. So an `Append` at or below the last applied number is a duplicate, and the state
  machine skips it. Every replica applies the same log in the same order, so all replicas make
  the same decision, and a new leader inherits the same table.
- *Check before proposing.* If the leader has already applied the sequence number, it replies
  `OK` at once and logs nothing. This only keeps retries out of the log; the apply-time check
  gives correctness.
- *A deviation from the paper.* The table keeps only the last sequence number, not the reply
  (Section 8 keeps the reply), because an applied `Append` always replies `OK`.
- `--no-dedup` turns off both checks. It is the control for Experiment 3.

== Linearizable reads

A `Get` follows the read-only protocol of Section 8 of the Raft paper @raft. It does not use
leases, because leases depend on clocks.

+ The leader waits until the entry at its commit index is from its own term (its no-op). Then it
  records `readIndex = commitIndex`.
+ The read takes a new heartbeat round number and wakes the peer threads. A reply in the
  leader's term, success or failure, acknowledges the round. The read waits for a majority,
  the leader included. All reads that wait for the same send share its round.
+ The read waits until the applied index reaches `readIndex`, then reads the store.

A deposed leader never completes step 2: it learns a higher term and steps down, or it gets no
replies and times out. `--unsafe-reads` skips only step 2. It is the control for Experiment 4.

== Batching

`--batch` turns on the stretch goal. Without it, each `AppendEntries` carries one entry and the
leader does one `fsync` per client entry. With it:

- The leader adds client entries to a pending list instead of the log. The flusher thread
  writes the whole list with one `fsync`. Entries that arrive during that `fsync` form the next
  batch.
- Each `AppendEntries` carries up to 1~MB of entries, and the follower stores them with one
  `fsync`.

== Fault injection

Faults act in each server's RPC layer, below Raft, so Raft and the request rules see only
messages that never arrive. The fault tool (`build/bin/fault`) sets them with a control message.

- *Partition.* The server drops all Raft traffic to and from the named peers, in both
  directions. Client requests still reach a partitioned old leader, which Experiment 4 needs.
- *Reply loss.* The server handles a client request, then skips the reply with a given
  probability. For Experiment 3, the server flag `--reply-loss` sets it for the whole life of
  the process, so a restart does not end it, as with a real lossy network.
- *Crash.* `cluster.sh kill` sends `kill -9`; `restart` starts the server again on its data.
- *Heal.* A message with no peers and a zero rate clears both faults.

== Evaluation tools

- *Workload client* (`build/bin/workload`). N closed-loop client threads, each with its own
  client library. Each picks a channel uniformly, then a `Get` or an `Append` by the mix. It
  logs one line per operation: its token (client id, sequence number), channel, start and end
  times, outcome, attempts and, if asked, every message token a `Get` returned.
- *Experiment driver* (`scripts/experiment.py`). It starts the cluster from a backup of
  pre-filled data directories (a copy taken while all servers are stopped, not a Raft snapshot),
  runs the workload, follows the experiment's fault timeline, heals, takes a final read of every
  channel and collects all logs into one folder per run.
- *History checker* (`scripts/analyze.py check`). For each channel, it takes the longest read as
  the message order, and checks the six rules of the plan: every read is a prefix of the order; a
  read includes every `Append` acknowledged before it started; a later read returns at least as
  much as an earlier one; a read has no message whose `Append` started after the read ended; an
  `Append` acknowledged before another started comes first; and every message appears at most
  once, with every acknowledged one in the final read.
- *Analysis* (`scripts/analyze.py exp1`--`exp6`). One row per run and one summary per variant
  (median, minimum and maximum over 5 runs), and the pass rule of each experiment.

= Assumptions and justifications <sec-assumptions>

#todo[Review. These are short lines from our design decisions.]

- *Failures are crash-recover and non-Byzantine.* Any number of servers can crash at the same
  time. A group serves only while a majority is up, so Backchannel prefers consistency to
  availability.
- *The network can lose, delay, duplicate and reorder messages, and can partition.* Raft
  tolerates all of these. The fault injector produces partitions and lost replies.
- *Each server's disk is local and survives a process crash.* So every promise is synced before
  a reply. The NFS home folder is shared and slow to sync, so no Raft data goes there.
- *The configuration is fixed at startup.* Membership changes and resharding are out of scope.
- *A client has at most one outstanding request.* This lets the dedup table keep only one
  sequence number per client.
- *Timing.* The election timeout is 250--500~ms, not the paper's 150--300~ms, to stay well above
  the 100~ms peer timeout and the `fsync` time. The commit wait (900~ms) stays under the
  client's attempt timeout (1~s), so the server never answers a client that has gone.
- *Threads and one mutex instead of an event loop.* A thread per connection and per peer with
  one lock is simple and obviously correct. An event loop would be faster but needs much more
  code.
- *One `fsync` per entry by default.* This is the slow, simple baseline. Batching (@sec-exp6)
  measures what grouping the writes buys.

= Achievements and underachievement <sec-achieve>

#todo[Write this section. Facts from the evaluation:]

- All six experiments ran on the Khoury cluster, 5 runs each, with 0 checker violations in every
  run that is not a control. Both controls showed their effect in every run.
- Replication, crash recovery, exactly-once writes, linearizable operations and batching meet
  their success criteria.
- Sharding is partly met: 3 groups reach 2.32#sym.times, under the 2.5#sym.times target. The
  reasons are in @sec-exp5.
- Known limitations: throughput falls after the peak, because the leader wakes every waiting
  request thread after each applied entry; restart time grows with the log, because there are no
  snapshots.

= Changes from the plan <sec-changes>

- *Batching, the stretch goal, was built and evaluated* (@sec-exp6).
- *Load for Experiments 1--4.* The plan fixed only Experiment 4's load. All four use 10
  closed-loop clients at most 20 operations a second each, so their numbers compare.
- *Channel counts.* Experiments 1 and 3 use 10 channels, Experiment 2 uses 100 (so a `Get`
  stays near 85~KB with a log of 10#super[5] entries), Experiment 4 uses 3 (as planned), and
  Experiments 5 and 6 use 3,000.
- *Experiment 3.* The reply loss is a server flag for the whole run, not a runtime fault, so a
  restarted leader keeps losing replies, as a real network would.
- *Experiment 4.* 2 of the 10 clients only read. With only update-heavy clients, the control
  showed no stale reads (@sec-exp4).
- *Experiment 5.* A first sweep with 300 channels and one client machine was limited by the
  client machine, not the cluster, for 2 and 3 groups. The final sweep uses 3,000 channels and
  at most 32 clients per client machine, on up to 4 client machines. The steps double (1 to 128
  clients), and we did not add steps between them.
- *Experiment 6.* Instead of a full sweep with batching off and on, we measure 3 load points: 1,
  8 and 32 clients.
- *Protocol.* A new status, `HISTORY_TOO_LARGE`, covers a history that does not fit in one
  frame. The dedup table keeps the last sequence number, not the reply.

= Evaluation <sec-eval>

== Setup

- *Machines.* Khoury Linux machines, one server per machine, data on each machine's local disk.
  Experiments 1--4 and 6 use one group on linux-071--073. Experiment 5 uses up to 9 server
  machines (linux-071--080 without 075) and up to 4 client machines (linux-081--084).
- *Clients.* For Experiments 1--4, all clients run on one machine with the driver, so every
  timestamp comes from one clock.
- *Runs.* Each variant runs 5 times. We report the median, with the minimum and maximum. Every
  run starts from fresh data directories or from a backup.
- *Throughput* counts completed operations from 2~s after the workload starts to its end.
- *Unavailability window* is the largest gap between two successful `Append`s, over all
  clients, that overlaps the fault. It uses only the client clock, and its error is the normal
  gap between `Append`s, about 10~ms.
- *Restart time* comes from one server's own log: reading the log (`opening the log` to
  `started`), then catching up (`started` to `caught up to index N`).
- *Correctness.* The checker checks the final read of every channel in Experiments 1--3, and
  every read in Experiment 4. Every run must also end with identical `raft.log` files on all
  replicas.

#todo[The figures come from `results/` with `docs/report-figures.py`; move it to `report.py` with the
submission work.]

== Experiment 1: Replication and failover <sec-exp1>

One group, 10 clients, 10 channels, 30~s. At 10~s, the driver kills the leader, kills a
follower, or partitions the leader from both followers for 10~s.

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
    midrule,
    [Leader crash], [0.552~s], [1], [197.4~ops/s], [1.48 / 5.13~ms],
    [Follower crash], [0.050~s], [0], [200.3~ops/s], [2.50 / 5.04~ms],
    [Leader partition], [0.950~s], [1], [194.5~ops/s], [1.76 / 4.53~ms],
    rule,
  ),
  caption: [Experiment 1, medians over 5 runs.],
) <tab-exp1>

- *Met.* Every leader-fault window is under the 2~s limit, the partitioned leader acknowledged
  no write, and no run lost a message. All replicas ended identical.
- A follower crash leaves no gap: its "window" is the normal gap between writes.
- *The client's timers, not Raft, set most of each window.* After a leader crash, the election
  ends 0.26--0.50~s later. The window is a constant 0.55~s: the clients try the other two
  servers, get `NOT_LEADER` with no hint, and wait their 500~ms before they try again. After a
  partition, the old leader accepts each request but cannot commit it, so each client waits its
  full 1~s attempt timeout (window 0.95~s).

== Experiment 2: Crash recovery <sec-exp2>

One group, 10 clients, 100 channels, 45~s, with logs of about 10#super[3], 10#super[4] and
10#super[5] entries. At 5~s the driver kills a follower and restarts it at 10~s. At 25~s it kills
all 3 servers and restarts them at 30~s.

#figure(
  image("figures/exp2-restart.svg", width: 58%),
  caption: [Follower restart time, split into reading the log and catching up (medians).],
) <fig-exp2>

- *Met.* The restarted follower caught up in every run, all replicas ended identical, and after
  the whole-group crash no acknowledged message was lost.
- *Reading the log grows linearly,* about 0.8~#sym.mu\s per entry: 1, 9 and 77~ms. A log of
  10#super[6] entries would take about 0.8~s.
- *Catching up does not grow with the log.* It depends on the entries the follower missed (about
  450 in 5~s), at one entry per `AppendEntries` without batching. So at our sizes, the catch-up
  is most of the restart time.
- After the whole-group crash, writes resume about 6~s after the kill: 5~s down, and about 1~s
  for the driver to restart the servers one at a time over ssh.

== Experiment 3: Exactly-once writes <sec-exp3>

One group, 10 clients, 10 channels, 60~s, 20% of client replies dropped, and a leader crash
every 10~s, restarted 5~s later.

#figure(
  image("figures/exp3-dedup.svg", width: 58%),
  caption: [Retries and duplicates per run, with dedup on and off (medians, with min and max).],
) <fig-exp3>

- *Met.* With dedup, the checker found no message twice in any run, although about 139
  `Append`s per run were retried.
- *Control met.* Without dedup, almost every retried `Append` became a duplicate (139 messages,
  168 extra copies per run), in every run.
- The real load is about 20~ops/s, not 200: each lost reply costs its client the 1~s attempt
  timeout. For the same reason, p99 latency is 4.1--4.7~s.

== Experiment 4: Linearizable operations <sec-exp4>

One group, 10 clients on 3 channels, each at most 20 operations a second, 60~s: 8 update-heavy
clients and 2 clients that only read. A leader crash at 10, 30 and 50~s, and a 5~s leader
partition at 20 and 40~s. Each crashed server restarts 5~s later. Every `Get` is checked.

#figure(
  image("figures/exp4-reads.svg", width: 100%),
  caption: [Checker violations per run, and `Get` latency, with and without the read's
    heartbeat round (medians).],
) <fig-exp4>

- *Met.* 0 violations of all six checks in every run, over about 6,800 checked reads per run.
- *Control met.* Without the heartbeat round, every run has about 325 stale reads (check 2) and
  about 320 reads that return less than an earlier read (check 3). They all come from the 2
  partitions: a partitioned old leader keeps answering its readers.
- *Cost.* The heartbeat round adds about 0.5~ms to a `Get` at p50 (1.14 against 0.64~ms).
- *Why readers.* With only update-heavy clients, the control showed no stale reads. Each client
  sends an `Append` soon after a partition starts; it times out on the old leader, so the client
  moves to the new leader before any write is acknowledged there. A reader never sends an
  `Append`, so it stays on the old leader. Readers are like chat users who read a channel and do
  not post.

== Experiment 5: Sharding <sec-exp5>

1, 2 and 3 groups, read-mostly mix (95% `Get`s), 3,000 channels with 100 messages each, no
faults. Closed-loop clients with no rate limit, at 1, 2, 4, ..., 128 clients, 20~s per step. The
peak is the first step that the next step beats by less than 5%.

#figure(
  image("figures/exp5-sharding.svg", width: 100%),
  caption: [Throughput against clients (medians, with min and max), and the peak speedup
    against the number of groups.],
) <fig-exp5>

#figure(
  table(
    columns: (auto, auto, auto, auto, auto, auto),
    align: (left, right, right, right, right, right),
    rule,
    table.header[Groups][Peak][Clients][`Get` p50 / p99][Speedup][Key split limit],
    midrule,
    [1], [21,655~ops/s], [32], [1.34 / 3.00~ms], [1.00#sym.times], [1.00#sym.times],
    [2], [35,207~ops/s], [64], [1.49 / 4.83~ms], [1.63#sym.times], [2.00#sym.times],
    [3], [50,215~ops/s], [64], [1.06 / 3.44~ms], [2.32#sym.times], [2.92#sym.times],
    rule,
  ),
  caption: [Experiment 5, the peak of each group count.],
) <tab-exp5>

- *Partly met.* Every reply came from the key's group: 0 failed operations in all 120 runs.
  Throughput grows with the groups, but 3 groups reach 2.32#sym.times, under the 2.5#sym.times
  target.
- *The key split* limits the speedup. The 3,000 keys split 1,027 / 980 / 993 over 3 groups, so
  the busiest group has 34.2% of the keys, and the speedup is at most 2.92#sym.times.
- *Each group does less when it shares the clients.* At its best step, each of 2 or 3 groups
  does 16,500--17,500~ops/s, about 80% of one group alone. The groups agree within 5% and the
  client machines within 1%, so no machine is slow. We did not find the cause. #todo[Decide how
  much to say here.]
- *The 3-group peak lies between two steps.* One group peaks at 32 clients, so 3 groups need
  about 96. At 64 clients each group has about 21; at 128, about 43, past the peak of one group.
- *Throughput falls after the peak.* For one group, from 21,655 to 13,791~ops/s at 128 clients.
  The leader wakes every waiting request thread after each applied entry, and almost all go back
  to sleep. Waking only the threads whose entry is applied would fix this.
- The client machines were not the limit: at most 43% CPU.

== Experiment 6: Batching <sec-exp6>

One group, update-heavy mix, 3,000 channels with 100 messages each, no rate limit, 20~s, at 1, 8
and 32 clients, with batching off and on.

#figure(
  image("figures/exp6-batching.svg", width: 100%),
  caption: [Throughput (medians, with min and max) and `Append` p50 latency, batching off and
    on.],
) <fig-exp6>

- *Met.* At 32 clients, batching gives 3.77#sym.times the throughput (3,139 to 11,847~ops/s),
  and the slowest run with batching beats the fastest run without it by 3.5#sym.times. `Append`
  p50 falls from 18.9 to 2.9~ms.
- *No cost at low load.* At 1 client, the throughput (0.98#sym.times) and the `Append` p50 (0.83
  and 0.85~ms) are the same within the spread: one client has only one entry in flight, so there
  is nothing to batch.
- *Without batching, more clients only make the queue longer.* The leader commits about
  1,600--1,900 `Append`s a second, one `fsync` and one `AppendEntries` each, so throughput falls
  from 8 to 32 clients.
- *Linearizability holds with batching.* We ran Experiment 4 (safe reads) again with batching
  on, 5 times. @tab-exp6 compares it with Experiment 4.

#figure(
  table(
    columns: (auto, auto, auto, auto, auto),
    align: (left, right, right, right, right),
    rule,
    table.header[Experiment 4][Reads checked][Violations][`Get` p50 / p99][`Append` p50 / p99],
    midrule,
    [Batching off], [6,776--6,892], [0], [1.14 / 3.30~ms], [1.39 / 3.89~ms],
    [Batching on], [6,806--6,877], [0], [1.41 / 3.25~ms], [1.43 / 2.87~ms],
    rule,
  ),
  caption: [Experiment 4 with batching off and on, 5 runs each.],
) <tab-exp6>

= How to run <sec-run>

#todo[Copy the final instructions from the README of the `submission` branch.]

- *Build* on Khoury Linux (g++ 8.5, C++17): `make` builds `build/bin/server`, `chat`, `workload`
  and `fault`.
- *Run a cluster:* `scripts/cluster.sh start clusters/local-6.txt` starts 6 servers (2 groups) on
  one machine. `build/bin/chat` posts and loads messages. `scripts/cluster.sh stop` stops them.
- *Run the experiments:* `./run-experiments.sh` deploys the servers on several Khoury machines,
  runs each experiment, and writes a text summary and a PDF report of graphs per experiment.

#heading(numbering: none)[References]

#bibliography("refs.bib", title: none, style: "ieee")
