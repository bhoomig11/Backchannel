#include <cassert>
#include <sys/socket.h>
#include <sys/time.h>
#include <utility>

#include "socket.h"

bool set_timeouts(const FileDescriptor &fd, int ms) {
    timeval tv{ms / 1000, (ms % 1000) * 1000};
    return setsockopt(fd.get(), SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) == 0 &&
           setsockopt(fd.get(), SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) == 0;
}

int Socket::Handle() const { return sockfd_.get(); }

void Socket::Init(FileDescriptor sockfd) {
    assert(!sockfd_.valid() && sockfd.valid());
    sockfd_ = std::move(sockfd);
}

bool Socket::valid() const { return sockfd_.valid(); }

int send_all(const Socket &socket, const char *buffer, size_t len) {
    int bytes_sent = 0;
    while (bytes_sent < static_cast<int>(len)) {
        int bytes =
            send(socket.Handle(), buffer + bytes_sent, len - bytes_sent, 0);
        if (bytes == -1) {
            return -1;
        }
        bytes_sent += bytes;
    }
    return bytes_sent;
}

int recv_all(const Socket &socket, char *buffer, size_t len) {
    int bytes_rcvd = 0;
    while (bytes_rcvd < static_cast<int>(len)) {
        int bytes =
            recv(socket.Handle(), buffer + bytes_rcvd, len - bytes_rcvd, 0);
        if (bytes == -1) {
            return -1;
        } else if (bytes == 0) {
            break;
        }
        bytes_rcvd += bytes;
    }
    return bytes_rcvd;
}
