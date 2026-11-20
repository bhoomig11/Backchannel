#include "socket.h"

#include <sys/socket.h>
#include <sys/time.h>
#include <netdb.h>
#include <cerrno>

bool Socket::connect_to(const std::string& host, int port, int timeout_ms) {
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (::getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0)
        return false;

    fd = FileDescriptor(::socket(res->ai_family, res->ai_socktype, 0));
    bool ok = fd.valid() && set_timeouts(timeout_ms) &&
              ::connect(fd.get(), res->ai_addr, res->ai_addrlen) == 0;
    ::freeaddrinfo(res);
    if (!ok) close();
    return ok;
}

bool Socket::send_all(const char* buf, size_t len) {
    while (len > 0) {
        ssize_t n = ::send(fd.get(), buf, len, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { close(); return false; }
        buf += n; len -= n;
    }
    return true;
}

bool Socket::recv_all(char* buf, size_t len) {
    while (len > 0) {
        ssize_t n = ::recv(fd.get(), buf, len, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { close(); return false; }   // 0 = peer closed, <0 = timeout/error
        buf += n; len -= n;
    }
    return true;
}

void Socket::close() { fd = FileDescriptor(); }

bool Socket::set_timeouts(int ms) {
    timeval tv{ms / 1000, (ms % 1000) * 1000};
    return ::setsockopt(fd.get(), SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) == 0 &&
           ::setsockopt(fd.get(), SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) == 0;
}
