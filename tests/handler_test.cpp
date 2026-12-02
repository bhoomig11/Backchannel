#include "protocol/shard.h"
#include "server/handler.h"
#include <cassert>
#include <cstdio>
using namespace backchannel;
using namespace backchannel::server;
using store::Request;
using store::Response;
using Status = Response::Status;

static Config two_groups() {
    std::vector<std::string> args;
    for (int i = 0; i < 6; ++i) {
        args.push_back("--server");
        args.push_back(std::to_string(i) + ":" + std::to_string(i / 3) + ":localhost:" +
                       std::to_string(7000 + i));
    }
    ConfigResult r = parse_config(args);
    assert(r.error.empty());
    return r.config;
}

// A key that hashes to the given group.
static std::string key_in(std::uint32_t group) {
    for (int c = 0;; ++c) {
        std::string key = "channel/" + std::to_string(c) + "/msgs";
        if (group_for_key(key, 2) == group) return key;
    }
}

int main() {
    Config config = two_groups();
    std::string k0 = key_in(0), k1 = key_in(1);

    // RESPONSE_OVERHEAD matches the real marshalled size.
    Response empty{1, 1, Status::ok, 0, 0, std::nullopt, ""};
    assert(store::marshal_response(empty).size() == store::RESPONSE_OVERHEAD);

    const Leadership leads{true, 0u};
    const Leadership follows{false, 0u};
    const Leadership no_leader{false, std::nullopt};
    Store store0;
    Handler leader(config, 0, store0);
    Store store1;
    Handler follower(config, 1, store1);

    Response r = leader.handle({7, 1, Request::Operation::get, k0, ""}, leads);
    assert(r.status == Status::not_found && r.client_id == 7 && r.seq_no == 1);
    assert(r.server_id == 0 && r.group_id == 0 && !r.hint);

    // An accepted append is ok, but only the applier writes the store.
    r = leader.handle({7, 2, Request::Operation::append, k0, "ab"}, leads);
    assert(r.status == Status::ok && r.value.empty());
    assert(!store0.get(k0));
    store0.append(k0, "ab");
    store0.append(k0, "cd");
    r = leader.handle({7, 4, Request::Operation::get, k0, ""}, leads);
    assert(r.status == Status::ok && r.value == "abcd");

    r = leader.handle({7, 5, Request::Operation::get, k1, ""}, leads);
    assert(r.status == Status::wrong_group && r.group_id == 0);

    r = leader.handle({7, 6, Request::Operation::append, k0, std::string(257, 'x')}, leads);
    assert(r.status == Status::too_large);
    r = leader.handle({7, 7, Request::Operation::append, k0, std::string(256, 'x')}, leads);
    assert(r.status == Status::ok);

    r = follower.handle({7, 8, Request::Operation::append, k0, "zz"}, follows);
    assert(r.status == Status::not_leader && r.hint && *r.hint == 0 && r.server_id == 1);
    assert(!store1.get(k0));  // follower stored nothing
    r = follower.handle({7, 9, Request::Operation::get, k0, ""}, no_leader);
    assert(r.status == Status::not_leader && !r.hint);  // no known leader: no hint
    r = follower.handle({7, 10, Request::Operation::get, k1, ""}, no_leader);
    assert(r.status == Status::wrong_group);  // group check comes before the leader check

    Store big;
    Handler big_leader(config, 0, big);
    std::string chunk(256, 'y');
    for (std::uint32_t n = 0; n * 256 <= store::MAX_FRAME; ++n) {
        big.append(k0, chunk);
    }
    r = big_leader.handle({7, 99, Request::Operation::get, k0, ""}, leads);
    assert(r.status == Status::history_too_large && r.value.empty());

    // check(), read() and reply() on their own.
    assert(!leader.check({7, 20, Request::Operation::get, k0, ""}, leads));
    assert(!leader.check({7, 21, Request::Operation::append, k0, "x"}, leads));
    auto rejected = follower.check({7, 22, Request::Operation::get, k0, ""}, follows);
    assert(rejected && rejected->status == Status::not_leader && rejected->hint == 0u);
    rejected = leader.check({7, 23, Request::Operation::get, k1, ""}, leads);
    assert(rejected && rejected->status == Status::wrong_group);
    rejected = leader.check({7, 24, Request::Operation::append, k0, std::string(257, 'x')}, leads);
    assert(rejected && rejected->status == Status::too_large);
    r = leader.read({7, 25, Request::Operation::get, k0, ""});
    assert(r.status == Status::ok && r.seq_no == 25 && r.value.substr(0, 4) == "abcd");
    r = follower.read({7, 26, Request::Operation::get, k0, ""});
    assert(r.status == Status::not_found && r.server_id == 1);  // read() skips the checks
    r = leader.reply({9, 27, Request::Operation::append, k0, "x"}, Status::ok);
    assert(r.client_id == 9 && r.seq_no == 27 && r.server_id == 0 && r.group_id == 0);
    assert(!r.hint && r.value.empty());

    std::puts("all handler tests passed");
}
