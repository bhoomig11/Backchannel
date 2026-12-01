#include <cstdint>
#include <cstdio>
#include <netdb.h>
#include <string>
#include <sys/socket.h>
#include <utility>

#include "connector.h"

Connector::Connector(int timeout_ms) : timeout_ms_(timeout_ms) {}

std::optional<Socket> Connector::connect_to(const std::string &host, uint16_t port) const {
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo *res = nullptr;
    int rc = getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res);
    if (rc != 0) {
        fprintf(stderr, "ERROR: failed to resolve %s: %s\n", host.c_str(),
                gai_strerror(rc));
        return std::nullopt;
    }

    FileDescriptor fd(socket(res->ai_family, res->ai_socktype, 0));
    bool ok = fd.valid() && set_timeouts(fd, timeout_ms_) &&
              connect(fd.get(), res->ai_addr, res->ai_addrlen) == 0;
    freeaddrinfo(res);
    if (!ok) {
        perror("ERROR: failed to connect");
        return std::nullopt;
    }

    Socket socket;
    socket.Init(std::move(fd));
    return socket;
}