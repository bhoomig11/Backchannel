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

Backchannel is the storage layer of an in-house chat app: a key-value store in which each chat
channel is one key. A hash splits the keys across shard groups of 3 servers, and each group
replicates its keys with Raft @raft, so the store survives crashes and keeps every history
consistent. We built it in C++17 and tested it on the Khoury Linux cluster. Every correctness goal
is met; 3 groups reach 2.32#sym.times the throughput of one, under our 2.5#sym.times target.

= Goals <sec-goals>

The chat app should use Backchannel like one storage server, without its limits: it keeps serving
through crashes, loses no acknowledged message, stores each message once, always returns an
up-to-date history, and scales with more shard groups. Batching was a stretch goal.

= Design and implementation <sec-design>

== Architecture

@fig-arch shows the implementation. Each chat server links the client library, which hashes a
channel's key to a shard group and sends the request to that group's leader. Each group is 3
server processes that replicate one Raft log. There is no central master. Every process gets the
same list of servers (`id:group:host:port`) from one cluster file, so every process computes the
same key-to-group map. The protocol code is shared by all processes.

#figure(
  cetz.canvas(length: 1mm, {
    import cetz.draw: *
    let fs = 9pt
    let ffs = 7pt
    let thin = 0.5pt
    let mid = 0.75pt
    let heavy = 1pt
    let label(pos, anchor, body, size: ffs) = content(pos, anchor: anchor, text(size, body))
    let arrow(..pts, paint: accent, dash: none, w: mid) = line(..pts,
      mark: (end: ">", fill: paint, scale: 0.8), stroke: (paint: paint, thickness: w, dash: dash))
    // A module: a white box with its name and its source files.
    let module(a, b, name, file, ink: accent) = {
      rect(a, b, stroke: thin + ink, fill: white)
      content(((a.at(0) + b.at(0)) / 2, (a.at(1) + b.at(1)) / 2), align(center,
        text(fs, name) + linebreak() + text(ffs, raw(file))))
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
    content((89.5, -58.5), align(center, text(fs)[Raft: election, replication, commit] +
      linebreak() + text(ffs)[ticker, peer, applier and flusher threads #h(1mm) #raw("raft")]))
    module((55, -71), (98, -83), [State machine: store, dedup], "state_machine, store")
    module((102, -71), (124, -83), [Raft log], "raft_log")
    rect((102, -88), (124, -96), stroke: (paint: accent, thickness: thin, dash: "dashed"),
      fill: white)
    content((113, -92), text(ffs)[local disk])

    arrow((76.5, -31), (76.5, -36))
    arrow((98, -23), (102, -23))
    arrow((76.5, -46), (76.5, -51))
    label((78.5, -48.5), "west", [replicate, read barrier])
    arrow((76.5, -66), (76.5, -71))
    label((78.5, -68.5), "west", [apply])
    arrow((113, -66), (113, -71))
    arrow((113, -83), (113, -88))

    // The followers.
    for y in (-38, -66) {
      rect((134, y), (160, y - 14), stroke: thin + accent, fill: white)
      content((147, y - 7), align(center, text(fs)[Follower] + linebreak() +
        text(ffs)[same modules]))
      arrow((124, -58.5), (134, y - 7))
    }
    label((147, -59), "center", [Raft RPCs])

    // A chat server with the client library, and the fault tool.
    label((0, -9), "base-west", [Chat server], size: fs)
    rect((0, -11), (33, -47), stroke: thin + server-ink, fill: server-fill)
    rect((3, -14), (30, -44), stroke: thin + accent, fill: white)
    content((16.5, -29), align(center, text(fs)[Client library] + linebreak() +
      text(ffs, raw("src/client/")) + v(1.5mm) +
      text(ffs)[key hash \ leader cache \ retries \ sequence numbers]))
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

== Code structure

#figure(
  table(
    columns: (auto, 1fr),
    align: (left, left),
    rule,
    table.header[Part][Files and role],
    midrule,
    [Protocol], [`src/protocol/`: sockets with timeouts (`socket`, `listener`, `connector`),
      framing and the client codec (`messages`), the Raft and fault-control codecs
      (`raft_messages`, `fault_messages`), big-endian encoding (`wire.h`), the config parser
      (`config`) and the key hash (`shard.h`)],
    [Client library], [`src/client/`: routing, leader cache, retries and sequence numbers
      (`client`), the chat message record (`record`) and the workload log format (`op_log`)],
    [Server], [`src/server/`: the process (`main.cpp`), connections and dispatch (`server`), the
      request rules (`handler`), Raft (`raft`), the persistent log (`raft_log`), the state
      machine and store (`state_machine`, `store`) and fault injection (`fault_injector`)],
    [Tools], [`src/tools/`: the chat CLI (`chat`), the workload client (`workload`) and the
      fault tool (`fault`)],
    [Scripts], [`scripts/`: `cluster.sh` (start, stop, crash and restart servers over ssh),
      `experiment.py` (the experiment driver), `analyze.py` (the history checker and the
      analysis) and `report.py` (the text summary and the PDF report)],
    [Experiments], [`run-experiments.sh` (one command to rerun the experiments),
      `experiments/hosts.conf` (the machines), and per experiment `data/`, `summary.txt` and
      `report.pdf` (our results)],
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
- A reply carries the request's client id and sequence number, so the client skips a late
  reply to an earlier request on the same connection.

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
- *Flags.* `--batch` turns on batching. `--no-dedup`, `--unsafe-reads` and `--reply-loss` are
  only for the control runs of Experiments 3 and 4.

== Raft

The implementation follows Figure 2 of the Raft paper @raft. @fig-paths shows how an `Append`
and a `Get` move through the threads of a leader.

#figure(
  cetz.canvas(length: 1cm, {
    import cetz.draw: *
    let fs = 8.5pt
    let ffs = 7pt
    let xs = (1.4, 5.6, 10.4, 15.0)
    let heads = (([Client], "src/client/"), ([Connection thread], "server, handler"),
      ([Leader Raft], "raft, raft_log"), ([Followers (#sym.times;2)], "raft, raft_log"))
    let bottom = -11.3
    for i in range(4) {
      rect((xs.at(i) - 1.35, 0.9), (xs.at(i) + 1.35, 0), stroke: 0.5pt + accent, fill: white)
      content((xs.at(i), 0.45), align(center, text(fs, heads.at(i).at(0)) + linebreak() +
        text(ffs, raw(heads.at(i).at(1)))))
      line((xs.at(i), 0), (xs.at(i), bottom), stroke: (paint: group-ink, thickness: 0.5pt,
        dash: "dashed"))
    }
    let msg(y, a, b, body, dash: none) = {
      line((xs.at(a), y), (xs.at(b), y), mark: (end: ">", fill: accent, scale: 0.7),
        stroke: (paint: accent, thickness: 0.75pt, dash: dash))
      content(((xs.at(a) + xs.at(b)) / 2, y + 0.22), text(ffs, body))
    }
    let note(y, i, body) = content((xs.at(i), y), box(fill: group-fill, stroke: 0.5pt + group-ink,
      inset: (x: 3pt, y: 2.5pt), text(ffs, body)))
    let section(y, body) = content((-0.2, y), anchor: "west", text(fs, weight: "bold", body))

    section(-0.55, [Write])
    msg(-1.0, 0, 1, [`Append(k, v)`, client id, seq])
    msg(-1.6, 1, 2, [rules pass, not applied: `replicate`])
    note(-2.2, 2, [append to `raft.log`, `fsync` (`--batch`: the flusher)])
    msg(-2.8, 2, 3, [peer thread: `AppendEntries`])
    note(-3.4, 3, [append, `fsync`])
    msg(-4.0, 3, 2, [success, match index], dash: "dashed")
    note(-4.6, 2, [a majority stores it: commit; the applier applies it])
    msg(-5.2, 2, 1, [applied, same term], dash: "dashed")
    msg(-5.8, 1, 0, [`OK`], dash: "dashed")

    section(-6.35, [Read])
    msg(-6.8, 0, 1, [`Get(k)`])
    msg(-7.4, 1, 2, [rules pass: read barrier])
    note(-8.0, 2, [own-term entry committed; readIndex #sym.arrow.l commitIndex; new round])
    msg(-8.6, 2, 3, [peer thread: `AppendEntries` (round)])
    msg(-9.2, 3, 2, [any reply in this term], dash: "dashed")
    note(-9.8, 2, [a majority acked the round; applied #sym.gt.eq readIndex])
    msg(-10.4, 2, 1, [ok], dash: "dashed")
    msg(-11.0, 1, 0, [`OK`, the history from the store], dash: "dashed")
  }),
  caption: [Write and read paths through the threads of a leader. Solid arrows are requests or
    calls; dashed arrows are replies or wake-ups.],
  placement: auto,
) <fig-paths>

- *Election.* Randomized 250--500~ms timeouts and 50~ms heartbeats. A vote needs a log at least
  as up-to-date as the voter's (Section 5.4.1). A leader that steps down resets its election
  timer, so a deposed leader does not disrupt the new one at once.
- *Replication.* The leader appends a client's `Append` to its log (with `fsync`) and wakes the
  peer threads. Each peer thread sends the entries its follower lacks. A follower stores new entries (with `fsync`) before it replies. On a mismatch,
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
- *Analysis* (`scripts/analyze.py exp1`--`exp6`). It writes one row per run (`runs.csv`) and
  one row per variant (`summary.csv`: median, minimum and maximum over the runs, and whether the
  variant passed the experiment's rule, with the problems if not).
- *Reports* (`scripts/report.py`). It turns the CSV files of an experiment into a text summary
  (`summary.txt`) and a PDF with tables and graphs (`report.pdf`).
- *One command* (`run-experiments.sh`). It checks the machines in `experiments/hosts.conf`,
  builds, writes the cluster files, and for each experiment runs the driver, the analysis and
  the report. Quick mode runs each variant once; `--full` repeats our 5 runs.

= Assumptions and justifications <sec-assumptions>

== Assumptions

- *Failures are crash-recover, not Byzantine.* Any number of servers can crash at once. A group
  serves only while a majority is up: Backchannel prefers consistency to availability.
- *The network can lose, delay, duplicate and reorder messages, and can partition.* Raft
  tolerates all of these. The fault injector produces partitions and lost replies.
- *Each server's disk is local and survives a process crash.* The NFS home folder is shared and
  slow to `fsync`, so no Raft data goes there. A server id always restarts on the same machine.
- *The configuration is fixed at startup.* One cluster file gives every process the same server
  list. Membership changes and resharding are out of scope.
- *A client has at most one request outstanding, and a retry keeps its sequence number.* A
  restarted client takes a new random id, so it counts as a new client.
- *Clocks are not trusted.* Reads use a heartbeat round, not leases. The experiments compare only
  times from one machine's clock.

== Design choices

- *Threads and one mutex, not an event loop.* With one lock there is no lock order, so Raft and
  the store cannot deadlock. An event loop would be faster but needs much more code.
- *The log first, the store last.* Only committed entries reach the store, in log order. An
  uncommitted entry can still be removed by a new leader, and the store has no undo.
- *Fail-stop on a disk error.* After a failed write or `fsync`, the disk state is unknown, so the
  server exits instead of risking a broken promise.
- *A dedup table of one number per client.* Because a client has one request outstanding, the
  last applied sequence number finds every duplicate. The reply need not be kept, because an
  applied `Append` always replies `OK`.
- *Timeouts in order.* The election timeout is 250--500~ms, not the paper's 150--300~ms, to stay
  well above the 100~ms peer timeout and the `fsync` time. The commit wait (900~ms) stays under
  the client's 1~s attempt timeout, so the server never answers a client that has gone.
- *A 500~ms wait before a client returns to a failed server.* Without it, a stale hint made one
  client open 45,300 connections in 1.9~s. The cost: a new leader is found up to 500~ms later.
- *The whole history in one reply.* A `Get` is one key and one reply, and the server never parses
  records. The largest history in our runs, 1,720 messages (about 150~KB), is far under the
  4~MiB frame; pagination is future work. Read latency grows with the history.
- *One `fsync` per entry by default.* This is the slow, simple baseline. Batching (#link(<sec-exp6>)[Experiment 6])
  measures what grouping the writes buys.

= Achievements and underachievement <sec-achieve>

All six experiments ran on the Khoury cluster, 5 runs each. Every run that is not a control has
0 checker violations and ends with identical replicas, and both controls show their effect in
every run. @tab-achieve sums up each goal; @sec-eval has the details. One command,
`run-experiments.sh`, reruns all of it; its quick mode reproduced every result in about 30
minutes.

#figure(
  table(
    columns: (auto, 1fr, auto),
    align: (left, left, left),
    rule,
    table.header[Goal][Result][Met],
    midrule,
    [Replication and failover], [Writes stop for 0.55~s after a leader crash and 0.95~s after a
      leader partition, under the 2~s limit; no message lost], [Yes],
    [Crash recovery], [A restarted follower always catches up; no acknowledged message lost
      after the whole group crashed], [Yes],
    [Exactly-once writes], [0 duplicates with dedup; about 168 extra copies per run without it],
      [Yes],
    [Linearizable operations], [0 violations over about 6,800 checked reads per run; about 325
      stale reads per run without the heartbeat round], [Yes],
    [Sharding], [3 groups reach 2.32#sym.times the throughput of one; the target was
      2.5#sym.times], [Partly],
    [Batching (stretch)], [3.77#sym.times the throughput at 32 clients, still 0 violations],
      [Yes],
    rule,
  ),
  caption: [Goals and results.],
) <tab-achieve>

*Sharding fell short.* Throughput grows with the groups, but not enough. We found two causes,
and a third we could not explain (#link(<sec-exp5>)[Experiment 5]):

- The hash does not split the 3,000 keys evenly: the busiest group gets 34.2% of them, which
  caps 3 groups at 2.92#sym.times.
- The sweep doubles the clients, so the 3-group peak falls between 64 and 128 clients.
- When groups share the client machines, each does about 80% of what one group does alone. The
  groups and the client machines are not the limit; we did not find the cause.

*Known limitations.*

- Throughput falls after the peak: the leader wakes every waiting request thread after each
  applied entry. Waking only the thread whose entry is applied would fix this.
- Restart time grows with the log, because there are no snapshots (about 0.8~#sym.mu\s per
  entry).
- Without batching, a follower that is far behind catches up one entry per round trip.
- A `Get` returns the whole history, so its latency grows with the channel.

= Changes from the plan <sec-changes>

- *Batching, the stretch goal, was built and evaluated* (#link(<sec-exp6>)[Experiment 6]).
- *Load for Experiments 1--4.* The plan fixed only Experiment 4's load. All four use 10
  closed-loop clients at most 20 operations a second each, so their numbers compare.
- *Channel counts.* Experiments 1 and 3 use 10 channels, Experiment 2 uses 100 (so a `Get`
  stays near 85~KB with a log of 10#super[5] entries), Experiment 4 uses 3 (as planned), and
  Experiments 5 and 6 use 3,000.
- *Experiment 3.* The reply loss is a server flag for the whole run, not a runtime fault, so a
  restarted leader keeps losing replies, as a real network would.
- *Experiment 4.* 2 of the 10 clients only read. With only update-heavy clients, the control
  showed no stale reads (#link(<sec-exp4>)[Experiment 4]).
- *Experiment 5.* A first sweep with 300 channels and one client machine was limited by the
  client machine, not the cluster, for 2 and 3 groups. The final sweep uses 3,000 channels and
  at most 32 clients per client machine, on up to 4 client machines. The steps double (1 to 128
  clients), and we did not add steps between them.
- *Experiment 6.* Instead of a full sweep with batching off and on, we measure 3 load points: 1,
  8 and 32 clients.
- *Protocol.* A new status, `HISTORY_TOO_LARGE`, covers a history that does not fit in one
  frame. The dedup table keeps the last sequence number, not the reply.

= Evaluation <sec-eval>

// The subsections of this section have no numbers.
#show heading.where(level: 2): set heading(numbering: none)

== Setup

- *Machines.* Khoury Linux machines, one server on each, with its data on the local disk.
  Experiments 1--4 and 6 use one group (linux-071--073). Experiment 5 uses up to 9 server
  machines and 4 client machines.
- *Runs.* Each variant runs 5 times, from fresh data or from a backup of pre-filled data. We
  report the median, with the minimum and maximum.
- *One clock.* In Experiments 1--4, the clients and the driver run on one machine, so all times
  in a run come from one clock.
- *Metrics.* Throughput counts the operations completed from 2~s after the start. The
  unavailability window is the largest gap between two successful `Append`s that overlaps the
  fault (error about 10~ms). Restart time comes from the server's own log lines.
- *Correctness.* The checker checks the final read of every channel (Experiments 1--3) or every
  read (Experiment 4). Every run must end with identical `raft.log` files on all replicas.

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

- *Met.* With dedup, the checker found no message twice in any run, although about 139
  `Append`s per run were retried.
- *Control met.* Without dedup, almost every retried `Append` became a duplicate (139 messages,
  168 extra copies per run), in every run.
- The real load is about 20~ops/s, not 200: each lost reply costs its client the 1~s attempt
  timeout. For the same reason, p99 latency is 4.1--4.7~s.

#figure(
  image("figures/exp3-dedup.svg", width: 58%),
  caption: [Retries and duplicates per run, with dedup on and off (medians, with min and max).],
) <fig-exp3>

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
  client machines within 1%, so no machine is slow. We did not find the cause.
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

The `README.md` has every step. In short, log in to a Khoury Linux machine and go to the project
folder, which must be in your home folder: all Khoury machines share it.

+ *Set up* passwordless ssh between the Khoury machines (one time). The machines already have
  g++ 8.5, make and Python 3.6.
+ *Build* with `make`. It makes `build/bin/server`, `chat`, `workload` and `fault`.
+ *Run a cluster on one machine.* `clusters/local-6.txt` has 2 groups of 3 servers. Kill and
  restart a server while a `loop` runs to see failover. Always stop the servers at the end.
  ```
  scripts/cluster.sh start clusters/local-6.txt
  S=$(scripts/cluster.sh args clusters/local-6.txt)
  build/bin/chat $S post general alice "hello"
  build/bin/chat $S load general
  build/bin/chat $S loop general alice 100       # one post every 200 ms
  scripts/cluster.sh kill clusters/local-6.txt 0
  scripts/cluster.sh restart clusters/local-6.txt 0
  scripts/cluster.sh stop clusters/local-6.txt
  ```
+ *Rerun the experiments.* `experiments/hosts.conf` names 9 server machines and 3 client
  machines. Run the script on a machine that is not in that file.
  ```
  ./run-experiments.sh all              # quick mode: each variant once, about 30 min
  ./run-experiments.sh exp1 exp3        # some experiments
  ./run-experiments.sh --full all       # 5 runs of each, as in this report, about 3 h
  ```
  The script checks the machines, builds, runs each experiment, checks its history and writes
  the results to `reruns/`: `summary.txt` (text) and `report.pdf` (graphs) for each experiment,
  and one line per experiment in `reruns/summary.txt`. Our own results are in `experiments/`.

#heading(numbering: none)[References]

#bibliography("refs.bib", title: none, style: "ieee")
