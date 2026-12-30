#ifndef GRAVITY_ENGINE_PAGE_H
#define GRAVITY_ENGINE_PAGE_H

#include "gravity/core/allocator.h"
#include "gravity/core/clock.h"
#include "gravity/core/jobs.h"
#include "gravity/core/span.h"
#include "gravity/core/spec_constants.h"
#include "gravity/core/status.h"
#include "gravity/css/css.h"
#include "gravity/dom/dom.h"
#include "gravity/engine/ports.h"
#include "gravity/html/html.h"
#include "gravity/layout/layout.h"
#include "gravity/net/net.h"
#include "gravity/paint/paint.h"
#include "gravity/script/script.h"
#include "gravity/url/url.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GravityPageConfig {
    uint32_t viewport_width;
    uint32_t viewport_height;
    float root_font_px;
    bool prefers_dark_color_scheme;
    bool enable_scripting;
    bool enable_scrollbar_chrome;
    const GravityAllocator* allocator;
    GravityTransportPort transport;
    GravityTextPort text_port;
    GravityTextShapingPort shaping_port;
    GravityGlyphPort glyph_port;
    GravityFontLoaderPort font_loader_port;
    GravityImageDecoderPort image_port;
    GravityScriptRuntimePort script_port;
    GravityJobSystemPort job_system;
    GravityClockPort clock_port;
    GravityCanvas2DPort canvas2d_port;
    GravityMediaPort media_port;
    GravityWasmPort wasm_port;
    GravityWebSocketPort websocket_port;
    GravityWorkerPort worker_port;
    GravityGpuCompositorPort gpu_compositor_port;
    GravityWebGlPort webgl_port;
    GravityMediaDecoderPort media_decoder_port;
    GravityClipboardPort clipboard_port;
    GravityImePort ime_port;
    GravityPreloadSink preload_sink;
    GravityDiagnosticSink diagnostic_sink;
    /* Total wall-clock budget (ms) for page subresource fetches (0 = unlimited). */
    uint32_t subresource_budget_ms;
    /* Maximum parallel subresource fetch workers (0 = default). */
    uint32_t max_subresource_workers;
    /* Wave 0 ABI slots (Track 1F): reproducible live benchmarks, connection pool & raster/layout options. */
    bool has_deterministic_random_seed;
    uint64_t deterministic_random_seed;
    const char* snapshot_dir_utf8;
    uint32_t max_connections_per_host;
    bool disable_incremental_layout;
    GravityImageResampleFilter image_resample_filter;
    bool enable_subpixel_glyphs;
} GravityPageConfig;

typedef enum GravityPointerEventKind {
    GRAVITY_POINTER_MOVE = 0,
    GRAVITY_POINTER_DOWN,
    GRAVITY_POINTER_UP,
    GRAVITY_POINTER_CLICK
} GravityPointerEventKind;

typedef struct GravityPointerEvent {
    GravityPointerEventKind kind;
    float x_px;
    float y_px;
    uint32_t button;
    uint32_t modifiers;
} GravityPointerEvent;

typedef enum GravityKeyEventKind {
    GRAVITY_KEY_DOWN = 0,
    GRAVITY_KEY_UP,
    GRAVITY_KEY_PRESS
} GravityKeyEventKind;

typedef struct GravityKeyEvent {
    GravityKeyEventKind kind;
    char key[GRAVITY_KEY_NAME_MAX];
    char code[GRAVITY_KEY_NAME_MAX];
    uint32_t codepoint;
    uint32_t modifiers;
} GravityKeyEvent;

typedef enum GravityAriaRole {
    GRAVITY_ARIA_NONE = 0,
    GRAVITY_ARIA_DOCUMENT,
    GRAVITY_ARIA_HEADING,
    GRAVITY_ARIA_REGION,
    GRAVITY_ARIA_BANNER,
    GRAVITY_ARIA_NAVIGATION,
    GRAVITY_ARIA_MAIN,
    GRAVITY_ARIA_CONTENTINFO,
    GRAVITY_ARIA_ARTICLE,
    GRAVITY_ARIA_LIST,
    GRAVITY_ARIA_LIST_ITEM,
    GRAVITY_ARIA_LINK,
    GRAVITY_ARIA_BUTTON,
    GRAVITY_ARIA_CHECKBOX,
    GRAVITY_ARIA_RADIO,
    GRAVITY_ARIA_TEXTBOX,
    GRAVITY_ARIA_COMBOBOX,
    GRAVITY_ARIA_IMG,
    GRAVITY_ARIA_TABLE,
    GRAVITY_ARIA_ROW,
    GRAVITY_ARIA_CELL,
    GRAVITY_ARIA_STATIC_TEXT
} GravityAriaRole;

typedef struct GravityAccessibilityNode {
    GravityNodeId dom_node;
    GravityAriaRole role;
    uint8_t heading_level;
    bool focusable;
    bool focused;
    bool checked;
    bool disabled;
    bool hidden;
    GravityRect bounds;
    char name[GRAVITY_ACCESSIBILITY_MAX_NAME];
    char value[GRAVITY_ACCESSIBILITY_MAX_NAME];
    int32_t parent_idx;
    int32_t first_child_idx;
    int32_t next_sibling_idx;
} GravityAccessibilityNode;

typedef struct GravityAccessibilityTree GravityAccessibilityTree;

typedef struct GravityPage GravityPage;

GravityPageConfig gravity_page_default_config(void);
GravityPage* gravity_page_create(const GravityPageConfig* config);
void gravity_page_destroy(GravityPage* page);

GravityStatus gravity_page_load_html(GravityPage* page,
                                     const uint8_t* html_bytes,
                                     size_t html_len,
                                     const char* base_url_utf8,
                                     size_t base_url_len);
GravityStatus gravity_page_navigate(GravityPage* page,
                                    const char* url_utf8,
                                    size_t url_len);
GravityStatus gravity_page_resize(GravityPage* page, uint32_t width, uint32_t height);
GravityStatus gravity_page_render(GravityPage* page);
GravityStatus gravity_page_invalidate_and_relayout(GravityPage* page);

const GravityDocument* gravity_page_document(const GravityPage* page);
GravityDocument* gravity_page_document_mut(GravityPage* page);
const GravityUrl* gravity_page_url(const GravityPage* page);
const GravityStyleTree* gravity_page_styles(const GravityPage* page);
const GravityLayoutTree* gravity_page_layout(const GravityPage* page);
const GravityDisplayList* gravity_page_display_list(const GravityPage* page);
const GravityFramebuffer* gravity_page_framebuffer(const GravityPage* page);
GravityDamageRegion gravity_page_last_damage(const GravityPage* page);

GravityNodeId gravity_page_query_selector(const GravityPage* page,
                                          const char* selector_utf8,
                                          size_t selector_len);
GravityNodeId gravity_page_hit_test(const GravityPage* page, float x_px, float y_px);

/* Phase 19: Event loop, interactive input, forms, and WAI-ARIA Accessibility Tree */
GravityStatus gravity_page_tick(GravityPage* page, uint64_t advance_ms);
uint64_t gravity_page_now_ms(const GravityPage* page);
size_t gravity_page_pending_task_count(const GravityPage* page);

GravityStatus gravity_page_dispatch_pointer_event(GravityPage* page,
                                                  const GravityPointerEvent* ev);
GravityStatus gravity_page_dispatch_key_event(GravityPage* page, const GravityKeyEvent* ev);
GravityStatus gravity_page_dispatch_scroll_event(GravityPage* page,
                                                 float delta_x_px,
                                                 float delta_y_px,
                                                 float at_x_px,
                                                 float at_y_px);
GravityNodeId gravity_page_focused_node(const GravityPage* page);

bool gravity_page_check_form_validity(const GravityPage* page, GravityNodeId form_or_control);
GravityStatus gravity_page_serialize_form(const GravityPage* page,
                                          GravityNodeId form_node,
                                          const GravityAllocator* allocator,
                                          GravityOwnedBuffer* out_urlencoded);

GravityStatus gravity_page_build_accessibility_tree(const GravityPage* page,
                                                    const GravityAllocator* allocator,
                                                    GravityAccessibilityTree** out_tree);
size_t gravity_accessibility_tree_count(const GravityAccessibilityTree* tree);
bool gravity_accessibility_tree_node_at(const GravityAccessibilityTree* tree,
                                        size_t index,
                                        GravityAccessibilityNode* out_node);
void gravity_accessibility_tree_destroy(GravityAccessibilityTree* tree);

/* Phase 24: Session History & Multi-Document Browsing Contexts (<iframe>) */
size_t gravity_page_history_length(const GravityPage* page);
size_t gravity_page_history_index(const GravityPage* page);
GravityStrSpan gravity_page_history_current_state(const GravityPage* page);
GravityStatus gravity_page_history_push_state(GravityPage* page,
                                              const char* state_json,
                                              size_t state_len,
                                              const char* url_utf8,
                                              size_t url_len);
GravityStatus gravity_page_history_replace_state(GravityPage* page,
                                                 const char* state_json,
                                                 size_t state_len,
                                                 const char* url_utf8,
                                                 size_t url_len);
GravityStatus gravity_page_history_go(GravityPage* page, int32_t delta);

size_t gravity_page_subframe_count(const GravityPage* page);
GravityPage* gravity_page_subframe_at(const GravityPage* page,
                                      size_t index,
                                      GravityNodeId* out_iframe_node);
GravityPage* gravity_page_subframe_for_node(const GravityPage* page, GravityNodeId iframe_node);

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_ENGINE_PAGE_H */
