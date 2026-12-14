#ifndef GRAVITY_ADAPTERS_SCRIPT_QUICKJS_H
#define GRAVITY_ADAPTERS_SCRIPT_QUICKJS_H

#include "gravity/core/allocator.h"
#include "gravity/core/span.h"
#include "gravity/core/status.h"
#include "gravity/script/script.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__SANITIZE_ADDRESS__)
#define GRAVITY_INTERNAL_ASAN_ACTIVE 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define GRAVITY_INTERNAL_ASAN_ACTIVE 1
#endif
#endif

enum GravityQuickJsDefaults {
    GRAVITY_QUICKJS_DEFAULT_MEMORY_LIMIT_BYTES = 128U * 1024U * 1024U,
#ifdef GRAVITY_INTERNAL_ASAN_ACTIVE
    GRAVITY_QUICKJS_DEFAULT_MAX_STACK_BYTES = 2U * 1024U * 1024U,
#else
    GRAVITY_QUICKJS_DEFAULT_MAX_STACK_BYTES = 512U * 1024U,
#endif
    GRAVITY_QUICKJS_DEFAULT_EVAL_TIMEOUT_MS = 2000U
};
#undef GRAVITY_INTERNAL_ASAN_ACTIVE

typedef struct GravityQuickJsConfig {
    const GravityAllocator* allocator;
    size_t memory_limit_bytes;
    size_t max_stack_size_bytes;
    bool enable_console_capture;
    uint32_t eval_timeout_ms;
} GravityQuickJsConfig;

typedef struct GravityQuickJsAdapter GravityQuickJsAdapter;

GravityQuickJsConfig gravity_script_quickjs_default_config(void);

GravityStatus gravity_script_quickjs_create(const GravityQuickJsConfig* config,
                                            GravityQuickJsAdapter** out_adapter);
void gravity_script_quickjs_destroy(GravityQuickJsAdapter* adapter);

GravityScriptRuntimePort gravity_script_quickjs_runtime_port(GravityQuickJsAdapter* adapter);

GravityStrSpan gravity_script_quickjs_console_log(const GravityQuickJsAdapter* adapter);
GravityStrSpan gravity_script_quickjs_last_error(const GravityQuickJsAdapter* adapter);

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_ADAPTERS_SCRIPT_QUICKJS_H */
