#include "record.h"

#include <utility>

namespace backchannel::client {

namespace {

void put_u16(std::string &out, std::uint16_t value) {
    out.push_back(static_cast<char>(value >> 8));
    out.push_back(static_cast<char>(value));
}

void put_u64(std::string &out, std::uint64_t value) {
    for (int shift = 56; shift >= 0; shift -= 8) {
        out.push_back(static_cast<char>(value >> shift));
    }
}

// Reads n big-endian bytes at pos. The caller checks bounds.
std::uint64_t get_be(const std::string &in, std::size_t pos, std::size_t n) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < n; ++i) {
        value = (value << 8) | static_cast<unsigned char>(in[pos + i]);
    }
    return value;
}

} // namespace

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
    out.push_back(static_cast<char>(message.sender.size()));
    put_u16(out, static_cast<std::uint16_t>(message.text.size()));
    put_u64(out, message.client_id);
    put_u64(out, message.seq);
    out += message.sender;
    out += message.text;
    return store::Value::from(std::move(out));
}

std::optional<std::vector<ChatMessage>> decode_history(const std::string &history) {
    std::vector<ChatMessage> messages;
    std::size_t pos = 0;

    while (pos < history.size()) {
        if (history.size() - pos < kRecordHeaderSize) {
            return std::nullopt;
        }
        std::size_t sender_len = get_be(history, pos, 1);
        std::size_t text_len = get_be(history, pos + 1, 2);
        std::size_t body = pos + kRecordHeaderSize;

        if (sender_len == 0 || text_len == 0 ||
            kRecordHeaderSize + sender_len + text_len > store::Value::capacity ||
            history.size() - body < sender_len + text_len) {
            return std::nullopt;
        }

        ChatMessage message;
        message.client_id = get_be(history, pos + 3, 8);
        message.seq = get_be(history, pos + 11, 8);
        message.sender = history.substr(body, sender_len);
        message.text = history.substr(body + sender_len, text_len);
        messages.push_back(std::move(message));

        pos = body + sender_len + text_len;
    }
    return messages;
}

} // namespace backchannel::client
