// Exactly-once appends with 3 real server processes: retries with the same
// (client id, seq) are applied once, also after a restart of the whole group.
#include "client/client.h"
#include "process_cluster.h"
#include <cstdio>
using namespace backchannel;
using namespace backchannel::client;
using test::ProcessCluster;

static const std::uint64_t kClient = 0x4242424242424242ULL;

// Sends one Append with a fixed client id and seq straight to a server, as a retry would.
static store::Response::Status send(const Config &config, int id, std::uint64_t seq,
                                    const std::string &text) {
    auto record = encode_record({"mallory", text, kClient, seq});
    assert(record);
    store::Request request{kClient, seq, store::Request::Operation::append, "channel/room/msgs",
                           record->message()};
    Connector connector(2000);
    std::optional<Socket> s = connector.connect_to("127.0.0.1", config.servers[id].port);
    assert(s && store::write_frame(*s, store::marshal_request(request)));
    std::optional<std::string> frame = store::read_frame(*s);
    assert(frame);
    auto reply = store::unmarshal_response(*frame);
    assert(reply);
    return reply->status;
}

static int copies(const Config &config, const std::string &text) {
    Client client(config);
    GetResult g = client.get("room");
    assert(g.outcome == GetResult::Outcome::ok);
    int n = 0;
    for (const ChatMessage &m : g.messages) n += m.text == text;
    return n;
}

static int start(ProcessCluster &cluster) {
    for (int id = 0; id < 3; ++id) cluster.launch(id);
    int leader = cluster.wait_for_leader({0, 1, 2});
    assert(leader != -1);
    return leader;
}

int main() {
    using Status = store::Response::Status;
    {
        ProcessCluster cluster(17180);
        const Config &config = cluster.config();
        int leader = start(cluster);

        // 1. A retry of an applied append is answered ok and is not logged again.
        assert(send(config, leader, 1, "x") == Status::ok);
        std::size_t log_size = cluster.raft_log(leader).size();
        assert(send(config, leader, 1, "x") == Status::ok);
        assert(cluster.raft_log(leader).size() == log_size);
        assert(copies(config, "x") == 1);
        std::puts("1. retry after the apply: ok, nothing logged, one copy: ok");

        // 2. Two copies sent at the same time can both reach the log; one is applied.
        Status a, b;
        std::thread t1([&] { a = send(config, leader, 2, "y"); });
        std::thread t2([&] { b = send(config, leader, 2, "y"); });
        t1.join();
        t2.join();
        assert(a == Status::ok && b == Status::ok && copies(config, "y") == 1);
        std::puts("2. two copies at once: one copy: ok");

        // 3. A late copy of an older request is skipped.
        assert(send(config, leader, 1, "x") == Status::ok && copies(config, "x") == 1);
        std::puts("3. older seq after a newer one: one copy: ok");

        // 4. After the whole group restarts, the table is rebuilt from the log.
        for (int id = 0; id < 3; ++id) cluster.kill(id);
        leader = start(cluster);
        assert(send(config, leader, 2, "y") == Status::ok);
        assert(send(config, leader, 1, "x") == Status::ok);
        assert(copies(config, "x") == 1 && copies(config, "y") == 1);
        std::puts("4. whole-group restart: retries still applied once: ok");
    }
    {
        // 5. The Experiment 3 control: with --no-dedup, a retry is applied again.
        ProcessCluster cluster(17185, {"--no-dedup"});
        int leader = start(cluster);
        assert(send(cluster.config(), leader, 1, "x") == Status::ok);
        assert(send(cluster.config(), leader, 1, "x") == Status::ok);
        assert(copies(cluster.config(), "x") == 2);
        std::puts("5. --no-dedup: the retry is applied two times: ok");
    }
    std::puts("all dedup tests passed");
}
