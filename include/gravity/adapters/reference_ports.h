#ifndef GRAVITY_ADAPTERS_REFERENCE_PORTS_H
#define GRAVITY_ADAPTERS_REFERENCE_PORTS_H

#include "gravity/core/allocator.h"
#include "gravity/core/clock.h"
#include "gravity/core/jobs.h"
#include "gravity/engine/ports.h"
#include "gravity/layout/layout.h"
#include "gravity/net/net.h"
#include "gravity/paint/paint.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum GravityRefPortDefaults {
    GRAVITY_REF_HTTP_OK = 200U,
    GRAVITY_REF_HTTP_NOT_FOUND = 404U,
    GRAVITY_REF_PORT_DEFAULT_BUDGET_UNLIMITED = 0U,
    GRAVITY_REF_THREAD_POOL_AUTO_THREADS = 0U,
    GRAVITY_REF_THREAD_POOL_MAX_THREADS = 256U
};

/**
 * OS-neutral deterministic counting allocator wrapper with hard byte budget enforcement.
 */
typedef struct GravityCountingAllocatorState {
    const GravityAllocator* upstream;
    size_t max_bytes_limit;
    size_t alloc_count;
    size_t realloc_count;
    size_t free_count;
    size_t rejected_alloc_count;
    size_t live_bytes;
    size_t peak_bytes;
    GravityAllocator port;
} GravityCountingAllocatorState;

/**
 * Initialize a counting allocator delegating to `upstream` (NULL uses gravity_default_allocator).
 * `max_bytes_limit == 0` disables the upper limit check.
 */
GravityStatus gravity_ref_counting_allocator_init(GravityCountingAllocatorState* state,
                                                  const GravityAllocator* upstream,
                                                  size_t max_bytes_limit);

/**
 * OS-neutral deterministic fixed-pitch monospace UTF-8 text measurement adapter.
 */
typedef struct GravityFixedTextPortState {
    float advance_em_ratio;
    float ascent_em_ratio;
    float descent_em_ratio;
    GravityTextPort port;
} GravityFixedTextPortState;

GravityStatus gravity_ref_fixed_text_port_init(GravityFixedTextPortState* state,
                                               float advance_em_ratio,
                                               float ascent_em_ratio,
                                               float descent_em_ratio);

/**
 * OS-neutral deterministic Ahem square-metric font adapter (`1em` pitch,
 * `0.8em` ascent, `0.2em` descent) backing both `GravityTextPort` and `GravityGlyphPort`
 * for exact WPT CSS conformance without platform font dependencies.
 */
typedef struct GravityAhemFontState {
    const GravityAllocator* allocator;
    GravityTextPort text_port;
    GravityGlyphPort glyph_port;
} GravityAhemFontState;

GravityStatus gravity_ref_ahem_font_port_init(GravityAhemFontState* state,
                                              const GravityAllocator* allocator);

typedef struct GravityStaticRouteEntry {
    const char* url;
    size_t url_len;
    uint16_t status_code;
    const char* content_type;
    size_t content_type_len;
    const uint8_t* body;
    size_t body_len;
} GravityStaticRouteEntry;

/**
 * OS-neutral static table transport adapter (e.g., offline bundle or deterministic test harness).
 */
typedef struct GravityStaticTransportState {
    const GravityStaticRouteEntry* routes;
    size_t route_count;
    size_t request_count;
    const GravityAllocator* allocator;
    GravityTransportPort port;
} GravityStaticTransportState;

GravityStatus gravity_ref_static_transport_init(GravityStaticTransportState* state,
                                                const GravityStaticRouteEntry* routes,
                                                size_t route_count,
                                                const GravityAllocator* allocator);

/**
 * Opaque C++23 parallel worker pool backing `GravityJobSystemPort`.
 * Pass `worker_count == GRAVITY_REF_THREAD_POOL_AUTO_THREADS` (0) to match CPU hardware threads.
 */
typedef struct GravityThreadPool GravityThreadPool;

GravityStatus gravity_ref_thread_pool_create(uint32_t worker_count,
                                             const GravityAllocator* allocator,
                                             GravityThreadPool** out_pool);
void gravity_ref_thread_pool_destroy(GravityThreadPool* pool);
GravityJobSystemPort gravity_ref_thread_pool_port(GravityThreadPool* pool);
uint32_t gravity_ref_thread_pool_worker_count(const GravityThreadPool* pool);

/**
 * Deterministic manual clock adapter backing `GravityClockPort`.
 */
typedef struct GravityManualClockState {
    uint64_t monotonic_ms;
    int64_t wall_epoch_sec;
    GravityClockPort port;
} GravityManualClockState;

GravityStatus gravity_ref_manual_clock_init(GravityManualClockState* state,
                                            uint64_t initial_ms,
                                            int64_t initial_epoch_sec);

/**
 * Software reference Canvas2D renderer backing `GravityCanvas2DPort`.
 */
GravityCanvas2DPort gravity_ref_canvas2d_port(const GravityAllocator* allocator);

/**
 * Lightweight WebAssembly 1.0 stack-machine interpreter backing `GravityWasmPort`.
 */
GravityWasmPort gravity_ref_wasm_port(const GravityAllocator* allocator);

/**
 * ThreadPool-backed Web Worker DIP port (`GravityWorkerPort`).
 * Forward-declared runtime port avoids linking gravity_script unless provided.
 */
struct GravityScriptRuntimePort;
typedef struct GravityRefWorkerPoolPortState GravityRefWorkerPoolPortState;

GravityStatus gravity_ref_worker_port_create(GravityThreadPool* pool,
                                             const struct GravityScriptRuntimePort* runtime_port,
                                             const GravityAllocator* allocator,
                                             GravityRefWorkerPoolPortState** out_state);
void gravity_ref_worker_port_destroy(GravityRefWorkerPoolPortState* state);
GravityWorkerPort gravity_ref_worker_port(GravityRefWorkerPoolPortState* state);

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_ADAPTERS_REFERENCE_PORTS_H */
