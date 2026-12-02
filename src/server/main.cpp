#include <cstdio>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "../protocol/config.h"
#include "raft_log.h"
#include "server.h"
#include "wall_clock.h"

using namespace backchannel;

static int usage_error(const std::string &error) {
    std::fprintf(stderr,
                 "error: %s\n"
                 "usage: server --me ID --data-dir DIR [--batch] [--no-dedup] [--unsafe-reads]\n"
                 "              --server ID:GROUP:HOST:PORT "
                 "[--server ...]\n",
                 error.c_str());
    return 2;
}

int main(int argc, char **argv) {
    std::vector<std::string> args(argv + 1, argv + argc);
    ConfigResult result = parse_config(args);
    if (!result.error.empty()) {
        return usage_error(result.error);
    }
    if (!result.me) {
        return usage_error("missing --me");
    }
    std::string data_dir;
    server::ServerOptions options;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--data-dir" && i + 1 < args.size()) {
            data_dir = args[i + 1];
        } else if (args[i] == "--batch") {
            options.batch = true;
        } else if (args[i] == "--no-dedup") {
            options.dedup = false;
        } else if (args[i] == "--unsafe-reads") {
            options.unsafe_reads = true;
        }
    }
    if (data_dir.empty()) {
        return usage_error("missing --data-dir");
    }

    // With the "started" line that follows, this line shows how long loading the log took.
    std::fprintf(stderr, "%.3f server %u: opening the log in %s\n", server::wall_seconds(),
                 *result.me, data_dir.c_str());
    std::optional<server::RaftLog> log = server::RaftLog::open(data_dir);
    if (!log) {
        std::fprintf(stderr, "server %u: cannot open the raft log in %s\n", *result.me,
                     data_dir.c_str());
        return 1;
    }
    server::Server server(std::move(result.config), *result.me, std::move(*log), options);
    return server.run();
}
