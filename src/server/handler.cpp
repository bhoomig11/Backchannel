#include "handler.h"

#include <utility>

#include "../protocol/shard.h"

namespace backchannel::server {

using store::Request;
using store::Response;
using Status = Response::Status;

Handler::Handler(const Config &config, std::uint32_t me, const Store &store)
    : config_(config), me_(me), group_(config.servers[me].group), store_(store) {}

std::optional<Response> Handler::check(const Request &request,
                                       const Leadership &leadership) const {
    if (group_for_key(request.key, config_.groups.size()) != group_) {
        return reply(request, Status::wrong_group);
    }
    if (request.op == Request::Operation::append &&
        request.value.size() > store::Value::capacity) {
        return reply(request, Status::too_large);
    }
    if (!leadership.is_leader) {
        Response rejected = reply(request, Status::not_leader);
        rejected.hint = leadership.hint;
        return rejected;
    }
    return std::nullopt;
}

Response Handler::read(const Request &request) const {
    Response answer = reply(request, Status::ok);
    std::optional<std::string> history = store_.get(request.key);
    if (!history) {
        answer.status = Status::not_found;
    } else if (history->size() > store::MAX_FRAME - store::RESPONSE_OVERHEAD) {
        answer.status = Status::history_too_large;
    } else {
        answer.value = std::move(*history);
    }
    return answer;
}

Response Handler::reply(const Request &request, Status status) const {
    return {request.client_id, request.seq_no, status, me_, group_, std::nullopt, ""};
}

Response Handler::handle(const Request &request, const Leadership &leadership) const {
    if (std::optional<Response> rejected = check(request, leadership)) {
        return *rejected;
    }
    return request.op == Request::Operation::get ? read(request) : reply(request, Status::ok);
}

} // namespace backchannel::server
