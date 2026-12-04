// build/bin/workload against 3 real server processes: prefill, run, final-read.
#include "client/op_log.h"
#include "process_cluster.h"
#include <algorithm>
#include <cstdio>
#include <map>
#include <set>
using namespace backchannel::client;
using test::ProcessCluster;

static std::vector<OpRecord> read_log(const std::string &path) {
    std::ifstream in(path);
    std::vector<OpRecord> ops;
    std::string line;
    while (std::getline(in, line)) {
        auto op = parse_op(line);
        assert(op);
        ops.push_back(*op);
    }
    return ops;
}

static bool is_prefix(const std::vector<Token> &a, const std::vector<Token> &b) {
    return a.size() <= b.size() && std::equal(a.begin(), a.end(), b.begin());
}

int main() {
    ProcessCluster cluster(17110);
    for (int id = 0; id < 3; ++id) cluster.launch(id);
    assert(cluster.wait_for_leader({0, 1, 2}) != -1);
    char dir_template[] = "/tmp/workload_test.XXXXXX";
    assert(::mkdtemp(dir_template));
    std::string dir = dir_template;
    std::string tool = "build/bin/workload" + cluster.server_args();
    auto run = [&](const std::string &command) {
        return std::system((tool + " " + command + " > /dev/null").c_str());
    };

    // 1. Prefill: every channel gets exactly its messages, in prefill order.
    assert(run("prefill --clients 3 --channels 5 --messages 10 --log " + dir + "/prefill.log") ==
           0);
    assert(run("final-read --clients 2 --channels 5 --log " + dir + "/final1.log") == 0);
    std::map<std::string, std::vector<Token>> prefilled;
    for (const OpRecord &op : read_log(dir + "/prefill.log")) {
        assert(op.kind == OpRecord::Kind::append && op.outcome == "ok");
        prefilled[op.channel].push_back({op.client_id, op.seq});
    }
    std::vector<OpRecord> final1 = read_log(dir + "/final1.log");
    assert(prefilled.size() == 5 && final1.size() == 5);
    for (const OpRecord &op : final1) {
        assert(op.kind == OpRecord::Kind::get && op.length == 10 && op.tokens.size() == 10);
        assert(op.tokens == prefilled[op.channel]);
    }
    std::puts("1. prefill of 5 channels x 10 messages, checked by a final read: ok");

    // 2. A run: unique tokens, every acknowledged append in the final read, every
    //    read a prefix of the final history of its channel, and the rate cap kept.
    assert(run("run --clients 4 --mix update --channels 5 --duration 1 --rate 200 --log-reads "
               "--log " + dir + "/run.log") == 0);
    assert(run("final-read --clients 2 --channels 5 --log " + dir + "/final2.log") == 0);
    std::map<std::string, std::vector<Token>> final_history;
    for (const OpRecord &op : read_log(dir + "/final2.log")) final_history[op.channel] = op.tokens;
    std::vector<OpRecord> ops = read_log(dir + "/run.log");
    std::set<std::pair<std::uint64_t, std::uint64_t>> appended;
    std::size_t appends = 0, gets = 0;
    for (const OpRecord &op : ops) {
        assert(op.start_us <= op.end_us && op.attempts >= 1);
        if (op.kind == OpRecord::Kind::append) {
            ++appends;
            assert(appended.insert({op.client_id, op.seq}).second);
            if (op.outcome == "ok") {
                const std::vector<Token> &h = final_history[op.channel];
                assert(std::find(h.begin(), h.end(), Token{op.client_id, op.seq}) != h.end());
            }
        } else {
            ++gets;
            assert(op.outcome == "ok" && op.tokens.size() == op.length);
            assert(is_prefix(op.tokens, final_history[op.channel]));
        }
    }
    assert(appends > 0 && gets > 0 && ops.size() <= 4 * 200 + 8);
    std::size_t total = 0;
    for (auto &entry : final_history) total += entry.second.size();
    assert(total == 50 + appends);
    std::printf("2. 1 s run at 200 ops/s per client: %zu appends, %zu gets; all appends in the "
                "final read, all reads prefixes: ok\n",
                appends, gets);

    // 3. Without --log-reads, a Get logs only its length.
    assert(run("run --clients 2 --mix read --channels 5 --duration 1 --log " + dir + "/run2.log") ==
           0);
    for (const OpRecord &op : read_log(dir + "/run2.log")) {
        if (op.kind == OpRecord::Kind::get) assert(op.tokens.empty() && op.length >= 10);
    }
    std::puts("3. read mix without --log-reads: lengths only: ok");

    // 4. --readers: the first N clients only Get, the others keep the mix.
    assert(run("run --clients 3 --readers 2 --mix update --channels 5 --duration 1 --rate 100 "
               "--log " + dir + "/run3.log") == 0);
    std::set<std::uint64_t> clients, writers;
    for (const OpRecord &op : read_log(dir + "/run3.log")) {
        clients.insert(op.client_id);
        if (op.kind == OpRecord::Kind::append) writers.insert(op.client_id);
    }
    assert(clients.size() == 3 && writers.size() == 1);
    std::puts("4. --readers 2 of 3 clients: 2 clients only Get: ok");

    // 5. Bad arguments are rejected.
    assert(run("run --clients 0 --log " + dir + "/x.log 2>/dev/null") != 0);
    assert(run("run --mix sideways --log " + dir + "/x.log 2>/dev/null") != 0);
    assert(run("run --clients 1 2>/dev/null") != 0);
    assert(run("run --clients 2 --readers 3 --log " + dir + "/x.log 2>/dev/null") != 0);
    assert(run("run --clients 2 --readers -1 --log " + dir + "/x.log 2>/dev/null") != 0);
    std::puts("5. bad arguments rejected: ok");

    std::string cleanup = "rm -rf '" + dir + "'";
    assert(std::system(cleanup.c_str()) == 0);
    std::puts("all workload tests passed");
}
