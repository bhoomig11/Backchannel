#include "state_machine.h"

namespace backchannel::server {

void StateMachine::apply(const raft::Entry &entry) {
    if (entry.kind != raft::Entry::Kind::append) {
        return;
    }
    if (already_applied(entry.client_id, entry.seq_no)) {
        return;
    }
    store_.append(entry.key, entry.value);
    if (dedup_) {
        last_seq_[entry.client_id] = entry.seq_no;
    }
}

bool StateMachine::already_applied(std::uint64_t client_id, std::uint64_t seq_no) const {
    if (!dedup_) {
        return false;
    }
    auto it = last_seq_.find(client_id);
    return it != last_seq_.end() && seq_no <= it->second;
}

} // namespace backchannel::server
