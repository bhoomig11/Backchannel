#include "op_log.h"

#include <cinttypes>
#include <cstdio>
#include <sstream>

namespace backchannel::client {

namespace {

std::string hex(std::uint64_t value) {
    char buffer[17];
    std::snprintf(buffer, sizeof(buffer), "%016" PRIx64, value);
    return buffer;
}

bool parse_hex(const std::string &text, std::uint64_t &out) {
    if (text.empty() || text.size() > 16) {
        return false;
    }
    out = 0;
    for (char c : text) {
        int digit;
        if (c >= '0' && c <= '9') {
            digit = c - '0';
        } else if (c >= 'a' && c <= 'f') {
            digit = c - 'a' + 10;
        } else {
            return false;
        }
        out = (out << 4) | static_cast<std::uint64_t>(digit);
    }
    return true;
}

bool parse_token(const std::string &text, Token &out) {
    std::size_t colon = text.find(':');
    if (colon == std::string::npos || !parse_hex(text.substr(0, colon), out.client_id)) {
        return false;
    }
    std::istringstream seq(text.substr(colon + 1));
    return static_cast<bool>(seq >> out.seq) && seq.peek() == EOF;
}

} // namespace

std::string format_op(const OpRecord &op) {
    std::ostringstream out;
    out << (op.kind == OpRecord::Kind::append ? 'A' : 'G') << ' ' << hex(op.client_id) << ' '
        << op.seq << ' ' << op.channel << ' ' << op.start_us << ' ' << op.end_us << ' '
        << op.outcome << ' ' << op.attempts;
    if (op.kind == OpRecord::Kind::get) {
        out << ' ' << op.length;
        for (const Token &t : op.tokens) {
            out << ' ' << hex(t.client_id) << ':' << t.seq;
        }
    }
    return out.str();
}

std::optional<OpRecord> parse_op(const std::string &line) {
    std::istringstream in(line);
    std::string kind, client_id, word;
    OpRecord op;
    if (!(in >> kind >> client_id >> op.seq >> op.channel >> op.start_us >> op.end_us >>
          op.outcome >> op.attempts) ||
        !parse_hex(client_id, op.client_id)) {
        return std::nullopt;
    }
    if (kind == "A") {
        op.kind = OpRecord::Kind::append;
        if (in >> word) {
            return std::nullopt;
        }
        return op;
    }
    if (kind != "G" || !(in >> op.length)) {
        return std::nullopt;
    }
    op.kind = OpRecord::Kind::get;
    while (in >> word) {
        Token token;
        if (!parse_token(word, token)) {
            return std::nullopt;
        }
        op.tokens.push_back(token);
    }
    if (!op.tokens.empty() && op.tokens.size() != op.length) {
        return std::nullopt;
    }
    return op;
}

} // namespace backchannel::client
