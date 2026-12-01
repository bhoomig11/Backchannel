#ifndef LISTENER_H
#define LISTENER_H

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
    explicit Listener(Socket listening);
    Socket socket_;
};

#endif