#ifndef BACKCHANNEL_OP_LOG_H
#define BACKCHANNEL_OP_LOG_H

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace backchannel::client {

// A message's unique id: the client that posted it and that post's seq.
struct Token {
    std::uint64_t client_id;
    std::uint64_t seq;

    bool operator==(const Token &other) const {
        return client_id == other.client_id && seq == other.seq;
    }
};

// One line of a workload log, one per operation:
//   A <client_id hex> <seq> <channel> <start_us> <end_us> <outcome> <attempts>
//   G <client_id hex> <seq> <channel> <start_us> <end_us> <outcome> <attempts> <len> [tokens]
// A token is <client_id hex>:<seq>. Times are wall-clock microseconds. Outcomes:
// ok, failed, unknown (Append) and ok, not_found, failed (Get).
struct OpRecord {
    enum class Kind { append, get };

    Kind kind;
    std::uint64_t client_id;
    std::uint64_t seq;
    std::string channel;
    std::int64_t start_us;
    std::int64_t end_us;
    std::string outcome;
    int attempts;
    std::size_t length = 0;     // Get only: messages read
    std::vector<Token> tokens;  // Get only, and only if logged: the messages read, in order
};

std::string format_op(const OpRecord &op);
// nullopt for a malformed line, or one with tokens that disagree with its length.
std::optional<OpRecord> parse_op(const std::string &line);

} // namespace backchannel::client

#endif // BACKCHANNEL_OP_LOG_H
