#ifndef BACKCHANNEL_RAFT_H
#define BACKCHANNEL_RAFT_H

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <tuple>
#include <vector>

#include "../protocol/config.h"
#include "../protocol/connector.h"
#include "../protocol/raft_messages.h"
#include "../protocol/socket.h"
#include "fault_injector.h"
#include "raft_log.h"

namespace backchannel::server {

struct Leadership {
    bool is_leader;
    std::optional<std::uint32_t> hint;  // the current term's leader, if known
};

struct RaftOptions {
    // Off: one entry per AppendEntries and one fsync per client entry.
    // On: up to 1 MB per AppendEntries, and waiting client entries share one fsync.
    bool batch = false;
    // Serve a Get without the heartbeat round. Only for the Experiment 4 control:
    // a deposed leader can then return stale data.
    bool unsafe_reads = false;
};

// One Raft replica. Except for start(), the caller must hold the mutex.
class Raft {
  public:
    using Apply = std::function<void(const raft::Entry &)>;
    enum class Outcome { ok, not_leader, timed_out };

    // apply runs under the mutex for each committed entry, in log order.
    Raft(const Config &config, std::uint32_t me, RaftLog log, std::mutex &mutex,
         RaftOptions options, FaultInjector &faults, Apply apply);

    // Launches the ticker, the applier, the flusher (batch only) and one thread per peer.
    // Call once.
    void start();

    // Adds the entry to the log and waits up to 900 ms for it to be applied.
    // Releases the lock while it waits.
    Outcome replicate(raft::Entry entry, std::unique_lock<std::mutex> &lock);

    // ok once a Get may read the store: this leader has committed an entry of its
    // term, a majority still accepts it as leader, and it has applied everything
    // committed when the read started. Waits up to 900 ms.
    Outcome read_barrier(std::unique_lock<std::mutex> &lock);

    raft::VoteReply on_request_vote(const raft::RequestVote &request);
    raft::AppendReply on_append_entries(const raft::AppendEntries &request);

    Leadership leadership() const;
    bool is_peer(std::uint32_t id) const;  // in this group, not this server

    // Called by the ticker; public for tests.
    void start_election();

    std::uint64_t term() const { return log_.term(); }
    std::optional<std::uint32_t> voted_for() const { return log_.voted_for(); }
    std::uint64_t commit_index() const { return commit_index_; }
    std::uint64_t last_applied() const { return last_applied_; }
    const RaftLog &log() const { return log_; }

  private:
    using Clock = std::chrono::steady_clock;
    enum class Role { follower, candidate, leader };

    struct Peer {
        ServerInfo info;
        bool vote_pending = false;  // candidate: no reply yet in this term
        Clock::time_point retry_at;
        Clock::time_point next_heartbeat;
        std::uint64_t next_index = 1;
        std::uint64_t match_index = 0;
        std::uint64_t sent_round = 0;   // round_ when the last AppendEntries was sent
        std::uint64_t acked_round = 0;  // highest sent_round answered in this term
    };

    static constexpr int kPeerTimeoutMs = 100;
    static constexpr std::chrono::milliseconds kHeartbeat{50};
    static constexpr std::chrono::milliseconds kRetryDelay{50};
    static constexpr std::chrono::milliseconds kTick{10};
    static constexpr int kElectionMinMs = 250;
    static constexpr int kElectionMaxMs = 500;
    static constexpr std::chrono::milliseconds kCommitWait{900};
    static constexpr std::size_t kBatchBytes = 1 << 20;

    const Config &config_;
    std::uint32_t me_;
    std::uint32_t group_;
    std::size_t majority_;
    RaftLog log_;
    std::mutex &mutex_;
    RaftOptions options_;
    FaultInjector &faults_;
    Apply apply_;
    std::condition_variable peers_cv_;    // new entries, or a role change
    std::condition_variable commit_cv_;   // commit_index_ advanced
    std::condition_variable clients_cv_;  // applied, read round acked, or term changed
    std::condition_variable flush_cv_;    // pending_ is not empty
    std::vector<Peer> peers_;  // never resized: peer threads hold references
    Role role_ = Role::follower;
    std::optional<std::uint32_t> leader_;  // the current term's leader, if known
    std::size_t votes_ = 0;
    std::uint64_t commit_index_ = 0;
    std::uint64_t last_applied_ = 0;
    std::uint64_t round_ = 0;  // read rounds requested; never reset, so old acks never count
    std::vector<raft::Entry> pending_;  // batch only: proposed, not yet in the log
    // leaderCommit of the first AppendEntries after the start that names a commit.
    std::optional<std::uint64_t> catch_up_target_;
    bool caught_up_ = false;
    Clock::time_point election_deadline_;
    std::mt19937 rng_;
    std::tuple<std::uint64_t, Role, std::optional<std::uint32_t>> last_noted_{0, Role::follower,
                                                                             std::nullopt};

    void ticker_loop();
    void applier_loop();
    void flusher_loop();
    void peer_loop(Peer &peer);
    // Sends one request and reads its reply. nullopt on failure, and the connection is closed.
    std::optional<std::string> call(const Connector &connector,
                                    std::optional<Socket> &connection,
                                    const ServerInfo &peer,
                                    const std::string &request);
    void handle_vote_reply(Peer &peer, std::uint64_t sent_term, const raft::VoteReply &reply);
    void handle_append_reply(Peer &peer, std::uint64_t sent_term, std::uint64_t sent_round,
                             const raft::AppendReply &reply);
    std::size_t acked(std::uint64_t round) const;  // this server and the peers that acked
    void advance_commit();
    std::uint64_t propose(raft::Entry entry);  // returns the entry's index

    void step_down(std::uint64_t term);  // adopts a higher term as a follower
    void become_follower(std::uint32_t leader);
    void become_leader();
    void reset_election_timer();
    void save_state(std::uint64_t term, std::optional<std::uint32_t> voted_for);
    void note_state();  // logs a role, term or leader change to stderr
    void note_caught_up();
    [[noreturn]] void fatal(const char *what) const;
};

} // namespace backchannel::server

#endif // BACKCHANNEL_RAFT_H
