#ifndef BACKCHANNEL_HANDLER_H
#define BACKCHANNEL_HANDLER_H

#include <cstdint>

#include "../protocol/config.h"
#include "../protocol/messages.h"
#include "store.h"

namespace backchannel::server {

// Turns one client Request into its Response. Not thread-safe: the caller locks.
class Handler {
  public:
    Handler(const Config &config, std::uint32_t me, Store &store);

    store::Response handle(const store::Request &request);

  private:
    const Config &config_;
    std::uint32_t me_;
    std::uint32_t group_;
    Store &store_;

    // Phase 2: the first server of each group leads. Raft replaces these.
    bool is_leader() const;
    std::uint32_t leader() const;
};

} // namespace backchannel::server

#endif // BACKCHANNEL_HANDLER_H
