#ifndef BACKCHANNEL_SERVER_H
#define BACKCHANNEL_SERVER_H

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>

#include "../protocol/config.h"
#include "../protocol/socket.h"
#include "handler.h"
#include "fault_injector.h"
#include "raft.h"
#include "raft_log.h"
#include "state_machine.h"

namespace backchannel::server {

struct ServerOptions {
    bool batch = false;  // see RaftOptions
    bool dedup = true;   // off only for the Experiment 3 control run
    bool unsafe_reads = false;  // see RaftOptions; only for the Experiment 4 control run
    std::uint32_t reply_loss_ppm = 0;  // a lossy network for the server's whole life (Experiment 3)
};

// One replica: listens on its port and serves each connection on its own thread.
// Client requests go to the Handler, Raft RPCs to Raft.
class Server {
  public:
    Server(Config config, std::uint32_t me, RaftLog log, ServerOptions options = {});

    // Returns 1 if the port cannot be opened; otherwise never returns.
    int run();

  private:
    static constexpr int kIdleTimeoutMs = 30000;

    Config config_;
    std::uint32_t me_;
    std::mutex mutex_;     // guards state_, raft_ and handler_
    FaultInjector faults_;
    StateMachine state_;
    Raft raft_;            // refers to config_, mutex_, faults_ and state_, so declared after them
    Handler handler_;      // refers to config_ and state_

    void serve(Socket socket);
    // The reply payload, or nullopt to close the connection.
    std::optional<std::string> dispatch(const std::string &frame);
};

} // namespace backchannel::server

#endif // BACKCHANNEL_SERVER_H
