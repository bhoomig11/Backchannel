#ifndef BACKCHANNEL_STATE_MACHINE_H
#define BACKCHANNEL_STATE_MACHINE_H

#include <cstdint>
#include <unordered_map>

#include "../protocol/raft_messages.h"
#include "store.h"

namespace backchannel::server {

// The replicated state: the chat histories and the dedup table. Every replica
// applies the same committed entries in the same order, so all copies match.
// Not thread-safe: the caller locks.
class StateMachine {
  public:
    explicit StateMachine(bool dedup) : dedup_(dedup) {}

    // Appends the entry's value unless its seq was already applied. Ignores a noop.
    void apply(const raft::Entry &entry);

    // A client sends one request at a time, and a retry keeps its seq, so a seq
    // at or below the last applied one is a duplicate. Always false with dedup off.
    bool already_applied(std::uint64_t client_id, std::uint64_t seq_no) const;

    const Store &store() const { return store_; }
    bool dedup() const { return dedup_; }

  private:
    bool dedup_;
    Store store_;
    std::unordered_map<std::uint64_t, std::uint64_t> last_seq_;  // client_id -> seq_no
};

} // namespace backchannel::server

#endif // BACKCHANNEL_STATE_MACHINE_H
