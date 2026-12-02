// A group of 3 real server processes for tests, crashed with SIGKILL like cluster.sh kill.
#ifndef BACKCHANNEL_PROCESS_CLUSTER_H
#define BACKCHANNEL_PROCESS_CLUSTER_H

#include "protocol/config.h"
#include "protocol/connector.h"
#include "protocol/messages.h"
#include <cassert>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace test {

using namespace backchannel;
using Clock = std::chrono::steady_clock;

// The pids of all running test servers, of every cluster, for the abort handler.
inline std::vector<pid_t> &all_pids() {
    static std::vector<pid_t> pids;
    return pids;
}

// A failed assert must not leave servers running on the test ports.
inline void kill_all_on_abort(int) {
    for (pid_t pid : all_pids()) {
        if (pid > 0) ::kill(pid, SIGKILL);
    }
    std::_Exit(1);
}

struct View {
    bool reachable = false;
    bool leader = false;
    std::optional<std::uint32_t> hint;
};

class ProcessCluster {
  public:
    static const int kServers = 3;

    ProcessCluster(std::uint16_t base_port, std::vector<std::string> flags = {})
        : flags_(std::move(flags)) {
        for (int i = 0; i < kServers; ++i) {
            args_.push_back("--server");
            args_.push_back(std::to_string(i) + ":0:127.0.0.1:" + std::to_string(base_port + i));
        }
        ConfigResult parsed = parse_config(args_);
        assert(parsed.error.empty());
        config_ = parsed.config;
        char root[] = "/tmp/process_cluster.XXXXXX";
        assert(::mkdtemp(root));
        root_ = root;
        std::signal(SIGABRT, kill_all_on_abort);
    }

    ~ProcessCluster() {
        for (int id = 0; id < kServers; ++id) {
            if (pids_[id] > 0) kill(id);
        }
        std::string cleanup = "rm -rf '" + root_ + "'";
        assert(std::system(cleanup.c_str()) == 0);
    }

    const Config &config() const { return config_; }

    // "--server ... --server ...", for the command line of a tool.
    std::string server_args() const {
        std::string out;
        for (const std::string &a : args_) out += " " + a;
        return out;
    }

    void launch(int id) {
        std::vector<std::string> args = {"build/bin/server", "--me", std::to_string(id),
                                         "--data-dir", dir(id)};
        args.insert(args.end(), flags_.begin(), flags_.end());
        args.insert(args.end(), args_.begin(), args_.end());
        std::string log = dir(id) + ".log";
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
        pids_[id] = pid;
        all_pids().push_back(pid);
    }

    void kill(int id) {
        assert(pids_[id] > 0);  // kill(0) would signal the whole process group
        ::kill(pids_[id], SIGKILL);
        ::waitpid(pids_[id], nullptr, 0);
        for (pid_t &pid : all_pids()) {
            if (pid == pids_[id]) pid = 0;  // the system may reuse it
        }
        pids_[id] = 0;
    }

    // SIGSTOP: the process keeps its sockets, and the kernel still accepts and
    // buffers connections, but it runs no code until resume().
    void pause(int id) {
        assert(pids_[id] > 0);
        ::kill(pids_[id], SIGSTOP);
    }
    void resume(int id) {
        assert(pids_[id] > 0);
        ::kill(pids_[id], SIGCONT);
    }

    // Asks one server a Get, as a client would.
    View ask(int id) const {
        View view;
        Connector connector(200);
        std::optional<Socket> s = connector.connect_to("127.0.0.1", config_.servers[id].port);
        store::Request get{1, 1, store::Request::Operation::get, "k", ""};
        if (!s || !store::write_frame(*s, store::marshal_request(get))) return view;
        std::optional<std::string> frame = store::read_frame(*s);
        auto r = frame ? store::unmarshal_response(*frame) : std::nullopt;
        if (!r) return view;
        view.reachable = true;
        view.leader = r->status != store::Response::Status::not_leader;
        view.hint = r->hint;
        return view;
    }

    // The one leader that every other live server points to, or -1 after 3 s.
    int wait_for_leader(const std::vector<int> &alive, double *seconds = nullptr) const {
        Clock::time_point start = Clock::now();
        while (Clock::now() - start < std::chrono::seconds(3)) {
            int leader = agreed_leader(alive);
            if (leader != -1) {
                if (seconds) *seconds = std::chrono::duration<double>(Clock::now() - start).count();
                return leader;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        return -1;
    }

    // The server's stderr: its role changes and fault changes.
    std::string server_log(int id) const {
        std::ifstream in(dir(id) + ".log");
        std::stringstream ss;
        ss << in.rdbuf();
        return ss.str();
    }

    std::string raft_log(int id) const {
        std::ifstream in(dir(id) + "/raft.log", std::ios::binary);
        std::stringstream ss;
        ss << in.rdbuf();
        return ss.str();
    }

    // True once all three raft.log files are equal, within 5 s.
    bool wait_for_identical_logs() const {
        Clock::time_point start = Clock::now();
        while (Clock::now() - start < std::chrono::seconds(5)) {
            std::string first = raft_log(0);
            if (!first.empty() && first == raft_log(1) && first == raft_log(2)) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        return false;
    }

  private:
    pid_t pids_[kServers] = {0, 0, 0};
    std::vector<std::string> flags_;
    std::vector<std::string> args_;
    Config config_;
    std::string root_;

    std::string dir(int id) const { return root_ + "/server-" + std::to_string(id); }

    int agreed_leader(const std::vector<int> &alive) const {
        int leader = -1;
        for (int id : alive) {
            View v = ask(id);
            if (!v.reachable) return -1;
            if (v.leader) {
                if (leader != -1) return -1;
                leader = id;
            }
        }
        if (leader == -1) return -1;
        for (int id : alive) {
            View v = ask(id);
            if (id != leader && (v.leader || v.hint != static_cast<std::uint32_t>(leader))) {
                return -1;
            }
        }
        return leader;
    }
};

} // namespace test

#endif // BACKCHANNEL_PROCESS_CLUSTER_H
