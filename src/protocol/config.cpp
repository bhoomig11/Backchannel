#include "config.h"

#include <charconv>
#include <utility>

namespace backchannel {

namespace {

template <typename T>
bool parse_uint(const std::string &text, T &out) {
    const char *end = text.data() + text.size();
    auto [ptr, ec] = std::from_chars(text.data(), end, out);
    return ec == std::errc() && ptr == end;
}

// "id:group:host:port"
std::optional<ServerInfo> parse_server(const std::string &entry) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (true) {
        std::size_t colon = entry.find(':', start);
        parts.push_back(entry.substr(start, colon - start));
        if (colon == std::string::npos) {
            break;
        }
        start = colon + 1;
    }

    ServerInfo server;
    if (parts.size() != 4 || parts[2].empty() ||
        !parse_uint(parts[0], server.id) || !parse_uint(parts[1], server.group) ||
        !parse_uint(parts[3], server.port) || server.port == 0) {
        return std::nullopt;
    }
    server.host = parts[2];
    return server;
}

ConfigResult fail(std::string error) {
    ConfigResult result;
    result.error = std::move(error);
    return result;
}

} // namespace

ConfigResult parse_config(const std::vector<std::string> &args) {
    std::vector<ServerInfo> entries;
    std::optional<std::uint32_t> me;

    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string &flag = args[i];
        if (flag != "--server" && flag != "--me") {
            continue;
        }
        if (i + 1 >= args.size()) {
            return fail(flag + " needs a value");
        }
        const std::string &value = args[++i];

        if (flag == "--server") {
            std::optional<ServerInfo> server = parse_server(value);
            if (!server) {
                return fail("bad --server \"" + value + "\", expected id:group:host:port");
            }
            entries.push_back(*server);
        } else {
            std::uint32_t id;
            if (me || !parse_uint(value, id)) {
                return fail("bad or repeated --me \"" + value + "\"");
            }
            me = id;
        }
    }

    std::size_t n = entries.size();
    if (n == 0) {
        return fail("no --server entries");
    }

    ConfigResult result;
    Config &config = result.config;
    config.servers.resize(n);
    std::vector<bool> seen(n, false);

    for (const ServerInfo &server : entries) {
        if (server.id >= n) {
            return fail("server id " + std::to_string(server.id) + " out of range 0.." +
                        std::to_string(n - 1));
        }
        if (seen[server.id]) {
            return fail("duplicate server id " + std::to_string(server.id));
        }
        if (server.group >= n) {
            return fail("group " + std::to_string(server.group) + " out of range");
        }
        seen[server.id] = true;
        config.servers[server.id] = server;
    }

    for (const ServerInfo &server : config.servers) {
        if (server.group >= config.groups.size()) {
            config.groups.resize(server.group + 1);
        }
        config.groups[server.group].push_back(server.id);
    }

    for (std::size_t g = 0; g < config.groups.size(); ++g) {
        if (config.groups[g].size() != kReplicasPerGroup) {
            return fail("group " + std::to_string(g) + " has " +
                        std::to_string(config.groups[g].size()) + " servers, expected " +
                        std::to_string(kReplicasPerGroup));
        }
    }

    if (me && *me >= n) {
        return fail("--me " + std::to_string(*me) + " is not in the server list");
    }
    result.me = me;
    return result;
}

} // namespace backchannel
