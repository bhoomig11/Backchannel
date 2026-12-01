#include "client/client.h"
#include "protocol/listener.h"
#include <atomic>
#include <cassert>
#include <cstdio>
#include <ctime>
#include <map>
#include <mutex>
#include <thread>
using namespace backchannel;
using namespace backchannel::client;
using store::Request; using store::Response; using Status = Response::Status;

enum Mode { LEADER, HINT, NOHINT, SILENT, BAD_GROUP, STALE };
struct Fake { std::atomic<int> mode{LEADER}; std::atomic<int> hint{0}; std::atomic<int> received{0}; };
Fake fakes[3];
std::mutex mu; std::map<std::string, std::string> store_map; std::vector<std::uint64_t> seqs_seen;
const std::uint16_t base = 17100;

void serve(Socket sock, std::uint32_t id) {
    while (auto frame = store::read_frame(sock)) {
        auto req = store::unmarshal_request(*frame);
        assert(req);
        Fake &f = fakes[id];
        f.received++;
        { std::lock_guard<std::mutex> g(mu); seqs_seen.push_back(req->seq_no); }
        Response r{req->client_id, req->seq_no, Status::ok, id, 0, std::nullopt, ""};
        int mode = f.mode;
        if (mode == SILENT) continue;
        if (mode == HINT) { r.status = Status::not_leader; r.hint = f.hint.load(); }
        else if (mode == NOHINT) { r.status = Status::not_leader; }
        else if (mode == BAD_GROUP) { r.group_id = 7; }
        else {
            std::lock_guard<std::mutex> g(mu);
            if (req->op == Request::Operation::append) store_map[req->key] += req->value;
            else if (!store_map.count(req->key)) r.status = Status::not_found;
            else r.value = store_map[req->key];
        }
        if (mode == STALE) {
            Response old = r; old.seq_no = req->seq_no - 1; old.status = Status::not_found;
            store::write_frame(sock, store::marshal_response(old));
        }
        store::write_frame(sock, store::marshal_response(r));
    }
}
void run_server(std::uint32_t id) {
    auto l = Listener::listen_on(base + id, 16);
    assert(l);
    while (true) if (auto s = l->try_accept()) std::thread(serve, std::move(*s), id).detach();
}
Config make_config(bool dead0) {
    std::vector<std::string> a;
    for (int i = 0; i < 3; ++i) {
        a.push_back("--server");
        a.push_back(std::to_string(i) + ":0:127.0.0.1:" + std::to_string(dead0 && i == 0 ? 17199 : base + i));
    }
    auto r = parse_config(a); assert(r.error.empty()); return r.config;
}
void set(int m0, int m1, int m2, int hint = 0) {
    int m[3] = {m0, m1, m2};
    for (int i = 0; i < 3; ++i) { fakes[i].mode = m[i]; fakes[i].hint = hint; fakes[i].received = 0; }
    std::lock_guard<std::mutex> g(mu); seqs_seen.clear();
}
double since(std::chrono::steady_clock::time_point t) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
}
#define T0 auto t0 = std::chrono::steady_clock::now()
int main() {
    for (std::uint32_t i = 0; i < 3; ++i) std::thread(run_server, i).detach();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    { set(LEADER, HINT, HINT, 0);
      for (int k = 0; k < 5; ++k) { Client c(make_config(false));
        assert(c.append("1", "maya", "hi").outcome == AppendResult::Outcome::ok); }
      Client c(make_config(false));
      assert(c.append("1", "bob", "yo").outcome == AppendResult::Outcome::ok);
      int before = fakes[1].received + fakes[2].received;
      for (int k = 0; k < 10; ++k) c.append("1", "bob", "again");
      assert(fakes[1].received + fakes[2].received == before);  // leader cached
      auto g = c.get("1");
      assert(g.outcome == GetResult::Outcome::ok && g.messages.size() == 16);
      assert(g.messages[0].sender == "maya" && g.messages[5].text == "yo");
      std::puts("1. hints followed, leader cached, history decoded: ok"); }

    { set(LEADER, LEADER, LEADER);
      Client c(make_config(false));
      assert(c.get("nobody").outcome == GetResult::Outcome::not_found);
      assert(c.append("1", "", "x").outcome == AppendResult::Outcome::failed);
      assert(c.append("1", "a", std::string(300, 'x')).outcome == AppendResult::Outcome::failed);
      assert(fakes[0].received + fakes[1].received + fakes[2].received == 1);  // local checks: no send
      std::puts("2. not_found; local rejections never sent: ok"); }

    { set(SILENT, LEADER, HINT, 1); int slow = 0;
      for (int k = 0; k < 10; ++k) { Client c(make_config(false)); T0;
        assert(c.append("2", "a", "b").outcome == AppendResult::Outcome::ok);
        slow += since(t0) > 0.9; }
      assert(slow > 0);
      std::printf("3. silent server -> timeout -> next server: ok (%d/10 clients hit it)\n", slow); }

    { set(NOHINT, NOHINT, LEADER); double worst = 0; int slow = 0;
      for (int k = 0; k < 10; ++k) { Client c(make_config(false)); T0;
        assert(c.append("3", "a", "b").outcome == AppendResult::Outcome::ok);
        double t = since(t0); worst = std::max(worst, t); slow += t > 0.4; }
      assert(slow > 0);
      std::printf("4. not_leader without hint -> wait, next server: ok (%d/10 clients hit it, worst %.2fs)\n", slow, worst); }

    { set(LEADER, LEADER, LEADER);
      T0;
      for (int k = 0; k < 10; ++k) { Client c(make_config(true));
        assert(c.append("4", "a", "b").outcome == AppendResult::Outcome::ok); }
      std::printf("5. dead server (connect refused) skipped: ok (10 clients, %.2fs)\n", since(t0)); }

    { set(BAD_GROUP, BAD_GROUP, BAD_GROUP);
      Client c(make_config(false)); T0;
      assert(c.append("5", "a", "b").outcome == AppendResult::Outcome::failed);
      std::printf("6. reply from another group -> fail fast: ok (%.3fs)\n", since(t0)); }

    { set(STALE, STALE, STALE);
      Client c(make_config(false));
      c.append("6", "a", "first");
      auto g = c.get("6");
      assert(g.outcome == GetResult::Outcome::ok && g.messages.size() == 1);
      std::puts("7. stale reply with old seq discarded: ok"); }

    { set(SILENT, SILENT, SILENT);
      Client c(make_config(false)); T0;
      auto r = c.append("7", "a", "b");
      double t = since(t0);
      assert(r.outcome == AppendResult::Outcome::unknown);
      std::lock_guard<std::mutex> g(mu);
      for (auto s : seqs_seen) assert(s == seqs_seen.front());
      std::printf("8. all silent -> unknown after %.2fs, %zu attempts, all seq %llu: ok\n",
                  t, seqs_seen.size(), (unsigned long long)seqs_seen.front()); }

    // Leader dead (connect refused), followers still hint it; after 1.5 s server 2 takes over.
    { set(LEADER, HINT, HINT, 0);
      std::thread([] { std::this_thread::sleep_for(std::chrono::milliseconds(1500));
                       fakes[1].hint = 2; fakes[2].mode = LEADER; }).detach();
      Client c(make_config(true)); T0;
      assert(c.append("8", "a", "b").outcome == AppendResult::Outcome::ok);
      int sent = fakes[1].received + fakes[2].received;
      assert(sent < 20);
      std::printf("9. hint to a dead leader -> wait, no spin: ok (%d requests in %.2fs)\n", sent, since(t0)); }

    // Whole group dead: refused connects must not spin either.
    { Config dead = make_config(true);
      for (ServerInfo &s : dead.servers) s.port = 17199;
      Client c(dead); T0; std::clock_t cpu0 = std::clock();
      assert(c.append("9", "a", "b").outcome == AppendResult::Outcome::unknown);
      double cpu = double(std::clock() - cpu0) / CLOCKS_PER_SEC;
      assert(cpu < 0.5);
      std::printf("10. whole group dead -> unknown after %.2fs, %.2fs CPU, no spin: ok\n", since(t0), cpu); }
    std::puts("all client tests passed");
    std::fflush(stdout); std::_Exit(0);
}
