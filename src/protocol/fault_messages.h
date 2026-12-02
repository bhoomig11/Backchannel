#ifndef BACKCHANNEL_FAULT_MESSAGES_H
#define BACKCHANNEL_FAULT_MESSAGES_H

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace backchannel::fault {

inline constexpr std::uint32_t kAllReplies = 1000000;  // loss_ppm for 100% reply loss
inline constexpr std::uint32_t kMaxBlocked = 1024;

// Replaces all of a server's faults. No blocked peers and a zero rate heals it.
struct FaultControl {
    std::vector<std::uint32_t> blocked;  // peers whose Raft traffic is dropped, both ways
    std::uint32_t loss_ppm;              // client replies dropped, per million
};

struct FaultReply {
    std::uint32_t server_id;  // the server that applied it
};

// Unmarshal functions return nullopt on a wrong type, a rate over kAllReplies, more
// than kMaxBlocked peers, truncation or trailing bytes.
std::string marshal_fault_control(const FaultControl &message);
std::optional<FaultControl> unmarshal_fault_control(const std::string &payload);
std::string marshal_fault_reply(const FaultReply &message);
std::optional<FaultReply> unmarshal_fault_reply(const std::string &payload);

} // namespace backchannel::fault

#endif // BACKCHANNEL_FAULT_MESSAGES_H
