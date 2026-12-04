#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <netinet/in.h>
#include <sys/socket.h>
#include <thread>
#include <utility>

#include "listener.h"

static sockaddr_in build_addr(uint16_t port) {
    sockaddr_in addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    return addr;
}

Listener::Listener(Socket listening) : socket_(std::move(listening)) {}

std::optional<Listener> Listener::listen_on(uint16_t port, uint8_t backlog) {
    FileDescriptor fd(::socket(AF_INET, SOCK_STREAM, 0));
    if (!fd.valid()) {
        perror("ERROR: failed to create socket");
        return std::nullopt;
    }

    int reuse = 1;
    if (::setsockopt(fd.get(), SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0) {
        perror("ERROR: failed to set SO_REUSEADDR");
        return std::nullopt;
    }

    sockaddr_in addr = build_addr(port);
    if (::bind(fd.get(), reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0) {
        perror("ERROR: failed to bind");
        return std::nullopt;
    }
    if (::listen(fd.get(), backlog) < 0) {
        perror("ERROR: failed to listen");
        return std::nullopt;
    }

    Socket listening;
    listening.init(std::move(fd));
    return Listener(std::move(listening));
}

std::optional<Socket> Listener::try_accept() const {
    int sockfd;
    do {
        sockfd = ::accept(socket_.handle(), nullptr, nullptr);
    } while (sockfd < 0 && errno == EINTR);

    if (sockfd < 0) {
        int err = errno;
        perror("ERROR: failed to accept");
        if (err == EMFILE || err == ENFILE) {
            // Out of fds: accept would fail instantly again, so back off
            // instead of letting the caller's loop spin.
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        return std::nullopt;
    }

    Socket socket;
    socket.init(FileDescriptor(sockfd));
    return socket;
}
