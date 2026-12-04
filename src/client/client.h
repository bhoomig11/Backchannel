#ifndef BACKCHANNEL_CLIENT_H
#define BACKCHANNEL_CLIENT_H

#include <chrono>
#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "../protocol/config.h"
#include "../protocol/connector.h"
#include "../protocol/messages.h"
#include "../protocol/socket.h"
#include "record.h"

namespace backchannel::client {

struct AppendResult {
    enum class Outcome { ok, failed, unknown };  // unknown: may or may not have taken effect
    Outcome outcome;
    std::string error;
    std::uint64_t seq = 0;  // (client_id, seq) names the message; 0 if never sent
    int attempts = 0;       // requests sent, retries included
};

struct GetResult {
    enum class Outcome { ok, not_found, failed };
    Outcome outcome;
    std::vector<ChatMessage> messages;  // set only when ok
    std::string error;
    std::uint64_t seq = 0;
    int attempts = 0;
};

// The store key of a chat channel.
std::string channel_key(const std::string &channel);

// Not thread-safe: one Client per thread.
class Client {
  public:
    explicit Client(Config config);

    AppendResult append(const std::string &channel, const std::string &sender,
                        const std::string &text);
    GetResult get(const std::string &channel);

    std::uint64_t client_id() const { return client_id_; }

  private:
    using Clock = std::chrono::steady_clock;

    static constexpr int kRequestTimeoutMs = 1000;
    static constexpr std::chrono::milliseconds kRetryCap{10000};
    static constexpr std::chrono::milliseconds kElectionTimeoutMax{500};

    Config config_;
    Connector connector_;
    std::vector<Socket> connections_;                         // by server id
    std::vector<std::optional<std::uint32_t>> leader_cache_;  // by group
    std::mt19937_64 rng_;                                     // must precede client_id_
    std::uint64_t client_id_;
    std::uint64_t next_seq_ = 1;

    std::uint32_t group_for(const std::string &key) const;
    std::uint32_t first_target(std::uint32_t group);
    std::uint32_t next_target(std::uint32_t group, std::uint32_t current) const;

    static AppendResult append_result(const std::optional<store::Response> &reply);
    static GetResult get_result(const std::optional<store::Response> &reply);

    // nullopt: retry cap reached. attempts counts the requests sent.
    std::optional<store::Response> send_with_retries(const store::Request &request,
                                                     std::uint32_t group, int &attempts);
    // nullopt: timeout or error; the connection is dropped.
    std::optional<store::Response> try_once(std::uint32_t server,
                                            const store::Request &request);

    Socket *connection_to(std::uint32_t server);  // nullptr if connect fails
    void drop_connection(std::uint32_t server);
};

} // namespace backchannel::client

#endif // BACKCHANNEL_CLIENT_H
