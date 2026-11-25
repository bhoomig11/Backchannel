#ifndef BACKCHANNEL_CONFIG_H
#define BACKCHANNEL_CONFIG_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace backchannel {

inline constexpr std::size_t kReplicasPerGroup = 3;

struct ServerInfo {
    std::uint32_t id = 0;
    std::uint32_t group = 0;
    std::string host;
    std::uint16_t port = 0;
};

struct Config {
    std::vector<ServerInfo> servers;                 // by server id
    std::vector<std::vector<std::uint32_t>> groups;  // by group: server ids, ascending
};

struct ConfigResult {
    Config config;
    std::optional<std::uint32_t> me;  // set only if --me was given
    std::string error;                // empty on success
};

// Reads "--server id:group:host:port" (repeated) and "--me id". Other args are ignored.
ConfigResult parse_config(const std::vector<std::string> &args);

} // namespace backchannel

#endif // BACKCHANNEL_CONFIG_H
