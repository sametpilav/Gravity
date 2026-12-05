#ifndef GRAVITY_SCRIPT_SCRIPT_H
#define GRAVITY_SCRIPT_SCRIPT_H

#include "gravity/core/allocator.h"
#include "gravity/core/span.h"
#include "gravity/core/status.h"
#include "gravity/dom/dom.h"
#include "gravity/html/html.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum GravityPreloadKind {
    GRAVITY_PRELOAD_SCRIPT = 0,
    GRAVITY_PRELOAD_STYLE,
    GRAVITY_PRELOAD_IMAGE,
    GRAVITY_PRELOAD_MODULE,
    GRAVITY_PRELOAD_OTHER
} GravityPreloadKind;

typedef struct GravityPreloadHint {
    GravityPreloadKind kind;
    GravityStrSpan url;
    GravityStrSpan base_url;
    GravityStrSpan crossorigin;
    bool is_async;
    bool is_defer;
} GravityPreloadHint;

typedef void (*GravityPreloadFn)(const GravityPreloadHint* hint, void* user_ctx);

typedef struct GravityPreloadSink {
    GravityPreloadFn emit;
    void* user_ctx;
} GravityPreloadSink;

/* WHATWG HTML §13.2.8 Speculative HTML resource pre-scanner */
GravityStatus gravity_html_speculative_scan(const char* utf8_html,
                                            size_t len,
                                            const GravityPreloadSink* sink);

typedef struct GravityScriptHostCallbacks {
    GravityStatus (*document_write)(const char* html_utf8, size_t len, void* host_ctx);
    GravityNodeId (*query_selector)(const char* selector_utf8, size_t len, void* host_ctx);
    void (*set_title)(const char* title_utf8, size_t len, void* host_ctx);
    GravityDocument* (*get_document)(void* host_ctx);
    GravityStatus (*fetch_url)(const char* url_utf8,
                               size_t url_len,
                               const char* method_utf8,
                               size_t method_len,
                               const uint8_t* body,
                               size_t body_len,
                               uint16_t* out_status,
                               const GravityAllocator* alloc,
                               GravityOwnedBuffer* out_body,
                               void* host_ctx);
    GravityStatus (*invalidate_layout)(void* host_ctx);
    void* host_ctx;
} GravityScriptHostCallbacks;

/* Dependency-inverted external JS/WASM VM adapter port */
typedef struct GravityScriptRuntimePort {
    void* (*create_vm)(const GravityScriptHostCallbacks* host, void* port_ctx);
    void (*destroy_vm)(void* vm, void* port_ctx);
    GravityStatus (*eval_script)(void* vm,
                                 const char* source_utf8,
                                 size_t source_len,
                                 const char* source_url,
                                 void* port_ctx);
    GravityStatus (*dispatch_event)(void* vm,
                                    const char* event_name,
                                    GravityNodeId target,
                                    void* port_ctx);
    void* port_ctx;
} GravityScriptRuntimePort;

typedef struct GravityScriptCoordinator GravityScriptCoordinator;

GravityStatus gravity_script_coordinator_create(const GravityScriptRuntimePort* runtime_port,
                                                const GravityScriptHostCallbacks* host_callbacks,
                                                const GravityAllocator* allocator,
                                                GravityScriptCoordinator** out_coord);
void gravity_script_coordinator_destroy(GravityScriptCoordinator* coord);

GravityStatus gravity_script_execute_inline_or_queue(GravityScriptCoordinator* coord,
                                                     const char* source_utf8,
                                                     size_t source_len,
                                                     const char* source_url,
                                                     bool is_defer,
                                                     bool is_async);
GravityStatus gravity_script_flush_deferred_and_dom_ready(GravityScriptCoordinator* coord,
                                                          GravityDocument* doc);
size_t gravity_script_executed_count(const GravityScriptCoordinator* coord);

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_SCRIPT_SCRIPT_H */
