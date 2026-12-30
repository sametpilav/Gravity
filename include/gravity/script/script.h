#ifndef GRAVITY_SCRIPT_SCRIPT_H
#define GRAVITY_SCRIPT_SCRIPT_H

#include "gravity/core/allocator.h"
#include "gravity/core/span.h"
#include "gravity/core/status.h"
#include "gravity/dom/dom.h"
#include "gravity/engine/ports.h"
#include "gravity/html/html.h"
#include "gravity/net/net.h"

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
GravityStatus gravity_html_speculative_scan_ex(const char* utf8_html,
                                               size_t len,
                                               bool scripting_enabled,
                                               const GravityPreloadSink* sink);
GravityStatus gravity_html_speculative_scan_bytes(const uint8_t* raw_bytes,
                                                  size_t len,
                                                  GravityStrSpan transport_label,
                                                  GravityEncodingId fallback_enc,
                                                  bool scripting_enabled,
                                                  const GravityPreloadSink* sink);

typedef enum GravityInteractionStateKind {
    GRAVITY_INTERACTION_HOVER = 0,
    GRAVITY_INTERACTION_ACTIVE = 1,
    GRAVITY_INTERACTION_FOCUS = 2,
    GRAVITY_INTERACTION_FOCUS_VISIBLE = 3,
    GRAVITY_INTERACTION_CLEAR_ALL = 4,
    GRAVITY_INTERACTION_KEYBOARD_MODALITY = 5,
    GRAVITY_INTERACTION_USER_INTERACTED = 6
} GravityInteractionStateKind;

typedef struct GravityScriptHostCallbacks {
    GravityStatus (*document_open)(void* host_ctx);
    GravityStatus (*document_write)(const char* html_utf8, size_t len, void* host_ctx);
    GravityStatus (*document_close)(void* host_ctx);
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
    uint64_t (*now_ms)(void* host_ctx);
    uint32_t (*set_timer)(uint64_t delay_ms, bool repeat, uint32_t callback_id, void* host_ctx);
    void (*clear_timer)(uint32_t timer_id, void* host_ctx);
    uint32_t (*request_animation_frame)(uint32_t callback_id, void* host_ctx);
    void (*cancel_animation_frame)(uint32_t raf_id, void* host_ctx);
    void (*queue_microtask)(uint32_t callback_id, void* host_ctx);
    GravityStatus (*begin_async_fetch)(const char* url_utf8,
                                       size_t url_len,
                                       const char* method_utf8,
                                       size_t method_len,
                                       const uint8_t* body,
                                       size_t body_len,
                                       uint32_t callback_id,
                                       void* host_ctx);
    bool (*get_bounding_rect)(GravityNodeId node, float out_xywh[4], void* host_ctx);
    bool (*get_offset_metrics)(GravityNodeId node,
                               GravityNodeId* out_offset_parent,
                               float out_ltwh[4],
                               void* host_ctx);
    bool (*get_scroll_client_metrics)(GravityNodeId node,
                                      float out_ltwh_cwch_swsh[8],
                                      void* host_ctx);
    bool (*get_computed_style_text)(GravityNodeId node,
                                    char* out_buf,
                                    size_t cap,
                                    size_t* out_len,
                                    void* host_ctx);
    bool (*get_doc_computed_style_text)(GravityDocument* doc,
                                        GravityNodeId node,
                                        char* out_buf,
                                        size_t cap,
                                        size_t* out_len,
                                        void* host_ctx);
    bool (*get_pseudo_computed_style_text)(GravityDocument* doc,
                                           GravityNodeId node,
                                           const char* pseudo_utf8,
                                           size_t pseudo_len,
                                           char* out_buf,
                                           size_t cap,
                                           size_t* out_len,
                                           void* host_ctx);
    uint64_t (*get_style_epoch)(GravityDocument* doc, void* host_ctx);
    GravityStatus (*set_adopted_stylesheets)(GravityDocument* doc,
                                             GravityNodeId scope_node,
                                             const char* const* css_texts,
                                             const size_t* css_lens,
                                             size_t count,
                                             void* host_ctx);
    bool (*get_ua_default_style_text)(GravityDocument* doc,
                                      GravityNodeId node,
                                      char* out_buf,
                                      size_t cap,
                                      size_t* out_len,
                                      void* host_ctx);
    void (*get_viewport_size)(uint32_t* out_w, uint32_t* out_h, void* host_ctx);
    void (*get_scroll_offset)(float* out_x, float* out_y, void* host_ctx);
    void (*scroll_to)(float x_px, float y_px, void* host_ctx);
    bool (*scroll_element)(GravityNodeId node, bool is_set, float* io_x, float* io_y, void* host_ctx);
    GravityStrSpan (*get_page_url)(void* host_ctx);
    void (*dispatch_form_submit)(GravityNodeId form_node, void* host_ctx);
    void (*set_focus_node)(GravityNodeId node, void* host_ctx);
    GravityNodeId (*get_focus_node)(void* host_ctx);
    const GravityCanvas2DPort* (*get_canvas_2d)(GravityNodeId canvas_elem,
                                                void** out_canvas_ctx,
                                                void* host_ctx);
    const GravityWasmPort* (*get_wasm_port)(void* host_ctx);
    const GravityWebSocketPort* (*get_websocket_port)(void* host_ctx);
    GravityStatus (*resolve_module)(const char* specifier_utf8,
                                    size_t specifier_len,
                                    const char* referrer_utf8,
                                    size_t referrer_len,
                                    const GravityAllocator* alloc,
                                    GravityOwnedBuffer* out_source,
                                    GravityOwnedBuffer* out_resolved_url,
                                    void* host_ctx);
    /* Phase 24: History, Multi-Document iframes, Workers */
    size_t (*history_length)(void* host_ctx);
    GravityStrSpan (*history_state)(void* host_ctx);
    GravityStatus (*history_push_state)(const char* state_json,
                                        size_t state_len,
                                        const char* url_utf8,
                                        size_t url_len,
                                        void* host_ctx);
    GravityStatus (*history_replace_state)(const char* state_json,
                                           size_t state_len,
                                           const char* url_utf8,
                                           size_t url_len,
                                           void* host_ctx);
    GravityStatus (*history_go)(int32_t delta, void* host_ctx);
    GravityStatus (*post_frame_message)(GravityNodeId iframe_node,
                                        bool to_parent,
                                        const char* msg_json,
                                        size_t msg_len,
                                        const char* target_origin,
                                        size_t target_origin_len,
                                        void* host_ctx);
    GravityStrSpan (*iframe_url)(GravityNodeId iframe_node, void* host_ctx);
    GravityStatus (*iframe_set_srcdoc)(GravityNodeId iframe_node,
                                       const char* html_utf8,
                                       size_t html_len,
                                       void* host_ctx);
    uint32_t (*spawn_worker)(const char* script_or_url_utf8,
                             size_t len,
                             const char* name_utf8,
                             size_t name_len,
                             void* host_ctx);
    GravityStatus (*post_worker_message)(uint32_t worker_id,
                                         const char* msg_json,
                                         size_t msg_len,
                                         void* host_ctx);
    void (*terminate_worker)(uint32_t worker_id, void* host_ctx);
    void (*worker_post_to_parent)(const char* msg_json, size_t msg_len, void* host_ctx);
    GravityNodeId (*get_current_script)(void* host_ctx);
    GravityDocument* (*get_iframe_document)(GravityNodeId iframe_node, void* host_ctx);
    GravityStatus (*iframe_doc_open)(GravityNodeId iframe_node, void* host_ctx);
    GravityStatus (*iframe_doc_write)(GravityNodeId iframe_node,
                                      const char* html_utf8,
                                      size_t html_len,
                                      void* host_ctx);
    GravityStatus (*iframe_doc_close)(GravityNodeId iframe_node, void* host_ctx);
    GravityStrSpan (*iframe_content_type)(GravityNodeId iframe_node, void* host_ctx);
    bool (*scroll_node_into_view)(GravityNodeId node, bool align_top, void* host_ctx);
    size_t (*get_client_rects)(GravityNodeId node,
                               float* out_xywh_quads,
                               size_t max_rects,
                               void* host_ctx);
    void (*notify_iframe_detach)(GravityNodeId iframe_node, void* host_ctx);
    bool (*get_bounding_rect_f64)(GravityNodeId node, double out_xywh[4], void* host_ctx);
    GravityNodeId (*hit_test)(double x_px, double y_px, void* host_ctx);
    bool (*get_doc_bounding_rect_f64)(const GravityDocument* doc,
                                      GravityNodeId node,
                                      double out_xywh[4],
                                      void* host_ctx);
    bool (*get_doc_scroll_client_metrics)(const GravityDocument* doc,
                                          GravityNodeId node,
                                          float out_ltwh_cwch_swsh[8],
                                          void* host_ctx);
    GravityStatus (*begin_async_fetch_opts)(const char* url_utf8,
                                            size_t url_len,
                                            const char* method_utf8,
                                            size_t method_len,
                                            const char* req_headers_utf8,
                                            size_t req_headers_len,
                                            const uint8_t* body,
                                            size_t body_len,
                                            uint8_t credentials_mode,
                                            uint32_t callback_id,
                                            void* host_ctx);
    bool (*register_font_bytes)(const char* family_utf8,
                                size_t family_len,
                                const uint8_t* bytes,
                                size_t byte_len,
                                const char* style_utf8,
                                size_t style_len,
                                int32_t weight,
                                const char* integrity_utf8,
                                size_t integrity_len,
                                float* out_ch_ratio,
                                float* out_lh_ratio,
                                void* host_ctx);
    const char* (*get_computed_size_keyword)(GravityDocument* doc,
                                             GravityNodeId node,
                                             const char* prop_utf8,
                                             size_t prop_len,
                                             void* host_ctx);
    void (*set_interaction_state)(GravityNodeId node,
                                  uint32_t kind,
                                  bool active,
                                  void* host_ctx);
    size_t (*get_interaction_states)(GravityNodeId* out_nodes,
                                       uint32_t* out_bits,
                                       size_t max_count,
                                       void* host_ctx);
    bool (*node_may_have_transition)(GravityDocument* doc,
                                     GravityNodeId node,
                                     void* host_ctx);
    void* host_ctx;
    /* HTML §4.12.1.1: restore document.currentScript when executing queued classic defer/async scripts. */
    void (*set_current_script)(GravityNodeId script_node, void* host_ctx);
    /* HTML §13.2.7: live document readiness ("loading", "interactive", "complete"). */
    GravityStrSpan (*get_ready_state)(void* host_ctx);
    /* CSS Font Loading 3 §4: enumerate resolved @font-face rules from external stylesheets as JSON. */
    GravityStatus (*list_font_faces)(const GravityAllocator* allocator,
                                     GravityOwnedBuffer* out_json,
                                     void* host_ctx);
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
    GravityStatus (*eval_module)(void* vm,
                                 const char* source_utf8,
                                 size_t source_len,
                                 const char* source_url,
                                 void* port_ctx);
    void (*invoke_callback)(void* vm, uint32_t callback_id, double arg0, void* port_ctx);
    void (*resolve_fetch)(void* vm,
                          uint32_t callback_id,
                          GravityStatus status,
                          uint16_t http_status,
                          const uint8_t* body,
                          size_t body_len,
                          void* port_ctx);
    void (*pump_microtasks)(void* vm, void* port_ctx);
    void (*notify_layout_observers)(void* vm, void* port_ctx);
    void (*dispatch_message)(void* vm,
                             uint32_t channel_kind, /* 0=window, 1=worker_instance, 2=worker_self, 3=popstate */
                             uint32_t worker_id,
                             const char* msg_json,
                             size_t msg_len,
                             const char* origin_utf8,
                             size_t origin_len,
                             void* port_ctx);
    void (*upgrade_custom_element)(void* vm,
                                   GravityDocument* doc,
                                   GravityNodeId node,
                                   void* port_ctx);
    GravityStatus (*dispatch_window_event)(void* vm,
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
GravityStatus gravity_script_execute_typed(GravityScriptCoordinator* coord,
                                           const char* source_utf8,
                                           size_t source_len,
                                           const char* source_url,
                                           bool is_defer,
                                           bool is_async,
                                           bool is_module);
GravityStatus gravity_script_flush_async_queue(GravityScriptCoordinator* coord);
GravityStatus gravity_script_flush_deferred_and_dom_ready(GravityScriptCoordinator* coord,
                                                          GravityDocument* doc);
void gravity_script_invoke_callback(GravityScriptCoordinator* coord,
                                    uint32_t callback_id,
                                    double arg0);
void gravity_script_resolve_fetch(GravityScriptCoordinator* coord,
                                  uint32_t callback_id,
                                  GravityStatus status,
                                  uint16_t http_status,
                                  const uint8_t* body,
                                  size_t body_len);
void gravity_script_pump_microtasks(GravityScriptCoordinator* coord);
void gravity_script_notify_layout_observers(GravityScriptCoordinator* coord);
void gravity_script_dispatch_message(GravityScriptCoordinator* coord,
                                     uint32_t channel_kind,
                                     uint32_t worker_id,
                                     const char* msg_json,
                                     size_t msg_len,
                                     const char* origin_utf8,
                                     size_t origin_len);
void gravity_script_upgrade_custom_element(GravityScriptCoordinator* coord,
                                           GravityDocument* doc,
                                           GravityNodeId node);
GravityStatus gravity_script_dispatch_dom_event(GravityScriptCoordinator* coord,
                                                const char* event_name,
                                                GravityNodeId target);
size_t gravity_script_pending_async_count(const GravityScriptCoordinator* coord);
size_t gravity_script_executed_count(const GravityScriptCoordinator* coord);

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_SCRIPT_SCRIPT_H */
