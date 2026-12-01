#include <cassert>
#include <cerrno>
#include <sys/socket.h>
#include <sys/time.h>
#include <utility>

#include "socket.h"

static bool set_fd_timeouts(int fd, int ms) {
    timeval tv{ms / 1000, (ms % 1000) * 1000};
    return setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) == 0 &&
           setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) == 0;
}

bool set_timeouts(const FileDescriptor &fd, int ms) { return set_fd_timeouts(fd.get(), ms); }

bool set_timeouts(const Socket &socket, int ms) { return set_fd_timeouts(socket.Handle(), ms); }

int Socket::Handle() const { return sockfd_.get(); }

void Socket::Init(FileDescriptor sockfd) {
    assert(!sockfd_.valid() && sockfd.valid());
    sockfd_ = std::move(sockfd);
}

bool Socket::valid() const { return sockfd_.valid(); }

int send_all(const Socket &socket, const char *buffer, size_t len) {
    size_t bytes_sent = 0;
    while (bytes_sent < len) {
        // MSG_NOSIGNAL: if the peer is gone, return -1 (EPIPE) instead of
        // raising SIGPIPE, which would kill the process.
        ssize_t bytes = send(socket.Handle(), buffer + bytes_sent,
                             len - bytes_sent, MSG_NOSIGNAL);
        if (bytes < 0 && errno == EINTR) {
            continue;
        }
        if (bytes <= 0) {
            return -1;
        }
        bytes_sent += static_cast<size_t>(bytes);
    }
    return static_cast<int>(bytes_sent);
}

int recv_all(const Socket &socket, char *buffer, size_t len) {
    size_t bytes_rcvd = 0;
    while (bytes_rcvd < len) {
        ssize_t bytes =
            recv(socket.Handle(), buffer + bytes_rcvd, len - bytes_rcvd, 0);
        if (bytes < 0 && errno == EINTR) {
            continue;
        }
        if (bytes < 0) {
            return -1;
        }
        if (bytes == 0) {
            // Peer closed. Clean only if nothing of this message arrived.
            return bytes_rcvd == 0 ? 0 : -1;
        }
        bytes_rcvd += static_cast<size_t>(bytes);
    }
    return static_cast<int>(bytes_rcvd);
}
