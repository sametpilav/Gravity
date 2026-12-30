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
/* RFC 7932 §8 / Appendix A+B Brotli static dictionary word emission. */
bool brotli_apply_static_dict_word(uint32_t word_len,
                                   uint32_t dict_index,
                                   size_t max_emit_bytes,
                                   std::vector<uint8_t>& out,
                                   size_t& out_written);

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
    /* Compact OpenType GPOS PairPos Format 2 (class-based kerning, zero pair truncation). */
    struct ClassRange {
        uint16_t start_gid = 0U;
        uint16_t end_gid = 0U;
        uint16_t cls = 0U;
    };
    struct CompactClassDef {
        uint16_t format = 0U;
        uint16_t start_gid = 0U;
        std::vector<uint16_t> fmt1_classes;
        std::vector<ClassRange> fmt2_ranges;
    };
    struct KernClassSubtable {
        std::vector<uint16_t> coverage_sorted;
        CompactClassDef class1;
        CompactClassDef class2;
        uint16_t class1_count = 0U;
        uint16_t class2_count = 0U;
        std::vector<int16_t> deltas; /* size = class1_count * class2_count */
    };
    /* OpenType 1.9 Variable Font horizontal metrics variation (fvar + avar + HVAR). */
    struct VarAxis {
        char tag[4]{};
        float min_value = 0.0F;
        float default_value = 0.0F;
        float max_value = 0.0F;
        std::vector<std::pair<float, float>> avar_map; /* (from, to) F2Dot14 pairs */
    };
    struct VarRegionAxis {
        float start_coord = 0.0F;
        float peak_coord = 0.0F;
        float end_coord = 0.0F;
    };
    struct VarItemData {
        std::vector<uint16_t> region_indices;
        uint16_t item_count = 0U;
        std::vector<int32_t> deltas; /* item_count * region_indices.size() */
    };
    struct HvarTable {
        std::vector<VarAxis> axes;
        uint16_t region_axis_count = 0U;
        uint16_t region_count = 0U;
        std::vector<VarRegionAxis> regions; /* region_count * region_axis_count */
        std::vector<VarItemData> item_data;
        bool has_adv_map = false;
        std::vector<uint32_t> adv_map_outer_inner; /* (outer << 16) | inner */
        bool has_wght_axis = false;
        bool valid = false;
    };
    /* OpenType 1.9 Variable Font glyph outline variation table (gvar). */
    struct GvarTable {
        uint16_t axis_count = 0U;
        uint16_t shared_tuple_count = 0U;
        uint16_t glyph_count = 0U;
        std::vector<float> shared_tuples; /* shared_tuple_count * axis_count (F2Dot14 -> float) */
        std::vector<uint32_t> glyph_offsets; /* glyph_count + 1 byte offsets into glyph_data */
        std::vector<uint8_t> glyph_data;
        bool valid = false;
    };
    struct SingleSubst {
        uint16_t from_gid = 0U;
        uint16_t to_gid = 0U;
        char feature_tag[4]{};
    };
    std::vector<KernPair> kern_pairs;
    std::vector<KernClassSubtable> kern_class_tables;
    HvarTable hvar;
    GvarTable gvar;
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
float lookup_hvar_advance_delta(const FontShapingContext& ctx,
                                uint16_t gid,
                                float font_size_px,
                                uint16_t font_weight) noexcept;
bool apply_gvar_glyph_deltas(const FontShapingContext& ctx,
                             uint16_t gid,
                             float font_size_px,
                             uint16_t font_weight,
                             const std::vector<uint16_t>& end_pts,
                             const std::vector<int32_t>& in_xs,
                             const std::vector<int32_t>& in_ys,
                             std::vector<float>& out_fx,
                             std::vector<float>& out_fy);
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
GravityStatus font_engine_add_for_family(GravityLoadedFont* f,
                                         const uint8_t* bytes,
                                         size_t len,
                                         const char* family_utf8,
                                         size_t family_len,
                                         uint16_t weight_override,
                                         bool italic_override);
bool font_engine_has_font(const GravityLoadedFont* f) noexcept;
bool font_engine_has_any_font(const GravityLoadedFont* f) noexcept;
bool font_engine_has_glyph(const GravityLoadedFont* f, uint32_t cp) noexcept;
bool font_engine_glyph_advance_em(const GravityLoadedFont* f,
                                  uint32_t cp,
                                  float& out_adv_em) noexcept;
bool font_engine_glyph_kern_em(const GravityLoadedFont* f,
                               uint32_t left_cp,
                               uint32_t right_cp,
                               float& out_kern_em) noexcept;
struct GlyphOutlinePoint {
    float x = 0.0F;
    float y = 0.0F;
};
struct GlyphOutlineContour {
    std::vector<GlyphOutlinePoint> pts;
};
bool font_engine_glyph_outline_em(const GravityLoadedFont* f,
                                  uint32_t cp,
                                  float em_px,
                                  std::vector<GlyphOutlineContour>& out_contours);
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
bool font_engine_rasterize_family(GravityLoadedFont* f,
                                  uint32_t cp,
                                  float fs,
                                  uint16_t weight,
                                  const char* font_family_utf8,
                                  size_t font_family_len,
                                  bool italic,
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
bool font_engine_rasterize_shaped_run_family(GravityLoadedFont* f,
                                             const char* utf8,
                                             size_t utf8_len,
                                             float fs,
                                             uint16_t weight,
                                             uint8_t direction,
                                             const char* font_family_utf8,
                                             size_t font_family_len,
                                             bool italic,
                                             const GravityShapedGlyph** out_glyphs,
                                             size_t* out_count,
                                             void** out_run_token);
void font_engine_free_shaped_run(void* run_token);
GravityTextMetrics font_engine_measure(const GravityLoadedFont* f,
                                       const char* utf8,
                                       size_t len,
                                       float fs,
                                       uint16_t weight);
GravityTextMetrics font_engine_measure_family(const GravityLoadedFont* f,
                                              const char* utf8,
                                              size_t len,
                                              float fs,
                                              uint16_t weight,
                                              const char* font_family_utf8,
                                              size_t font_family_len,
                                              bool italic);
float font_engine_normal_line_height_family(const GravityLoadedFont* f,
                                            float fs,
                                            uint16_t weight,
                                            const char* font_family_utf8,
                                            size_t font_family_len,
                                            bool italic);
float font_engine_x_height_family(const GravityLoadedFont* f,
                                  float fs,
                                  uint16_t weight,
                                  const char* font_family_utf8,
                                  size_t font_family_len,
                                  bool italic);
float font_engine_cap_height_family(const GravityLoadedFont* f,
                                    float fs,
                                    uint16_t weight,
                                    const char* font_family_utf8,
                                    size_t font_family_len,
                                    bool italic);
void font_engine_shape_run(const GravityLoadedFont* f,
                           const char* utf8,
                           size_t len,
                           float fs,
                           uint16_t weight,
                           GravityCssDirection dir,
                           float* out_width_px);
void font_engine_shape_run_family(const GravityLoadedFont* f,
                                  const char* utf8,
                                  size_t len,
                                  float fs,
                                  uint16_t weight,
                                  GravityCssDirection dir,
                                  const char* font_family_utf8,
                                  size_t font_family_len,
                                  bool italic,
                                  float* out_width_px);
#endif

} /* namespace gravity::codecs_internal */

#endif /* GRAVITY_CODECS_INTERNAL_HPP */
