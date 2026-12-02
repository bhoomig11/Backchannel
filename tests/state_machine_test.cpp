#include "server/state_machine.h"
#include <cassert>
#include <cstdio>
using namespace backchannel;
using namespace backchannel::server;
using raft::Entry;

static Entry append(std::uint64_t client, std::uint64_t seq, std::string value) {
    return {1, Entry::Kind::append, client, seq, "k", std::move(value)};
}

int main() {
    // 1. A retry with the same seq, or an older seq, is applied once.
    {
        StateMachine sm(true);
        assert(!sm.already_applied(7, 1));
        sm.apply(append(7, 1, "a"));
        assert(sm.already_applied(7, 1) && !sm.already_applied(7, 2));
        sm.apply(append(7, 1, "a"));  // retry
        sm.apply(append(7, 2, "b"));
        sm.apply(append(7, 2, "b"));  // retry
        sm.apply(append(7, 1, "a"));  // a late copy of an older request
        assert(sm.store().get("k") == std::string("ab"));
        assert(sm.already_applied(7, 1) && sm.already_applied(7, 2));
    }

    // 2. Seqs need not be consecutive: a Get also uses a seq but is never applied.
    {
        StateMachine sm(true);
        sm.apply(append(7, 1, "a"));
        sm.apply(append(7, 5, "b"));
        assert(sm.store().get("k") == std::string("ab"));
    }

    // 3. Each client has its own seqs.
    {
        StateMachine sm(true);
        sm.apply(append(7, 1, "a"));
        sm.apply(append(8, 1, "b"));
        sm.apply(append(8, 1, "b"));
        assert(sm.store().get("k") == std::string("ab"));
        assert(sm.already_applied(8, 1) && !sm.already_applied(9, 1));
    }

    // 4. A noop changes nothing, not even the table.
    {
        StateMachine sm(true);
        sm.apply({3, Entry::Kind::noop, 0, 0, "", ""});
        assert(!sm.store().get("k") && !sm.already_applied(0, 0));
    }

    // 5. With dedup off, every copy is applied (the Experiment 3 control).
    {
        StateMachine sm(false);
        sm.apply(append(7, 1, "a"));
        sm.apply(append(7, 1, "a"));
        assert(sm.store().get("k") == std::string("aa"));
        assert(!sm.already_applied(7, 1));
    }

    std::puts("all state machine tests passed");
}
