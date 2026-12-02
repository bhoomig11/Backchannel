// Leader election with 3 real server processes.
#include "process_cluster.h"
#include <cstdio>
using test::ProcessCluster;

int main() {
    ProcessCluster cluster(17160);
    double took = 0;

    // 1. Three servers elect exactly one leader, and the others point to it.
    for (int id = 0; id < 3; ++id) cluster.launch(id);
    int first = cluster.wait_for_leader({0, 1, 2}, &took);
    assert(first != -1);
    std::printf("1. one leader elected: server %d after %.2fs: ok\n", first, took);

    // 2. Kill the leader: the other two elect a new one.
    cluster.kill(first);
    std::vector<int> rest;
    for (int id = 0; id < 3; ++id) {
        if (id != first) rest.push_back(id);
    }
    int second = cluster.wait_for_leader(rest, &took);
    assert(second != -1 && second != first);
    std::printf("2. leader killed: server %d leads after %.2fs: ok\n", second, took);

    // 3. The old leader restarts as a follower of the new leader.
    cluster.launch(first);
    int still = cluster.wait_for_leader({0, 1, 2}, &took);
    assert(still == second);
    std::printf("3. old leader restarted: follows server %d after %.2fs: ok\n", second, took);

    // 4. With only one server left, no leader can be elected.
    int other = rest[0] == second ? rest[1] : rest[0];
    cluster.kill(second);
    cluster.kill(other);
    test::Clock::time_point start = test::Clock::now();
    while (test::Clock::now() - start < std::chrono::seconds(2)) {
        test::View v = cluster.ask(first);
        assert(v.reachable && !v.leader);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    std::puts("4. one of three servers alive: no leader for 2s: ok");

    std::puts("all raft election tests passed");
}
