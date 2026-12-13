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

enum GravityQuickJsDefaults {
    GRAVITY_QUICKJS_DEFAULT_MEMORY_LIMIT_BYTES = 16U * 1024U * 1024U,
    GRAVITY_QUICKJS_DEFAULT_MAX_STACK_BYTES = 512U * 1024U,
    GRAVITY_QUICKJS_DEFAULT_EVAL_TIMEOUT_MS = 2000U
};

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
