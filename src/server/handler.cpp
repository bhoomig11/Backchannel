#include "handler.h"

#include <utility>

#include "../protocol/shard.h"

namespace backchannel::server {

using store::Request;
using store::Response;
using Status = Response::Status;

Handler::Handler(const Config &config, std::uint32_t me, Store &store)
    : config_(config), me_(me), group_(config.servers[me].group), store_(store) {}

Response Handler::handle(const Request &request, const Leadership &leadership) {
    Response reply{request.client_id, request.seq_no, Status::ok, me_, group_, std::nullopt, ""};

    if (group_for_key(request.key, config_.groups.size()) != group_) {
        reply.status = Status::wrong_group;
        return reply;
    }
    if (request.op == Request::Operation::append &&
        request.value.size() > store::Value::capacity) {
        reply.status = Status::too_large;
        return reply;
    }
    if (!leadership.is_leader) {
        reply.status = Status::not_leader;
        reply.hint = leadership.hint;
        return reply;
    }

    if (request.op == Request::Operation::append) {
        // Step 3 only: applied on the leader alone. Step 4 replicates it first.
        store_.append(request.key, request.value);
        return reply;
    }

    std::optional<std::string> history = store_.get(request.key);
    if (!history) {
        reply.status = Status::not_found;
    } else if (history->size() > store::MAX_FRAME - store::RESPONSE_OVERHEAD) {
        reply.status = Status::history_too_large;
    } else {
        reply.value = std::move(*history);
    }
    return reply;
}

} // namespace backchannel::server
