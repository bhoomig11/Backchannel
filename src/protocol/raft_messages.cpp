#include "raft_messages.h"

#include <utility>

#include "messages.h"
#include "wire.h"

namespace backchannel::raft {

namespace {

using store::MessageType;
using wire::put;
using wire::put_bool;
using wire::put_bytes;
using wire::Reader;

constexpr auto kMaxKind = static_cast<std::uint8_t>(Entry::Kind::append);

bool get_type(Reader &in, MessageType expected) {
    std::uint8_t type;
    return in.get(type) && type == static_cast<std::uint8_t>(expected);
}

// term u64 | kind u8 | client_id u64 | seq_no u64 | key (u32 len + bytes) | value (u32 len + bytes)
void put_entry(std::string &out, const Entry &entry) {
    put(out, entry.term);
    put(out, static_cast<std::uint8_t>(entry.kind));
    put(out, entry.client_id);
    put(out, entry.seq_no);
    put_bytes(out, entry.key);
    put_bytes(out, entry.value);
}

bool get_entry(Reader &in, Entry &entry) {
    std::uint8_t kind;
    if (!in.get(entry.term) || !in.get(kind) || kind > kMaxKind || !in.get(entry.client_id) ||
        !in.get(entry.seq_no) || !in.get_bytes(entry.key) || !in.get_bytes(entry.value)) {
        return false;
    }
    entry.kind = static_cast<Entry::Kind>(kind);
    return entry.kind != Entry::Kind::noop || (entry.client_id == 0 && entry.seq_no == 0 &&
                                               entry.key.empty() && entry.value.empty());
}

} // namespace

std::string encode_entry(const Entry &entry) {
    std::string out;
    put_entry(out, entry);
    return out;
}

std::optional<Entry> decode_entry(const std::string &bytes) {
    Reader in(bytes);
    Entry entry;
    if (!get_entry(in, entry) || !in.done()) {
        return std::nullopt;
    }
    return entry;
}

// type u8 | term u64 | candidate_id u32 | last_log_index u64 | last_log_term u64
std::string marshal_request_vote(const RequestVote &message) {
    std::string out;
    put(out, static_cast<std::uint8_t>(MessageType::request_vote));
    put(out, message.term);
    put(out, message.candidate_id);
    put(out, message.last_log_index);
    put(out, message.last_log_term);
    return out;
}

std::optional<RequestVote> unmarshal_request_vote(const std::string &payload) {
    Reader in(payload);
    RequestVote message;
    if (!get_type(in, MessageType::request_vote) || !in.get(message.term) ||
        !in.get(message.candidate_id) || !in.get(message.last_log_index) ||
        !in.get(message.last_log_term) || !in.done()) {
        return std::nullopt;
    }
    return message;
}

// type u8 | term u64 | granted u8
std::string marshal_vote_reply(const VoteReply &message) {
    std::string out;
    put(out, static_cast<std::uint8_t>(MessageType::vote_reply));
    put(out, message.term);
    put_bool(out, message.granted);
    return out;
}

std::optional<VoteReply> unmarshal_vote_reply(const std::string &payload) {
    Reader in(payload);
    VoteReply message;
    if (!get_type(in, MessageType::vote_reply) || !in.get(message.term) ||
        !in.get_bool(message.granted) || !in.done()) {
        return std::nullopt;
    }
    return message;
}

// type u8 | term u64 | leader_id u32 | prev_log_index u64 | prev_log_term u64
// | leader_commit u64 | count u32 | count entries
std::string marshal_append_entries(const AppendEntries &message) {
    std::string out;
    put(out, static_cast<std::uint8_t>(MessageType::append_entries));
    put(out, message.term);
    put(out, message.leader_id);
    put(out, message.prev_log_index);
    put(out, message.prev_log_term);
    put(out, message.leader_commit);
    put(out, static_cast<std::uint32_t>(message.entries.size()));
    for (const Entry &entry : message.entries) {
        put_entry(out, entry);
    }
    return out;
}

std::optional<AppendEntries> unmarshal_append_entries(const std::string &payload) {
    Reader in(payload);
    AppendEntries message;
    std::uint32_t count;
    if (!get_type(in, MessageType::append_entries) || !in.get(message.term) ||
        !in.get(message.leader_id) || !in.get(message.prev_log_index) ||
        !in.get(message.prev_log_term) || !in.get(message.leader_commit) || !in.get(count)) {
        return std::nullopt;
    }
    // No reserve(count): count comes from the wire and may be a lie.
    for (std::uint32_t i = 0; i < count; ++i) {
        Entry entry;
        if (!get_entry(in, entry)) {
            return std::nullopt;
        }
        message.entries.push_back(std::move(entry));
    }
    if (!in.done()) {
        return std::nullopt;
    }
    return message;
}

// type u8 | term u64 | success u8 | match_index u64 | conflict_index u64 | conflict_term u64
std::string marshal_append_reply(const AppendReply &message) {
    std::string out;
    put(out, static_cast<std::uint8_t>(MessageType::append_reply));
    put(out, message.term);
    put_bool(out, message.success);
    put(out, message.match_index);
    put(out, message.conflict_index);
    put(out, message.conflict_term);
    return out;
}

std::optional<AppendReply> unmarshal_append_reply(const std::string &payload) {
    Reader in(payload);
    AppendReply message;
    if (!get_type(in, MessageType::append_reply) || !in.get(message.term) ||
        !in.get_bool(message.success) || !in.get(message.match_index) ||
        !in.get(message.conflict_index) || !in.get(message.conflict_term) || !in.done()) {
        return std::nullopt;
    }
    return message;
}

} // namespace backchannel::raft
