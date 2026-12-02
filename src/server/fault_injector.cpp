#include "fault_injector.h"

#include <algorithm>
#include <cstdio>
#include <utility>

#include "../protocol/fault_messages.h"

namespace backchannel::server {

void FaultInjector::set(std::vector<std::uint32_t> blocked, std::uint32_t loss_ppm) {
    std::lock_guard<std::mutex> lock(mutex_);
    blocked_ = std::move(blocked);
    loss_ppm_ = loss_ppm;
}

bool FaultInjector::blocked(std::uint32_t peer) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return std::find(blocked_.begin(), blocked_.end(), peer) != blocked_.end();
}

bool FaultInjector::drop_reply() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (loss_ppm_ == 0) {
        return false;
    }
    std::uniform_int_distribution<std::uint32_t> draw(0, fault::kAllReplies - 1);
    return draw(rng_) < loss_ppm_;
}

std::string FaultInjector::describe() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::string peers;
    for (std::uint32_t id : blocked_) {
        peers += (peers.empty() ? "" : ",") + std::to_string(id);
    }
    char loss[32];
    std::snprintf(loss, sizeof(loss), "%.1f%%", static_cast<double>(loss_ppm_) / 10000);
    return "blocked " + (peers.empty() ? std::string("none") : peers) + "; reply loss " + loss;
}

} // namespace backchannel::server
