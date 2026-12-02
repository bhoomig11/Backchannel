#include "protocol/messages.h"
#include "protocol/raft_messages.h"
#include <cassert>
#include <cstdio>
using namespace backchannel;
using namespace backchannel::raft;
using store::MessageType;

static Entry append_entry(std::uint64_t term, std::string key, std::string value) {
    return {term, Entry::Kind::append, 0xA1A2A3A4A5A6A7A8ULL, 42, std::move(key), std::move(value)};
}

static Entry noop(std::uint64_t term) {
    return {term, Entry::Kind::noop, 0, 0, "", ""};
}

static bool same(const Entry &a, const Entry &b) {
    return a.term == b.term && a.kind == b.kind && a.client_id == b.client_id &&
           a.seq_no == b.seq_no && a.key == b.key && a.value == b.value;
}

// Every strict prefix and one trailing byte must be rejected.
template <typename F>
static void rejects_bad_lengths(const std::string &bytes, F decode) {
    for (std::size_t n = 0; n < bytes.size(); ++n) {
        assert(!decode(bytes.substr(0, n)));
    }
    assert(!decode(bytes + '\0'));
}

int main() {
    // Entry: 8 + 1 + 8 + 8 + 4 + 4 = 33 bytes of overhead, big-endian.
    Entry e = append_entry(0x0102030405060708ULL, std::string("k\0ey", 4), "v\xff");
    std::string eb = encode_entry(e);
    assert(eb.size() == ENTRY_OVERHEAD + 4 + 2);
    assert(eb[0] == 1 && eb[7] == 8 && eb[8] == 1);
    auto ed = decode_entry(eb);
    assert(ed && same(*ed, e));
    rejects_bad_lengths(eb, [](const std::string &b) { return decode_entry(b); });
    auto nd = decode_entry(encode_entry(noop(3)));
    assert(nd && same(*nd, noop(3)));

    std::string bad_kind = eb;
    bad_kind[8] = 2;
    assert(!decode_entry(bad_kind));
    Entry n1 = noop(1);
    n1.client_id = 1;
    assert(!decode_entry(encode_entry(n1)));
    Entry n2 = noop(1);
    n2.seq_no = 1;
    assert(!decode_entry(encode_entry(n2)));
    Entry n3 = noop(1);
    n3.key = "k";
    assert(!decode_entry(encode_entry(n3)));
    Entry n4 = noop(1);
    n4.value = "v";
    assert(!decode_entry(encode_entry(n4)));

    // RequestVote: 1 + 8 + 4 + 8 + 8 = 29 bytes.
    RequestVote rv{~0ULL, 0x01020304, 17, 5};
    std::string rvb = marshal_request_vote(rv);
    assert(rvb.size() == 29);
    assert(store::message_type(rvb) == MessageType::request_vote);
    assert(rvb[9] == 1 && rvb[12] == 4);
    auto rvd = unmarshal_request_vote(rvb);
    assert(rvd && rvd->term == ~0ULL && rvd->candidate_id == 0x01020304 &&
           rvd->last_log_index == 17 && rvd->last_log_term == 5);
    rejects_bad_lengths(rvb, [](const std::string &b) { return unmarshal_request_vote(b); });

    // VoteReply: 1 + 8 + 1 = 10 bytes.
    for (bool granted : {false, true}) {
        std::string vb = marshal_vote_reply({9, granted});
        assert(vb.size() == 10);
        assert(store::message_type(vb) == MessageType::vote_reply);
        auto vd = unmarshal_vote_reply(vb);
        assert(vd && vd->term == 9 && vd->granted == granted);
        rejects_bad_lengths(vb, [](const std::string &b) { return unmarshal_vote_reply(b); });
    }
    std::string bad_bool = marshal_vote_reply({9, true});
    bad_bool[9] = 2;
    assert(!unmarshal_vote_reply(bad_bool));

    // AppendEntries: 1 + 8 + 4 + 8 + 8 + 8 + 4 = 41 bytes without entries.
    AppendEntries hb{4, 2, 10, 3, 9, {}};
    std::string hbb = marshal_append_entries(hb);
    assert(hbb.size() == 41);
    assert(store::message_type(hbb) == MessageType::append_entries);
    auto hbd = unmarshal_append_entries(hbb);
    assert(hbd && hbd->term == 4 && hbd->leader_id == 2 && hbd->prev_log_index == 10 &&
           hbd->prev_log_term == 3 && hbd->leader_commit == 9 && hbd->entries.empty());

    AppendEntries ae{4, 2, 10, 3, 9, {noop(4), e, append_entry(4, "channel/1/msgs", "hi")}};
    std::string aeb = marshal_append_entries(ae);
    assert(aeb.size() == 41 + 33 + eb.size() + 33 + 14 + 2);
    auto aed = unmarshal_append_entries(aeb);
    assert(aed && aed->entries.size() == 3);
    for (std::size_t i = 0; i < 3; ++i) {
        assert(same(aed->entries[i], ae.entries[i]));
    }
    rejects_bad_lengths(aeb, [](const std::string &b) { return unmarshal_append_entries(b); });

    // A count larger than the entries sent is truncation, not a crash.
    std::string big_count = hbb;
    big_count[37] = '\x7f';
    assert(!unmarshal_append_entries(big_count));
    // A bad entry inside the batch fails the whole message.
    std::string bad_entry = marshal_append_entries({4, 2, 10, 3, 9, {n1}});
    assert(!unmarshal_append_entries(bad_entry));

    // AppendReply: 1 + 8 + 1 + 8 + 8 + 8 = 34 bytes.
    AppendReply ar{7, false, 0, 12, 6};
    std::string arb = marshal_append_reply(ar);
    assert(arb.size() == 34);
    assert(store::message_type(arb) == MessageType::append_reply);
    auto ard = unmarshal_append_reply(arb);
    assert(ard && ard->term == 7 && !ard->success && ard->match_index == 0 &&
           ard->conflict_index == 12 && ard->conflict_term == 6);
    auto ok = unmarshal_append_reply(marshal_append_reply({7, true, 13, 0, 0}));
    assert(ok && ok->success && ok->match_index == 13);
    rejects_bad_lengths(arb, [](const std::string &b) { return unmarshal_append_reply(b); });
    std::string bad_success = arb;
    bad_success[9] = 2;
    assert(!unmarshal_append_reply(bad_success));

    // Each decoder rejects the other types.
    assert(!unmarshal_request_vote(arb));
    assert(!unmarshal_vote_reply(rvb));
    assert(!unmarshal_append_entries(rvb));
    assert(!unmarshal_append_reply(hbb));
    assert(!store::unmarshal_request(rvb));

    // message_type: 1..8 are known, 0 and 9+ are not.
    assert(!store::message_type(std::string(1, '\0')));
    assert(store::message_type(std::string(1, '\x08')) == MessageType::fault_reply);
    assert(!store::message_type(std::string(1, '\x09')));
    assert(!store::message_type(""));

    std::puts("all raft message tests passed");
}
