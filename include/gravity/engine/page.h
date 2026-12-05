#ifndef GRAVITY_ENGINE_PAGE_H
#define GRAVITY_ENGINE_PAGE_H

#include "gravity/core/allocator.h"
#include "gravity/core/jobs.h"
#include "gravity/core/span.h"
#include "gravity/core/spec_constants.h"
#include "gravity/core/status.h"
#include "gravity/css/css.h"
#include "gravity/dom/dom.h"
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
    const GravityAllocator* allocator;
    GravityTransportPort transport;
    GravityTextPort text_port;
    GravityGlyphPort glyph_port;
    GravityImageDecoderPort image_port;
    GravityScriptRuntimePort script_port;
    GravityJobSystemPort job_system;
    GravityPreloadSink preload_sink;
    GravityDiagnosticSink diagnostic_sink;
} GravityPageConfig;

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

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_ENGINE_PAGE_H */
