#ifndef BACKCHANNEL_HANDLER_H
#define BACKCHANNEL_HANDLER_H

#include <cstdint>

#include "../protocol/config.h"
#include "../protocol/messages.h"
#include "raft.h"
#include "store.h"

namespace backchannel::server {

// Checks a client Request and answers a Get from the store. For an accepted
// Append it returns ok, and the caller replicates it. Not thread-safe: the caller locks.
class Handler {
  public:
    Handler(const Config &config, std::uint32_t me, const Store &store);

    store::Response handle(const store::Request &request, const Leadership &leadership);

  private:
    const Config &config_;
    std::uint32_t me_;
    std::uint32_t group_;
    const Store &store_;
};

} // namespace backchannel::server

#endif // BACKCHANNEL_HANDLER_H
