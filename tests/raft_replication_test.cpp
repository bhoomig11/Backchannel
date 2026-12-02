// Replication, commit and repair with 3 real server processes, with batching off and on.
#include "client/client.h"
#include "process_cluster.h"
#include <cstdio>
using namespace backchannel;
using namespace backchannel::client;
using test::Clock;
using test::ProcessCluster;

static void post(Client &client, const std::string &channel, const std::string &text) {
    assert(client.append(channel, "alice", text).outcome == AppendResult::Outcome::ok);
}

static std::vector<std::string> texts(Client &client, const std::string &channel) {
    GetResult g = client.get(channel);
    assert(g.outcome == GetResult::Outcome::ok);
    std::vector<std::string> out;
    for (const ChatMessage &m : g.messages) out.push_back(m.text);
    return out;
}

static std::vector<int> others(int id) {
    std::vector<int> out;
    for (int i = 0; i < 3; ++i) {
        if (i != id) out.push_back(i);
    }
    return out;
}

// The index in the last "caught up to index N" line of a server's log, or 0 if no
// such line comes within 2 s after `lines` of them.
static unsigned long long caught_up(const ProcessCluster &cluster, int id, int lines) {
    const std::string marker = "caught up to index ";
    for (int tries = 0; tries < 200; ++tries) {
        std::string log = cluster.server_log(id);
        int found = 0;
        std::size_t last = std::string::npos;
        for (std::size_t at = log.find(marker); at != std::string::npos;
             at = log.find(marker, at + 1)) {
            ++found;
            last = at;
        }
        if (found > lines) {
            return std::stoull(log.substr(last + marker.size()));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return 0;
}

// One Append sent straight to a server; true if any reply came back within 2 s.
static bool raw_append_replied(const Config &config, int id, const std::string &text) {
    auto record = encode_record({"mallory", text, 42, 1});
    assert(record);
    store::Request request{42, 1, store::Request::Operation::append, "channel/room/msgs",
                           record->message()};
    Connector connector(2000);
    std::optional<Socket> s = connector.connect_to("127.0.0.1", config.servers[id].port);
    assert(s && store::write_frame(*s, store::marshal_request(request)));
    return store::read_frame(*s).has_value();
}

static void scenario(std::uint16_t base_port, bool batch) {
    const char *mode = batch ? "batch on" : "batch off";
    ProcessCluster cluster(base_port, batch ? std::vector<std::string>{"--batch"}
                                            : std::vector<std::string>{});
    for (int id = 0; id < 3; ++id) cluster.launch(id);
    int leader = cluster.wait_for_leader({0, 1, 2});
    assert(leader != -1);
    Client client(cluster.config());
    std::vector<std::string> expected;
    auto post_n = [&](int n) {
        for (int i = 0; i < n; ++i) {
            std::string text = "m" + std::to_string(expected.size());
            post(client, "room", text);
            expected.push_back(text);
        }
    };
    post_n(30);
    assert(texts(client, "room") == expected);

    // 1. A follower crash: writes go on without delay.
    std::vector<int> followers = others(leader);
    cluster.kill(followers[0]);
    double worst = 0;
    for (int i = 0; i < 10; ++i) {
        Clock::time_point start = Clock::now();
        post_n(1);
        worst = std::max(worst, std::chrono::duration<double>(Clock::now() - start).count());
    }
    assert(worst < 0.5);
    std::printf("%s: 1. follower crash: slowest of 10 writes %.3fs: ok\n", mode, worst);

    // 2. Catch-up: restart it, then crash the other follower. Commits now need the
    //    restarted follower, so they succeed only if it caught up. Its first start
    //    logged one "caught up" line; the restart logs a second one, at least at the
    //    leader's commit when it came back: the noop and 40 messages.
    cluster.launch(followers[0]);
    cluster.kill(followers[1]);
    post_n(10);
    assert(caught_up(cluster, followers[0], 1) >= 41);
    cluster.launch(followers[1]);
    std::printf("%s: 2. restarted follower caught up and commits: ok\n", mode);

    // 3. A leader crash loses no acknowledged message.
    cluster.kill(leader);
    post_n(10);
    assert(texts(client, "room") == expected);
    cluster.launch(leader);
    std::printf("%s: 3. leader crash: all %zu messages kept: ok\n", mode, expected.size());

    // 4. Concurrent clients: every append lands exactly once.
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&cluster, t] {
            Client c(cluster.config());
            for (int i = 0; i < 10; ++i) post(c, "busy", std::to_string(t) + ":" + std::to_string(i));
        });
    }
    for (std::thread &t : threads) t.join();
    assert(texts(client, "busy").size() == 40);
    assert(cluster.wait_for_identical_logs());
    std::printf("%s: 4. 4 concurrent clients, identical logs on all replicas: ok\n", mode);

    // 5. Repair: a leader alone stores an entry it cannot commit. The others elect a
    //    new leader without it, and the old leader's entry is replaced.
    int old = cluster.wait_for_leader({0, 1, 2});
    assert(old != -1);
    std::vector<int> pair = others(old);
    cluster.kill(pair[0]);
    cluster.kill(pair[1]);
    assert(!raw_append_replied(cluster.config(), old, "never committed"));
    cluster.kill(old);
    cluster.launch(pair[0]);
    cluster.launch(pair[1]);
    assert(cluster.wait_for_leader(pair) != -1);
    post_n(1);
    cluster.launch(old);
    assert(cluster.wait_for_identical_logs());
    assert(texts(client, "room") == expected);
    std::printf("%s: 5. uncommitted entry of a lone leader replaced: ok\n", mode);
}

int main() {
    scenario(17170, false);
    scenario(17175, true);
    std::puts("all raft replication tests passed");
}
