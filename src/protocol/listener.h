#ifndef BACKCHANNEL_LISTENER_H
#define BACKCHANNEL_LISTENER_H

#include <cstdint>
#include <optional>

#include "socket.h"

// A Listener exists only if it is listening: the only way to get one is
// listen_on() so do not use a Listener after moving from it.
class Listener {
  public:
    // Empty on any failure
    static std::optional<Listener> listen_on(uint16_t port, uint8_t backlog);
    // Blocks until a client connects
    std::optional<Socket> try_accept() const;

  private:
    Socket socket_;

    explicit Listener(Socket listening);
};

#endif // BACKCHANNEL_LISTENER_H
