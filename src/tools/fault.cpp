// Sets network faults on servers for the experiments, and finds a group's leader.
#include <cstdio>
#include <cstdlib>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "../client/client.h"
#include "../protocol/config.h"
#include "../protocol/connector.h"
#include "../protocol/fault_messages.h"
#include "../protocol/messages.h"
#include "../protocol/shard.h"

using namespace backchannel;

namespace {

constexpr int kTimeoutMs = 2000;  // above the server's 900 ms read wait

int usage_error(const std::string &error) {
    std::fprintf(stderr,
                 "error: %s\n"
                 "usage: fault --server ID:GROUP:HOST:PORT [--server ...] COMMAND\n"
                 "  set <id|all> [--block ID,ID,...] [--loss RATE]   replaces the faults\n"
                 "  heal <id|all>                                    clears them\n"
                 "  leader <group>                                   prints the leader's id\n",
                 error.c_str());
    return 2;
}

std::optional<std::string> round_trip(const ServerInfo &server, const std::string &request) {
    Connector connector(kTimeoutMs);
    std::optional<Socket> socket = connector.connect_to(server.host, server.port);
    if (!socket || !store::write_frame(*socket, request)) {
        return std::nullopt;
    }
    return store::read_frame(*socket);
}

bool send_faults(const Config &config, std::uint32_t id, const fault::FaultControl &control) {
    std::optional<std::string> frame =
        round_trip(config.servers[id], fault::marshal_fault_control(control));
    auto reply = frame ? fault::unmarshal_fault_reply(*frame) : std::nullopt;
    if (!reply || reply->server_id != id) {
        std::fprintf(stderr, "server %u: no reply\n", id);
        return false;
    }
    std::printf("server %u: blocked", id);
    for (std::uint32_t peer : control.blocked) std::printf(" %u", peer);
    std::printf("%s; reply loss %.1f%%\n", control.blocked.empty() ? " none" : "",
                static_cast<double>(control.loss_ppm) / 10000);
    return true;
}

// Each server of the group votes for the leader it knows: itself if it answers a Get,
// or its hint. A majority must agree, so a cut-off old leader cannot win.
int find_leader(const Config &config, std::uint32_t group) {
    std::string key;
    for (int c = 0;; ++c) {
        key = client::channel_key(std::to_string(c));
        if (group_for_key(key, config.groups.size()) == group) break;
    }
    std::map<std::uint32_t, int> votes;
    for (std::uint32_t id : config.groups[group]) {
        store::Request get{1, 1, store::Request::Operation::get, key, ""};
        std::optional<std::string> frame =
            round_trip(config.servers[id], store::marshal_request(get));
        auto reply = frame ? store::unmarshal_response(*frame) : std::nullopt;
        if (!reply) continue;
        if (reply->status != store::Response::Status::not_leader) {
            ++votes[id];
        } else if (reply->hint) {
            ++votes[*reply->hint];
        }
    }
    for (const auto &vote : votes) {
        if (vote.second > static_cast<int>(config.groups[group].size() / 2)) {
            return static_cast<int>(vote.first);
        }
    }
    return -1;
}

bool parse_ids(const std::string &text, std::vector<std::uint32_t> &ids) {
    std::stringstream in(text);
    std::string part;
    while (std::getline(in, part, ',')) {
        char *end = nullptr;
        unsigned long id = std::strtoul(part.c_str(), &end, 10);
        if (part.empty() || *end != '\0') return false;
        ids.push_back(static_cast<std::uint32_t>(id));
    }
    return !ids.empty();
}

} // namespace

int main(int argc, char **argv) {
    std::vector<std::string> args(argv + 1, argv + argc);
    std::vector<std::string> server_args;
    std::size_t i = 0;
    while (i + 1 < args.size() && args[i] == "--server") {
        server_args.push_back(args[i]);
        server_args.push_back(args[i + 1]);
        i += 2;
    }
    ConfigResult parsed = parse_config(server_args);
    if (!parsed.error.empty()) {
        return usage_error(parsed.error);
    }
    const Config &config = parsed.config;
    std::vector<std::string> command(args.begin() + static_cast<std::ptrdiff_t>(i), args.end());
    if (command.size() < 2) {
        return usage_error("missing command");
    }

    if (command[0] == "leader" && command.size() == 2) {
        unsigned long group = std::strtoul(command[1].c_str(), nullptr, 10);
        if (group >= config.groups.size()) {
            return usage_error("no such group");
        }
        int leader = find_leader(config, static_cast<std::uint32_t>(group));
        if (leader < 0) {
            std::fprintf(stderr, "group %lu: no leader that a majority agrees on\n", group);
            return 1;
        }
        std::printf("%d\n", leader);
        return 0;
    }

    if (command[0] != "set" && command[0] != "heal") {
        return usage_error("unknown command " + command[0]);
    }
    std::vector<std::uint32_t> targets;
    if (command[1] == "all") {
        for (const ServerInfo &s : config.servers) targets.push_back(s.id);
    } else if (!parse_ids(command[1], targets) || targets.size() != 1 ||
               targets[0] >= config.servers.size()) {
        return usage_error("bad server id " + command[1]);
    }

    fault::FaultControl control{{}, 0};
    if (command[0] == "set") {
        for (std::size_t j = 2; j < command.size(); ++j) {
            if (command[j] == "--block" && j + 1 < command.size()) {
                if (!parse_ids(command[++j], control.blocked)) {
                    return usage_error("bad --block list " + command[j]);
                }
            } else if (command[j] == "--loss" && j + 1 < command.size()) {
                double rate = std::atof(command[++j].c_str());
                if (rate < 0 || rate > 1) {
                    return usage_error("--loss must be between 0 and 1");
                }
                control.loss_ppm = static_cast<std::uint32_t>(rate * fault::kAllReplies + 0.5);
            } else {
                return usage_error("unknown option " + command[j]);
            }
        }
    } else if (command.size() != 2) {
        return usage_error("heal takes only a server id or all");
    }

    bool ok = true;
    for (std::uint32_t id : targets) {
        ok = send_faults(config, id, control) && ok;
    }
    return ok ? 0 : 1;
}
