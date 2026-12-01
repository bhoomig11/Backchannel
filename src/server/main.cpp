#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "../protocol/config.h"
#include "server.h"

using namespace backchannel;

static int usage_error(const std::string &error) {
    std::fprintf(stderr,
                 "error: %s\n"
                 "usage: server --me ID --server ID:GROUP:HOST:PORT [--server ...]\n",
                 error.c_str());
    return 2;
}

int main(int argc, char **argv) {
    ConfigResult result = parse_config(std::vector<std::string>(argv + 1, argv + argc));
    if (!result.error.empty()) {
        return usage_error(result.error);
    }
    if (!result.me) {
        return usage_error("missing --me");
    }

    server::Server server(std::move(result.config), *result.me);
    return server.run();
}
