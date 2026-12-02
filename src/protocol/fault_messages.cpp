#include "fault_messages.h"

#include "messages.h"
#include "wire.h"

namespace backchannel::fault {

namespace {

using store::MessageType;
using wire::put;
using wire::Reader;

bool get_type(Reader &in, MessageType expected) {
    std::uint8_t type;
    return in.get(type) && type == static_cast<std::uint8_t>(expected);
}

} // namespace

// type u8 | count u32 | count blocked ids u32 | loss_ppm u32
std::string marshal_fault_control(const FaultControl &message) {
    std::string out;
    put(out, static_cast<std::uint8_t>(MessageType::fault_control));
    put(out, static_cast<std::uint32_t>(message.blocked.size()));
    for (std::uint32_t id : message.blocked) {
        put(out, id);
    }
    put(out, message.loss_ppm);
    return out;
}

std::optional<FaultControl> unmarshal_fault_control(const std::string &payload) {
    Reader in(payload);
    FaultControl message;
    std::uint32_t count;
    if (!get_type(in, MessageType::fault_control) || !in.get(count) || count > kMaxBlocked) {
        return std::nullopt;
    }
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uint32_t id;
        if (!in.get(id)) {
            return std::nullopt;
        }
        message.blocked.push_back(id);
    }
    if (!in.get(message.loss_ppm) || message.loss_ppm > kAllReplies || !in.done()) {
        return std::nullopt;
    }
    return message;
}

// type u8 | server_id u32
std::string marshal_fault_reply(const FaultReply &message) {
    std::string out;
    put(out, static_cast<std::uint8_t>(MessageType::fault_reply));
    put(out, message.server_id);
    return out;
}

std::optional<FaultReply> unmarshal_fault_reply(const std::string &payload) {
    Reader in(payload);
    FaultReply message;
    if (!get_type(in, MessageType::fault_reply) || !in.get(message.server_id) || !in.done()) {
        return std::nullopt;
    }
    return message;
}

} // namespace backchannel::fault
