#ifndef BACKCHANNEL_SOCKET_H
#define BACKCHANNEL_SOCKET_H

#include <cstddef>
#include "descriptor.h"

class Socket {
  public:
    Socket() = default;

    int handle() const;
    void init(FileDescriptor sockfd);
    bool valid() const;

  private:
    FileDescriptor sockfd_;
};

// Sets the same send and receive timeout on a socket fd. Takes a
// FileDescriptor so it can run before connect(), on Linux bounding it too.
bool set_timeouts(const FileDescriptor &fd, int ms);
// Same, for an accepted or connected Socket.
bool set_timeouts(const Socket &socket, int ms);

// Sends all len bytes. Returns len, or -1 on error or timeout
// (errno is EAGAIN/EWOULDBLOCK on timeout). Never raises SIGPIPE.
int send_all(const Socket &socket, const char *buffer, size_t len);

// Receives exactly len bytes. Returns:
//   len  all bytes received
//   0    peer closed before sending any byte (clean disconnect)
//   -1   error, timeout (errno EAGAIN/EWOULDBLOCK), or peer closed mid-message
int recv_all(const Socket &socket, char *buffer, size_t len);

#endif // BACKCHANNEL_SOCKET_H
