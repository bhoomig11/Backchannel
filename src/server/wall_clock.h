#ifndef BACKCHANNEL_WALL_CLOCK_H
#define BACKCHANNEL_WALL_CLOCK_H

#include <chrono>

namespace backchannel::server {

// Seconds since the epoch, for log lines. The experiment analysis compares the
// times of one server's lines, so they all come from the same clock.
inline double wall_seconds() {
    using namespace std::chrono;
    return duration<double>(system_clock::now().time_since_epoch()).count();
}

} // namespace backchannel::server

#endif // BACKCHANNEL_WALL_CLOCK_H
