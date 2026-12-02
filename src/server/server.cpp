#include "server.h"

#include <cstdio>
#include <thread>
#include <utility>

#include "../protocol/listener.h"
#include "../protocol/messages.h"
#include "../protocol/raft_messages.h"

namespace backchannel::server {

using store::MessageType;
using store::Request;
using store::Response;

// Raft applies each committed entry to state_, which is the only writer of the store.
Server::Server(Config config, std::uint32_t me, RaftLog log, ServerOptions options)
    : config_(std::move(config)), me_(me), state_(options.dedup),
      raft_(config_, me_, std::move(log), mutex_, RaftOptions{options.batch, options.unsafe_reads},
            [this](const raft::Entry &entry) { state_.apply(entry); }),
      handler_(config_, me_, state_.store()) {}

int Server::run() {
    const ServerInfo &self = config_.servers[me_];
    std::optional<Listener> listener = Listener::listen_on(self.port, 128);
    if (!listener) {
        std::fprintf(stderr, "server %u: cannot listen on port %u\n", me_, self.port);
        return 1;
    }
    std::fprintf(stderr, "server %u (group %u) listening on port %u, dedup %s\n", me_,
                 self.group, self.port, state_.dedup() ? "on" : "off");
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
        std::optional<Request> request = store::unmarshal_request(frame);
        if (!request) {
            return std::nullopt;
        }
        std::unique_lock<std::mutex> lock(mutex_);
        if (std::optional<Response> rejected = handler_.check(*request, raft_.leadership())) {
            return store::marshal_response(*rejected);
        }
        if (request->op == Request::Operation::get) {
            Raft::Outcome outcome = raft_.read_barrier(lock);
            if (outcome == Raft::Outcome::timed_out) {
                return std::nullopt;
            }
            if (outcome == Raft::Outcome::not_leader) {
                Response reply = handler_.reply(*request, Response::Status::not_leader);
                reply.hint = raft_.leadership().hint;
                return store::marshal_response(reply);
            }
            return store::marshal_response(handler_.read(*request));
        }
        Response reply = handler_.reply(*request, Response::Status::ok);
        if (!state_.already_applied(request->client_id, request->seq_no)) {
            raft::Entry entry{0, raft::Entry::Kind::append, request->client_id, request->seq_no,
                              request->key, request->value};
            Raft::Outcome outcome = raft_.replicate(std::move(entry), lock);
            if (outcome == Raft::Outcome::timed_out) {
                return std::nullopt;  // unknown: the client retries with the same seq
            }
            if (outcome == Raft::Outcome::not_leader) {
                reply.status = Response::Status::not_leader;
                reply.hint = raft_.leadership().hint;
            }
        }
        return store::marshal_response(reply);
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
