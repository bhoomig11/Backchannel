// Partitions and reply loss on 3 real server processes, set with build/bin/fault or,
// for reply loss, with the server's --reply-loss flag.
#include "client/client.h"
#include "client/record.h"
#include "process_cluster.h"
#include <algorithm>
#include <cstdio>
using namespace backchannel;
using namespace backchannel::client;
using test::ProcessCluster;
using Status = store::Response::Status;

static int tool(const ProcessCluster &cluster, const std::string &command) {
    std::string line =
        "build/bin/fault" + cluster.server_args() + " " + command + " >/dev/null 2>&1";
    return std::system(line.c_str());
}

static int tool_leader(const ProcessCluster &cluster) {
    std::string line = "build/bin/fault" + cluster.server_args() + " leader 0 2>/dev/null";
    std::FILE *out = ::popen(line.c_str(), "r");
    assert(out);
    int leader = -1;
    if (std::fscanf(out, "%d", &leader) != 1) leader = -1;
    ::pclose(out);
    return leader;
}

static std::string others(int id) {
    std::string out;
    for (int i = 0; i < 3; ++i) {
        if (i != id) out += (out.empty() ? "" : ",") + std::to_string(i);
    }
    return out;
}

// One request straight to a server. nullopt if no reply came within timeout_ms.
static std::optional<store::Response> ask(const Config &config, int id,
                                          const store::Request &request, int timeout_ms) {
    Connector connector(timeout_ms);
    std::optional<Socket> s = connector.connect_to("127.0.0.1", config.servers[id].port);
    if (!s || !store::write_frame(*s, store::marshal_request(request))) return std::nullopt;
    std::optional<std::string> frame = store::read_frame(*s);
    return frame ? store::unmarshal_response(*frame) : std::nullopt;
}

static store::Request append(std::uint64_t client, std::uint64_t seq, const std::string &text) {
    auto record = encode_record({"x", text, client, seq});
    assert(record);
    return {client, seq, store::Request::Operation::append, "channel/room/msgs", record->message()};
}

static const store::Request kGet{5, 1, store::Request::Operation::get, "channel/room/msgs", ""};

static std::vector<std::string> history(const ProcessCluster &cluster) {
    Client client(cluster.config());
    GetResult g = client.get("room");
    assert(g.outcome == GetResult::Outcome::ok);
    std::vector<std::string> texts;
    for (const ChatMessage &m : g.messages) texts.push_back(m.text);
    return texts;
}

static int count(const std::string &text, const std::string &word) {
    int n = 0;
    for (std::size_t at = text.find(word); at != std::string::npos; at = text.find(word, at + 1)) {
        ++n;
    }
    return n;
}

static int start(ProcessCluster &cluster) {
    for (int id = 0; id < 3; ++id) cluster.launch(id);
    int leader = cluster.wait_for_leader({0, 1, 2});
    assert(leader != -1);
    return leader;
}

// 1. A partitioned leader: the others take over, the old leader acknowledges
//    nothing and answers no read, and after the heal nothing acknowledged is lost.
static void partition() {
    ProcessCluster cluster(17120);
    const Config &config = cluster.config();
    int old = start(cluster);
    Client writer(config);
    std::vector<std::string> expected;
    for (int i = 0; i < 10; ++i) {
        expected.push_back("a" + std::to_string(i));
        assert(writer.append("room", "x", expected.back()).outcome == AppendResult::Outcome::ok);
    }

    assert(tool(cluster, "set " + std::to_string(old) + " --block " + others(old)) == 0);
    std::vector<int> rest;
    for (int id = 0; id < 3; ++id) {
        if (id != old) rest.push_back(id);
    }
    int fresh = cluster.wait_for_leader(rest);
    assert(fresh != -1 && fresh != old && tool_leader(cluster) == fresh);

    auto lost = ask(config, old, append(99, 1, "lost"), 2000);
    assert(!lost || lost->status == Status::not_leader);
    auto stale = ask(config, old, kGet, 2000);
    assert(!stale || stale->status == Status::not_leader);
    for (int i = 0; i < 5; ++i) {
        expected.push_back("b" + std::to_string(i));
        assert(writer.append("room", "x", expected.back()).outcome == AppendResult::Outcome::ok);
    }
    std::printf("1. partitioned leader %d: server %d leads; old leader acknowledged nothing, "
                "answered no read: ok\n", old, fresh);

    assert(tool(cluster, "heal " + std::to_string(old)) == 0);
    assert(cluster.wait_for_leader({0, 1, 2}) == fresh);
    assert(cluster.wait_for_identical_logs());
    assert(history(cluster) == expected);
    std::this_thread::sleep_for(std::chrono::seconds(1));
    int elected = 0;
    for (int id = 0; id < 3; ++id) elected += count(cluster.server_log(id), ": leader\n");
    assert(elected == 2);  // no new election after the heal
    std::puts("2. heal: same leader, identical logs, all 15 acknowledged writes kept: ok");
}

// 3. The Experiment 4 control: with --unsafe-reads, a partitioned old leader answers a
//    Get from its own store and misses a write acknowledged by the new leader.
static void unsafe_partition() {
    ProcessCluster cluster(17125, {"--unsafe-reads"});
    const Config &config = cluster.config();
    int old = start(cluster);
    assert(ask(config, old, append(98, 1, "old"), 2000)->status == Status::ok);
    assert(tool(cluster, "set " + std::to_string(old) + " --block " + others(old)) == 0);
    std::vector<int> rest;
    for (int id = 0; id < 3; ++id) {
        if (id != old) rest.push_back(id);
    }
    int fresh = cluster.wait_for_leader(rest);
    assert(fresh != -1);
    assert(ask(config, fresh, append(98, 2, "fresh"), 2000)->status == Status::ok);
    auto reply = ask(config, old, kGet, 2000);
    assert(reply && reply->status == Status::ok);
    auto messages = decode_history(reply->value);
    assert(messages && messages->size() == 1 && messages->front().text == "old");
    std::puts("3. --unsafe-reads: the partitioned old leader returned a stale read: ok");
}

// 4. 50% reply loss: a request retried with its seq until a reply arrives is applied
//    once with dedup, and more than once without it.
static void reply_loss(std::uint16_t port, bool dedup) {
    ProcessCluster cluster(port, dedup ? std::vector<std::string>{}
                                       : std::vector<std::string>{"--no-dedup"});
    const Config &config = cluster.config();
    int leader = start(cluster);
    assert(tool(cluster, "set all --loss 0.5") == 0);
    int attempts = 0;
    for (std::uint64_t seq = 1; seq <= 10; ++seq) {
        while (true) {
            ++attempts;
            auto reply = ask(config, leader, append(97, seq, "m" + std::to_string(seq)), 300);
            if (reply) {
                assert(reply->status == Status::ok);
                break;
            }
        }
    }
    assert(tool(cluster, "heal all") == 0);
    std::vector<std::string> texts = history(cluster);
    int copies = static_cast<int>(texts.size());
    for (std::uint64_t seq = 1; seq <= 10; ++seq) {
        int n = static_cast<int>(std::count(texts.begin(), texts.end(), "m" + std::to_string(seq)));
        assert(dedup ? n == 1 : n >= 1);
    }
    assert(attempts > 10);
    if (dedup) {
        assert(copies == 10);
        std::printf("4. 50%% reply loss, dedup on: %d attempts for 10 appends, 10 copies: ok\n",
                    attempts);
    } else {
        assert(copies > 10);
        std::printf("5. 50%% reply loss, --no-dedup: %d attempts, %d copies of 10 appends: ok\n",
                    attempts, copies);
    }
}

// True if the server accepted the request but sent no reply within 500 ms. A server
// just launched may not listen yet, so the connect is retried for up to 2 s.
static bool reply_dropped(const Config &config, int id) {
    Connector connector(500);
    std::optional<Socket> s;
    for (int tries = 0; tries < 200 && !s; ++tries) {
        s = connector.connect_to("127.0.0.1", config.servers[id].port);
        if (!s) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    assert(s && store::write_frame(*s, store::marshal_request(kGet)));
    return !store::read_frame(*s);
}

// 6. --reply-loss: the loss holds from the start and after a restart, with no fault
//    message, like a lossy network. A heal message still clears it.
static void startup_loss() {
    ProcessCluster cluster(17115, {"--reply-loss", "1"});
    const Config &config = cluster.config();
    std::string bad = "build/bin/server --me 0 --data-dir /tmp/unused" + cluster.server_args() +
                      " --reply-loss 2 2>/dev/null";
    int status = std::system(bad.c_str());
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 2);

    for (int id = 0; id < 3; ++id) cluster.launch(id);
    assert(reply_dropped(config, 0));
    cluster.kill(0);
    cluster.launch(0);
    assert(reply_dropped(config, 0));
    assert(count(cluster.server_log(0), "faults: blocked none; reply loss 100.0%") == 2);
    assert(tool(cluster, "heal 0") == 0);
    assert(!reply_dropped(config, 0));
    std::puts("6. --reply-loss: replies dropped from the start and after a restart; heal clears "
              "it: ok");
}

int main() {
    partition();
    unsafe_partition();
    reply_loss(17130, true);
    reply_loss(17135, false);
    startup_loss();

    // 7. The tool rejects bad commands.
    ProcessCluster cluster(17140);
    assert(tool(cluster, "set 0 --loss 2") != 0);
    assert(tool(cluster, "set 9") != 0);
    assert(tool(cluster, "set 0 --block 1,x") != 0);
    assert(tool(cluster, "leader 1") != 0);
    assert(tool(cluster, "heal 0") != 0);  // no server is running
    std::puts("7. bad fault commands rejected: ok");

    std::puts("all fault tests passed");
}
