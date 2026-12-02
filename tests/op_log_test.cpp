#include "client/op_log.h"
#include <cassert>
#include <cstdio>
using namespace backchannel::client;

int main() {
    OpRecord a;
    a.kind = OpRecord::Kind::append;
    a.client_id = 0x00ab00000000ffffULL;
    a.seq = 42;
    a.channel = "17";
    a.start_us = 1764600000000001;
    a.end_us = 1764600000000999;
    a.outcome = "unknown";
    a.attempts = 3;
    std::string line = format_op(a);
    assert(line == "A 00ab00000000ffff 42 17 1764600000000001 1764600000000999 unknown 3");
    auto pa = parse_op(line);
    assert(pa && pa->kind == OpRecord::Kind::append && pa->client_id == a.client_id &&
           pa->seq == 42 && pa->channel == "17" && pa->start_us == a.start_us &&
           pa->end_us == a.end_us && pa->outcome == "unknown" && pa->attempts == 3);

    OpRecord g = a;
    g.kind = OpRecord::Kind::get;
    g.outcome = "ok";
    g.attempts = 1;
    g.length = 2;
    g.tokens = {{0xffffffffffffffffULL, 1}, {7, 18446744073709551615ULL}};
    line = format_op(g);
    assert(line == "G 00ab00000000ffff 42 17 1764600000000001 1764600000000999 ok 1 2 "
                   "ffffffffffffffff:1 0000000000000007:18446744073709551615");
    auto pg = parse_op(line);
    assert(pg && pg->kind == OpRecord::Kind::get && pg->length == 2 && pg->tokens == g.tokens);

    // A Get logged without tokens keeps only its length.
    g.tokens.clear();
    g.length = 120;
    pg = parse_op(format_op(g));
    assert(pg && pg->length == 120 && pg->tokens.empty());

    // Malformed lines.
    assert(!parse_op(""));
    assert(!parse_op("X 00ab00000000ffff 42 17 1 2 ok 1"));                // kind
    assert(!parse_op("A 00AB00000000ffff 42 17 1 2 ok 1"));                // upper-case hex
    assert(!parse_op("A 00ab00000000ffff 42 17 1 2 ok"));                  // missing attempts
    assert(!parse_op("A 00ab00000000ffff 42 17 1 2 ok 1 extra"));          // trailing field
    assert(!parse_op("G 00ab00000000ffff 42 17 1 2 ok 1"));                // missing length
    assert(!parse_op("G 00ab00000000ffff 42 17 1 2 ok 1 2 0000000000000007:1"));  // 1 of 2
    assert(!parse_op("G 00ab00000000ffff 42 17 1 2 ok 1 1 0000000000000007-1"));  // token
    assert(!parse_op("G 00ab00000000ffff 42 17 1 2 ok 1 1 0000000000000007:x"));  // seq

    std::puts("all op log tests passed");
}
