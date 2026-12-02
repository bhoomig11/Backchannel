#include "server.h"

#include <cstdio>
#include <thread>
#include <utility>

#include "../protocol/listener.h"
#include "../protocol/messages.h"
#include "../protocol/raft_messages.h"

namespace backchannel::server {

using store::MessageType;

Server::Server(Config config, std::uint32_t me, RaftLog log)
    : config_(std::move(config)), me_(me), raft_(config_, me_, std::move(log), mutex_),
      handler_(config_, me_, store_) {}

int Server::run() {
    const ServerInfo &self = config_.servers[me_];
    std::optional<Listener> listener = Listener::listen_on(self.port, 128);
    if (!listener) {
        std::fprintf(stderr, "server %u: cannot listen on port %u\n", me_, self.port);
        return 1;
    }
    std::fprintf(stderr, "server %u (group %u) listening on port %u\n", me_, self.group,
                 self.port);
    raft_.start();

    while (true) {
        std::optional<Socket> socket = listener->try_accept();
        if (!socket) {
            continue;
        }
        set_timeouts(*socket, kIdleTimeoutMs);
        std::thread(&Server::serve, this, std::move(*socket)).detach();
    }
}

void Server::serve(Socket socket) {
    while (std::optional<std::string> frame = store::read_frame(socket)) {
        std::optional<std::string> reply = dispatch(*frame);
        if (!reply || !store::write_frame(socket, *reply)) {
            return;
        }
    }
}

// Handles one message under the lock. The caller sends the reply after unlocking.
std::optional<std::string> Server::dispatch(const std::string &frame) {
    std::optional<MessageType> type = store::message_type(frame);
    if (type == MessageType::client_request) {
        std::optional<store::Request> request = store::unmarshal_request(frame);
        if (!request) {
            return std::nullopt;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        return store::marshal_response(handler_.handle(*request, raft_.leadership()));
    }
    if (type == MessageType::request_vote) {
        std::optional<raft::RequestVote> request = raft::unmarshal_request_vote(frame);
        if (!request || !raft_.is_peer(request->candidate_id)) {
            return std::nullopt;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        return raft::marshal_vote_reply(raft_.on_request_vote(*request));
    }
    if (type == MessageType::append_entries) {
        std::optional<raft::AppendEntries> request = raft::unmarshal_append_entries(frame);
        if (!request || !raft_.is_peer(request->leader_id)) {
            return std::nullopt;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        return raft::marshal_append_reply(raft_.on_append_entries(*request));
    }
    return std::nullopt;  // replies come back on our own connections, never here
}

} // namespace backchannel::server
