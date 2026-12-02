#include "protocol/fault_messages.h"
#include "protocol/messages.h"
#include <cassert>
#include <cstdio>
using namespace backchannel;
using namespace backchannel::fault;

int main() {
    // FaultControl: 1 + 4 + 4 per peer + 4 bytes.
    std::string b = marshal_fault_control({{1, 0x01020304}, 200000});
    assert(b.size() == 1 + 4 + 8 + 4);
    assert(store::message_type(b) == store::MessageType::fault_control);
    assert(b[5] == 0 && b[8] == 1 && b[9] == 1 && b[12] == 4);
    auto c = unmarshal_fault_control(b);
    assert(c && c->blocked == std::vector<std::uint32_t>({1, 0x01020304}) && c->loss_ppm == 200000);

    auto heal = unmarshal_fault_control(marshal_fault_control({{}, 0}));
    assert(heal && heal->blocked.empty() && heal->loss_ppm == 0);
    assert(unmarshal_fault_control(marshal_fault_control({{}, kAllReplies})));
    assert(!unmarshal_fault_control(marshal_fault_control({{}, kAllReplies + 1})));
    assert(!unmarshal_fault_control(
        marshal_fault_control({std::vector<std::uint32_t>(kMaxBlocked + 1, 0), 0})));
    for (std::size_t n = 0; n < b.size(); ++n) assert(!unmarshal_fault_control(b.substr(0, n)));
    assert(!unmarshal_fault_control(b + '\0'));

    // FaultReply: 1 + 4 bytes.
    std::string r = marshal_fault_reply({7});
    assert(r.size() == 5 && store::message_type(r) == store::MessageType::fault_reply);
    auto rd = unmarshal_fault_reply(r);
    assert(rd && rd->server_id == 7);
    for (std::size_t n = 0; n < r.size(); ++n) assert(!unmarshal_fault_reply(r.substr(0, n)));
    assert(!unmarshal_fault_reply(r + '\0'));

    // Each decoder rejects the other type.
    assert(!unmarshal_fault_control(r) && !unmarshal_fault_reply(b));
    std::puts("all fault message tests passed");
}
