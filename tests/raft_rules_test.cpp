// Raft RPC rules on one replica, without threads or network.
#include "server/raft.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <unistd.h>
using namespace backchannel;
using namespace backchannel::server;
using raft::AppendEntries;
using raft::Entry;
using raft::RequestVote;

static Config one_group() {
    std::vector<std::string> args;
    for (int i = 0; i < 3; ++i) {
        args.push_back("--server");
        args.push_back(std::to_string(i) + ":0:127.0.0.1:" + std::to_string(17190 + i));
    }
    ConfigResult r = parse_config(args);
    assert(r.error.empty());
    return r.config;
}

static Entry entry(std::uint64_t term, std::uint64_t seq) {
    return {term, Entry::Kind::append, 99, seq, "k", "v" + std::to_string(seq)};
}

static std::unique_ptr<Raft> open_raft(const Config &config, const std::string &dir,
                                       std::mutex &mutex) {
    auto log = RaftLog::open(dir);
    assert(log);
    static FaultInjector faults;
    return std::make_unique<Raft>(config, 0, std::move(*log), mutex, RaftOptions{}, faults,
                                  [](const Entry &) {});
}

int main() {
    Config config = one_group();
    char root_template[] = "/tmp/raft_rules_test.XXXXXX";
    assert(::mkdtemp(root_template));
    std::string root = root_template;
    std::mutex mutex;  // never contended: no threads are started

    // 1. Votes: one per term, first come first served; a new term clears the vote.
    {
        std::string dir = root + "/votes";
        {
            auto raft = open_raft(config, dir, mutex);
            assert(raft->term() == 0 && !raft->voted_for() && !raft->leadership().is_leader);
            assert(!raft->leadership().hint);

            auto v = raft->on_request_vote({1, 1, 0, 0});
            assert(v.granted && v.term == 1 && raft->term() == 1 && raft->voted_for() == 1u);
            assert(raft->on_request_vote({1, 1, 0, 0}).granted);   // same candidate again
            assert(!raft->on_request_vote({1, 2, 0, 0}).granted);  // already voted in term 1

            v = raft->on_request_vote({2, 2, 0, 0});
            assert(v.granted && raft->term() == 2 && raft->voted_for() == 2u);
            v = raft->on_request_vote({1, 1, 5, 5});  // stale term
            assert(!v.granted && v.term == 2 && raft->voted_for() == 2u);
        }
        // The term and the vote are on disk.
        auto raft = open_raft(config, dir, mutex);
        assert(raft->term() == 2 && raft->voted_for() == 2u);
        assert(!raft->on_request_vote({2, 1, 0, 0}).granted);
    }

    // 2. No vote for a candidate with an out-of-date log.
    {
        auto raft = open_raft(config, root + "/uptodate", mutex);
        auto a = raft->on_append_entries({2, 1, 0, 0, 0, {entry(1, 1), entry(2, 2)}});
        assert(a.success && a.match_index == 2 && raft->log().last_index() == 2);

        auto v = raft->on_request_vote({3, 2, 5, 1});  // lower last term, longer log
        assert(!v.granted && raft->term() == 3 && !raft->voted_for());
        v = raft->on_request_vote({3, 2, 1, 2});       // same last term, shorter log
        assert(!v.granted && !raft->voted_for());
        v = raft->on_request_vote({3, 1, 2, 2});       // same last term, same length
        assert(v.granted && raft->voted_for() == 1u);
        v = raft->on_request_vote({4, 2, 1, 3});       // higher last term, shorter log
        assert(v.granted && raft->voted_for() == 2u);
    }

    // 3. AppendEntries: stale term, consistency check, conflict hints.
    {
        auto raft = open_raft(config, root + "/append", mutex);
        assert(raft->on_append_entries({3, 1, 0, 0, 0, {entry(1, 1), entry(1, 2), entry(3, 3)}})
                   .success);
        assert(raft->leadership().hint == 1u && !raft->leadership().is_leader);

        auto a = raft->on_append_entries({2, 2, 0, 0, 0, {}});  // stale leader
        assert(!a.success && a.term == 3 && raft->leadership().hint == 1u);

        a = raft->on_append_entries({3, 1, 7, 3, 0, {}});       // log too short
        assert(!a.success && a.conflict_index == 4 && a.conflict_term == 0);

        a = raft->on_append_entries({3, 1, 2, 2, 0, {}});       // term 1 at index 2, not 2
        assert(!a.success && a.conflict_term == 1 && a.conflict_index == 1);

        a = raft->on_append_entries({3, 1, 3, 3, 0, {}});       // heartbeat that matches
        assert(a.success && a.match_index == 3);
    }

    // 4. A conflict cuts the log; a matching or late entry does not.
    {
        auto raft = open_raft(config, root + "/conflict", mutex);
        assert(raft->on_append_entries({2, 1, 0, 0, 0, {entry(1, 1), entry(2, 2), entry(2, 3)}})
                   .success);

        auto a = raft->on_append_entries({4, 2, 1, 1, 0, {entry(4, 9)}});  // conflict at 2
        assert(a.success && a.match_index == 2);
        assert(raft->log().last_index() == 2 && raft->log().at(2).seq_no == 9);

        assert(raft->on_append_entries({4, 2, 2, 4, 0, {entry(4, 10)}}).success);
        a = raft->on_append_entries({4, 2, 1, 1, 0, {entry(4, 9)}});      // late duplicate
        assert(a.success && a.match_index == 2 && raft->log().last_index() == 3);
    }

    // 5. commitIndex = min(leaderCommit, last new entry), and never decreases.
    {
        auto raft = open_raft(config, root + "/commit", mutex);
        auto a = raft->on_append_entries({1, 1, 0, 0, 10, {entry(1, 1), entry(1, 2)}});
        assert(a.success && raft->commit_index() == 2);
        assert(raft->on_append_entries({1, 1, 2, 1, 1, {}}).success);
        assert(raft->commit_index() == 2);
        assert(raft->on_append_entries({1, 1, 1, 1, 9, {}}).success);  // last new entry is 1
        assert(raft->commit_index() == 2);
        assert(raft->on_append_entries({1, 1, 2, 1, 9, {entry(1, 3)}}).success);
        assert(raft->commit_index() == 3);
    }

    // 6. A candidate votes for itself, saves it, and yields to a leader of its term.
    {
        std::string dir = root + "/candidate";
        {
            auto raft = open_raft(config, dir, mutex);
            raft->start_election();
            assert(raft->term() == 1 && raft->voted_for() == 0u);
            assert(!raft->leadership().is_leader && !raft->leadership().hint);
            assert(!raft->on_request_vote({1, 2, 0, 0}).granted);  // voted for itself

            raft->start_election();  // a split vote: the next election, a new term
            assert(raft->term() == 2 && raft->voted_for() == 0u);

            auto a = raft->on_append_entries({2, 1, 0, 0, 0, {}});
            assert(a.success && raft->term() == 2 && raft->leadership().hint == 1u);
        }
        auto raft = open_raft(config, dir, mutex);
        assert(raft->term() == 2 && raft->voted_for() == 0u);
    }

    // 7. A higher term in any request makes the server a follower with no vote.
    {
        auto raft = open_raft(config, root + "/higher", mutex);
        raft->start_election();
        assert(raft->term() == 1);
        auto a = raft->on_append_entries({5, 2, 0, 0, 0, {}});
        assert(a.success && a.term == 5 && raft->term() == 5 && !raft->voted_for());
        assert(raft->leadership().hint == 2u);
    }

    // 8. Only servers of this group, other than this one, are peers.
    {
        auto raft = open_raft(config, root + "/peers", mutex);
        assert(!raft->is_peer(0) && raft->is_peer(1) && raft->is_peer(2) && !raft->is_peer(3));
    }

    std::string cleanup = "rm -rf '" + root + "'";
    assert(std::system(cleanup.c_str()) == 0);
    std::puts("all raft rules tests passed");
}
