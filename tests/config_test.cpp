#include "protocol/config.h"
#include <cassert>
#include <cstdio>
using namespace backchannel;
using A = std::vector<std::string>;
static A six(A extra = {}) {
    A a = {"--server","3:1:linux-074:7000","--server","0:0:linux-071:7000","--server","1:0:linux-072:7000",
           "--server","2:0:linux-073:7000","--server","4:1:linux-075:7000","--server","5:1:linux-076:7000"};
    a.insert(a.end(), extra.begin(), extra.end());
    return a;
}
static void bad(A a, const char *label) {
    auto r = parse_config(a);
    assert(!r.error.empty());
    std::printf("  %-18s -> %s\n", label, r.error.c_str());
}
int main() {
    auto r = parse_config(six({"--me", "5", "--threads", "4"}));
    assert(r.error.empty() && r.me && *r.me == 5);
    assert(r.config.servers.size() == 6 && r.config.groups.size() == 2);
    assert(r.config.servers[3].host == "linux-074" && r.config.servers[3].group == 1 && r.config.servers[3].port == 7000);
    assert((r.config.groups[0] == std::vector<std::uint32_t>{0,1,2}));
    assert((r.config.groups[1] == std::vector<std::uint32_t>{3,4,5}));
    auto c = parse_config(six());
    assert(c.error.empty() && !c.me);
    std::puts("valid configs ok; rejected:");
    bad({}, "empty");
    bad(six({"--me"}), "--me no value");
    bad(six({"--me", "9"}), "--me not in list");
    bad(six({"--me", "1", "--me", "2"}), "repeated --me");
    bad(six({"--server", "6:2:h:1"}), "group of 1");
    bad({"--server","0:0:h:1","--server","0:0:h:2","--server","2:0:h:3"}, "duplicate id");
    bad({"--server","0:0:h:1","--server","1:0:h:2","--server","5:0:h:3"}, "id gap");
    bad({"--server","0:0:h:1","--server","1:0:h:2","--server","2:2:h:3"}, "group gap");
    bad({"--server","0:0:h:70000"}, "port too big");
    bad({"--server","0:0::7000"}, "empty host");
    bad({"--server","0:0:h"}, "3 parts");
    bad({"--server","x:0:h:1"}, "non-numeric id");
    bad({"--server","-1:0:h:1"}, "negative id");
    std::puts("all config tests passed");
}
