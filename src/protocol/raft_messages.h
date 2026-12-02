#ifndef BACKCHANNEL_RAFT_MESSAGES_H
#define BACKCHANNEL_RAFT_MESSAGES_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace backchannel::raft {

// Log indexes start at 1. Index 0 is an empty sentinel with term 0.
struct Entry {
    enum class Kind : std::uint8_t {
        noop = 0,
        append = 1,
    };

    std::uint64_t term;
    Kind kind;
    std::uint64_t client_id;  // 0 for a noop
    std::uint64_t seq_no;     // 0 for a noop
    std::string key;          // empty for a noop
    std::string value;        // empty for a noop
};

struct RequestVote {
    std::uint64_t term;
    std::uint32_t candidate_id;
    std::uint64_t last_log_index;
    std::uint64_t last_log_term;
};

struct VoteReply {
    std::uint64_t term;
    bool granted;
};

// replicate log entries or send as heartbeat
struct AppendEntries {
    std::uint64_t term;
    std::uint32_t leader_id;
    std::uint64_t prev_log_index;
    std::uint64_t prev_log_term;
    std::uint64_t leader_commit;
    std::vector<Entry> entries; //empty for heartbeat
};

struct AppendReply {
    std::uint64_t term;
    bool success;
    std::uint64_t match_index;     // prev_log_index + entry count, on success
    std::uint64_t conflict_index;  // on failure: where the leader backs up to; 0 if unused
    std::uint64_t conflict_term;   // on failure: the follower's term at the conflict; 0 if unused
};

// Encoded size of an entry besides its key and value.
inline constexpr std::size_t ENTRY_OVERHEAD = 33;

// Entry encoding, also used for records in the log file. decode_entry rejects
// a bad kind, a noop with any non-empty field, truncation or trailing bytes.
std::string encode_entry(const Entry &entry);
std::optional<Entry> decode_entry(const std::string &bytes);

// Unmarshal functions return nullopt on a wrong type, a bool other than 0/1,
// a bad entry, truncation or trailing bytes.
std::string marshal_request_vote(const RequestVote &message);
std::optional<RequestVote> unmarshal_request_vote(const std::string &payload);
std::string marshal_vote_reply(const VoteReply &message);
std::optional<VoteReply> unmarshal_vote_reply(const std::string &payload);
std::string marshal_append_entries(const AppendEntries &message);
std::optional<AppendEntries> unmarshal_append_entries(const std::string &payload);
std::string marshal_append_reply(const AppendReply &message);
std::optional<AppendReply> unmarshal_append_reply(const std::string &payload);

} // namespace backchannel::raft

#endif // BACKCHANNEL_RAFT_MESSAGES_H
