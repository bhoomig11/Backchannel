#ifndef BACKCHANNEL_MESSAGES_H
#define BACKCHANNEL_MESSAGES_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include "socket.h"

namespace backchannel::store {

// Largest frame either side sends or accepts, length prefix excluded.
// A frame whose length prefix exceeds this is corrupt: close the connection.
inline constexpr std::uint32_t MAX_FRAME = 4u * 1024 * 1024;  // 4 MiB

// First byte of every frame's payload.
enum class MessageType : std::uint8_t {
    client_request = 1,
    client_response = 2,
    request_vote = 3,
    vote_reply = 4,
    append_entries = 5,
    append_reply = 6,
    fault_control = 7,
    fault_reply = 8,
};

// An Append value: one encoded message record, at most 256 bytes.
// Empty for Get.
class Value {
  public:
    static std::optional<Value> from(std::string message) {
        if (message.size() > capacity) {
            return std::nullopt;
        }
        return Value{std::move(message)};
    }

    static constexpr std::size_t capacity = 256;

    const std::string &message() const { return message_; }

  private:
    Value(std::string message) : message_(std::move(message)) {}

    std::string message_;
};

struct Request {
    enum class Operation : std::uint16_t {
        append = 0,
        get = 1,
    };

    std::uint64_t client_id;  // random, fixed for the client's life
    std::uint64_t seq_no;     // starts at 1; the same on every retry
    Operation op;
    std::string key;          // opaque, e.g. "channel/42/msgs"
    std::string value;        // empty for Get; over Value::capacity -> server replies too_large
};

struct Response {
    enum class Status : std::uint16_t {
        ok = 0,
        not_found = 1,
        too_large = 2,
        not_leader = 3,
        wrong_group = 4,
        history_too_large = 5,  // reply would exceed MAX_FRAME
    };

    std::uint64_t client_id;  // copied from the request
    std::uint64_t seq_no;     // copied from the request
    Status status;
    std::uint32_t server_id;  // the server that replied
    std::uint32_t group_id;   // that server's group
    std::optional<std::uint32_t> hint;  // a leader's server id; only set on not_leader
    std::string value;        // opaque history; only meaningful for ok on Get, else empty
};

// Marshalling. Unmarshal functions return nullopt on a wrong type, bad enum value,
// truncation or trailing bytes.
std::string marshal_request(const Request &request);
std::optional<Request> unmarshal_request(const std::string &payload);
std::string marshal_response(const Response &response);
std::optional<Response> unmarshal_response(const std::string &payload);

// Bytes of a marshalled Response besides its value; a value over
// MAX_FRAME - RESPONSE_OVERHEAD cannot be sent.
inline constexpr std::uint32_t RESPONSE_OVERHEAD = 36;

// nullopt for an empty payload or an unknown type.
std::optional<MessageType> message_type(const std::string &payload);

// Framing: u32 length, then the payload, sent with one send_all.
bool write_frame(const Socket &socket, const std::string &payload);
// nullopt on error, timeout, close, or a length over MAX_FRAME: drop the connection.
std::optional<std::string> read_frame(const Socket &socket);

} // namespace backchannel::store

#endif // BACKCHANNEL_MESSAGES_H
