#include "gravity/core/clock.h"

#include <chrono>

namespace {

uint64_t default_monotonic_ms(void*) {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

int64_t default_wall_epoch_sec(void*) {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return static_cast<int64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(now).count());
}

const GravityClockPort kDefaultClockPort = {
    &default_monotonic_ms,
    &default_wall_epoch_sec,
    nullptr,
};

} /* namespace */

extern "C" {

const GravityClockPort* gravity_default_clock_port(void) {
    return &kDefaultClockPort;
}

} /* extern "C" */
