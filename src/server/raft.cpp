#include "raft.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <thread>
#include <utility>

#include "../protocol/messages.h"
#include "wall_clock.h"

namespace backchannel::server {

using raft::AppendEntries;
using raft::AppendReply;
using raft::Entry;
using raft::RequestVote;
using raft::VoteReply;

namespace {

unsigned long long ull(std::uint64_t value) {
    return static_cast<unsigned long long>(value);
}

} // namespace

Raft::Raft(const Config &config, std::uint32_t me, RaftLog log, std::mutex &mutex,
           RaftOptions options, FaultInjector &faults, Apply apply)
    : config_(config), me_(me), group_(config.servers[me].group),
      majority_(config.groups[group_].size() / 2 + 1), log_(std::move(log)), mutex_(mutex),
      options_(options), faults_(faults), apply_(std::move(apply)),
      rng_(std::random_device{}() ^ me) {
    for (std::uint32_t id : config_.groups[group_]) {
        if (id != me_) {
            Peer peer;
            peer.info = config_.servers[id];
            peers_.push_back(std::move(peer));
        }
    }
    reset_election_timer();
    last_noted_ = {term(), role_, leader_};
    std::fprintf(stderr,
                 "%.3f server %u: started, term %llu, log %llu entries, batch %s, reads %s\n",
                 wall_seconds(), me_, ull(term()), ull(log_.last_index()),
                 options_.batch ? "on" : "off", options_.unsafe_reads ? "unsafe" : "safe");
}

void Raft::start() {
    std::thread(&Raft::ticker_loop, this).detach();
    std::thread(&Raft::applier_loop, this).detach();
    if (options_.batch) {
        std::thread(&Raft::flusher_loop, this).detach();
    }
    for (Peer &peer : peers_) {
        std::thread(&Raft::peer_loop, this, std::ref(peer)).detach();
    }
}

VoteReply Raft::on_request_vote(const RequestVote &request) {
    if (request.term > term()) {
        step_down(request.term);
    }
    VoteReply reply{term(), false};
    if (request.term < term()) {
        return reply;
    }
    std::uint64_t last = log_.last_index();
    std::uint64_t last_term = log_.term_at(last);
    bool up_to_date = request.last_log_term > last_term ||
                      (request.last_log_term == last_term && request.last_log_index >= last);
    if (up_to_date && (!voted_for() || *voted_for() == request.candidate_id)) {
        if (voted_for() != request.candidate_id) {
            save_state(term(), request.candidate_id);
        }
        reset_election_timer();
        reply.granted = true;
    }
    return reply;
}

AppendReply Raft::on_append_entries(const AppendEntries &request) {
    if (request.term > term()) {
        step_down(request.term);
    }
    AppendReply reply{term(), false, 0, 0, 0};
    if (request.term < term()) {
        return reply;
    }
    become_follower(request.leader_id);
    reset_election_timer();

    std::uint64_t prev = request.prev_log_index;
    if (prev > log_.last_index()) {
        reply.conflict_index = log_.last_index() + 1;
        return reply;
    }
    if (log_.term_at(prev) != request.prev_log_term) {
        std::uint64_t conflict = log_.term_at(prev);
        std::uint64_t first = prev;
        while (first > 1 && log_.term_at(first - 1) == conflict) {
            --first;
        }
        reply.conflict_term = conflict;
        reply.conflict_index = first;
        return reply;
    }

    // Cut the log only at a real conflict, never for a late or duplicate request.
    std::size_t i = 0;
    for (; i < request.entries.size(); ++i) {
        std::uint64_t index = prev + 1 + i;
        if (index > log_.last_index()) {
            break;
        }
        if (log_.term_at(index) != request.entries[i].term) {
            if (index <= commit_index_) {
                fatal("leader conflicts with a committed entry");
            }
            if (!log_.truncate_from(index)) {
                fatal("cannot truncate the log");
            }
            break;
        }
    }
    if (i < request.entries.size()) {
        std::vector<Entry> fresh(request.entries.begin() + static_cast<std::ptrdiff_t>(i),
                                 request.entries.end());
        if (!log_.append(fresh)) {
            fatal("cannot append to the log");
        }
    }

    std::uint64_t last_new = prev + request.entries.size();
    std::uint64_t commit = std::min(request.leader_commit, last_new);
    if (commit > commit_index_) {
        commit_index_ = commit;
        commit_cv_.notify_all();
    }
    // A new leader sends leaderCommit 0 until its first entry commits, because the
    // commit index is not saved on disk. 0 is not a real target.
    if (!catch_up_target_ && request.leader_commit > 0) {
        catch_up_target_ = request.leader_commit;
        note_caught_up();
    }
    reply.success = true;
    reply.match_index = last_new;
    return reply;
}

Leadership Raft::leadership() const {
    return {role_ == Role::leader, leader_};
}

bool Raft::is_peer(std::uint32_t id) const {
    return id != me_ && id < config_.servers.size() && config_.servers[id].group == group_;
}

Raft::Outcome Raft::replicate(Entry entry, std::unique_lock<std::mutex> &lock) {
    if (role_ != Role::leader) {
        return Outcome::not_leader;
    }
    std::uint64_t sent_term = term();
    entry.term = sent_term;
    std::uint64_t index = propose(std::move(entry));
    auto still_waiting = [&] {
        return last_applied_ < index && term() == sent_term && role_ == Role::leader;
    };
    Clock::time_point deadline = Clock::now() + kCommitWait;
    while (still_waiting() && clients_cv_.wait_until(lock, deadline) != std::cv_status::timeout) {
    }
    if (last_applied_ >= index) {
        // Another leader may have replaced the entry before it committed.
        return log_.term_at(index) == sent_term ? Outcome::ok : Outcome::not_leader;
    }
    return still_waiting() ? Outcome::timed_out : Outcome::not_leader;
}

Raft::Outcome Raft::read_barrier(std::unique_lock<std::mutex> &lock) {
    if (role_ != Role::leader) {
        return Outcome::not_leader;
    }
    std::uint64_t read_term = term();
    Clock::time_point deadline = Clock::now() + kCommitWait;
    auto leading = [&] { return role_ == Role::leader && term() == read_term; };

    // Until an entry of its own term commits, a new leader does not know which
    // entries are committed. Its noop is that entry.
    auto knows_commit = [&] { return !leading() || log_.term_at(commit_index_) == read_term; };
    if (!clients_cv_.wait_until(lock, deadline, knows_commit)) {
        return Outcome::timed_out;
    }
    if (!leading()) {
        return Outcome::not_leader;
    }

    std::uint64_t read_index = commit_index_;

    // A deposed leader cannot get a majority to answer in its term. Every
    // AppendEntries sent from now on carries this round.
    if (!options_.unsafe_reads) {
        std::uint64_t round = ++round_;
        peers_cv_.notify_all();
        auto confirmed = [&] { return !leading() || acked(round) >= majority_; };
        if (!clients_cv_.wait_until(lock, deadline, confirmed)) {
            return Outcome::timed_out;
        }
        if (!leading()) {
            return Outcome::not_leader;
        }
    }

    auto applied = [&] { return !leading() || last_applied_ >= read_index; };
    if (!clients_cv_.wait_until(lock, deadline, applied)) {
        return Outcome::timed_out;
    }
    return leading() ? Outcome::ok : Outcome::not_leader;
}

std::uint64_t Raft::propose(Entry entry) {
    if (options_.batch) {
        pending_.push_back(std::move(entry));
        flush_cv_.notify_one();
        return log_.last_index() + pending_.size();
    }
    if (!log_.append({std::move(entry)})) {
        fatal("cannot append to the log");
    }
    peers_cv_.notify_all();
    return log_.last_index();
}

void Raft::start_election() {
    save_state(term() + 1, me_);
    role_ = Role::candidate;
    leader_.reset();
    votes_ = 1;
    reset_election_timer();
    Clock::time_point now = Clock::now();
    for (Peer &peer : peers_) {
        peer.vote_pending = true;
        peer.retry_at = now;
    }
    note_state();
    if (votes_ >= majority_) {
        become_leader();
    }
    peers_cv_.notify_all();
}

void Raft::ticker_loop() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (true) {
        lock.unlock();
        std::this_thread::sleep_for(kTick);
        lock.lock();
        if (role_ != Role::leader && Clock::now() >= election_deadline_) {
            start_election();
        }
    }
}

void Raft::applier_loop() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (true) {
        commit_cv_.wait(lock, [&] { return last_applied_ < commit_index_; });
        while (last_applied_ < commit_index_) {
            ++last_applied_;
            apply_(log_.at(last_applied_));
        }
        note_caught_up();
        clients_cv_.notify_all();
    }
}

// The fsync runs under the lock. Client entries that arrive meanwhile wait for
// the lock, then join pending_ together, so the next fsync covers all of them.
void Raft::flusher_loop() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (true) {
        flush_cv_.wait(lock, [&] { return !pending_.empty(); });
        std::vector<Entry> batch;
        batch.swap(pending_);
        if (role_ != Role::leader) {
            continue;  // step_down already woke the waiting clients
        }
        if (!log_.append(batch)) {
            fatal("cannot append to the log");
        }
        peers_cv_.notify_all();
    }
}

void Raft::peer_loop(Peer &peer) {
    Connector connector(kPeerTimeoutMs);
    std::optional<Socket> connection;  // used only by this thread
    std::unique_lock<std::mutex> lock(mutex_);
    while (true) {
        Clock::time_point now = Clock::now();
        std::uint64_t sent_term = term();
        std::uint64_t sent_round = round_;
        bool is_vote = false;
        std::string request;
        if (role_ == Role::candidate && peer.vote_pending && now >= peer.retry_at) {
            std::uint64_t last = log_.last_index();
            request = raft::marshal_request_vote({term(), me_, last, log_.term_at(last)});
            is_vote = true;
        } else if (role_ == Role::leader && now >= peer.retry_at &&
                   (peer.next_index <= log_.last_index() || now >= peer.next_heartbeat ||
                    peer.sent_round < round_)) {
            std::uint64_t prev = peer.next_index - 1;
            std::vector<Entry> entries;
            if (peer.next_index <= log_.last_index()) {
                entries = log_.entries_from(peer.next_index, options_.batch ? kBatchBytes : 0);
            }
            request = raft::marshal_append_entries(
                {term(), me_, prev, log_.term_at(prev), commit_index_, std::move(entries)}
            );
            peer.next_heartbeat = now + kHeartbeat;
            peer.sent_round = round_;
        } else {
            Clock::time_point wake = now + std::chrono::seconds(1);
            if (role_ == Role::leader) {
                bool urgent = peer.next_index <= log_.last_index() || peer.sent_round < round_;
                wake = urgent ? peer.retry_at : std::max(peer.next_heartbeat, peer.retry_at);
            } else if (role_ == Role::candidate && peer.vote_pending) {
                wake = peer.retry_at;
            }
            peers_cv_.wait_until(lock, wake);
            continue;
        }

        lock.unlock();
        std::optional<std::string> reply = call(connector, connection, peer.info, request);
        std::optional<VoteReply> vote;
        std::optional<AppendReply> append;
        if (reply && is_vote) {
            vote = raft::unmarshal_vote_reply(*reply);
        } else if (reply) {
            append = raft::unmarshal_append_reply(*reply);
        }
        if (!vote && !append) {
            connection.reset();
        }
        lock.lock();

        if (vote) {
            handle_vote_reply(peer, sent_term, *vote);
        } else if (append) {
            handle_append_reply(peer, sent_term, sent_round, *append);
        } else {
            peer.retry_at = Clock::now() + kRetryDelay;
        }
    }
}

std::optional<std::string> Raft::call(const Connector &connector,
                                      std::optional<Socket> &connection,
                                      const ServerInfo &peer,
                                      const std::string &request) {
    if (faults_.blocked(peer.id)) {
        connection.reset();  // a partition: as if the network dropped everything
        return std::nullopt;
    }
    if (!connection) {
        connection = connector.connect_to(peer.host, peer.port);
        if (!connection) {
            return std::nullopt;
        }
    }
    std::optional<std::string> reply;
    if (store::write_frame(*connection, request)) {
        reply = store::read_frame(*connection);
    }
    if (!reply) {
        connection.reset();  // a late reply must not be read as the next one
    }
    return reply;
}

void Raft::handle_vote_reply(Peer &peer, std::uint64_t sent_term, const VoteReply &reply) {
    if (reply.term > term()) {
        step_down(reply.term);
        return;
    }
    if (role_ != Role::candidate || term() != sent_term || !peer.vote_pending) {
        return;  // a reply from an older election
    }
    peer.vote_pending = false;
    if (reply.granted && ++votes_ >= majority_) {
        become_leader();
    }
}

void Raft::handle_append_reply(Peer &peer, std::uint64_t sent_term, std::uint64_t sent_round,
                               const AppendReply &reply) {
    if (reply.term > term()) {
        step_down(reply.term);
        return;
    }
    if (role_ != Role::leader || term() != sent_term) {
        return;
    }
    // Any reply in this term, even a failure, shows the peer still accepts this leader.
    if (sent_round > peer.acked_round) {
        peer.acked_round = sent_round;
        clients_cv_.notify_all();
    }
    if (reply.success) {
        peer.match_index = std::max(peer.match_index, reply.match_index);
        peer.next_index = peer.match_index + 1;
        advance_commit();
        return;
    }

    // Back up next_index with the follower's hint, but always move it back.
    std::uint64_t next = reply.conflict_index;
    if (reply.conflict_term != 0) {
        std::uint64_t i = log_.last_index();
        while (i > 0 && log_.term_at(i) > reply.conflict_term) {
            --i;
        }
        if (i > 0 && log_.term_at(i) == reply.conflict_term) {
            next = i + 1;
        }
    }
    if (next == 0 || next >= peer.next_index) {
        next = peer.next_index - 1;
    }
    peer.next_index = std::max(next, peer.match_index + 1);
}

std::size_t Raft::acked(std::uint64_t round) const {
    std::size_t count = 1;
    for (const Peer &peer : peers_) {
        if (peer.acked_round >= round) {
            ++count;
        }
    }
    return count;
}

// Commits by counting replicas only for entries of the current term. Earlier
// entries then commit with them.
void Raft::advance_commit() {
    for (std::uint64_t n = log_.last_index(); n > commit_index_ && log_.term_at(n) == term(); --n) {
        std::size_t replicas = 1;
        for (const Peer &peer : peers_) {
            if (peer.match_index >= n) {
                ++replicas;
            }
        }
        if (replicas >= majority_) {
            commit_index_ = n;
            commit_cv_.notify_all();
            return;
        }
    }
}

void Raft::step_down(std::uint64_t new_term) {
    save_state(new_term, std::nullopt);
    // A leader's timer is not running, so its deadline is long past: without a fresh
    // one, a deposed leader would start an election at once and disrupt the new leader.
    if (role_ == Role::leader) {
        reset_election_timer();
    }
    role_ = Role::follower;
    leader_.reset();
    votes_ = 0;
    pending_.clear();
    note_state();
    clients_cv_.notify_all();  // waiting clients must now reply not_leader
}

void Raft::become_follower(std::uint32_t leader) {
    if (role_ == Role::leader) {
        fatal("two leaders in one term");
    }
    role_ = Role::follower;
    leader_ = leader;
    votes_ = 0;
    note_state();
}

void Raft::become_leader() {
    role_ = Role::leader;
    leader_ = me_;
    Clock::time_point now = Clock::now();
    for (Peer &peer : peers_) {
        peer.vote_pending = false;
        peer.next_index = log_.last_index() + 1;
        peer.match_index = 0;
        peer.next_heartbeat = now;
        peer.retry_at = now;
    }
    note_state();
    // A noop lets this leader commit the entries of earlier terms at once.
    propose(Entry{term(), Entry::Kind::noop, 0, 0, "", ""});
    peers_cv_.notify_all();
}

void Raft::reset_election_timer() {
    std::uniform_int_distribution<int> ms(kElectionMinMs, kElectionMaxMs);
    election_deadline_ = Clock::now() + std::chrono::milliseconds(ms(rng_));
}

void Raft::save_state(std::uint64_t new_term, std::optional<std::uint32_t> vote) {
    if (!log_.save_state(new_term, vote)) {
        fatal("cannot save the term and vote");
    }
}

void Raft::note_state() {
    auto now = std::make_tuple(term(), role_, leader_);
    if (now == last_noted_) {
        return;
    }
    last_noted_ = now;
    if (role_ == Role::follower && leader_) {
        std::fprintf(stderr, "%.3f server %u: term %llu: follower, leader is server %u\n",
                     wall_seconds(), me_, ull(term()), *leader_);
    } else if (role_ == Role::follower) {
        std::fprintf(stderr, "%.3f server %u: term %llu: follower, leader unknown\n",
                     wall_seconds(), me_, ull(term()));
    } else {
        std::fprintf(stderr, "%.3f server %u: term %llu: %s\n", wall_seconds(), me_, ull(term()),
                     role_ == Role::leader ? "leader" : "candidate");
    }
}

// Logged once per start, when this server has applied everything that was committed when
// it first heard from a leader. Experiment 2 measures the restart time with it.
void Raft::note_caught_up() {
    if (caught_up_ || !catch_up_target_ || last_applied_ < *catch_up_target_) {
        return;
    }
    caught_up_ = true;
    std::fprintf(stderr, "%.3f server %u: caught up to index %llu\n", wall_seconds(), me_,
                 ull(*catch_up_target_));
}

void Raft::fatal(const char *what) const {
    std::fprintf(stderr, "%.3f server %u: fatal: %s\n", wall_seconds(), me_, what);
    std::fflush(stderr);
    std::_Exit(1);
}

} // namespace backchannel::server
