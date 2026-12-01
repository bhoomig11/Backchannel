#include "messages.h"

namespace backchannel::store {

namespace {

// Big-endian, byte by byte.
template <typename T>
void put(std::string &out, T value) {
    for (int shift = static_cast<int>(sizeof(T) - 1) * 8; shift >= 0; shift -= 8) {
        out.push_back(static_cast<char>(value >> shift));
    }
}

void put_bytes(std::string &out, const std::string &bytes) {
    put(out, static_cast<std::uint32_t>(bytes.size()));
    out += bytes;
}

// Bounds-checked reads from a payload.
class Reader {
  public:
    explicit Reader(const std::string &in) : in_(in) {}

    template <typename T>
    bool get(T &out) {
        if (in_.size() - pos_ < sizeof(T)) {
            return false;
        }
        std::uint64_t value = 0;
        for (std::size_t i = 0; i < sizeof(T); ++i) {
            value = (value << 8) | static_cast<unsigned char>(in_[pos_++]);
        }
        out = static_cast<T>(value);
        return true;
    }

    bool get_bytes(std::string &out) {
        std::uint32_t len;
        if (!get(len) || in_.size() - pos_ < len) {
            return false;
        }
        out = in_.substr(pos_, len);
        pos_ += len;
        return true;
    }

    bool done() const { return pos_ == in_.size(); }

  private:
    const std::string &in_;
    std::size_t pos_ = 0;
};

constexpr auto kMaxOp = static_cast<std::uint16_t>(Request::Operation::get);
constexpr auto kMaxStatus = static_cast<std::uint16_t>(Response::Status::history_too_large);

} // namespace

// type u8 | client_id u64 | seq_no u64 | op u16 | key (u32 len + bytes) | value (u32 len + bytes)
std::string marshal_request(const Request &request) {
    std::string out;
    put(out, static_cast<std::uint8_t>(MessageType::client_request));
    put(out, request.client_id);
    put(out, request.seq_no);
    put(out, static_cast<std::uint16_t>(request.op));
    put_bytes(out, request.key);
    put_bytes(out, request.value);
    return out;
}

std::optional<Request> unmarshal_request(const std::string &payload) {
    Reader in(payload);
    Request request;
    std::uint8_t type;
    std::uint16_t op;
    if (!in.get(type) || type != static_cast<std::uint8_t>(MessageType::client_request) ||
        !in.get(request.client_id) || !in.get(request.seq_no) ||
        !in.get(op) || op > kMaxOp ||
        !in.get_bytes(request.key) || !in.get_bytes(request.value) || !in.done()) {
        return std::nullopt;
    }
    request.op = static_cast<Request::Operation>(op);
    return request;
}

// type u8 | client_id u64 | seq_no u64 | status u16 | server_id u32 | group_id u32
// | hint flag u8 | hint u32 (0 if no hint) | value (u32 len + bytes)
std::string marshal_response(const Response &response) {
    std::string out;
    put(out, static_cast<std::uint8_t>(MessageType::client_response));
    put(out, response.client_id);
    put(out, response.seq_no);
    put(out, static_cast<std::uint16_t>(response.status));
    put(out, response.server_id);
    put(out, response.group_id);
    put(out, static_cast<std::uint8_t>(response.hint ? 1 : 0));
    put(out, response.hint.value_or(0));
    put_bytes(out, response.value);
    return out;
}

std::optional<Response> unmarshal_response(const std::string &payload) {
    Reader in(payload);
    Response response;
    std::uint8_t type;
    std::uint16_t status;
    std::uint8_t has_hint;
    std::uint32_t hint;
    if (!in.get(type) || type != static_cast<std::uint8_t>(MessageType::client_response) ||
        !in.get(response.client_id) || !in.get(response.seq_no) ||
        !in.get(status) || status > kMaxStatus ||
        !in.get(response.server_id) || !in.get(response.group_id) ||
        !in.get(has_hint) || has_hint > 1 || !in.get(hint) ||
        !in.get_bytes(response.value) || !in.done()) {
        return std::nullopt;
    }
    response.status = static_cast<Response::Status>(status);
    if (has_hint) {
        response.hint = hint;
    }
    return response;
}

std::optional<MessageType> message_type(const std::string &payload) {
    if (payload.empty()) {
        return std::nullopt;
    }
    auto type = static_cast<std::uint8_t>(payload[0]);
    if (type != static_cast<std::uint8_t>(MessageType::client_request) &&
        type != static_cast<std::uint8_t>(MessageType::client_response)) {
        return std::nullopt;
    }
    return static_cast<MessageType>(type);
}

bool write_frame(const Socket &socket, const std::string &payload) {
    if (payload.size() > MAX_FRAME) {
        return false;
    }
    std::string frame;
    frame.reserve(sizeof(std::uint32_t) + payload.size());
    put(frame, static_cast<std::uint32_t>(payload.size()));
    frame += payload;
    return send_all(socket, frame.data(), frame.size()) == static_cast<int>(frame.size());
}

std::optional<std::string> read_frame(const Socket &socket) {
    char header[sizeof(std::uint32_t)];
    if (recv_all(socket, header, sizeof(header)) != static_cast<int>(sizeof(header))) {
        return std::nullopt;
    }
    std::uint32_t len = 0;
    for (char byte : header) {
        len = (len << 8) | static_cast<unsigned char>(byte);
    }
    if (len > MAX_FRAME) {
        return std::nullopt;
    }
    std::string payload(len, '\0');
    if (len > 0 && recv_all(socket, payload.data(), len) != static_cast<int>(len)) {
        return std::nullopt;
    }
    return payload;
}

} // namespace backchannel::store
