#ifndef SOCKET_H
#define SOCKET_H

#include <cstddef>
#include "descriptor.h"

class Socket {
  public:
    Socket() = default;

    int Handle() const;
    void Init(FileDescriptor sockfd);
    bool valid() const;

  private:
    FileDescriptor sockfd_;
};

// Sets the same send and receive timeout on a socket fd. Takes a
// FileDescriptor so it can run before connect(), on Linux bounding it too.
bool set_timeouts(const FileDescriptor &fd, int ms);

int send_all(const Socket &socket, const char *buffer, size_t len);
int recv_all(const Socket &socket, char *buffer, size_t len);

#endif
