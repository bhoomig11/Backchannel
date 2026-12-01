#include "server.h"

#include <cstdio>
#include <thread>
#include <utility>

#include "../protocol/listener.h"
#include "../protocol/messages.h"

namespace backchannel::server {

Server::Server(Config config, std::uint32_t me)
    : config_(std::move(config)), me_(me), handler_(config_, me_, store_) {}

int Server::run() {
    const ServerInfo &self = config_.servers[me_];
    std::optional<Listener> listener = Listener::listen_on(self.port, 128);
    if (!listener) {
        std::fprintf(stderr, "server %u: cannot listen on port %u\n", me_, self.port);
        return 1;
    }
    std::fprintf(stderr, "server %u (group %u) listening on port %u\n", me_, self.group,
                 self.port);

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
        // TODO: Raft message types get dispatched here
        if (store::message_type(*frame) != store::MessageType::client_request) {
            return;
        }
        std::optional<store::Request> request = store::unmarshal_request(*frame);
        if (!request) {
            return;
        }

        store::Response reply;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            reply = handler_.handle(*request);
        }
        if (!store::write_frame(socket, store::marshal_response(reply))) {
            return;
        }
    }
}

} // namespace backchannel::server
