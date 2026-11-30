#ifndef BACKCHANNEL_SERVER_H
#define BACKCHANNEL_SERVER_H

#include <cstdint>
#include <mutex>

#include "../protocol/config.h"
#include "../protocol/socket.h"
#include "handler.h"
#include "store.h"

namespace backchannel::server {

// One replica: listens on its port and serves each connection on its own thread.
class Server {
  public:
    Server(Config config, std::uint32_t me);

    // Returns 1 if the port cannot be opened; otherwise never returns.
    int run();

  private:
    static constexpr int kIdleTimeoutMs = 30000;

    Config config_;
    std::uint32_t me_;
    Store store_;
    Handler handler_;  // refers to config_ and store_, so declared after them
    std::mutex mutex_;  // guards handler_ and store_

    void serve(Socket socket);
};

} // namespace backchannel::server

#endif // BACKCHANNEL_SERVER_H
