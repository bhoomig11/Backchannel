#include "client.h"

#include <algorithm>
#include <thread>
#include <utility>

#include "../protocol/shard.h"

namespace backchannel::client {

namespace {

using store::Request;
using store::Response;
using Status = Response::Status;

// std::random_device yields 32 bits per call; combine two for a 64-bit seed.
std::uint64_t random_seed() {
    std::random_device device;
    return (static_cast<std::uint64_t>(device()) << 32) ^ device();
}

} // namespace

std::string channel_key(const std::string &channel) {
    return "channel/" + channel + "/msgs";
}

Client::Client(Config config)
    : config_(std::move(config)),
      connector_(kRequestTimeoutMs),
      connections_(config_.servers.size()),
      leader_cache_(config_.groups.size()),
      rng_(random_seed()),
      client_id_(rng_()) {}

AppendResult Client::append(const std::string &channel, const std::string &sender,
                            const std::string &text) {
    std::optional<store::Value> record =
        encode_record({sender, text, client_id_, next_seq_});
    if (!record) {
        return {AppendResult::Outcome::failed, "empty sender or text, or message too large"};
    }

    Request request{client_id_, next_seq_++, Request::Operation::append, channel_key(channel),
                    record->message()};
    int attempts = 0;
    std::optional<Response> reply = send_with_retries(request, group_for(request.key), attempts);
    AppendResult result = append_result(reply);
    result.seq = request.seq_no;
    result.attempts = attempts;
    return result;
}

AppendResult Client::append_result(const std::optional<Response> &reply) {
    if (!reply) {
        return {AppendResult::Outcome::unknown,
                "no reply within 10 s; the message may or may not have been posted"};
    }

    switch (reply->status) {
    case Status::ok:
        return {AppendResult::Outcome::ok, ""};
    case Status::wrong_group:
        return {AppendResult::Outcome::failed, "wrong group: server lists differ"};
    case Status::too_large:
        return {AppendResult::Outcome::failed, "server rejected the message as too large"};
    default:
        return {AppendResult::Outcome::failed, "unexpected reply status"};
    }
}

GetResult Client::get(const std::string &channel) {
    Request request{client_id_, next_seq_++, Request::Operation::get, channel_key(channel), ""};
    int attempts = 0;
    std::optional<Response> reply = send_with_retries(request, group_for(request.key), attempts);
    GetResult result = get_result(reply);
    result.seq = request.seq_no;
    result.attempts = attempts;
    return result;
}

GetResult Client::get_result(const std::optional<Response> &reply) {
    if (!reply) {
        return {GetResult::Outcome::failed, {}, "no reply within 10 s"};
    }

    switch (reply->status) {
    case Status::ok: {
        std::optional<std::vector<ChatMessage>> messages = decode_history(reply->value);
        if (!messages) {
            return {GetResult::Outcome::failed, {}, "corrupt history"};
        }
        return {GetResult::Outcome::ok, std::move(*messages), ""};
    }
    case Status::not_found:
        return {GetResult::Outcome::not_found, {}, ""};
    case Status::wrong_group:
        return {GetResult::Outcome::failed, {}, "wrong group: server lists differ"};
    case Status::history_too_large:
        return {GetResult::Outcome::failed, {}, "history too large"};
    default:
        return {GetResult::Outcome::failed, {}, "unexpected reply status"};
    }
}

std::uint32_t Client::group_for(const std::string &key) const {
    return group_for_key(key, config_.groups.size());
}

std::uint32_t Client::first_target(std::uint32_t group) {
    if (leader_cache_[group]) {
        return *leader_cache_[group];
    }
    const std::vector<std::uint32_t> &servers = config_.groups[group];
    std::uniform_int_distribution<std::size_t> pick(0, servers.size() - 1);
    return servers[pick(rng_)];
}

std::uint32_t Client::next_target(std::uint32_t group, std::uint32_t current) const {
    const std::vector<std::uint32_t> &servers = config_.groups[group];
    auto it = std::find(servers.begin(), servers.end(), current);
    if (it == servers.end() || ++it == servers.end()) {
        return servers.front();
    }
    return *it;
}

std::optional<Response> Client::send_with_retries(const Request &request, std::uint32_t group,
                                                  int &attempts) {
    const Clock::time_point deadline = Clock::now() + kRetryCap;
    std::uint32_t target = first_target(group);
    std::vector<bool> failed(config_.servers.size(), false);  // since the last wait

    while (Clock::now() < deadline) {
        // Going back to a server that just failed (a stale hint, or a full round of
        // dead servers) would spin; wait for an election first.
        if (failed[target]) {
            std::this_thread::sleep_for(kElectionTimeoutMax);
            std::fill(failed.begin(), failed.end(), false);
        }
        ++attempts;
        std::optional<Response> reply = try_once(target, request);

        if (!reply) {
            failed[target] = true;
            if (leader_cache_[group] == target) {
                leader_cache_[group].reset();
            }
            target = next_target(group, target);
            continue;
        }

        // A server outside the key's group answered: the server lists differ.
        if (reply->group_id != group) {
            reply->status = Status::wrong_group;
            return reply;
        }

        if (reply->status == Status::not_leader) {
            std::optional<std::uint32_t> hint = reply->hint;
            bool usable = hint && *hint < config_.servers.size() &&
                          config_.servers[*hint].group == group && *hint != target;
            if (usable) {
                target = *hint;
                leader_cache_[group] = target;
            } else {
                leader_cache_[group].reset();
                std::this_thread::sleep_for(kElectionTimeoutMax);
                target = next_target(group, target);
            }
            continue;
        }

        if (reply->status != Status::wrong_group) {
            leader_cache_[group] = target;
        }
        return reply;
    }
    return std::nullopt;
}

std::optional<Response> Client::try_once(std::uint32_t server, const Request &request) {
    Socket *socket = connection_to(server);
    if (!socket) {
        return std::nullopt;
    }
    if (!store::write_frame(*socket, store::marshal_request(request))) {
        drop_connection(server);
        return std::nullopt;
    }

    // Each read is bounded by the socket timeout; skip replies to earlier requests.
    const Clock::time_point deadline =
        Clock::now() + std::chrono::milliseconds(kRequestTimeoutMs);
    while (Clock::now() < deadline) {
        std::optional<std::string> frame = store::read_frame(*socket);
        if (!frame) {
            break;
        }
        std::optional<Response> reply = store::unmarshal_response(*frame);
        if (!reply) {
            break;
        }
        if (reply->client_id == client_id_ && reply->seq_no == request.seq_no) {
            return reply;
        }
    }
    drop_connection(server);
    return std::nullopt;
}

Socket *Client::connection_to(std::uint32_t server) {
    Socket &socket = connections_[server];
    if (!socket.valid()) {
        const ServerInfo &info = config_.servers[server];
        std::optional<Socket> fresh = connector_.connect_to(info.host, info.port);
        if (!fresh) {
            return nullptr;
        }
        socket = std::move(*fresh);
    }
    return &socket;
}

void Client::drop_connection(std::uint32_t server) {
    connections_[server] = Socket();
}

} // namespace backchannel::client
