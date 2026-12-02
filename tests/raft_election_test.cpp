// Leader election with 3 real server processes, killed with SIGKILL like cluster.sh kill.
#include "protocol/config.h"
#include "protocol/connector.h"
#include "protocol/messages.h"
#include <cassert>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <optional>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>
using namespace backchannel;
using Clock = std::chrono::steady_clock;
using store::Request;
using store::Response;

static const int kServers = 3;
static const std::uint16_t kBasePort = 17160;

static std::vector<std::string> server_args() {
    std::vector<std::string> args;
    for (int i = 0; i < kServers; ++i) {
        args.push_back("--server");
        args.push_back(std::to_string(i) + ":0:127.0.0.1:" + std::to_string(kBasePort + i));
    }
    return args;
}

static std::string root;
static pid_t pids[kServers];

static void launch(int id) {
    std::vector<std::string> args = {"build/bin/server", "--me", std::to_string(id), "--data-dir",
                                     root + "/server-" + std::to_string(id)};
    for (const std::string &a : server_args()) args.push_back(a);
    std::string log = root + "/server-" + std::to_string(id) + ".log";
    pid_t pid = ::fork();
    assert(pid >= 0);
    if (pid == 0) {
        int fd = ::open(log.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
        ::dup2(fd, STDERR_FILENO);
        std::vector<char *> argv;
        for (std::string &a : args) argv.push_back(a.data());
        argv.push_back(nullptr);
        ::execv(argv[0], argv.data());
        std::_Exit(127);
    }
    pids[id] = pid;
}

// A failed assert must not leave servers running on the test ports.
static void kill_all_on_abort(int) {
    for (pid_t pid : pids) {
        if (pid > 0) ::kill(pid, SIGKILL);
    }
    std::_Exit(1);
}

static void kill_server(int id) {
    ::kill(pids[id], SIGKILL);
    ::waitpid(pids[id], nullptr, 0);
    pids[id] = 0;
}

struct View {
    bool reachable = false;
    bool leader = false;
    std::optional<std::uint32_t> hint;
};

// Asks one server a Get, as a client would.
static View ask(const Config &config, int id) {
    View view;
    Connector connector(200);
    std::optional<Socket> s = connector.connect_to("127.0.0.1", config.servers[id].port);
    if (!s || !store::write_frame(*s, store::marshal_request({1, 1, Request::Operation::get,
                                                              "k", ""}))) {
        return view;
    }
    std::optional<std::string> frame = store::read_frame(*s);
    std::optional<Response> r = frame ? store::unmarshal_response(*frame) : std::nullopt;
    if (!r) return view;
    view.reachable = true;
    view.leader = r->status != Response::Status::not_leader;
    view.hint = r->hint;
    return view;
}

// The one leader that every other live server points to, or -1.
static int agreed_leader(const Config &config, const std::vector<int> &alive) {
    int leader = -1;
    for (int id : alive) {
        View v = ask(config, id);
        if (!v.reachable) return -1;
        if (v.leader) {
            if (leader != -1) return -1;
            leader = id;
        }
    }
    if (leader == -1) return -1;
    for (int id : alive) {
        View v = ask(config, id);
        if (id != leader && (v.leader || v.hint != static_cast<std::uint32_t>(leader))) return -1;
    }
    return leader;
}

static int wait_for_leader(const Config &config, const std::vector<int> &alive, double *seconds) {
    Clock::time_point start = Clock::now();
    while (Clock::now() - start < std::chrono::seconds(3)) {
        int leader = agreed_leader(config, alive);
        if (leader != -1) {
            *seconds = std::chrono::duration<double>(Clock::now() - start).count();
            return leader;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return -1;
}

int main() {
    std::vector<std::string> args = server_args();
    ConfigResult parsed = parse_config(args);
    assert(parsed.error.empty());
    Config config = parsed.config;
    char root_template[] = "/tmp/raft_election_test.XXXXXX";
    assert(::mkdtemp(root_template));
    root = root_template;
    std::signal(SIGABRT, kill_all_on_abort);
    double took = 0;

    // 1. Three servers elect exactly one leader, and the others point to it.
    for (int id = 0; id < kServers; ++id) launch(id);
    int first = wait_for_leader(config, {0, 1, 2}, &took);
    assert(first != -1);
    std::printf("1. one leader elected: server %d after %.2fs: ok\n", first, took);

    // 2. Kill the leader: the other two elect a new one.
    kill_server(first);
    std::vector<int> rest;
    for (int id = 0; id < kServers; ++id) {
        if (id != first) rest.push_back(id);
    }
    int second = wait_for_leader(config, rest, &took);
    assert(second != -1 && second != first);
    std::printf("2. leader killed: server %d leads after %.2fs: ok\n", second, took);

    // 3. The old leader restarts as a follower of the new leader.
    launch(first);
    int still = wait_for_leader(config, {0, 1, 2}, &took);
    assert(still == second);
    std::printf("3. old leader restarted: follows server %d after %.2fs: ok\n", second, took);

    // 4. With only one server left, no leader can be elected.
    kill_server(second);
    int other = rest[0] == second ? rest[1] : rest[0];
    kill_server(other);
    int last = first;
    Clock::time_point start = Clock::now();
    while (Clock::now() - start < std::chrono::seconds(2)) {
        View v = ask(config, last);
        assert(v.reachable && !v.leader);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    std::puts("4. one of three servers alive: no leader for 2s: ok");

    kill_server(last);
    std::string cleanup = "rm -rf '" + root + "'";
    assert(std::system(cleanup.c_str()) == 0);
    std::puts("all raft election tests passed");
}
