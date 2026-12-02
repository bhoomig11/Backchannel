#ifndef BACKCHANNEL_FAULT_INJECTOR_H
#define BACKCHANNEL_FAULT_INJECTOR_H

#include <cstdint>
#include <mutex>
#include <random>
#include <string>
#include <vector>

namespace backchannel::server {

// The network faults of one server, set by fault control messages and kept in
// memory only. Thread-safe with its own mutex, so it never needs the server's.
class FaultInjector {
  public:
    void set(std::vector<std::uint32_t> blocked, std::uint32_t loss_ppm);

    // True while all Raft traffic to and from this peer must be dropped.
    bool blocked(std::uint32_t peer) const;

    // True for the share of client replies that must be dropped.
    bool drop_reply();

    std::string describe() const;  // for the log, e.g. "blocked 1,2; reply loss 20.0%"

  private:
    mutable std::mutex mutex_;
    std::vector<std::uint32_t> blocked_;
    std::uint32_t loss_ppm_ = 0;
    std::mt19937 rng_{std::random_device{}()};
};

} // namespace backchannel::server

#endif // BACKCHANNEL_FAULT_INJECTOR_H
