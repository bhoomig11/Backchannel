#include "client/record.h"
#include <cassert>
#include <cstdio>
using namespace backchannel::client;
int main() {
    auto v = encode_record({"maya", "hi", 0x0102030405060708ULL, 1});
    assert(v && v->message().size() == 25);
    const std::string &b = v->message();
    assert(b[0] == 4 && b[1] == 0 && b[2] == 2 && b[3] == 1 && b[10] == 8 && b[18] == 1);
    auto w = encode_record({"bob", std::string(200, 'x'), 7, 2});
    std::string hist = v->message() + w->message();
    auto d = decode_history(hist);
    assert(d && d->size() == 2);
    assert((*d)[0].sender == "maya" && (*d)[0].text == "hi" && (*d)[0].client_id == 0x0102030405060708ULL && (*d)[0].seq == 1);
    assert((*d)[1].sender == "bob" && (*d)[1].text.size() == 200 && (*d)[1].seq == 2);
    // high bytes survive (unsigned char handling)
    auto hi = encode_record({"z", "y", ~0ULL, ~0ULL});
    auto dh = decode_history(hi->message());
    assert(dh && (*dh)[0].client_id == ~0ULL);
    // limits
    assert(!encode_record({"", "hi", 1, 1}));
    assert(!encode_record({"a", "", 1, 1}));
    assert(encode_record({"a", std::string(236, 'x'), 1, 1}));   // 19+1+236 = 256
    assert(!encode_record({"a", std::string(237, 'x'), 1, 1}));  // 257
    // corrupt histories
    assert(decode_history("") && decode_history("")->empty());
    assert(!decode_history(hist.substr(0, hist.size() - 1)));    // truncated text
    assert(!decode_history(hist.substr(0, 30)));                 // truncated header
    std::string zero = v->message(); zero[0] = 0;
    assert(!decode_history(zero));
    std::puts("all record tests passed");
}
