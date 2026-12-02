#include "client/client.h"
#include "server/server.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <unistd.h>
#include <memory>
#include <thread>
using namespace backchannel;
using namespace backchannel::client;

static Config two_groups() {
    std::vector<std::string> args;
    for (int i = 0; i < 6; ++i) {
        args.push_back("--server");
        args.push_back(std::to_string(i) + ":" + std::to_string(i / 3) + ":127.0.0.1:" +
                       std::to_string(17200 + i));
    }
    ConfigResult r = parse_config(args);
    assert(r.error.empty());
    return r.config;
}

int main() {
    Config config = two_groups();
    char root[] = "/tmp/server_test.XXXXXX";
    assert(::mkdtemp(root));
    std::vector<std::unique_ptr<server::Server>> servers;
    for (std::uint32_t id = 0; id < 6; ++id) {
        auto log = server::RaftLog::open(std::string(root) + "/server-" + std::to_string(id));
        assert(log);
        servers.push_back(std::make_unique<server::Server>(config, id, std::move(*log)));
        std::thread([s = servers.back().get()] { s->run(); }).detach();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    // Many fresh clients: random start servers exercise NOT_LEADER hints in both groups.
    for (int c = 0; c < 20; ++c) {
        Client client(config);
        for (int ch = 0; ch < 10; ++ch) {
            AppendResult r = client.append(std::to_string(ch), "user" + std::to_string(c), "hi");
            assert(r.outcome == AppendResult::Outcome::ok);
        }
    }
    Client reader(config);
    for (int ch = 0; ch < 10; ++ch) {
        GetResult g = reader.get(std::to_string(ch));
        assert(g.outcome == GetResult::Outcome::ok && g.messages.size() == 20);
        assert(g.messages[0].sender == "user0" && g.messages[19].sender == "user19");
    }
    assert(reader.get("never-posted").outcome == GetResult::Outcome::not_found);
    std::puts("1. 20 clients x 10 channels across 2 groups, hints followed: ok");

    // Concurrent clients on one channel: every append lands exactly once.
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([&config, t] {
            Client client(config);
            for (int i = 0; i < 50; ++i) {
                assert(client.append("busy", "t" + std::to_string(t), std::to_string(i)).outcome ==
                       AppendResult::Outcome::ok);
            }
        });
    }
    for (std::thread &t : threads) t.join();
    GetResult busy = reader.get("busy");
    assert(busy.outcome == GetResult::Outcome::ok && busy.messages.size() == 400);
    std::puts("2. 8 threads x 50 concurrent appends to one channel: ok (400 messages)");

    std::string cleanup = "rm -rf '" + std::string(root) + "'";
    assert(std::system(cleanup.c_str()) == 0);
    std::puts("all server tests passed");
    std::fflush(stdout);
    std::_Exit(0);
}
