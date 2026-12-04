#ifndef BACKCHANNEL_CONNECTOR_H
#define BACKCHANNEL_CONNECTOR_H

#include <cstdint>
#include <optional>
#include <string>

#include "socket.h"

// Opens outgoing connections; owns none of them. The caller owns each
// returned Socket and drops it after a timeout or error.
class Connector {
  public:
    // timeout_ms bounds connect() and every send/recv on returned Sockets.
    explicit Connector(int timeout_ms);

    // host may be a hostname or a dotted IPv4 address. Empty on any failure.
    std::optional<Socket> connect_to(const std::string &host, uint16_t port) const;

  private:
    int timeout_ms_;
};

#endif // BACKCHANNEL_CONNECTOR_H
