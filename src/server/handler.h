#ifndef BACKCHANNEL_HANDLER_H
#define BACKCHANNEL_HANDLER_H

#include <cstdint>
#include <optional>

#include "../protocol/config.h"
#include "../protocol/messages.h"
#include "raft.h"
#include "store.h"

namespace backchannel::server {

// The client request rules. Not thread-safe: the caller locks.
class Handler {
  public:
    Handler(const Config &config, std::uint32_t me, const Store &store);

    // The rejection (wrong group, too large, not leader), or nullopt if accepted.
    std::optional<store::Response> check(const store::Request &request,
                                         const Leadership &leadership) const;
    // Answers a Get from the store.
    store::Response read(const store::Request &request) const;
    // A reply to this request from this server, with no value.
    store::Response reply(const store::Request &request, store::Response::Status status) const;

    // check(), then read() for a Get or an ok for an Append, which the caller replicates.
    store::Response handle(const store::Request &request, const Leadership &leadership) const;

  private:
    const Config &config_;
    std::uint32_t me_;
    std::uint32_t group_;
    const Store &store_;
};

} // namespace backchannel::server

#endif // BACKCHANNEL_HANDLER_H
