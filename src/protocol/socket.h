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

int send_all(const Socket &socket, const char *buffer, size_t len);
int recv_all(const Socket &socket, char *buffer, size_t len);

#endif
