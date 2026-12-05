#ifndef GRAVITY_PAINT_PAINT_H
#define GRAVITY_PAINT_PAINT_H

#include "gravity/core/allocator.h"
#include "gravity/core/jobs.h"
#include "gravity/core/span.h"
#include "gravity/core/spec_constants.h"
#include "gravity/core/status.h"
#include "gravity/css/css.h"
#include "gravity/layout/layout.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum GravityPaintOpKind {
    GRAVITY_PAINT_PUSH_CLIP = 0,
    GRAVITY_PAINT_POP_CLIP,
    GRAVITY_PAINT_PUSH_OPACITY,
    GRAVITY_PAINT_POP_OPACITY,
    GRAVITY_PAINT_PUSH_TRANSFORM,
    GRAVITY_PAINT_POP_TRANSFORM,
    GRAVITY_PAINT_BOX_SHADOW,
    GRAVITY_PAINT_FILL_RECT,
    GRAVITY_PAINT_LINEAR_GRADIENT,
    GRAVITY_PAINT_STROKE_BORDER,
    GRAVITY_PAINT_DRAW_IMAGE,
    GRAVITY_PAINT_DRAW_TEXT
} GravityPaintOpKind;

typedef struct GravityPaintCommand {
    GravityPaintOpKind kind;
    GravityRect rect;
    GravityEdgeSizes border_widths;
    GravityCssBorderStyle border_styles[4]; /* top, right, bottom, left */
    GravityCssCornerRadii radii;
    GravityCssColor color;
    GravityCssColor border_colors[4]; /* top, right, bottom, left */
    GravityCssGradient gradient;
    GravityCssBoxShadow box_shadow;
    GravityCssTransform2D transform;
    float opacity;
    float font_size_px;
    uint16_t font_weight;
    GravityStrSpan text;
    const uint8_t* image_rgba;
    uint32_t image_width;
    uint32_t image_height;
    GravityNodeId dom_node;
} GravityPaintCommand;

typedef struct GravityImageDecoderPort {
    GravityStatus (*decode_image)(const uint8_t* bytes,
                                  size_t len,
                                  uint32_t* out_width,
                                  uint32_t* out_height,
                                  uint8_t** out_rgba,
                                  size_t* out_rgba_len,
                                  void* user_ctx);
    void (*free_image)(uint8_t* rgba, size_t rgba_len, void* user_ctx);
    void* user_ctx;
} GravityImageDecoderPort;

typedef struct GravityNodeImageBinding {
    GravityNodeId dom_node;
    uint32_t width;
    uint32_t height;
    const uint8_t* rgba;
    size_t rgba_len;
} GravityNodeImageBinding;

typedef struct GravityGlyphBitmap {
    int32_t bearing_x;
    int32_t bearing_y;
    uint32_t width;
    uint32_t height;
    float advance_px;
    const uint8_t* alpha_coverage;
} GravityGlyphBitmap;

typedef struct GravityGlyphPort {
    bool (*rasterize_codepoint)(uint32_t codepoint,
                                float font_size_px,
                                uint16_t font_weight,
                                GravityGlyphBitmap* out_glyph,
                                void** out_glyph_token,
                                void* user_ctx);
    void (*free_glyph)(void* glyph_token, void* user_ctx);
    void* user_ctx;
} GravityGlyphPort;

typedef struct GravityRasterizeOptions {
    GravityGlyphPort glyph_port;
    GravityJobSystemPort job_system;
    bool disable_simd;
} GravityRasterizeOptions;

typedef struct GravityRenderPort {
    void (*fill_rect)(const GravityRect* rect,
                      const GravityCssCornerRadii* radii,
                      GravityCssColor color,
                      void* user_ctx);
    void (*draw_text)(const GravityRect* baseline_rect,
                      const char* utf8,
                      size_t len,
                      float font_size_px,
                      uint16_t font_weight,
                      GravityCssColor color,
                      void* user_ctx);
    void (*push_clip)(const GravityRect* clip_rect, void* user_ctx);
    void (*pop_clip)(void* user_ctx);
    void* user_ctx;
} GravityRenderPort;

typedef struct GravityDamageRegion {
    GravityRect bounds;
    bool is_empty;
    size_t dirty_tile_count;
} GravityDamageRegion;

typedef struct GravityDisplayList GravityDisplayList;
typedef struct GravityFramebuffer GravityFramebuffer;

GravityStatus gravity_paint_build_display_list(const GravityLayoutTree* layout,
                                               const GravityAllocator* allocator,
                                               GravityDisplayList** out_list);
GravityStatus gravity_paint_build_display_list_ex(const GravityLayoutTree* layout,
                                                  const GravityNodeImageBinding* images,
                                                  size_t image_count,
                                                  const GravityAllocator* allocator,
                                                  GravityDisplayList** out_list);
void gravity_display_list_destroy(GravityDisplayList* list);
size_t gravity_display_list_command_count(const GravityDisplayList* list);
bool gravity_display_list_get_command(const GravityDisplayList* list,
                                      size_t index,
                                      GravityPaintCommand* out_cmd);
void gravity_display_list_replay(const GravityDisplayList* list, const GravityRenderPort* port);

GravityDamageRegion gravity_paint_compute_damage(const GravityLayoutTree* prev_layout,
                                                 const GravityLayoutTree* next_layout,
                                                 uint32_t viewport_width,
                                                 uint32_t viewport_height);

GravityStatus gravity_framebuffer_create(uint32_t width,
                                         uint32_t height,
                                         const GravityAllocator* allocator,
                                         GravityFramebuffer** out_fb);
void gravity_framebuffer_destroy(GravityFramebuffer* fb);
void gravity_framebuffer_clear(GravityFramebuffer* fb, GravityCssColor color);
uint32_t gravity_framebuffer_width(const GravityFramebuffer* fb);
uint32_t gravity_framebuffer_height(const GravityFramebuffer* fb);
const uint8_t* gravity_framebuffer_pixels(const GravityFramebuffer* fb, size_t* out_byte_len);

GravityStatus gravity_paint_rasterize(const GravityDisplayList* list,
                                      const GravityRect* damage_clip,
                                      GravityFramebuffer* fb);
GravityStatus gravity_paint_rasterize_ex(const GravityDisplayList* list,
                                         const GravityRect* damage_clip,
                                         const GravityRasterizeOptions* opts,
                                         GravityFramebuffer* fb);
bool gravity_paint_cpu_has_avx2(void);
bool gravity_paint_cpu_has_neon(void);
GravityStatus gravity_framebuffer_write_ppm(const GravityFramebuffer* fb,
                                            const GravityAllocator* allocator,
                                            GravityOwnedBuffer* out_ppm);

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_PAINT_PAINT_H */
