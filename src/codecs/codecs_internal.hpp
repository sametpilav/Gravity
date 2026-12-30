#ifndef GRAVITY_CODECS_INTERNAL_HPP
#define GRAVITY_CODECS_INTERNAL_HPP

#include "gravity/codecs/codecs.h"

#include <cstdint>
#include <string_view>
#include <vector>

namespace gravity::codecs_internal {

struct DecodedImageFrame {
    uint32_t width = 0U;
    uint32_t height = 0U;
    uint32_t delay_ms = 0U;
    std::vector<uint8_t> rgba;
};

/* Shared RFC 1950/1951 DEFLATE/zlib inflater (used by PNG/APNG and WOFF1) */
using InflateEmitFn = bool (*)(const uint8_t* data, size_t len, void* user_ctx);

GravityStatus inflate_zlib_stream(const uint8_t* src,
                                  size_t len,
                                  std::vector<uint8_t>& out);
GravityStatus inflate_zlib_stream_cb(const uint8_t* src,
                                     size_t len,
                                     size_t max_output_bytes,
                                     InflateEmitFn emit,
                                     void* user_ctx);
GravityStatus inflate_deflate_raw(const uint8_t* src,
                                  size_t len,
                                  std::vector<uint8_t>& out);
GravityStatus inflate_deflate_raw_cb(const uint8_t* src,
                                     size_t len,
                                     size_t max_output_bytes,
                                     InflateEmitFn emit,
                                     void* user_ctx);

/* Shared C11 allocator transfer helper for GravityImageCodecPort */
GravityStatus copy_rgba_to_frame(const DecodedImageFrame& src,
                                 const GravityAllocator* allocator,
                                 GravityImageFrame* out_frame) noexcept;

#ifdef GRAVITY_HAVE_CODEC_PNG
bool looks_like_png(const uint8_t* bytes, size_t len) noexcept;
uint32_t png_frame_count(const uint8_t* bytes, size_t len) noexcept;
GravityStatus decode_png_frame(const uint8_t* bytes,
                               size_t len,
                               uint32_t frame_index,
                               DecodedImageFrame& out_frame);
#endif

#ifdef GRAVITY_HAVE_CODEC_GIF
bool looks_like_gif(const uint8_t* bytes, size_t len) noexcept;
uint32_t gif_frame_count(const uint8_t* bytes, size_t len) noexcept;
GravityStatus decode_gif_frame(const uint8_t* bytes,
                               size_t len,
                               uint32_t frame_index,
                               DecodedImageFrame& out_frame);
#endif

#ifdef GRAVITY_HAVE_CODEC_JPEG
bool looks_like_jpeg(const uint8_t* bytes, size_t len) noexcept;
GravityStatus decode_jpeg(const uint8_t* bytes,
                          size_t len,
                          uint32_t& out_w,
                          uint32_t& out_h,
                          std::vector<uint8_t>& out_rgba);
#endif

#ifdef GRAVITY_HAVE_CODEC_SVG
struct GravityLoadedFont;
bool looks_like_svg(const uint8_t* bytes, size_t len) noexcept;
GravityStatus decode_svg_vector(const uint8_t* bytes,
                                size_t len,
                                uint32_t& out_w,
                                uint32_t& out_h,
                                std::vector<uint8_t>& out_rgba,
                                const GravityLoadedFont* svg_font = nullptr);
#endif

#ifdef GRAVITY_HAVE_CODEC_WEBP
bool looks_like_webp(const uint8_t* bytes, size_t len) noexcept;
uint32_t webp_frame_count(const uint8_t* bytes, size_t len) noexcept;
GravityStatus decode_webp_frame(const uint8_t* bytes,
                                size_t len,
                                uint32_t frame_index,
                                DecodedImageFrame& out_frame);
#endif

bool looks_like_ico(const uint8_t* bytes, size_t len) noexcept;
uint32_t ico_frame_count(const uint8_t* bytes, size_t len) noexcept;
GravityStatus decode_ico_frame(const uint8_t* bytes,
                               size_t len,
                               uint32_t frame_index,
                               DecodedImageFrame& out_frame);

#ifdef GRAVITY_HAVE_CODEC_FONT
/* Font container unpackers (TTF / OTF CFF / WOFF1 / WOFF2 Brotli + OpenType shaping) */
GravityStatus unpack_font_to_sfnt(const uint8_t* font_bytes,
                                  size_t font_len,
                                  std::vector<uint8_t>& out_sfnt);

struct FontShapingContext {
    struct LigatureEntry {
        uint16_t first_glyph = 0U;
        std::vector<uint16_t> comp_glyphs;
        uint16_t lig_glyph = 0U;
    };
    struct KernPair {
        uint32_t key = 0U; /* (left << 16) | right */
        int16_t value = 0;
    };
    struct SingleSubst {
        uint16_t from_gid = 0U;
        uint16_t to_gid = 0U;
        char feature_tag[4]{};
    };
    std::vector<KernPair> kern_pairs;
    std::vector<LigatureEntry> ligatures;
    std::vector<SingleSubst> single_substs;
    bool has_gpos_mark = false;
    bool valid = false;
};

void build_shaping_context(const uint8_t* sfnt_bytes,
                           size_t sfnt_len,
                           FontShapingContext& out_ctx);
int16_t lookup_kern_delta(const FontShapingContext& ctx,
                          uint16_t left_gid,
                          uint16_t right_gid) noexcept;
void apply_gsub_ligatures(const FontShapingContext& ctx,
                          std::vector<uint16_t>& gids);
uint16_t lookup_gsub_feature_single(const FontShapingContext& ctx,
                                    uint16_t gid,
                                    const char tag[4]) noexcept;

/* OTF CFF Type 2 glyph outline evaluator */
struct CffContourSegment {
    float x0 = 0.0F;
    float y0 = 0.0F;
    float x1 = 0.0F;
    float y1 = 0.0F;
};

struct CffParsedTable {
    bool valid = false;
    uint16_t num_glyphs = 0U;
    int32_t default_width_x = 0;
    int32_t nominal_width_x = 0;
    std::vector<std::pair<size_t, size_t>> charstrings;
    std::vector<std::pair<size_t, size_t>> global_subrs;
    std::vector<std::pair<size_t, size_t>> local_subrs;
    std::vector<uint8_t> raw_cff;
};

bool parse_cff_table(const uint8_t* cff_bytes, size_t cff_len, CffParsedTable& out_cff);
bool extract_cff_glyph_segments(const CffParsedTable& cff,
                                uint16_t glyph_id,
                                float scale,
                                std::vector<CffContourSegment>& out_segments,
                                float& out_advance_scaled);

struct GravityLoadedFont;
GravityLoadedFont* font_engine_create();
void font_engine_destroy(GravityLoadedFont* f);
GravityStatus font_engine_load(GravityLoadedFont* f, const uint8_t* bytes, size_t len);
GravityStatus font_engine_add(GravityLoadedFont* f, const uint8_t* bytes, size_t len);
GravityStatus font_engine_add_for_lang(GravityLoadedFont* f,
                                       const uint8_t* bytes,
                                       size_t len,
                                       const char* lang_tag_utf8,
                                       size_t lang_tag_len);
bool font_engine_has_font(const GravityLoadedFont* f) noexcept;
bool font_engine_has_any_font(const GravityLoadedFont* f) noexcept;
bool font_engine_glyph_advance_em(const GravityLoadedFont* f,
                                  uint32_t cp,
                                  float& out_adv_em) noexcept;
bool font_engine_glyph_kern_em(const GravityLoadedFont* f,
                               uint32_t left_cp,
                               uint32_t right_cp,
                               float& out_kern_em) noexcept;
bool font_engine_rasterize_for_lang(const GravityLoadedFont* f,
                                    uint32_t cp,
                                    float fs,
                                    const char* lang_tag_utf8,
                                    size_t lang_tag_len,
                                    std::vector<uint8_t>& out_alpha,
                                    uint32_t& out_w,
                                    uint32_t& out_h,
                                    int32_t& out_bearing_x,
                                    int32_t& out_bearing_y);
bool font_engine_rasterize(GravityLoadedFont* f,
                           uint32_t cp,
                           float fs,
                           uint16_t weight,
                           GravityGlyphBitmap* out_bmp,
                           void** out_tok);
bool font_engine_rasterize_shaped_run(GravityLoadedFont* f,
                                      const char* utf8,
                                      size_t utf8_len,
                                      float fs,
                                      uint16_t weight,
                                      uint8_t direction,
                                      const GravityShapedGlyph** out_glyphs,
                                      size_t* out_count,
                                      void** out_run_token);
void font_engine_free_shaped_run(void* run_token);
GravityTextMetrics font_engine_measure(const GravityLoadedFont* f,
                                       const char* utf8,
                                       size_t len,
                                       float fs,
                                       uint16_t weight);
void font_engine_shape_run(const GravityLoadedFont* f,
                           const char* utf8,
                           size_t len,
                           float fs,
                           uint16_t weight,
                           GravityCssDirection dir,
                           float* out_width_px);
#endif

} /* namespace gravity::codecs_internal */

#endif /* GRAVITY_CODECS_INTERNAL_HPP */
