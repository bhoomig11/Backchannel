#include "protocol/shard.h"
#include <cassert>
#include <cstdio>
using namespace backchannel;
int main() {
    assert(fnv1a_64("") == 0xcbf29ce484222325ULL);
    assert(fnv1a_64("a") == 0xaf63dc4c8601ec8cULL);
    assert(fnv1a_64("foobar") == 0x85944171f73967e8ULL);
    // byte >= 0x80 must be treated as unsigned
    assert(fnv1a_64("\xff") == ((0xcbf29ce484222325ULL ^ 0xffULL) * 0x100000001b3ULL));

    for (const char *shape : {"plain", "doubled"}) {
        for (int g : {1, 2, 3}) {
            int count[3] = {0, 0, 0};
            for (int c = 0; c < 1000; ++c) {
                std::string id = std::to_string(c);
                std::string mid = std::string(shape) == "plain" ? id : id + id;
                count[group_for_key("channel/" + mid + "/msgs", g)]++;
            }
            for (int i = 0; i < g; ++i) {
                assert(count[i] > 1000 / g * 8 / 10);  // within 20% of even
            }
            std::printf("%-7s G=%d: %d %d %d\n", shape, g, count[0], count[1], count[2]);
        }
    }
    std::puts("all shard tests passed");
}
