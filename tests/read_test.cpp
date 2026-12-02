// Linearizable reads with 3 real server processes.
#include "client/client.h"
#include "client/record.h"
#include "process_cluster.h"
#include <cstdio>
using namespace backchannel;
using namespace backchannel::client;
using test::Clock;
using test::ProcessCluster;

// One Get straight to a server. The history, or nullopt for any answer but ok.
static std::optional<std::vector<ChatMessage>> raw_get(const Config &config, int id) {
    store::Request request{5, 1, store::Request::Operation::get, "channel/room/msgs", ""};
    Connector connector(1000);
    std::optional<Socket> s = connector.connect_to("127.0.0.1", config.servers[id].port);
    if (!s || !store::write_frame(*s, store::marshal_request(request))) return std::nullopt;
    std::optional<std::string> frame = store::read_frame(*s);
    auto reply = frame ? store::unmarshal_response(*frame) : std::nullopt;
    if (!reply || reply->status != store::Response::Status::ok) return std::nullopt;
    auto messages = decode_history(reply->value);
    assert(messages);
    return messages;
}

// Sends one Append straight to a server and returns its status.
static store::Response::Status raw_append(const Config &config, int id, std::uint64_t seq,
                                          const std::string &text) {
    auto record = encode_record({"bob", text, 77, seq});
    assert(record);
    store::Request request{77, seq, store::Request::Operation::append, "channel/room/msgs",
                           record->message()};
    Connector connector(2000);
    std::optional<Socket> s = connector.connect_to("127.0.0.1", config.servers[id].port);
    assert(s && store::write_frame(*s, store::marshal_request(request)));
    std::optional<std::string> frame = store::read_frame(*s);
    auto reply = frame ? store::unmarshal_response(*frame) : std::nullopt;
    assert(reply);
    return reply->status;
}

static bool contains(const std::vector<ChatMessage> &messages, const std::string &text) {
    for (const ChatMessage &m : messages) {
        if (m.text == text) return true;
    }
    return false;
}

// Pauses the leader, lets the others elect a new one and write through it, then
// sends a Get to the old leader while it is paused and resumes it. Returns how
// many of the trials returned a history without the new write.
static int stale_reads(std::uint16_t base_port, std::vector<std::string> flags, int trials) {
    ProcessCluster cluster(base_port, std::move(flags));
    const Config &config = cluster.config();
    for (int id = 0; id < 3; ++id) cluster.launch(id);
    int stale = 0;
    for (int trial = 0; trial < trials; ++trial) {
        int old = cluster.wait_for_leader({0, 1, 2});
        assert(old != -1);
        cluster.pause(old);
        std::vector<int> rest;
        for (int id = 0; id < 3; ++id) {
            if (id != old) rest.push_back(id);
        }
        int fresh = cluster.wait_for_leader(rest);
        assert(fresh != -1);
        std::string text = "new " + std::to_string(trial);
        assert(raw_append(config, fresh, trial + 1, text) == store::Response::Status::ok);

        store::Request get{5, 1, store::Request::Operation::get, "channel/room/msgs", ""};
        Connector connector(2000);
        std::optional<Socket> s = connector.connect_to("127.0.0.1", config.servers[old].port);
        assert(s && store::write_frame(*s, store::marshal_request(get)));
        cluster.resume(old);
        std::optional<std::string> frame = store::read_frame(*s);
        auto reply = frame ? store::unmarshal_response(*frame) : std::nullopt;
        if (reply && reply->status == store::Response::Status::ok) {
            auto messages = decode_history(reply->value);
            assert(messages);
            stale += !contains(*messages, text);
        } else if (reply) {
            assert(reply->status == store::Response::Status::not_leader);
        }
    }
    return stale;
}

// Pauses both followers, so the leader still believes it leads but no majority can
// answer. True if a Get to it is answered ok anyway.
static bool isolated_leader_answers(std::uint16_t base_port, std::vector<std::string> flags) {
    ProcessCluster cluster(base_port, std::move(flags));
    for (int id = 0; id < 3; ++id) cluster.launch(id);
    int leader = cluster.wait_for_leader({0, 1, 2});
    assert(leader != -1);
    for (int id = 0; id < 3; ++id) {
        if (id != leader) cluster.pause(id);
    }
    store::Request get{5, 1, store::Request::Operation::get, "channel/room/msgs", ""};
    Connector connector(2000);
    std::optional<Socket> s = connector.connect_to("127.0.0.1", cluster.config().servers[leader].port);
    assert(s && store::write_frame(*s, store::marshal_request(get)));
    std::optional<std::string> frame = store::read_frame(*s);
    auto reply = frame ? store::unmarshal_response(*frame) : std::nullopt;
    for (int id = 0; id < 3; ++id) {
        if (id != leader) cluster.resume(id);
    }
    return reply && reply->status != store::Response::Status::not_leader;
}

// Kills the leader just after a write is acknowledged, 5 times. The followers may
// not have applied that write yet. The first Get that a new leader answers must
// still contain every acknowledged write.
static void first_reads_after_failover() {
    ProcessCluster cluster(17150);
    const Config &config = cluster.config();
    for (int id = 0; id < 3; ++id) cluster.launch(id);
    int leader = cluster.wait_for_leader({0, 1, 2});
    assert(leader != -1);
    Client writer(config);
    std::size_t acknowledged = 0;

    for (int round = 0; round < 5; ++round) {
        for (int i = 0; i < 20; ++i) {
            assert(writer.append("room", "alice", "m" + std::to_string(acknowledged)).outcome ==
                   AppendResult::Outcome::ok);
            ++acknowledged;
        }
        cluster.kill(leader);
        std::optional<std::vector<ChatMessage>> first;
        int answered = -1;
        Clock::time_point start = Clock::now();
        while (!first && Clock::now() - start < std::chrono::seconds(3)) {
            for (int id = 0; id < 3 && !first; ++id) {
                if (id == leader) continue;
                first = raw_get(config, id);
                answered = id;
            }
            // Each Get is a new connection; without a pause, closed connections in
            // TIME_WAIT use up the local ports and the servers cannot reach each other.
            if (!first) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        assert(first && first->size() == acknowledged);
        assert(first->back().text == "m" + std::to_string(acknowledged - 1));
        cluster.launch(leader);
        leader = answered;
    }
    std::printf("1. first read from a new leader, 5 failovers: all %zu writes: ok\n", acknowledged);
}

int main() {
    first_reads_after_failover();

    // 2. A deposed leader never serves a stale read. (A paused process keeps the
    //    messages sent to it, so it usually steps down first. A real partition drops
    //    them: case 3 covers that.)
    int stale = stale_reads(17155, {}, 5);
    assert(stale == 0);
    std::puts("2. Get to a deposed leader, 5 trials: no stale read: ok");

    // 3. A leader cut off from both followers cannot confirm it still leads, so it
    //    does not answer. With --unsafe-reads (the Experiment 4 control) it answers
    //    from its own store, which is how a deposed leader serves stale data.
    assert(!isolated_leader_answers(17155, {}));
    assert(isolated_leader_answers(17145, {"--unsafe-reads"}));
    std::puts("3. isolated leader: no answer; with --unsafe-reads it answers: ok");

    std::puts("all read tests passed");
}
