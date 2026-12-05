#ifndef GRAVITY_CORE_JOBS_H
#define GRAVITY_CORE_JOBS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*GravityParallelForFn)(size_t start_index,
                                     size_t end_index,
                                     uint32_t worker_index,
                                     void* task_ctx);

/**
 * Dependency-Inversion port for parallel range execution across host workers.
 * Core engine libraries (`gravity_paint`, `gravity_page`) NEVER spawn threads;
 * callers inject concurrency through this port.
 */
typedef struct GravityJobSystemPort {
    void (*parallel_for)(size_t count,
                         size_t min_grain,
                         GravityParallelForFn fn,
                         void* task_ctx,
                         void* port_ctx);
    uint32_t (*worker_count)(void* port_ctx);
    void* port_ctx;
} GravityJobSystemPort;

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_CORE_JOBS_H */
