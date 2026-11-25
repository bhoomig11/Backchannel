#ifndef BACKCHANNEL_RECORD_H
#define BACKCHANNEL_RECORD_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "../protocol/messages.h"

namespace backchannel::client {

// Layout: sender_len u8 | text_len u16 | client_id u64 | seq u64 | sender | text
// Integers are big-endian
struct ChatMessage {
    std::string sender;
    std::string text;
    std::uint64_t client_id;
    std::uint64_t seq;
};

inline constexpr std::size_t kRecordHeaderSize = 19;

// nullopt: empty sender or text, or the record exceeds Value::capacity
std::optional<store::Value> encode_record(const ChatMessage &message);

// nullopt: the history is corrupt
std::optional<std::vector<ChatMessage>> decode_history(const std::string &history);

} // namespace backchannel::client

#endif // BACKCHANNEL_RECORD_H
