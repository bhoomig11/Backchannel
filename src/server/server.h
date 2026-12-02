#ifndef BACKCHANNEL_SERVER_H
#define BACKCHANNEL_SERVER_H

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>

#include "../protocol/config.h"
#include "../protocol/socket.h"
#include "handler.h"
#include "raft.h"
#include "raft_log.h"
#include "store.h"

namespace backchannel::server {

// One replica: listens on its port and serves each connection on its own thread.
// Client requests go to the Handler, Raft RPCs to Raft.
class Server {
  public:
    Server(Config config, std::uint32_t me, RaftLog log, RaftOptions options = {});

    // Returns 1 if the port cannot be opened; otherwise never returns.
    int run();

  private:
    static constexpr int kIdleTimeoutMs = 30000;

    Config config_;
    std::uint32_t me_;
    std::mutex mutex_;  // guards raft_, handler_ and store_
    Store store_;
    Raft raft_;         // refers to config_, mutex_ and store_, so declared after them
    Handler handler_;   // refers to config_ and store_

    void apply(const raft::Entry &entry);
    void serve(Socket socket);
    // The reply payload, or nullopt to close the connection.
    std::optional<std::string> dispatch(const std::string &frame);
};

} // namespace backchannel::server

#endif // BACKCHANNEL_SERVER_H
