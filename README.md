# Backchannel

A sharded, Raft-replicated key-value store for chat. CS 6650 (Fall 2026) final project, Team 5: Rishiraj Dhar, Bhoomika Gupta.

Each chat channel is one key. A post appends a message to the channel's history, and a load reads the full history. Keys are split across shard groups by hash. Each group has 3 servers that replicate with Raft. There is no central master: a follower redirects a client to its leader.

## Guarantees

- **Replication and failover.** A group serves requests while a majority of its servers is up.
- **Crash recovery.** A restarted server replays its persisted log. No acknowledged write is lost, even if all 3 servers of a group crash at the same time.
- **Exactly-once writes.** A retried append takes effect one time only.
- **Linearizable operations.** A load always sees every post that was acknowledged before the load started.
- **Sharding.** Throughput increases with the number of groups.

The full design and the experiments are in the plan report, `plan-report.typ` (compile it with `typst compile plan-report.typ`).

## Layout

| Path | Content |
|---|---|
| `src/protocol/` | Sockets, wire format and framing, config parser, key → group hash |
| `src/client/` | Client library and the chat message record |
| `src/server/` | RPC layer, request handler, Raft, store, server binary |
| `src/tools/chat.cpp` | CLI client |
| `scripts/cluster.sh` | Starts, stops, kills and restarts the servers in a cluster file |
| `clusters/` | Cluster files for localhost and for the Khoury machines |
| `tests/` | Test suites |
| `docs/` | Design decisions and handover notes |

## Build and test

Requires C++17 (g++ 8.5 or later) on Linux or macOS.

```
make        # builds build/bin/server and build/bin/chat
make test   # runs all test suites
```

## Run

A cluster file lists one server on each line, as `id:group:host:port`. Every process gets the same list.

```
scripts/cluster.sh start clusters/local-6.txt
S=$(scripts/cluster.sh args clusters/local-6.txt)

build/bin/chat $S post general alice "hello"
build/bin/chat $S load general
build/bin/chat $S loop general alice 30     # one post every 200 ms

scripts/cluster.sh kill clusters/local-6.txt 0       # crash server 0 (kill -9)
scripts/cluster.sh restart clusters/local-6.txt 0    # restart it from its log
scripts/cluster.sh stop clusters/local-6.txt
```

Always run `cluster.sh stop` after a run. The servers continue to run after the shell exits.

To run on the Khoury cluster, set up passwordless ssh one time, then use a `clusters/khoury-*.txt` file:

```
ssh-keygen -t ed25519
cat ~/.ssh/id_ed25519.pub >> ~/.ssh/authorized_keys
chmod 600 ~/.ssh/authorized_keys
```

Each server keeps its Raft state in `/tmp/$USER/backchannel/server-<id>/` on the local disk, not on the NFS home directory.

## Protocol summary

- **Frame:** a big-endian u32 length, then the payload (at most 4 MiB). The first payload byte is the message type.
- **Operations:** `Append(key, value)` with a value of at most 256 bytes, and `Get(key)`.
- **Statuses:** `OK`, `NOT_FOUND`, `TOO_LARGE`, `NOT_LEADER` (with an optional leader hint), `WRONG_GROUP`, `HISTORY_TOO_LARGE`.
- **Routing:** FNV-1a-64 over the key bytes, folded (`h ^= h >> 32`), then `mod` the number of groups.
- **Retries:** each request has a random 64-bit client id and a seq number. A retry uses the same seq, so the server can remove duplicates. After 10 s, the client reports that the request may or may not have taken effect.

See `docs/decisions.md` for the full list of decisions.

## License

MIT. See `LICENSE`.
