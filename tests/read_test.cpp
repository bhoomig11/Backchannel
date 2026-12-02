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

int main() {
    ProcessCluster cluster(17150);
    const Config &config = cluster.config();
    for (int id = 0; id < 3; ++id) cluster.launch(id);
    int leader = cluster.wait_for_leader({0, 1, 2});
    assert(leader != -1);
    Client writer(config);
    std::size_t acknowledged = 0;

    // 1. Kill the leader just after a write is acknowledged. The followers may not
    //    have applied that write yet. The first Get that a new leader answers must
    //    still contain every acknowledged write.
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

    std::puts("all read tests passed");
}
