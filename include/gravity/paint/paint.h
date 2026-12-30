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
    GRAVITY_PAINT_DRAW_TEXT,
    GRAVITY_PAINT_RADIAL_GRADIENT,
    GRAVITY_PAINT_CONIC_GRADIENT,
    GRAVITY_PAINT_TEXT_DECORATION,
    GRAVITY_PAINT_TEXT_SHADOW,
    GRAVITY_PAINT_PUSH_LAYER_FX,
    GRAVITY_PAINT_POP_LAYER_FX,
    GRAVITY_PAINT_PUSH_CLIP_PATH,
    GRAVITY_PAINT_POP_CLIP_PATH,
    GRAVITY_PAINT_PUSH_BACKDROP_FILTER,
    GRAVITY_PAINT_BORDER_IMAGE,
    GRAVITY_PAINT_PUSH_PRESERVE_3D,
    GRAVITY_PAINT_POP_PRESERVE_3D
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

    bool gradient_repeating;
    float gradient_cx_pct;
    float gradient_cy_pct;
    bool shadow_inset;
    GravityCssBlendMode blend_mode;
    GravityCssFilter filter;
    GravityCssClipPath clip_path;
    GravityCssTransform3D transform_3d;
    bool has_transform_origin;
    float transform_origin_x;
    float transform_origin_y;
    GravityCssTextShadow text_shadow;
    uint8_t text_decoration_line;
    bool has_mask;
    GravityCssGradient mask_gradient;
    const uint8_t* mask_rgba;
    uint32_t mask_width;
    uint32_t mask_height;
    GravityCssBgRepeat bg_repeat;
    GravityCssBgSizeKind bg_size_kind;
    float bg_pos_x_pct;
    float bg_pos_y_pct;
    float bg_pos_x_px;
    float bg_pos_y_px;
    bool bg_pos_x_is_px;
    bool bg_pos_y_is_px;
    float bg_size_w_px;
    float bg_size_h_px;
    bool vertical_text;
    bool vertical_upright;
    uint8_t direction; /* GravityCssDirection: 0 = LTR, 1 = RTL */
    /* CSS Masking 1 §7 mask-size / mask-position / mask-repeat */
    GravityCssBgRepeat mask_repeat;
    GravityCssBgSizeKind mask_size_kind;
    float mask_pos_x_pct;
    float mask_pos_y_pct;
    float mask_pos_x_px;
    float mask_pos_y_px;
    bool mask_pos_x_is_px;
    bool mask_pos_y_is_px;
    GravityCssLength mask_size_w;
    GravityCssLength mask_size_h;
    /* CSS Fonts 4 §5.2 font-family list & italic state for DRAW_TEXT / TEXT_SHADOW */
    GravityStrSpan font_family;
    bool font_italic;
    /* Wave 0 ABI slots (Tracks 1A/1C): 2-axis bg repeat, clip/origin areas, masking, border-image, 3D & stroke. */
    GravityCssBgRepeatAxis bg_repeat_x;
    GravityCssBgRepeatAxis bg_repeat_y;
    GravityCssBoxArea bg_clip;
    bool has_bg_origin;
    GravityCssBoxArea bg_origin;
    GravityCssMaskMode mask_mode;
    GravityCssMaskComposite mask_composite;
    bool has_mask_clip;
    GravityCssBoxArea mask_clip;
    bool has_mask_origin;
    GravityCssBoxArea mask_origin;
    GravityCssBorderImage border_image;
    float text_stroke_width_px;
    GravityCssColor text_stroke_color;
    bool backface_hidden;
    bool preserve_3d;
} GravityPaintCommand;

typedef struct GravityImageFrame {
    uint32_t width;
    uint32_t height;
    uint32_t delay_ms;
    uint8_t* rgba;
    size_t rgba_len;
    void* codec_priv;
} GravityImageFrame;

typedef struct GravityImageCodecPort {
    const char* name;
    bool (*probe)(const uint8_t* bytes, size_t len, void* user_ctx);
    uint32_t (*frame_count)(const uint8_t* bytes, size_t len, void* user_ctx);
    GravityStatus (*decode_frame)(const uint8_t* bytes,
                                  size_t len,
                                  uint32_t frame_index,
                                  GravityImageFrame* out_frame,
                                  const GravityAllocator* allocator,
                                  void* user_ctx);
    void (*free_frame)(GravityImageFrame* frame,
                       const GravityAllocator* allocator,
                       void* user_ctx);
    void* user_ctx;
} GravityImageCodecPort;

typedef struct GravityImageDecoderRegistry GravityImageDecoderRegistry;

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

GravityImageDecoderRegistry* gravity_image_registry_create(const GravityAllocator* allocator);
void gravity_image_registry_destroy(GravityImageDecoderRegistry* registry);
GravityStatus gravity_image_registry_register(GravityImageDecoderRegistry* registry,
                                            const GravityImageCodecPort* codec);
size_t gravity_image_registry_codec_count(const GravityImageDecoderRegistry* registry);
const GravityImageCodecPort* gravity_image_registry_codec_at(
    const GravityImageDecoderRegistry* registry,
    size_t index);
uint32_t gravity_image_registry_frame_count(const GravityImageDecoderRegistry* registry,
                                            const uint8_t* bytes,
                                            size_t len);
GravityStatus gravity_image_registry_decode_frame(const GravityImageDecoderRegistry* registry,
                                                const uint8_t* bytes,
                                                size_t len,
                                                uint32_t frame_index,
                                                GravityImageFrame* out_frame);
void gravity_image_registry_free_frame(const GravityImageDecoderRegistry* registry,
                                       GravityImageFrame* frame);
GravityImageDecoderPort gravity_image_registry_as_image_port(
    const GravityImageDecoderRegistry* registry);

typedef struct GravityNodeImageBinding {
    GravityNodeId dom_node;
    uint32_t width;
    uint32_t height;
    const uint8_t* rgba;
    size_t rgba_len;
    uint8_t pseudo_kind;
} GravityNodeImageBinding;

typedef struct GravityGlyphBitmap {
    int32_t bearing_x;
    int32_t bearing_y;
    uint32_t width;
    uint32_t height;
    float advance_px;
    const uint8_t* alpha_coverage;
} GravityGlyphBitmap;

typedef struct GravityShapedGlyph {
    int32_t bearing_x;
    int32_t bearing_y;
    uint32_t width;
    uint32_t height;
    float advance_px;
    const uint8_t* alpha_coverage;
    uint32_t codepoint;
    bool is_mark;
    /* Wave 0 ABI slots (Track 1F): OpenType GPOS placement offsets & horizontal subpixel phase [0..3]. */
    float x_offset_px;
    float y_offset_px;
    uint8_t subpixel_phase;
} GravityShapedGlyph;

typedef struct GravityGlyphPort {
    bool (*rasterize_codepoint)(uint32_t codepoint,
                                float font_size_px,
                                uint16_t font_weight,
                                GravityGlyphBitmap* out_glyph,
                                void** out_glyph_token,
                                void* user_ctx);
    void (*free_glyph)(void* glyph_token, void* user_ctx);
    bool (*rasterize_shaped_run)(const char* utf8,
                                 size_t utf8_len,
                                 float font_size_px,
                                 uint16_t font_weight,
                                 uint8_t direction,
                                 const GravityShapedGlyph** out_glyphs,
                                 size_t* out_count,
                                 void** out_run_token,
                                 void* user_ctx);
    void (*free_shaped_run)(void* run_token, void* user_ctx);
    void* user_ctx;
    /* Optional family/style-aware callbacks (CSS Fonts 4 §5.2); NULL falls back to default callbacks. */
    bool (*rasterize_codepoint_family)(uint32_t codepoint,
                                       float font_size_px,
                                       uint16_t font_weight,
                                       const char* font_family_utf8,
                                       size_t font_family_len,
                                       bool italic,
                                       GravityGlyphBitmap* out_glyph,
                                       void** out_glyph_token,
                                       void* user_ctx);
    bool (*rasterize_shaped_run_family)(const char* utf8,
                                        size_t utf8_len,
                                        float font_size_px,
                                        uint16_t font_weight,
                                        uint8_t direction,
                                        const char* font_family_utf8,
                                        size_t font_family_len,
                                        bool italic,
                                        const GravityShapedGlyph** out_glyphs,
                                        size_t* out_count,
                                        void** out_run_token,
                                        void* user_ctx);
    /* Optional CSS Fonts 4 §5.2 cmap coverage query: returns false if codepoint maps to .notdef (gid 0). */
    bool (*has_glyph)(uint32_t codepoint, void* user_ctx);
    /* Optional Wave 0 ABI slot (Track 1F): 4-phase subpixel shaped run callback; NULL falls back cleanly. */
    bool (*rasterize_shaped_run_subpixel)(const char* utf8,
                                          size_t utf8_len,
                                          float font_size_px,
                                          uint16_t font_weight,
                                          uint8_t direction,
                                          const char* font_family_utf8,
                                          size_t font_family_len,
                                          bool italic,
                                          float origin_x_subpixel,
                                          const GravityShapedGlyph** out_glyphs,
                                          size_t* out_count,
                                          void** out_run_token,
                                          void* user_ctx);
} GravityGlyphPort;

typedef struct GravityFontFaceData {
    void* font_handle;
    GravityGlyphPort glyph_port;
    GravityTextPort text_port;
    GravityTextShapingPort shaping_port;
} GravityFontFaceData;

typedef struct GravityFontLoaderPort {
    GravityStatus (*load_font)(const uint8_t* font_bytes,
                               size_t font_len,
                               GravityFontFaceData* out_face,
                               void* user_ctx);
    void (*unload_font)(GravityFontFaceData* face, void* user_ctx);
    void* user_ctx;
} GravityFontLoaderPort;

/* Image resampling kernel selection for software rasterization & codecs (0 = default auto/bilinear). */
typedef enum GravityImageResampleFilter {
    GRAVITY_IMAGE_RESAMPLE_AUTO = 0,
    GRAVITY_IMAGE_RESAMPLE_BILINEAR = 1,
    GRAVITY_IMAGE_RESAMPLE_MITCHELL = 2,
    GRAVITY_IMAGE_RESAMPLE_LANCZOS3 = 3
} GravityImageResampleFilter;

typedef struct GravityRasterizeOptions {
    GravityGlyphPort glyph_port;
    GravityJobSystemPort job_system;
    bool disable_simd;
    /* Wave 0 ABI slots (Track 1F): high-quality resampling & 4-phase subpixel glyph rasterization. */
    GravityImageResampleFilter image_resample_filter;
    bool enable_subpixel_glyphs;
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
GravityStatus gravity_paint_build_display_list_chrome(const GravityLayoutTree* layout,
                                                      const GravityNodeImageBinding* images,
                                                      size_t image_count,
                                                      bool enable_scrollbar_chrome,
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
GravityStatus gravity_framebuffer_write_png(const GravityFramebuffer* fb,
                                            const GravityAllocator* allocator,
                                            GravityOwnedBuffer* out_png);

#ifdef __cplusplus
}
#endif

#endif /* GRAVITY_PAINT_PAINT_H */
