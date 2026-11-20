#ifndef SOCKET_H
#define SOCKET_H

#include <cstddef>
#include <string>

#include "descriptor.h"

class Socket {
public:
    bool connect_to(const std::string& host, int port, int timeout_ms);
    bool send_all(const char* buf, size_t len);
    bool recv_all(char* buf, size_t len);
    void close();

private:
    FileDescriptor fd;

    bool set_timeouts(int ms);
};

#endif // SOCKET_H
