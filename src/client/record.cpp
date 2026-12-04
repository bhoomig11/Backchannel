#include "record.h"

#include <utility>

#include "../protocol/wire.h"

namespace backchannel::client {

std::optional<store::Value> encode_record(const ChatMessage &message) {
    if (message.sender.empty() || message.text.empty()) {
        return std::nullopt;
    }
    std::size_t size = kRecordHeaderSize + message.sender.size() + message.text.size();
    if (size > store::Value::capacity) {
        return std::nullopt;
    }

    std::string out;
    out.reserve(size);
    wire::put(out, static_cast<std::uint8_t>(message.sender.size()));
    wire::put(out, static_cast<std::uint16_t>(message.text.size()));
    wire::put(out, message.client_id);
    wire::put(out, message.seq);
    out += message.sender;
    out += message.text;
    return store::Value::from(std::move(out));
}

std::optional<std::vector<ChatMessage>> decode_history(const std::string &history) {
    std::vector<ChatMessage> messages;
    wire::Reader in(history);
    while (!in.done()) {
        std::uint8_t sender_len;
        std::uint16_t text_len;
        ChatMessage message;
        if (!in.get(sender_len) || !in.get(text_len) || !in.get(message.client_id) ||
            !in.get(message.seq) || sender_len == 0 || text_len == 0 ||
            kRecordHeaderSize + sender_len + text_len > store::Value::capacity ||
            !in.get_raw(message.sender, sender_len) || !in.get_raw(message.text, text_len)) {
            return std::nullopt;
        }
        messages.push_back(std::move(message));
    }
    return messages;
}

} // namespace backchannel::client
