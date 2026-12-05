#ifndef GRAVITY_CORE_CLOCK_H
#define GRAVITY_CORE_CLOCK_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Dependency-Inversion clock interface for cookies, HTTP caching, HSTS,
 * CORS preflight TTLs, and the Phase 19 event loop.
 * Passing nullptr to gravity APIs selects the default std::chrono clock.
 */
typedef struct GravityClockPort {
    uint64_t (*monotonic_ms)(void* user_ctx);
    int64_t (*wall_epoch_sec)(void* user_ctx);
    void* user_ctx;
} GravityClockPort;

const GravityClockPort* gravity_default_clock_port(void);

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_CORE_CLOCK_H */
