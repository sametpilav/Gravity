#include "codecs_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gravity::codecs_internal {
struct GposExtendedTable;
GposExtendedTable* create_gpos_extended_table(const uint8_t* sfnt_bytes, size_t sfnt_len);
void destroy_gpos_extended_table(GposExtendedTable* tbl) noexcept;
bool lookup_gpos_mark_to_base(const GposExtendedTable* tbl,
                              uint16_t base_gid,
                              uint16_t mark_gid,
                              int16_t& out_dx_units,
                              int16_t& out_dy_units) noexcept;
bool lookup_gpos_mark_to_mark(const GposExtendedTable* tbl,
                              uint16_t mark1_gid,
                              uint16_t mark2_gid,
                              int16_t& out_dx_units,
                              int16_t& out_dy_units) noexcept;
bool lookup_gpos_cursive(const GposExtendedTable* tbl,
                         uint16_t prev_gid,
                         uint16_t curr_gid,
                         int16_t& out_prev_exit_x,
                         int16_t& out_prev_exit_y,
                         int16_t& out_curr_entry_x,
                         int16_t& out_curr_entry_y) noexcept;
} /* namespace gravity::codecs_internal */

namespace {

struct GposExtendedDeleter {
    void operator()(gravity::codecs_internal::GposExtendedTable* p) const noexcept {
        gravity::codecs_internal::destroy_gpos_extended_table(p);
    }
};

constexpr size_t kSfntHeaderSize = 12U;
constexpr size_t kSfntRecordSize = 16U;
constexpr int kGlyphSupersample = 4;
constexpr float kHalf = 0.5F;
constexpr float kQuadFlatTol = 0.25F;
constexpr uint32_t kCmapFormat4 = 4U;
constexpr uint32_t kCmapFormat12 = 12U;
constexpr uint16_t kGlyfFlagOnCurve = 0x01U;
constexpr uint16_t kGlyfFlagXShort = 0x02U;
constexpr uint16_t kGlyfFlagYShort = 0x04U;
constexpr uint16_t kGlyfFlagRepeat = 0x08U;
constexpr uint16_t kGlyfFlagXSameOrPos = 0x10U;
constexpr uint16_t kGlyfFlagYSameOrPos = 0x20U;
constexpr uint16_t kCompFlagArgWords = 0x0001U;
constexpr uint16_t kCompFlagArgsXyValues = 0x0002U;
constexpr uint16_t kCompFlagHasScale = 0x0008U;
constexpr uint16_t kCompFlagMoreComponents = 0x0020U;
constexpr uint16_t kCompFlagHasXyScale = 0x0040U;
constexpr uint16_t kCompFlagHas2x2 = 0x0080U;
constexpr float kF2Dot14Scale = 16384.0F;
/* CSS Fonts 4 §2.4: default oblique angle 14deg (tan(14 deg) = 0.24932800) for synthetic italic. */
constexpr float kSyntheticItalicShearTan = 0.24932800F;
/* CSS Values 4 §5.1.1: fallback advance ratio for 'ch' when U+0030 ('0') is absent from the font. */
constexpr float kCssFallbackChAdvanceRatio = 0.5F;
/* Unicode General Category Cc non-rendering control bounds (CSS Text 3 §4.1.2 / CSS Fonts 3 §5.2). */
constexpr uint32_t kAsciiControlEnd = 0x001FU;
constexpr uint32_t kAsciiTab = 0x0009U;
constexpr uint32_t kAsciiDel = 0x007FU;
constexpr uint32_t kC1ControlEnd = 0x009FU;
/* Unicode General Category Zl/Zp line & paragraph separators (CSS Text 3 §4.1.2 / HarfBuzz). */
constexpr uint32_t kUnicodeLineSeparator = 0x2028U;
constexpr uint32_t kUnicodeParagraphSeparator = 0x2029U;
/* Unicode §23.4 Default_Ignorable Variation Selectors (VS1..VS16 & VS17..VS256). */
constexpr uint32_t kUnicodeVarSelStart = 0xFE00U;
constexpr uint32_t kUnicodeVarSelEnd = 0xFE0FU;
constexpr uint32_t kUnicodeVarSelSuppStart = 0xE0100U;
constexpr uint32_t kUnicodeVarSelSuppEnd = 0xE01EFU;
constexpr uint32_t kMaxGlyfPoints = 65535U;
constexpr size_t kLocaShortEntryBytes = 2U;
constexpr size_t kLocaLongEntryBytes = 4U;
constexpr size_t kDefaultGsubSingleTagCount = 7U;
constexpr float kMaxGlyphCoordPx = 1048576.0F;
constexpr int kMaxRasterGlyphDimPx = 512;

uint16_t be16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8U) | p[1]);
}

int16_t be_s16(const uint8_t* p) noexcept {
    return static_cast<int16_t>(be16(p));
}

uint32_t be32(const uint8_t* p) noexcept {
    return (static_cast<uint32_t>(p[0]) << 24U) | (static_cast<uint32_t>(p[1]) << 16U) |
           (static_cast<uint32_t>(p[2]) << 8U) | static_cast<uint32_t>(p[3]);
}

struct TableSlice {
    const uint8_t* ptr = nullptr;
    size_t len = 0U;
};

struct FontPt {
    float x = 0.0F;
    float y = 0.0F;
    bool on_curve = true;
};

struct GlyphEdge {
    float x0 = 0.0F;
    float y0 = 0.0F;
    float x1 = 0.0F;
    float y1 = 0.0F;
    int dir = 1;
};

struct CachedGlyph {
    int32_t bearing_x = 0;
    int32_t bearing_y = 0;
    uint32_t width = 0U;
    uint32_t height = 0U;
    float advance_px = 0.0F;
    std::vector<uint8_t> alpha;
};

struct ParsedTrueTypeFont {
    std::vector<uint8_t> storage;
    TableSlice head;
    TableSlice maxp;
    TableSlice hhea;
    TableSlice hmtx;
    TableSlice cmap;
    TableSlice loca;
    TableSlice glyf;
    bool has_cff = false;
    gravity::codecs_internal::CffParsedTable cff;
    gravity::codecs_internal::FontShapingContext shaping;
    std::unique_ptr<gravity::codecs_internal::GposExtendedTable, GposExtendedDeleter> gpos_ext;

    static constexpr int16_t kDefaultAscentUnits = static_cast<int16_t>(
        (static_cast<int32_t>(GRAVITY_DEFAULT_FONT_UPEM) *
         static_cast<int32_t>(GRAVITY_LAYOUT_ASCENT_NUM)) /
        static_cast<int32_t>(GRAVITY_LAYOUT_ASCENT_DEN));
    static constexpr int16_t kDefaultDescentUnits = static_cast<int16_t>(
        -(static_cast<int32_t>(GRAVITY_DEFAULT_FONT_UPEM) -
          static_cast<int32_t>(kDefaultAscentUnits)));
    uint16_t units_per_em = static_cast<uint16_t>(GRAVITY_DEFAULT_FONT_UPEM);
    int16_t ascent = kDefaultAscentUnits;
    int16_t descent = kDefaultDescentUnits;
    int16_t metric_ascent = kDefaultAscentUnits;
    int16_t metric_descent = kDefaultDescentUnits;
    int16_t metric_line_gap = 0;
    int16_t line_gap = 0;
    float normal_lh_units = static_cast<float>(GRAVITY_DEFAULT_FONT_UPEM);
    int16_t x_height = 0;
    int16_t cap_height = 0;
    uint16_t num_glyphs = 0U;
    uint16_t num_h_metrics = 0U;
    int16_t index_to_loc_format = 0;
    uint16_t weight_class = GRAVITY_CSS_FONT_WEIGHT_NORMAL;
    bool is_bold = false;
    bool is_italic = false;
    std::string family_lower;
    size_t cmap_subtable_off = 0U;
    uint16_t cmap_format = 0U;
    bool valid = false;
};

bool find_table(const uint8_t* data, size_t len, const char tag[4], TableSlice& out) noexcept;

/* OpenType 'name' table family extractor (nameID 16 Typographic Family preferred over nameID 1 Font Family). */
std::string parse_sfnt_family_lower(const uint8_t* data, size_t len) {
    TableSlice name_tbl{};
    constexpr size_t kNameHdrBytes = 6U;
    constexpr size_t kNameRecBytes = 12U;
    constexpr uint16_t kNameIdFontFamily = 1U;
    constexpr uint16_t kNameIdTypoFamily = 16U;
    constexpr uint16_t kPlatformMac = 1U;
    constexpr uint16_t kPlatformWindows = 3U;
    constexpr uint16_t kLangWindowsEnUs = 0x0409U;
    if (!find_table(data, len, "name", name_tbl) || name_tbl.len < kNameHdrBytes) return {};
    const uint16_t count = be16(name_tbl.ptr + 2U);
    const uint16_t str_off = be16(name_tbl.ptr + 4U);
    if (str_off > name_tbl.len) return {};

    int best_rank = -1;
    std::string best;
    for (uint16_t i = 0U; i < count; ++i) {
        const size_t ro = kNameHdrBytes + static_cast<size_t>(i) * kNameRecBytes;
        if (ro + kNameRecBytes > name_tbl.len) break;
        const uint16_t plat = be16(name_tbl.ptr + ro);
        const uint16_t enc = be16(name_tbl.ptr + ro + 2U);
        const uint16_t lang = be16(name_tbl.ptr + ro + 4U);
        const uint16_t nid = be16(name_tbl.ptr + ro + 6U);
        const uint16_t slen = be16(name_tbl.ptr + ro + 8U);
        const uint16_t soff = be16(name_tbl.ptr + ro + 10U);
        if (nid != kNameIdFontFamily && nid != kNameIdTypoFamily) continue;
        const size_t abs_off = static_cast<size_t>(str_off) + soff;
        if (abs_off + slen > name_tbl.len || slen == 0U) continue;

        int rank = -1;
        std::string decoded;
        if (plat == kPlatformWindows && (enc == 1U || enc == 10U) && (slen % 2U == 0U)) {
            rank = (nid == kNameIdTypoFamily ? 40 : 20) + (lang == kLangWindowsEnUs ? 10 : 0);
            decoded.reserve(slen / 2U);
            for (size_t k = 0U; k + 1U < slen; k += 2U) {
                const uint16_t ch = be16(name_tbl.ptr + abs_off + k);
                if (ch >= 0x20U && ch < 0x7FU) {
                    char c = static_cast<char>(ch);
                    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
                    decoded.push_back(c);
                }
            }
        } else if (plat == kPlatformMac && enc == 0U) {
            rank = (nid == kNameIdTypoFamily ? 15 : 5);
            decoded.reserve(slen);
            for (size_t k = 0U; k < slen; ++k) {
                const uint8_t b = name_tbl.ptr[abs_off + k];
                if (b >= 0x20U && b < 0x7FU) {
                    char c = static_cast<char>(b);
                    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
                    decoded.push_back(c);
                }
            }
        }
        while (!decoded.empty() && decoded.front() == ' ') decoded.erase(decoded.begin());
        while (!decoded.empty() && decoded.back() == ' ') decoded.pop_back();
        if (rank > best_rank && !decoded.empty()) {
            best_rank = rank;
            best = std::move(decoded);
        }
    }
    return best;
}

bool find_table(const uint8_t* data, size_t len, const char tag[4], TableSlice& out) noexcept {
    if (len < kSfntHeaderSize) return false;
    const uint16_t num_tables = be16(data + 4U);
    if (kSfntHeaderSize + static_cast<size_t>(num_tables) * kSfntRecordSize > len) return false;
    for (uint16_t i = 0U; i < num_tables; ++i) {
        const uint8_t* rec = data + kSfntHeaderSize + static_cast<size_t>(i) * kSfntRecordSize;
        if (std::memcmp(rec, tag, 4U) == 0) {
            const uint32_t off = be32(rec + 8U);
            const uint32_t tlen = be32(rec + 12U);
            if (static_cast<size_t>(off) + tlen <= len) {
                out.ptr = data + off;
                out.len = tlen;
                return true;
            }
            return false;
        }
    }
    return false;
}

bool load_truetype(const uint8_t* raw_bytes, size_t raw_len, ParsedTrueTypeFont& font) {
    if (raw_bytes == nullptr || raw_len < kSfntHeaderSize) return false;
    std::vector<uint8_t> unpacked;
    if (gravity::codecs_internal::unpack_font_to_sfnt(raw_bytes, raw_len, unpacked) != GRAVITY_OK ||
        unpacked.size() < kSfntHeaderSize) {
        return false;
    }
    const uint32_t sfnt = be32(unpacked.data());
    if (sfnt != static_cast<uint32_t>(GRAVITY_TTF_SFNT_VERSION_1) &&
        sfnt != 0x74727565U /* 'true' */ &&
        sfnt != static_cast<uint32_t>(GRAVITY_OTF_CFF_SIGNATURE)) {
        return false;
    }

    font = ParsedTrueTypeFont{};
    font.storage = std::move(unpacked);
    const uint8_t* d = font.storage.data();
    const size_t n = font.storage.size();

    if (!find_table(d, n, "head", font.head) || font.head.len < 54U ||
        !find_table(d, n, "maxp", font.maxp) || font.maxp.len < 6U ||
        !find_table(d, n, "hhea", font.hhea) || font.hhea.len < 36U ||
        !find_table(d, n, "hmtx", font.hmtx) ||
        !find_table(d, n, "cmap", font.cmap) || font.cmap.len < 4U) {
        return false;
    }
    find_table(d, n, "loca", font.loca);
    find_table(d, n, "glyf", font.glyf);
    TableSlice cff_slice;
    if (find_table(d, n, "CFF ", cff_slice)) {
        font.has_cff = gravity::codecs_internal::parse_cff_table(cff_slice.ptr, cff_slice.len, font.cff);
    }
    gravity::codecs_internal::build_shaping_context(d, n, font.shaping);
    font.gpos_ext.reset(gravity::codecs_internal::create_gpos_extended_table(d, n));

    font.units_per_em = be16(font.head.ptr + 18U);
    if (font.units_per_em == 0U) font.units_per_em = static_cast<uint16_t>(GRAVITY_DEFAULT_FONT_UPEM);
    const uint16_t mac_style = be16(font.head.ptr + 44U);
    constexpr uint16_t kMacStyleBoldBit = 0x0001U;
    constexpr uint16_t kMacStyleItalicBit = 0x0002U;
    constexpr uint16_t kOs2FsSelectionItalicBit = 0x0001U;
    constexpr uint16_t kOs2FsSelectionObliqueBit = 0x0200U;
    constexpr uint16_t kOs2FsSelectionUseTypoMetricsBit = 0x0080U;
    constexpr size_t kOs2FsSelectionOffset = 62U;
    constexpr size_t kOs2TypoMetricsEndOffset = 74U;
    constexpr size_t kOs2TypoAscenderOffset = 68U;
    constexpr size_t kOs2TypoDescenderOffset = 70U;
    constexpr size_t kOs2TypoLineGapOffset = 72U;
    constexpr uint16_t kOs2VersionWithXCapHeight = 2U;
    constexpr size_t kOs2XHeightOffset = 86U;
    constexpr size_t kOs2CapHeightOffset = 88U;
    constexpr size_t kOs2XCapEndOffset = 90U;
    font.is_bold = ((mac_style & kMacStyleBoldBit) != 0U);
    font.is_italic = ((mac_style & kMacStyleItalicBit) != 0U);
    font.weight_class = font.is_bold ? static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_BOLD)
                                     : static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_NORMAL);
    bool use_typo_metrics = false;
    int16_t typo_ascent = 0;
    int16_t typo_descent = 0;
    int16_t typo_line_gap = 0;
    TableSlice os2_slice;
    if (find_table(d, n, "OS/2", os2_slice) && os2_slice.len >= 6U) {
        const uint16_t os2_ver = be16(os2_slice.ptr);
        const uint16_t wc = be16(os2_slice.ptr + 4U);
        if (wc >= 100U && wc <= 1000U) {
            font.weight_class = wc;
            if (wc >= 600U) font.is_bold = true;
        }
        if (os2_slice.len >= kOs2FsSelectionOffset + 2U) {
            const uint16_t fs_sel = be16(os2_slice.ptr + kOs2FsSelectionOffset);
            if ((fs_sel & (kOs2FsSelectionItalicBit | kOs2FsSelectionObliqueBit)) != 0U) {
                font.is_italic = true;
            }
            if ((fs_sel & kOs2FsSelectionUseTypoMetricsBit) != 0U &&
                os2_slice.len >= kOs2TypoMetricsEndOffset) {
                typo_ascent = be_s16(os2_slice.ptr + kOs2TypoAscenderOffset);
                typo_descent = be_s16(os2_slice.ptr + kOs2TypoDescenderOffset);
                typo_line_gap = be_s16(os2_slice.ptr + kOs2TypoLineGapOffset);
                use_typo_metrics = (typo_ascent > 0);
            }
        }
        if (os2_ver >= kOs2VersionWithXCapHeight && os2_slice.len >= kOs2XCapEndOffset) {
            const int16_t sxh = be_s16(os2_slice.ptr + kOs2XHeightOffset);
            const int16_t scap = be_s16(os2_slice.ptr + kOs2CapHeightOffset);
            if (sxh > 0) font.x_height = sxh;
            if (scap > 0) font.cap_height = scap;
        }
    }
    font.family_lower = parse_sfnt_family_lower(d, n);
    font.index_to_loc_format = be_s16(font.head.ptr + 50U);

    font.ascent = be_s16(font.hhea.ptr + 4U);
    font.descent = be_s16(font.hhea.ptr + 6U);
    font.line_gap = be_s16(font.hhea.ptr + 8U);
    /* OpenType 1.9 / CSS Inline 3 §2.2: prefer OS/2 typographic metrics when USE_TYPO_METRICS (bit 7)
       is set; otherwise use hhea ascender - descender + max(0, lineGap) matching Blink/DirectWrite. */
    if (use_typo_metrics) {
        font.metric_ascent = typo_ascent;
        font.metric_descent = typo_descent;
        font.metric_line_gap = std::max<int16_t>(0, typo_line_gap);
        font.normal_lh_units = static_cast<float>(typo_ascent) +
                               std::fabs(static_cast<float>(typo_descent)) +
                               static_cast<float>(font.metric_line_gap);
    } else {
        font.metric_ascent = font.ascent;
        font.metric_descent = font.descent;
        font.metric_line_gap = std::max<int16_t>(0, font.line_gap);
        font.normal_lh_units = static_cast<float>(font.ascent) +
                               std::fabs(static_cast<float>(font.descent)) +
                               static_cast<float>(font.metric_line_gap);
    }
    font.num_h_metrics = be16(font.hhea.ptr + 34U);
    font.num_glyphs = be16(font.maxp.ptr + 4U);

    const uint16_t cmap_tables = be16(font.cmap.ptr + 2U);
    for (uint16_t i = 0U; i < cmap_tables; ++i) {
        const size_t rec_off = 4U + static_cast<size_t>(i) * 8U;
        if (rec_off + 8U > font.cmap.len) break;
        const uint16_t plat = be16(font.cmap.ptr + rec_off);
        const uint16_t enc = be16(font.cmap.ptr + rec_off + 2U);
        const uint32_t sub_off = be32(font.cmap.ptr + rec_off + 4U);
        if (sub_off + 4U > font.cmap.len) continue;
        const uint16_t fmt = be16(font.cmap.ptr + sub_off);
        const bool unicode_pid = (plat == 0U || (plat == 3U && (enc == 1U || enc == 10U)));
        if (unicode_pid && (fmt == kCmapFormat12 || (fmt == kCmapFormat4 && font.cmap_format != kCmapFormat12))) {
            font.cmap_subtable_off = sub_off;
            font.cmap_format = fmt;
        }
    }
    font.valid = (font.cmap_format != 0U && font.num_glyphs > 0U);
    return font.valid;
}

uint16_t lookup_glyph_index(const ParsedTrueTypeFont& f, uint32_t cp) noexcept {
    if (!f.valid || f.cmap_subtable_off == 0U) return 0U;
    const uint8_t* sub = f.cmap.ptr + f.cmap_subtable_off;
    const size_t avail = f.cmap.len - f.cmap_subtable_off;

    if (f.cmap_format == kCmapFormat12 && avail >= 16U) {
        const uint32_t ngroups = be32(sub + 12U);
        const uint32_t max_groups = static_cast<uint32_t>((avail - 16U) / 12U);
        uint32_t lo = 0U;
        uint32_t hi = std::min(ngroups, max_groups);
        while (lo < hi) {
            const uint32_t mid = lo + (hi - lo) / 2U;
            const uint8_t* g = sub + 16U + static_cast<size_t>(mid) * 12U;
            const uint32_t start_cc = be32(g);
            const uint32_t end_cc = be32(g + 4U);
            if (cp < start_cc) {
                hi = mid;
            } else if (cp > end_cc) {
                lo = mid + 1U;
            } else {
                const uint32_t start_gid = be32(g + 8U);
                return static_cast<uint16_t>(start_gid + (cp - start_cc));
            }
        }
        return 0U;
    }

    if (f.cmap_format == kCmapFormat4 && avail >= 14U && cp <= 0xFFFFU) {
        const uint16_t seg_count_x2 = be16(sub + 6U);
        const size_t seg_count = seg_count_x2 / 2U;
        const size_t end_codes_off = 14U;
        const size_t start_codes_off = end_codes_off + seg_count_x2 + 2U;
        const size_t id_delta_off = start_codes_off + seg_count_x2;
        const size_t id_range_off = id_delta_off + seg_count_x2;
        if (id_range_off + seg_count_x2 > avail) return 0U;

        const uint16_t c16 = static_cast<uint16_t>(cp);
        for (size_t i = 0U; i < seg_count; ++i) {
            const uint16_t end_c = be16(sub + end_codes_off + i * 2U);
            if (c16 > end_c) continue;
            const uint16_t start_c = be16(sub + start_codes_off + i * 2U);
            if (c16 < start_c) break;
            const uint16_t delta = be16(sub + id_delta_off + i * 2U);
            const uint16_t range_off = be16(sub + id_range_off + i * 2U);
            if (range_off == 0U) {
                return static_cast<uint16_t>(c16 + delta);
            }
            const size_t roff_pos = id_range_off + i * 2U;
            const size_t gidx_pos = roff_pos + range_off + static_cast<size_t>(c16 - start_c) * 2U;
            if (gidx_pos + 2U > avail) return 0U;
            const uint16_t gid = be16(sub + gidx_pos);
            return gid == 0U ? 0U : static_cast<uint16_t>(gid + delta);
        }
    }
    return 0U;
}

float glyph_advance_units(const ParsedTrueTypeFont& f, uint16_t gid) noexcept {
    if (f.num_h_metrics == 0U || f.hmtx.ptr == nullptr) return 0.0F;
    const uint16_t clamped = std::min<uint16_t>(gid, static_cast<uint16_t>(f.num_h_metrics - 1U));
    const size_t off = static_cast<size_t>(clamped) * 4U;
    if (off + 4U > f.hmtx.len) return 0.0F;
    return static_cast<float>(be16(f.hmtx.ptr + off));
}

bool glyph_offset_range(const ParsedTrueTypeFont& f,
                        uint16_t gid,
                        size_t& out_start,
                        size_t& out_end) noexcept {
    if (f.glyf.ptr == nullptr || f.loca.ptr == nullptr || gid >= f.num_glyphs) return false;
    if (f.index_to_loc_format == 0) {
        const size_t next_idx = static_cast<size_t>(gid) + 1U;
        if (next_idx * kLocaShortEntryBytes + kLocaShortEntryBytes > f.loca.len) return false;
        out_start = static_cast<size_t>(be16(f.loca.ptr + static_cast<size_t>(gid) * kLocaShortEntryBytes)) *
                    kLocaShortEntryBytes;
        out_end = static_cast<size_t>(be16(f.loca.ptr + next_idx * kLocaShortEntryBytes)) *
                  kLocaShortEntryBytes;
    } else {
        const size_t next_idx = static_cast<size_t>(gid) + 1U;
        if (next_idx * kLocaLongEntryBytes + kLocaLongEntryBytes > f.loca.len) return false;
        out_start = static_cast<size_t>(be32(f.loca.ptr + static_cast<size_t>(gid) * kLocaLongEntryBytes));
        out_end = static_cast<size_t>(be32(f.loca.ptr + next_idx * kLocaLongEntryBytes));
    }
    return out_start <= out_end && out_end <= f.glyf.len;
}

void flatten_ttf_quad(FontPt p0, FontPt p1, FontPt p2, float flat_tol, std::vector<FontPt>& out) {
    const float mx = (p0.x + 2.0F * p1.x + p2.x) * 0.25F;
    const float my = (p0.y + 2.0F * p1.y + p2.y) * 0.25F;
    const float lx = (p0.x + p2.x) * kHalf;
    const float ly = (p0.y + p2.y) * kHalf;
    if (std::hypot(mx - lx, my - ly) <= flat_tol || out.size() > 4096U) {
        out.push_back(p2);
        return;
    }
    const FontPt q0{(p0.x + p1.x) * kHalf, (p0.y + p1.y) * kHalf, true};
    const FontPt q1{(p1.x + p2.x) * kHalf, (p1.y + p2.y) * kHalf, true};
    const FontPt m{(q0.x + q1.x) * kHalf, (q0.y + q1.y) * kHalf, true};
    flatten_ttf_quad(p0, q0, m, flat_tol, out);
    flatten_ttf_quad(m, q1, p2, flat_tol, out);
}

bool extract_glyph_contours_poly(const ParsedTrueTypeFont& f,
                                 uint16_t gid,
                                 float scale_px,
                                 float a,
                                 float b,
                                 float c,
                                 float d,
                                 float tx,
                                 float ty,
                                 int depth,
                                 std::vector<GlyphEdge>* out_edges,
                                 std::vector<gravity::codecs_internal::GlyphOutlineContour>* out_contours,
                                 float font_size_px = 0.0F,
                                 uint16_t font_weight = GRAVITY_CSS_FONT_WEIGHT_NORMAL) {
    if (depth > 8) return false;
    size_t gs = 0U, ge = 0U;
    if (!glyph_offset_range(f, gid, gs, ge)) return false;
    if (gs == ge) return true; /* Blank space glyph */
    if (gs + 10U > ge) return false;

    const uint8_t* g = f.glyf.ptr + gs;
    const size_t glen = ge - gs;
    const int16_t num_contours = be_s16(g);

    if (num_contours < 0) {
        size_t pos = 10U;
        bool more = true;
        while (more && pos + 4U <= glen) {
            const uint16_t flags = be16(g + pos);
            const uint16_t sub_gid = be16(g + pos + 2U);
            pos += 4U;
            float dx_u = 0.0F;
            float dy_u = 0.0F;
            if ((flags & kCompFlagArgWords) != 0U) {
                if (pos + 4U > glen) break;
                dx_u = static_cast<float>(be_s16(g + pos));
                dy_u = static_cast<float>(be_s16(g + pos + 2U));
                pos += 4U;
            } else {
                if (pos + 2U > glen) break;
                dx_u = static_cast<float>(static_cast<int8_t>(g[pos]));
                dy_u = static_cast<float>(static_cast<int8_t>(g[pos + 1U]));
                pos += 2U;
            }
            float ma = 1.0F, mb = 0.0F, mc = 0.0F, md = 1.0F;
            if ((flags & kCompFlagHasScale) != 0U) {
                if (pos + 2U > glen) break;
                ma = md = static_cast<float>(be_s16(g + pos)) / kF2Dot14Scale;
                pos += 2U;
            } else if ((flags & kCompFlagHasXyScale) != 0U) {
                if (pos + 4U > glen) break;
                ma = static_cast<float>(be_s16(g + pos)) / kF2Dot14Scale;
                md = static_cast<float>(be_s16(g + pos + 2U)) / kF2Dot14Scale;
                pos += 4U;
            } else if ((flags & kCompFlagHas2x2) != 0U) {
                if (pos + 8U > glen) break;
                ma = static_cast<float>(be_s16(g + pos)) / kF2Dot14Scale;
                mb = static_cast<float>(be_s16(g + pos + 2U)) / kF2Dot14Scale;
                mc = static_cast<float>(be_s16(g + pos + 4U)) / kF2Dot14Scale;
                md = static_cast<float>(be_s16(g + pos + 6U)) / kF2Dot14Scale;
                pos += 8U;
            }
            const float off_x = ((flags & kCompFlagArgsXyValues) != 0U) ? (dx_u * scale_px) : 0.0F;
            const float off_y = ((flags & kCompFlagArgsXyValues) != 0U) ? (dy_u * scale_px) : 0.0F;
            extract_glyph_contours_poly(
                f, sub_gid, scale_px, a * ma + c * mb, b * ma + d * mb, a * mc + c * md,
                b * mc + d * md, tx + off_x, ty + off_y, depth + 1, out_edges, out_contours,
                font_size_px, font_weight);
            more = (flags & kCompFlagMoreComponents) != 0U;
        }
        return true;
    }

    if (num_contours == 0) return true;
    const size_t hdr_end = 10U + static_cast<size_t>(num_contours) * 2U;
    if (hdr_end + 2U > glen) return false;
    std::vector<uint16_t> end_pts(static_cast<size_t>(num_contours));
    for (int16_t i = 0; i < num_contours; ++i) {
        const uint16_t ep = be16(g + 10U + static_cast<size_t>(i) * 2U);
        if (i > 0 && ep < end_pts[static_cast<size_t>(i - 1)]) return false;
        end_pts[static_cast<size_t>(i)] = ep;
    }
    const uint32_t npts_u32 = static_cast<uint32_t>(end_pts.back()) + 1U;
    const uint16_t instr_len = be16(g + hdr_end);
    size_t pos = hdr_end + 2U + instr_len;
    if (pos > glen || npts_u32 == 0U || npts_u32 > kMaxGlyfPoints) return false;
    const uint16_t npts = static_cast<uint16_t>(npts_u32);

    std::vector<uint8_t> flags(npts, 0U);
    size_t fi = 0U;
    while (fi < npts && pos < glen) {
        const uint8_t fl = g[pos++];
        flags[fi++] = fl;
        if ((fl & kGlyfFlagRepeat) != 0U && pos < glen) {
            const uint8_t rep = g[pos++];
            for (uint8_t r = 0U; r < rep && fi < npts; ++r) flags[fi++] = fl;
        }
    }
    if (fi != npts) return false;

    std::vector<int32_t> xs(npts, 0);
    std::vector<int32_t> ys(npts, 0);
    int32_t cur_x = 0;
    for (size_t i = 0U; i < npts; ++i) {
        const uint8_t fl = flags[i];
        if ((fl & kGlyfFlagXShort) != 0U) {
            if (pos >= glen) return false;
            const int32_t v = g[pos++];
            cur_x += ((fl & kGlyfFlagXSameOrPos) != 0U) ? v : -v;
        } else if ((fl & kGlyfFlagXSameOrPos) == 0U) {
            if (pos + 2U > glen) return false;
            cur_x += be_s16(g + pos);
            pos += 2U;
        }
        xs[i] = cur_x;
    }
    int32_t cur_y = 0;
    for (size_t i = 0U; i < npts; ++i) {
        const uint8_t fl = flags[i];
        if ((fl & kGlyfFlagYShort) != 0U) {
            if (pos >= glen) return false;
            const int32_t v = g[pos++];
            cur_y += ((fl & kGlyfFlagYSameOrPos) != 0U) ? v : -v;
        } else if ((fl & kGlyfFlagYSameOrPos) == 0U) {
            if (pos + 2U > glen) return false;
            cur_y += be_s16(g + pos);
            pos += 2U;
        }
        ys[i] = cur_y;
    }

    std::vector<float> var_xs;
    std::vector<float> var_ys;
    const bool has_gvar = gravity::codecs_internal::apply_gvar_glyph_deltas(
        f.shaping, gid, font_size_px, font_weight, end_pts, xs, ys, var_xs, var_ys);

    const float flat_tol = std::max(0.05F, kQuadFlatTol);
    size_t cstart = 0U;
    for (int16_t ci = 0; ci < num_contours; ++ci) {
        const size_t cend = end_pts[static_cast<size_t>(ci)];
        if (cend < cstart || cend >= npts) break;
        std::vector<FontPt> raw_pts;
        for (size_t pi = cstart; pi <= cend; ++pi) {
            const float px_u = (has_gvar ? var_xs[pi] : static_cast<float>(xs[pi])) * scale_px;
            const float py_u = (has_gvar ? var_ys[pi] : static_cast<float>(ys[pi])) * scale_px;
            const float fx = a * px_u + c * py_u + tx;
            const float fy = -(b * px_u + d * py_u + ty);
            raw_pts.push_back(FontPt{fx, fy, (flags[pi] & kGlyfFlagOnCurve) != 0U});
        }
        cstart = cend + 1U;
        if (raw_pts.size() < 2U) continue;

        std::vector<FontPt> norm;
        const size_t n = raw_pts.size();
        size_t first_on = n;
        for (size_t k = 0U; k < n; ++k) {
            if (raw_pts[k].on_curve) { first_on = k; break; }
        }
        if (first_on == n) {
            norm.push_back(FontPt{
                (raw_pts.back().x + raw_pts[0].x) * kHalf,
                (raw_pts.back().y + raw_pts[0].y) * kHalf, true});
            first_on = 0U;
        }
        for (size_t k = 0U; k < n; ++k) {
            norm.push_back(raw_pts[(first_on + k) % n]);
        }

        std::vector<FontPt> poly;
        poly.push_back(norm[0]);
        for (size_t k = 1U; k < norm.size(); ++k) {
            const FontPt& p = norm[k];
            if (p.on_curve) {
                poly.push_back(p);
            } else {
                const FontPt& next = (k + 1U < norm.size()) ? norm[k + 1U] : norm[0];
                if (next.on_curve) {
                    flatten_ttf_quad(poly.back(), p, next, flat_tol, poly);
                    ++k;
                } else {
                    const FontPt mid{(p.x + next.x) * kHalf, (p.y + next.y) * kHalf, true};
                    flatten_ttf_quad(poly.back(), p, mid, flat_tol, poly);
                }
            }
        }
        if (out_contours != nullptr && poly.size() >= 3U) {
            gravity::codecs_internal::GlyphOutlineContour oc;
            oc.pts.reserve(poly.size());
            for (const FontPt& pt : poly) oc.pts.push_back(gravity::codecs_internal::GlyphOutlinePoint{pt.x, pt.y});
            out_contours->push_back(std::move(oc));
        }
        if (out_edges != nullptr) {
            for (size_t k = 0U; k < poly.size(); ++k) {
                const FontPt& pa = poly[k];
                const FontPt& pb = poly[(k + 1U) % poly.size()];
                if (std::fabs(pa.y - pb.y) < 1e-5F) continue;
                if (pa.y < pb.y) {
                    out_edges->push_back(GlyphEdge{pa.x, pa.y, pb.x, pb.y, 1});
                } else {
                    out_edges->push_back(GlyphEdge{pb.x, pb.y, pa.x, pa.y, -1});
                }
            }
        }
    }
    return true;
}

bool extract_glyph_contours(const ParsedTrueTypeFont& f,
                            uint16_t gid,
                            float scale_px,
                            float a,
                            float b,
                            float c,
                            float d,
                            float tx,
                            float ty,
                            int depth,
                            std::vector<GlyphEdge>& out_edges,
                            float font_size_px = 0.0F,
                            uint16_t font_weight = GRAVITY_CSS_FONT_WEIGHT_NORMAL) {
    return extract_glyph_contours_poly(f, gid, scale_px, a, b, c, d, tx, ty, depth, &out_edges,
                                       nullptr, font_size_px, font_weight);
}

CachedGlyph apply_synthetic_bold(const CachedGlyph& src, float fs) {
    if (src.alpha.empty() || src.width == 0U || src.height == 0U) return src;
    const uint32_t extra = static_cast<uint32_t>(std::clamp<int>(
        static_cast<int>(std::lround(fs * 0.04F)), 1, 2));
    CachedGlyph dst{};
    dst.bearing_x = src.bearing_x;
    dst.bearing_y = src.bearing_y;
    dst.width = src.width + extra;
    dst.height = src.height;
    dst.advance_px = src.advance_px + static_cast<float>(extra) * kHalf;
    dst.alpha.assign(static_cast<size_t>(dst.width) * dst.height, 0U);
    for (uint32_t y = 0U; y < src.height; ++y) {
        const uint8_t* sr = src.alpha.data() + static_cast<size_t>(y) * src.width;
        uint8_t* dr = dst.alpha.data() + static_cast<size_t>(y) * dst.width;
        for (uint32_t x = 0U; x < src.width; ++x) {
            uint8_t v = sr[x];
            if (v == 0U) continue;
            for (uint32_t s = 0U; s <= extra; ++s) {
                if (v > dr[x + s]) dr[x + s] = v;
            }
        }
    }
    return dst;
}

CachedGlyph rasterize_ttf_glyph_by_id(const ParsedTrueTypeFont& f,
                                      uint16_t gid,
                                      float font_size_px,
                                      bool synth_bold,
                                      uint16_t font_weight = GRAVITY_CSS_FONT_WEIGHT_NORMAL,
                                      uint8_t subpixel_phase = 0U,
                                      bool synth_italic = false) {
    CachedGlyph out{};
    const float fs = (std::isfinite(font_size_px) && font_size_px > 0.0F)
                         ? std::min(font_size_px, kMaxGlyphCoordPx)
                         : static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    if (f.units_per_em == 0U) return out;
    const float scale = fs / static_cast<float>(f.units_per_em);
    const uint8_t eff_phase =
        static_cast<uint8_t>(subpixel_phase & static_cast<uint8_t>(GRAVITY_FONT_SUBPIXEL_PHASE_MASK));
    const float sub_shift_px =
        static_cast<float>(eff_phase) / static_cast<float>(GRAVITY_FONT_SUBPIXEL_PHASE_COUNT);
    const float var_adv = gravity::codecs_internal::lookup_hvar_advance_delta(
        f.shaping, gid, fs, font_weight);
    out.advance_px = std::max(0.0F, (glyph_advance_units(f, gid) + var_adv) * scale);

    const float italic_shear = synth_italic ? kSyntheticItalicShearTan : 0.0F;
    std::vector<GlyphEdge> edges;
    if (f.has_cff) {
        std::vector<gravity::codecs_internal::CffContourSegment> cff_segs;
        float cff_adv = 0.0F;
        if (gravity::codecs_internal::extract_cff_glyph_segments(f.cff, gid, scale, cff_segs, cff_adv)) {
            if (cff_adv > 0.0F && out.advance_px <= 0.0F) out.advance_px = cff_adv;
            for (const auto& s : cff_segs) {
                if (std::fabs(s.y0 - s.y1) <= 1e-6F) continue;
                /* CFF segments use Y-down raster space; shear top (-y) to the right (+x). */
                const float x0 = s.x0 - s.y0 * italic_shear + sub_shift_px;
                const float x1 = s.x1 - s.y1 * italic_shear + sub_shift_px;
                if (s.y0 < s.y1) edges.push_back(GlyphEdge{x0, s.y0, x1, s.y1, 1});
                else edges.push_back(GlyphEdge{x1, s.y1, x0, s.y0, -1});
            }
        }
        if (edges.empty()) return out;
    } else if (!extract_glyph_contours(f, gid, scale, 1.0F, 0.0F, italic_shear, 1.0F, sub_shift_px, 0.0F, 0,
                                       edges, fs, font_weight) ||
               edges.empty()) {
        return out;
    }

    float min_x = edges[0].x0, min_y = edges[0].y0;
    float max_x = edges[0].x0, max_y = edges[0].y0;
    for (const GlyphEdge& e : edges) {
        if (!std::isfinite(e.x0) || !std::isfinite(e.y0) ||
            !std::isfinite(e.x1) || !std::isfinite(e.y1)) {
            return out;
        }
        min_x = std::min({min_x, e.x0, e.x1});
        min_y = std::min(min_y, e.y0);
        max_x = std::max({max_x, e.x0, e.x1});
        max_y = std::max(max_y, e.y1);
    }

    const int ix0 = static_cast<int>(std::floor(std::clamp(min_x, -kMaxGlyphCoordPx, kMaxGlyphCoordPx)));
    const int iy0 = static_cast<int>(std::floor(std::clamp(min_y, -kMaxGlyphCoordPx, kMaxGlyphCoordPx)));
    const int ix1 = static_cast<int>(std::ceil(std::clamp(max_x, -kMaxGlyphCoordPx, kMaxGlyphCoordPx)));
    const int iy1 = static_cast<int>(std::ceil(std::clamp(max_y, -kMaxGlyphCoordPx, kMaxGlyphCoordPx)));
    if (ix1 <= ix0 || iy1 <= iy0) return out;

    const uint32_t bw = static_cast<uint32_t>(std::min(ix1 - ix0, kMaxRasterGlyphDimPx));
    const uint32_t bh = static_cast<uint32_t>(std::min(iy1 - iy0, kMaxRasterGlyphDimPx));
    out.bearing_x = ix0;
    out.bearing_y = -iy0; /* raster space had Y downward from baseline -> upward offset is -iy0 */
    out.width = bw;
    out.height = bh;
    out.alpha.assign(static_cast<size_t>(bw) * bh, 0U);

    struct CrossX {
        float x = 0.0F;
        int dir = 1;
    };
    std::vector<CrossX> xs;
    for (uint32_t py = 0U; py < bh; ++py) {
        std::vector<int> row_hits(bw, 0);
        for (int sy = 0; sy < kGlyphSupersample; ++sy) {
            const float scan_y =
                static_cast<float>(iy0 + static_cast<int>(py)) +
                (static_cast<float>(sy) + kHalf) / static_cast<float>(kGlyphSupersample);
            xs.clear();
            for (const GlyphEdge& e : edges) {
                if (scan_y >= e.y0 && scan_y < e.y1) {
                    const float t = (scan_y - e.y0) / (e.y1 - e.y0);
                    xs.push_back(CrossX{e.x0 + t * (e.x1 - e.x0), e.dir});
                }
            }
            if (xs.empty()) continue;
            std::sort(xs.begin(), xs.end(), [](const CrossX& a, const CrossX& b) { return a.x < b.x; });
            for (uint32_t px = 0U; px < bw; ++px) {
                for (int sx = 0; sx < kGlyphSupersample; ++sx) {
                    const float sample_x =
                        static_cast<float>(ix0 + static_cast<int>(px)) +
                        (static_cast<float>(sx) + kHalf) / static_cast<float>(kGlyphSupersample);
                    int wind = 0;
                    for (const CrossX& cx : xs) {
                        if (cx.x > sample_x) break;
                        wind += cx.dir;
                    }
                    if (wind != 0) ++row_hits[px];
                }
            }
        }
        const float denom = static_cast<float>(kGlyphSupersample * kGlyphSupersample);
        for (uint32_t px = 0U; px < bw; ++px) {
            const uint8_t a8 = static_cast<uint8_t>(std::lround(
                (static_cast<float>(row_hits[px]) / denom) *
                static_cast<float>(GRAVITY_CSS_CHANNEL_MAX)));
            out.alpha[static_cast<size_t>(py) * bw + px] = a8;
        }
    }
    return synth_bold ? apply_synthetic_bold(out, fs) : out;
}

uint32_t decode_utf8_step(const char* s, size_t len, size_t& i) noexcept {
    const uint8_t b = static_cast<uint8_t>(s[i++]);
    if (b < 0x80U) return b;
    if ((b & 0xE0U) == 0xC0U && i < len) {
        return ((b & 0x1FU) << 6U) | (static_cast<uint8_t>(s[i++]) & 0x3FU);
    }
    if ((b & 0xF0U) == 0xE0U && i + 1U < len) {
        const uint8_t b1 = static_cast<uint8_t>(s[i++]);
        const uint8_t b2 = static_cast<uint8_t>(s[i++]);
        return ((b & 0x0FU) << 12U) | ((b1 & 0x3FU) << 6U) | (b2 & 0x3FU);
    }
    if ((b & 0xF8U) == 0xF0U && i + 2U < len) {
        const uint8_t b1 = static_cast<uint8_t>(s[i++]);
        const uint8_t b2 = static_cast<uint8_t>(s[i++]);
        const uint8_t b3 = static_cast<uint8_t>(s[i++]);
        return ((b & 0x07U) << 18U) | ((b1 & 0x3FU) << 12U) | ((b2 & 0x3FU) << 6U) | (b3 & 0x3FU);
    }
    return static_cast<uint32_t>(GRAVITY_UNICODE_REPLACEMENT);
}

} /* namespace */

namespace gravity::codecs_internal {

struct FontFaceEntry {
    ParsedTrueTypeFont font{};
    std::string lang_tag;
    std::string family_alias_lower;
    std::unordered_map<uint64_t, CachedGlyph> glyph_cache;
};

struct GravityLoadedFont {
    uint64_t instance_id = 0ULL;
    uint64_t faces_version = 1ULL;
    std::vector<std::unique_ptr<FontFaceEntry>> faces;
};

namespace {

std::atomic<uint64_t> g_next_font_instance_id{1ULL};

constexpr size_t kThreadLocalFamilyCacheSlots = 32U;
constexpr size_t kThreadLocalMetricCacheSlots = 64U;
constexpr size_t kMaxCachedFamilyKeyLen = 256U;
constexpr size_t kShapeWidthCacheSlots = 8192U;
constexpr size_t kShapeWidthCacheMask = kShapeWidthCacheSlots - 1U;
constexpr size_t kShapeWidthMaxTextBytes = 192U;
constexpr size_t kShapeWidthMaxFamilyBytes = 96U;
constexpr uint64_t kShapeWidthFnvOffset = 14695981039346656037ULL;
constexpr uint64_t kShapeWidthFnvPrime = 1099511628211ULL;

struct ThreadShapeWidthSlot {
    uint64_t font_id = 0ULL;
    uint64_t font_ver = 0ULL;
    uint32_t font_size_bits = 0U;
    uint16_t weight = 0U;
    uint8_t dir = 0U;
    uint8_t italic = 0U;
    uint8_t text_len = 0U;
    uint8_t fam_len = 0U;
    bool valid = false;
    float width_px = 0.0F;
    char text[kShapeWidthMaxTextBytes]{};
    char fam[kShapeWidthMaxFamilyBytes]{};
};

struct ThreadShapeWidthCache {
    std::unique_ptr<std::array<ThreadShapeWidthSlot, kShapeWidthCacheSlots>> slots;
    std::array<ThreadShapeWidthSlot, kShapeWidthCacheSlots>& ensure() {
        if (!slots) {
            slots = std::make_unique<std::array<ThreadShapeWidthSlot, kShapeWidthCacheSlots>>();
        }
        return *slots;
    }
};

ThreadShapeWidthCache& thread_shape_width_cache() {
    thread_local ThreadShapeWidthCache cache{};
    return cache;
}

uint64_t fnv1a_mix_u64(uint64_t h, uint64_t v) noexcept {
    constexpr uint32_t kByteShift = 8U;
    constexpr uint64_t kByteMask = 0xFFULL;
    for (uint32_t i = 0U; i < static_cast<uint32_t>(sizeof(uint64_t)); ++i) {
        h ^= (v >> (i * kByteShift)) & kByteMask;
        h *= kShapeWidthFnvPrime;
    }
    return h;
}

uint64_t fnv1a_mix_bytes(uint64_t h, const char* data, size_t len) noexcept {
    for (size_t i = 0U; i < len; ++i) {
        h ^= static_cast<uint8_t>(data[i]);
        h *= kShapeWidthFnvPrime;
    }
    return h;
}

struct ThreadFamilyCandSlot {
    std::string key;
    std::vector<std::string> cands;
    uint64_t stamp = 0ULL;
};

void expand_css_family_candidates(std::string_view fam_list, std::vector<std::string>& out_cands);
size_t select_face_for_cp_family(const GravityLoadedFont* f,
                                 uint32_t cp,
                                 uint16_t requested_weight,
                                 const std::vector<std::string>* family_cands,
                                 bool want_italic,
                                 uint16_t& out_gid,
                                 bool& out_synth_bold) noexcept;

struct ThreadPrimaryMetricSlot {
    uint64_t font_id = 0ULL;
    uint64_t font_ver = 0ULL;
    uint16_t weight = 0U;
    bool italic = false;
    std::string family;
    size_t space_face_idx = 0U;
    float normal_lh_ratio = 0.0F;
    float metric_ascent_ratio = 0.0F;
    float metric_descent_ratio = 0.0F;
    float metric_line_gap_ratio = 0.0F;
    float x_height_ratio = 0.0F;
    float cap_height_ratio = 0.0F;
    float ch_advance_ratio = 0.0F;
    bool ch_synth_bold = false;
    bool ch_has_hvar = false;
    float ascent_ratio = 0.0F;
    float descent_ratio = 0.0F;
    uint64_t stamp = 0ULL;
};

struct ThreadFontLookupCache {
    std::array<ThreadFamilyCandSlot, kThreadLocalFamilyCacheSlots> fam_slots{};
    std::array<ThreadPrimaryMetricSlot, kThreadLocalMetricCacheSlots> metric_slots{};
    uint64_t clock = 1ULL;
};

ThreadFontLookupCache& thread_font_cache() {
    thread_local ThreadFontLookupCache cache{};
    return cache;
}

const std::vector<std::string>* lookup_or_expand_css_family_candidates(
    std::string_view fam_list,
    std::vector<std::string>& fallback_buf) {
    if (fam_list.empty()) return nullptr;
    if (fam_list.size() > kMaxCachedFamilyKeyLen) {
        expand_css_family_candidates(fam_list, fallback_buf);
        return fallback_buf.empty() ? nullptr : &fallback_buf;
    }
    ThreadFontLookupCache& c = thread_font_cache();
    size_t evict_idx = 0U;
    uint64_t oldest = UINT64_MAX;
    for (size_t i = 0U; i < c.fam_slots.size(); ++i) {
        auto& sl = c.fam_slots[i];
        if (sl.stamp != 0ULL && sl.key == fam_list) {
            sl.stamp = ++c.clock;
            return sl.cands.empty() ? nullptr : &sl.cands;
        }
        if (sl.stamp < oldest) {
            oldest = sl.stamp;
            evict_idx = i;
        }
    }
    auto& dst = c.fam_slots[evict_idx];
    dst.key.assign(fam_list.data(), fam_list.size());
    expand_css_family_candidates(fam_list, dst.cands);
    dst.stamp = ++c.clock;
    return dst.cands.empty() ? nullptr : &dst.cands;
}

const ThreadPrimaryMetricSlot& lookup_or_compute_primary_metrics(
    const GravityLoadedFont* f,
    uint16_t font_weight,
    const char* font_family_utf8,
    size_t font_family_len,
    bool italic) {
    const std::string_view fam_sv(
        (font_family_utf8 != nullptr && font_family_len > 0U) ? font_family_utf8 : "",
        (font_family_utf8 != nullptr) ? font_family_len : 0U);
    ThreadFontLookupCache& c = thread_font_cache();
    size_t evict_idx = 0U;
    uint64_t oldest = UINT64_MAX;
    for (size_t i = 0U; i < c.metric_slots.size(); ++i) {
        auto& sl = c.metric_slots[i];
        if (sl.stamp != 0ULL && sl.font_id == f->instance_id && sl.font_ver == f->faces_version &&
            sl.weight == font_weight && sl.italic == italic && sl.family == fam_sv) {
            sl.stamp = ++c.clock;
            return sl;
        }
        if (sl.stamp < oldest) {
            oldest = sl.stamp;
            evict_idx = i;
        }
    }
    auto& dst = c.metric_slots[evict_idx];
    dst.font_id = f->instance_id;
    dst.font_ver = f->faces_version;
    dst.weight = font_weight;
    dst.italic = italic;
    if (fam_sv.size() <= kMaxCachedFamilyKeyLen) {
        dst.family.assign(fam_sv.data(), fam_sv.size());
    } else {
        dst.family.clear();
    }
    std::vector<std::string> fam_tmp;
    const std::vector<std::string>* fam_ptr = lookup_or_expand_css_family_candidates(fam_sv, fam_tmp);

    uint16_t gid = 0U;
    bool sb = false;
    dst.space_face_idx = select_face_for_cp_family(
        f, static_cast<uint32_t>(' '), font_weight, fam_ptr, italic, gid, sb);
    const ParsedTrueTypeFont& sp_font = f->faces[dst.space_face_idx]->font;
    if (sp_font.units_per_em > 0U) {
        const float inv_upem = 1.0F / static_cast<float>(sp_font.units_per_em);
        dst.normal_lh_ratio = (sp_font.normal_lh_units > 0.0F) ? (sp_font.normal_lh_units * inv_upem) : 0.0F;
        dst.metric_ascent_ratio = static_cast<float>(sp_font.metric_ascent) * inv_upem;
        dst.metric_descent_ratio = std::fabs(static_cast<float>(sp_font.metric_descent) * inv_upem);
        dst.metric_line_gap_ratio = static_cast<float>(sp_font.metric_line_gap) * inv_upem;
        dst.ascent_ratio = static_cast<float>(sp_font.ascent) * inv_upem;
        dst.descent_ratio = std::fabs(static_cast<float>(sp_font.descent) * inv_upem);
    } else {
        dst.normal_lh_ratio = 0.0F;
        dst.metric_ascent_ratio = 0.0F;
        dst.metric_descent_ratio = 0.0F;
        dst.metric_line_gap_ratio = 0.0F;
        dst.ascent_ratio = 0.0F;
        dst.descent_ratio = 0.0F;
    }

    const size_t x_idx = select_face_for_cp_family(
        f, static_cast<uint32_t>('x'), font_weight, fam_ptr, italic, gid, sb);
    const ParsedTrueTypeFont& xf = f->faces[x_idx]->font;
    dst.x_height_ratio = (xf.units_per_em > 0U && xf.x_height > 0)
                             ? (static_cast<float>(xf.x_height) / static_cast<float>(xf.units_per_em))
                             : 0.0F;

    const size_t cap_idx = select_face_for_cp_family(
        f, static_cast<uint32_t>('H'), font_weight, fam_ptr, italic, gid, sb);
    const ParsedTrueTypeFont& cf = f->faces[cap_idx]->font;
    dst.cap_height_ratio = (cf.units_per_em > 0U && cf.cap_height > 0)
                               ? (static_cast<float>(cf.cap_height) / static_cast<float>(cf.units_per_em))
                               : 0.0F;

    uint16_t zero_gid = 0U;
    bool zero_sb = false;
    const size_t z_idx = select_face_for_cp_family(
        f, static_cast<uint32_t>('0'), font_weight, fam_ptr, italic, zero_gid, zero_sb);
    const ParsedTrueTypeFont& zf = f->faces[z_idx]->font;
    if (zero_gid == 0U) {
        /* CSS Values 4 §5.1.1: when the '0' (U+0030) glyph is absent, 'ch' defaults to 0.5em. */
        dst.ch_advance_ratio = kCssFallbackChAdvanceRatio;
        dst.ch_synth_bold = false;
        dst.ch_has_hvar = false;
    } else {
        dst.ch_synth_bold = zero_sb;
        dst.ch_has_hvar = zf.shaping.hvar.valid;
        if (zf.units_per_em > 0U && !dst.ch_has_hvar) {
            dst.ch_advance_ratio = glyph_advance_units(zf, zero_gid) / static_cast<float>(zf.units_per_em);
        } else {
            dst.ch_advance_ratio = 0.0F;
        }
    }

    dst.stamp = (fam_sv.size() <= kMaxCachedFamilyKeyLen) ? (++c.clock) : 0ULL;
    return dst;
}

constexpr uint16_t kBoldWeightThreshold = 600U;
constexpr uint16_t kSynthBoldFaceMaxWeight = 550U;
constexpr int kFontWeightBandPenalty = 1000;
constexpr int kFontItalicMismatchPenalty = 5000;

std::string normalize_family_token(std::string_view raw) {
    size_t s = 0U;
    size_t e = raw.size();
    while (s < e && (raw[s] == ' ' || raw[s] == '\t' || raw[s] == '\r' || raw[s] == '\n')) ++s;
    while (e > s && (raw[e - 1U] == ' ' || raw[e - 1U] == '\t' || raw[e - 1U] == '\r' || raw[e - 1U] == '\n')) --e;
    if (e >= s + 2U && ((raw[s] == '"' && raw[e - 1U] == '"') || (raw[s] == '\'' && raw[e - 1U] == '\''))) {
        ++s;
        --e;
    }
    std::string out;
    out.reserve(e - s);
    bool prev_ws = false;
    for (size_t i = s; i < e; ++i) {
        char ch = raw[i];
        if (ch == ' ' || ch == '\t') {
            if (!out.empty() && !prev_ws) out.push_back(' ');
            prev_ws = true;
            continue;
        }
        prev_ws = false;
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
        out.push_back(ch);
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

void expand_css_family_candidates(std::string_view fam_list, std::vector<std::string>& out_cands) {
    out_cands.clear();
    if (fam_list.empty()) return;
    auto push_unique = [&](std::string_view nm) {
        if (nm.empty()) return;
        for (const std::string& ex : out_cands) {
            if (ex == nm) return;
        }
        out_cands.emplace_back(nm);
    };
    size_t pos = 0U;
    while (pos < fam_list.size()) {
        bool in_sq = false;
        bool in_dq = false;
        size_t end = pos;
        while (end < fam_list.size()) {
            const char ch = fam_list[end];
            if (ch == '\'' && !in_dq) in_sq = !in_sq;
            else if (ch == '"' && !in_sq) in_dq = !in_dq;
            else if (ch == ',' && !in_sq && !in_dq) break;
            ++end;
        }
        const std::string tok = normalize_family_token(fam_list.substr(pos, end - pos));
        pos = (end < fam_list.size()) ? (end + 1U) : fam_list.size();
        if (tok.empty()) continue;
        if (tok == "sans-serif") {
            push_unique("arial");
            push_unique("segoe ui");
            push_unique("helvetica");
            push_unique("dejavu sans");
            push_unique("liberation sans");
        } else if (tok == "serif") {
            push_unique("times new roman");
            push_unique("georgia");
            push_unique("dejavu serif");
            push_unique("liberation serif");
        } else if (tok == "monospace" || tok == "ui-monospace") {
            push_unique("consolas");
            push_unique("courier new");
            push_unique("dejavu sans mono");
            push_unique("liberation mono");
        } else if (tok == "system-ui" || tok == "-apple-system" ||
                   tok == "blinkmacsystemfont" || tok == "ui-sans-serif") {
            push_unique("segoe ui");
            push_unique("arial");
            push_unique("helvetica");
            push_unique("dejavu sans");
        } else if (tok == "ui-serif") {
            push_unique("georgia");
            push_unique("times new roman");
            push_unique("dejavu serif");
        } else if (tok == "helvetica" || tok == "helvetica neue") {
            push_unique(tok);
            push_unique("arial");
        } else if (tok == "times") {
            push_unique("times");
            push_unique("times new roman");
        } else if (tok == "courier") {
            push_unique("courier");
            push_unique("courier new");
        } else {
            push_unique(tok);
        }
    }
}

bool is_non_rendering_control_cp(uint32_t cp) noexcept {
    return (cp <= kAsciiControlEnd && cp != kAsciiTab) ||
           (cp >= kAsciiDel && cp <= kC1ControlEnd);
}

bool is_bidi_format_skip_cp(uint32_t cp) noexcept {
    return (cp >= static_cast<uint32_t>(GRAVITY_UNICODE_ZWSP) &&
            cp <= static_cast<uint32_t>(GRAVITY_UNICODE_RLM)) ||
           (cp >= static_cast<uint32_t>(GRAVITY_UNICODE_BIDI_LRE) &&
            cp <= static_cast<uint32_t>(GRAVITY_UNICODE_BIDI_RLO)) ||
           cp == static_cast<uint32_t>(GRAVITY_UNICODE_WORD_JOINER) ||
           (cp >= static_cast<uint32_t>(GRAVITY_UNICODE_BIDI_LRI) &&
            cp <= static_cast<uint32_t>(GRAVITY_UNICODE_BIDI_PDI)) ||
           cp == static_cast<uint32_t>(GRAVITY_UNICODE_BOM) ||
           (cp >= kUnicodeVarSelStart && cp <= kUnicodeVarSelEnd) ||
           (cp >= kUnicodeVarSelSuppStart && cp <= kUnicodeVarSelSuppEnd);
}

bool is_rtl_script_cp(uint32_t cp) noexcept {
    return (cp >= 0x0590U && cp <= 0x05FFU) || /* Hebrew */
           (cp >= 0x0600U && cp <= 0x06FFU) || /* Arabic */
           (cp >= 0x0750U && cp <= 0x077FU) || /* Arabic Supplement */
           (cp >= 0x08A0U && cp <= 0x08FFU) || /* Arabic Extended-A */
           (cp >= 0xFB50U && cp <= 0xFDFFU) || /* Arabic Presentation Forms-A */
           (cp >= 0xFE70U && cp <= 0xFEFFU);   /* Arabic Presentation Forms-B */
}

uint32_t mirror_rtl_bracket(uint32_t cp) noexcept {
    switch (cp) {
        case '(': return ')';
        case ')': return '(';
        case '[': return ']';
        case ']': return '[';
        case '{': return '}';
        case '}': return '{';
        case '<': return '>';
        case '>': return '<';
        default: return cp;
    }
}

uint64_t glyph_cache_key(uint16_t gid,
                         float fs,
                         bool synth_bold,
                         uint16_t var_weight_q = 0U,
                         uint8_t subpixel_phase = 0U,
                         bool synth_italic = false) noexcept {
    constexpr uint32_t kSubpixelPhaseShiftBits = 16U;
    constexpr uint32_t kSynthItalicKeyBit = 31U;
    constexpr float kMaxCacheFontPx = 262143.0F;
    const float clamped_fs =
        (std::isfinite(fs) && fs > 0.0F) ? std::min(fs, kMaxCacheFontPx) : 0.0F;
    const uint32_t qpx = static_cast<uint32_t>(std::lround(clamped_fs * 4.0F)) & 0xFFFFFU;
    const uint64_t wq = static_cast<uint64_t>(var_weight_q & 0x7FU);
    const uint64_t sp = static_cast<uint64_t>(
        subpixel_phase & static_cast<uint8_t>(GRAVITY_FONT_SUBPIXEL_PHASE_MASK));
    return (static_cast<uint64_t>(qpx) << 33U) |
           (wq << 53U) |
           (synth_bold ? (static_cast<uint64_t>(1U) << 32U) : 0ULL) |
           (synth_italic ? (static_cast<uint64_t>(1U) << kSynthItalicKeyBit) : 0ULL) |
           (sp << kSubpixelPhaseShiftBits) |
           static_cast<uint64_t>(gid);
}

size_t select_face_for_cp_family(const GravityLoadedFont* f,
                                 uint32_t cp,
                                 uint16_t requested_weight,
                                 const std::vector<std::string>* family_cands,
                                 bool want_italic,
                                 uint16_t& out_gid,
                                 bool& out_synth_bold) noexcept {
    out_gid = 0U;
    out_synth_bold = false;
    if (f == nullptr || f->faces.empty()) return 0U;
    const uint16_t target_w = requested_weight > 0U
                                  ? requested_weight
                                  : static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_NORMAL);
    const bool want_bold = (target_w >= kBoldWeightThreshold);

    auto score_face = [&](const ParsedTrueTypeFont& pf) noexcept -> int {
        const int face_w = static_cast<int>(pf.weight_class);
        const int dist = std::abs(face_w - static_cast<int>(target_w));
        const bool face_bold = (pf.is_bold || pf.weight_class >= kBoldWeightThreshold);
        const int bold_pen = (want_bold != face_bold) ? kFontWeightBandPenalty : 0;
        const int ital_pen = (want_italic != pf.is_italic) ? kFontItalicMismatchPenalty : 0;
        return ital_pen + bold_pen + dist;
    };

    /* CSS Fonts 4 §5.2: resolve family stack in declared priority order before falling back globally. */
    if (family_cands != nullptr && !family_cands->empty()) {
        for (const std::string& cand : *family_cands) {
            size_t fam_best_idx = SIZE_MAX;
            uint16_t fam_best_gid = 0U;
            int fam_best_score = 0x7FFFFFFF;
            for (size_t i = 0U; i < f->faces.size(); ++i) {
                const FontFaceEntry& fe = *f->faces[i];
                if (!fe.lang_tag.empty() || !fe.font.valid) continue;
                const bool fam_match = (!fe.family_alias_lower.empty() && fe.family_alias_lower == cand) ||
                                       (!fe.font.family_lower.empty() && fe.font.family_lower == cand);
                if (!fam_match) continue;
                const uint16_t gid = lookup_glyph_index(fe.font, cp);
                if (gid == 0U) continue;
                const int sc = score_face(fe.font);
                if (fam_best_idx == SIZE_MAX || sc < fam_best_score) {
                    fam_best_idx = i;
                    fam_best_gid = gid;
                    fam_best_score = sc;
                }
            }
            if (fam_best_idx != SIZE_MAX) {
                const ParsedTrueTypeFont& chosen = f->faces[fam_best_idx]->font;
                out_gid = fam_best_gid;
                out_synth_bold =
                    (want_bold && chosen.weight_class < kSynthBoldFaceMaxWeight &&
                     !chosen.is_bold && !chosen.shaping.hvar.has_wght_axis);
                return fam_best_idx;
            }
        }
    }

    size_t best_idx = SIZE_MAX;
    uint16_t best_gid = 0U;
    int best_score = 0x7FFFFFFF;
    for (size_t i = 0U; i < f->faces.size(); ++i) {
        if (!f->faces[i]->lang_tag.empty()) continue;
        const ParsedTrueTypeFont& pf = f->faces[i]->font;
        if (!pf.valid) continue;
        const uint16_t gid = lookup_glyph_index(pf, cp);
        if (gid == 0U) continue;
        const int score = score_face(pf);
        if (best_idx == SIZE_MAX || score < best_score) {
            best_idx = i;
            best_gid = gid;
            best_score = score;
        }
    }
    if (best_idx == SIZE_MAX) {
        best_idx = 0U;
        best_gid = 0U;
    }
    const ParsedTrueTypeFont& chosen = f->faces[best_idx]->font;
    out_gid = best_gid;
    out_synth_bold = (want_bold && chosen.weight_class < kSynthBoldFaceMaxWeight &&
                      !chosen.is_bold && !chosen.shaping.hvar.has_wght_axis);
    return best_idx;
}

size_t select_face_for_cp(const GravityLoadedFont* f,
                          uint32_t cp,
                          uint16_t requested_weight,
                          uint16_t& out_gid,
                          bool& out_synth_bold) noexcept {
    return select_face_for_cp_family(f, cp, requested_weight, nullptr, false, out_gid, out_synth_bold);
}

const CachedGlyph& get_or_rasterize_gid(FontFaceEntry& entry,
                                        uint16_t gid,
                                        float fs,
                                        bool synth_bold,
                                        uint16_t font_weight = GRAVITY_CSS_FONT_WEIGHT_NORMAL,
                                        uint8_t subpixel_phase = 0U,
                                        bool synth_italic = false) {
    constexpr uint16_t kWeightQuantStep = 10U;
    const uint8_t eff_phase =
        static_cast<uint8_t>(subpixel_phase & static_cast<uint8_t>(GRAVITY_FONT_SUBPIXEL_PHASE_MASK));
    const uint16_t wq = entry.font.shaping.gvar.valid
        ? static_cast<uint16_t>(std::clamp<uint16_t>(font_weight, 100U, 1000U) / kWeightQuantStep)
        : 0U;
    const uint64_t key = glyph_cache_key(gid, fs, synth_bold, wq, eff_phase, synth_italic);
    auto it = entry.glyph_cache.find(key);
    if (it == entry.glyph_cache.end()) {
        it = entry.glyph_cache
                 .emplace(key, rasterize_ttf_glyph_by_id(
                                   entry.font, gid, fs, synth_bold, font_weight, eff_phase,
                                   synth_italic))
                 .first;
    }
    return it->second;
}

} /* namespace */

GravityLoadedFont* font_engine_create() {
    auto* f = new (std::nothrow) GravityLoadedFont();
    if (f != nullptr) {
        f->instance_id = g_next_font_instance_id.fetch_add(1ULL, std::memory_order_relaxed);
    }
    return f;
}

void font_engine_destroy(GravityLoadedFont* f) {
    delete f;
}

GravityStatus font_engine_load(GravityLoadedFont* f, const uint8_t* bytes, size_t len) {
    if (f == nullptr || bytes == nullptr || len == 0U) return GRAVITY_ERR_INVALID_ARG;
    auto entry = std::make_unique<FontFaceEntry>();
    if (!load_truetype(bytes, len, entry->font)) return GRAVITY_ERR_SYNTAX;
    f->faces.clear();
    f->faces.push_back(std::move(entry));
    ++f->faces_version;
    return GRAVITY_OK;
}

GravityStatus font_engine_add(GravityLoadedFont* f, const uint8_t* bytes, size_t len) {
    if (f == nullptr || bytes == nullptr || len == 0U) return GRAVITY_ERR_INVALID_ARG;
    auto entry = std::make_unique<FontFaceEntry>();
    if (!load_truetype(bytes, len, entry->font)) return GRAVITY_ERR_SYNTAX;
    f->faces.push_back(std::move(entry));
    ++f->faces_version;
    return GRAVITY_OK;
}

GravityStatus font_engine_add_for_lang(GravityLoadedFont* f,
                                       const uint8_t* bytes,
                                       size_t len,
                                       const char* lang_tag_utf8,
                                       size_t lang_tag_len) {
    if (f == nullptr || bytes == nullptr || len == 0U) return GRAVITY_ERR_INVALID_ARG;
    auto entry = std::make_unique<FontFaceEntry>();
    if (!load_truetype(bytes, len, entry->font)) return GRAVITY_ERR_SYNTAX;
    if (lang_tag_utf8 != nullptr && lang_tag_len > 0U) {
        entry->lang_tag.reserve(lang_tag_len);
        for (size_t i = 0U; i < lang_tag_len; ++i) {
            char ch = lang_tag_utf8[i];
            if (ch == '_') ch = '-';
            else if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
            entry->lang_tag.push_back(ch);
        }
    }
    f->faces.push_back(std::move(entry));
    ++f->faces_version;
    return GRAVITY_OK;
}

GravityStatus font_engine_add_for_family(GravityLoadedFont* f,
                                         const uint8_t* bytes,
                                         size_t len,
                                         const char* family_utf8,
                                         size_t family_len,
                                         uint16_t weight_override,
                                         bool italic_override) {
    if (f == nullptr || bytes == nullptr || len == 0U) return GRAVITY_ERR_INVALID_ARG;
    auto entry = std::make_unique<FontFaceEntry>();
    if (!load_truetype(bytes, len, entry->font)) return GRAVITY_ERR_SYNTAX;
    if (family_utf8 != nullptr && family_len > 0U) {
        entry->family_alias_lower = normalize_family_token(std::string_view(family_utf8, family_len));
    }
    if (weight_override >= 100U && weight_override <= 1000U) {
        entry->font.weight_class = weight_override;
        entry->font.is_bold = (weight_override >= kBoldWeightThreshold);
    }
    if (italic_override) {
        entry->font.is_italic = true;
    }
    f->faces.push_back(std::move(entry));
    ++f->faces_version;
    return GRAVITY_OK;
}

bool font_engine_rasterize_for_lang(const GravityLoadedFont* f,
                                    uint32_t cp,
                                    float fs,
                                    const char* lang_tag_utf8,
                                    size_t lang_tag_len,
                                    std::vector<uint8_t>& out_alpha,
                                    uint32_t& out_w,
                                    uint32_t& out_h,
                                    int32_t& out_bearing_x,
                                    int32_t& out_bearing_y) {
    out_alpha.clear();
    out_w = 0U;
    out_h = 0U;
    out_bearing_x = 0;
    out_bearing_y = 0;
    if (f == nullptr || f->faces.empty() || lang_tag_utf8 == nullptr || lang_tag_len == 0U) {
        return false;
    }
    std::string want;
    want.reserve(lang_tag_len);
    for (size_t i = 0U; i < lang_tag_len; ++i) {
        char ch = lang_tag_utf8[i];
        if (ch == '_') ch = '-';
        else if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
        want.push_back(ch);
    }
    const size_t dash = want.find('-');
    const std::string_view want_primary =
        (dash == std::string::npos) ? std::string_view(want) : std::string_view(want).substr(0U, dash);

    size_t best_idx = SIZE_MAX;
    uint16_t best_gid = 0U;
    int best_rank = 0;
    for (size_t i = 0U; i < f->faces.size(); ++i) {
        const FontFaceEntry& fe = *f->faces[i];
        if (!fe.font.valid || fe.lang_tag.empty()) continue;
        int rank = 0;
        if (fe.lang_tag == want) {
            rank = 3;
        } else {
            const size_t fd = fe.lang_tag.find('-');
            const std::string_view fp = (fd == std::string::npos)
                                            ? std::string_view(fe.lang_tag)
                                            : std::string_view(fe.lang_tag).substr(0U, fd);
            if (fp == want_primary) {
                rank = (fd == std::string::npos) ? 2 : 1;
            }
        }
        if (rank <= best_rank) continue;
        const uint16_t gid = lookup_glyph_index(fe.font, cp);
        if (gid == 0U) continue;
        best_idx = i;
        best_gid = gid;
        best_rank = rank;
    }
    if (best_idx == SIZE_MAX || best_gid == 0U) return false;
    const CachedGlyph cg = rasterize_ttf_glyph_by_id(f->faces[best_idx]->font, best_gid, fs, false);
    if (cg.width == 0U || cg.height == 0U || cg.alpha.empty()) return false;
    out_alpha = cg.alpha;
    out_w = cg.width;
    out_h = cg.height;
    out_bearing_x = cg.bearing_x;
    out_bearing_y = cg.bearing_y;
    return true;
}

bool font_engine_has_font(const GravityLoadedFont* f) noexcept {
    if (f == nullptr) return false;
    for (const auto& fe : f->faces) {
        if (fe != nullptr && fe->font.valid && fe->lang_tag.empty()) return true;
    }
    return false;
}

bool font_engine_has_any_font(const GravityLoadedFont* f) noexcept {
    if (f == nullptr) return false;
    for (const auto& fe : f->faces) {
        if (fe != nullptr && fe->font.valid) return true;
    }
    return false;
}

bool font_engine_glyph_advance_em(const GravityLoadedFont* f,
                                  uint32_t cp,
                                  float& out_adv_em) noexcept {
    if (!font_engine_has_font(f)) return false;
    uint16_t gid = 0U;
    bool synth_bold = false;
    const size_t fi = select_face_for_cp(f, cp, GRAVITY_CSS_FONT_WEIGHT_NORMAL, gid, synth_bold);
    (void)synth_bold;
    if (gid == 0U) return false;
    const ParsedTrueTypeFont& pf = f->faces[fi]->font;
    if (pf.units_per_em == 0U) return false;
    out_adv_em = glyph_advance_units(pf, gid) / static_cast<float>(pf.units_per_em);
    return true;
}

bool font_engine_glyph_kern_em(const GravityLoadedFont* f,
                               uint32_t left_cp,
                               uint32_t right_cp,
                               float& out_kern_em) noexcept {
    out_kern_em = 0.0F;
    if (!font_engine_has_font(f)) return false;
    uint16_t lgid = 0U, rgid = 0U;
    bool sb = false;
    const size_t lfi = select_face_for_cp(f, left_cp, GRAVITY_CSS_FONT_WEIGHT_NORMAL, lgid, sb);
    const size_t rfi = select_face_for_cp(f, right_cp, GRAVITY_CSS_FONT_WEIGHT_NORMAL, rgid, sb);
    (void)sb;
    if (lgid == 0U || rgid == 0U || lfi != rfi) return false;
    const ParsedTrueTypeFont& pf = f->faces[lfi]->font;
    if (pf.units_per_em == 0U) return false;
    const int16_t kd = lookup_kern_delta(pf.shaping, lgid, rgid);
    if (kd == 0) return false;
    out_kern_em = static_cast<float>(kd) / static_cast<float>(pf.units_per_em);
    return true;
}

bool font_engine_glyph_outline_em(const GravityLoadedFont* f,
                                  uint32_t cp,
                                  float em_px,
                                  std::vector<GlyphOutlineContour>& out_contours) {
    out_contours.clear();
    if (!font_engine_has_font(f) || !std::isfinite(em_px) || em_px <= 0.0F) return false;
    uint16_t gid = 0U;
    bool synth_bold = false;
    const size_t fi = select_face_for_cp(f, cp, GRAVITY_CSS_FONT_WEIGHT_NORMAL, gid, synth_bold);
    if (gid == 0U || fi >= f->faces.size()) return false;
    const ParsedTrueTypeFont& pf = f->faces[fi]->font;
    if (pf.units_per_em == 0U || pf.has_cff) return false;
    const float scale = em_px / static_cast<float>(pf.units_per_em);
    return extract_glyph_contours_poly(
               pf, gid, scale, 1.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0, nullptr, &out_contours) &&
           !out_contours.empty();
}

bool font_engine_has_glyph(const GravityLoadedFont* f, uint32_t cp) noexcept {
    if (!font_engine_has_font(f)) return false;
    for (const auto& fe : f->faces) {
        if (fe != nullptr && fe->lang_tag.empty() && fe->font.valid &&
            lookup_glyph_index(fe->font, cp) != 0U) {
            return true;
        }
    }
    return false;
}

bool font_engine_rasterize_family(GravityLoadedFont* f,
                                  uint32_t cp,
                                  float fs,
                                  uint16_t weight,
                                  const char* font_family_utf8,
                                  size_t font_family_len,
                                  bool italic,
                                  GravityGlyphBitmap* out_bmp,
                                  void** out_tok) {
    if (!font_engine_has_font(f) || out_bmp == nullptr) return false;
    if (is_bidi_format_skip_cp(cp) || is_non_rendering_control_cp(cp)) {
        *out_bmp = GravityGlyphBitmap{};
        if (out_tok != nullptr) *out_tok = nullptr;
        return true;
    }
    std::vector<std::string> fam_tmp;
    const std::vector<std::string>* fam_ptr =
        (font_family_utf8 != nullptr && font_family_len > 0U)
            ? lookup_or_expand_css_family_candidates(
                  std::string_view(font_family_utf8, font_family_len), fam_tmp)
            : nullptr;
    const uint32_t eff_cp =
        (cp == kUnicodeLineSeparator || cp == kUnicodeParagraphSeparator)
            ? static_cast<uint32_t>(GRAVITY_UNICODE_SPACE)
            : cp;
    uint16_t gid = 0U;
    bool synth_bold = false;
    const size_t fi = select_face_for_cp_family(
        f, eff_cp, weight, fam_ptr, italic, gid, synth_bold);
    const bool synth_italic = (italic && !f->faces[fi]->font.is_italic);
    const CachedGlyph& cg = get_or_rasterize_gid(
        *f->faces[fi], gid, fs, synth_bold, weight, 0U, synth_italic);
    out_bmp->bearing_x = cg.bearing_x;
    out_bmp->bearing_y = cg.bearing_y;
    out_bmp->width = cg.width;
    out_bmp->height = cg.height;
    out_bmp->advance_px = cg.advance_px;
    out_bmp->alpha_coverage = cg.alpha.empty() ? nullptr : cg.alpha.data();
    if (out_tok != nullptr) *out_tok = nullptr;
    return true;
}

bool font_engine_rasterize(GravityLoadedFont* f,
                           uint32_t cp,
                           float fs,
                           uint16_t weight,
                           GravityGlyphBitmap* out_bmp,
                           void** out_tok) {
    return font_engine_rasterize_family(f, cp, fs, weight, nullptr, 0U, false, out_bmp, out_tok);
}

GravityTextMetrics font_engine_measure_family(const GravityLoadedFont* f,
                                              const char* utf8,
                                              size_t len,
                                              float font_size_px,
                                              uint16_t font_weight,
                                              const char* font_family_utf8,
                                              size_t font_family_len,
                                              bool italic) {
    if (!font_engine_has_font(f) || utf8 == nullptr || len == 0U) {
        return gravity_layout_default_measure_text(utf8, len, font_size_px, font_weight);
    }
    const float fs = font_size_px > 0.0F ? font_size_px
                                         : static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    const ThreadPrimaryMetricSlot& pm = lookup_or_compute_primary_metrics(
        f, font_weight, font_family_utf8, font_family_len, italic);
    if (len == 1U && utf8[0] == '0' && !pm.ch_has_hvar && pm.ch_advance_ratio > 0.0F) {
        constexpr float kSynthBoldScale = 0.04F;
        constexpr int kSynthBoldMinPx = 1;
        constexpr int kSynthBoldMaxPx = 2;
        float adv = pm.ch_advance_ratio * fs;
        if (pm.ch_synth_bold) {
            const float extra = static_cast<float>(std::clamp<int>(
                static_cast<int>(std::lround(fs * kSynthBoldScale)), kSynthBoldMinPx, kSynthBoldMaxPx));
            adv += extra * kHalf;
        }
        GravityTextMetrics tm{};
        tm.width_px = std::max(0.0F, adv);
        tm.ascent_px = pm.ascent_ratio * fs;
        tm.descent_px = pm.descent_ratio * fs;
        return tm;
    }
    float shaped_w = 0.0F;
    font_engine_shape_run_family(f, utf8, len, font_size_px, font_weight, GRAVITY_DIRECTION_LTR,
                                 font_family_utf8, font_family_len, italic, &shaped_w);
    GravityTextMetrics tm{};
    tm.width_px = shaped_w;
    tm.ascent_px = pm.ascent_ratio * fs;
    tm.descent_px = pm.descent_ratio * fs;
    return tm;
}

GravityTextMetrics font_engine_measure(const GravityLoadedFont* f,
                                       const char* utf8,
                                       size_t len,
                                       float font_size_px,
                                       uint16_t font_weight) {
    return font_engine_measure_family(f, utf8, len, font_size_px, font_weight, nullptr, 0U, false);
}

float font_engine_normal_line_height_family(const GravityLoadedFont* f,
                                            float font_size_px,
                                            uint16_t font_weight,
                                            const char* font_family_utf8,
                                            size_t font_family_len,
                                            bool italic) {
    if (!font_engine_has_font(f) || font_size_px <= 0.0F) return 0.0F;
    const ThreadPrimaryMetricSlot& pm = lookup_or_compute_primary_metrics(
        f, font_weight, font_family_utf8, font_family_len, italic);
    /* CSS Inline 3 §2.2 / OpenType 1.9 / Blink SimpleFontData::PlatformInit:
       round typographic/hhea ascent, descent, and lineGap to integer CSS pixels before summing. */
    if (pm.metric_ascent_ratio > 0.0F || pm.metric_descent_ratio > 0.0F) {
        const float rounded_lh =
            std::round(pm.metric_ascent_ratio * font_size_px) +
            std::round(pm.metric_descent_ratio * font_size_px) +
            std::round(pm.metric_line_gap_ratio * font_size_px);
        if (rounded_lh > 0.0F) return rounded_lh;
    }
    return pm.normal_lh_ratio * font_size_px;
}

float font_engine_x_height_family(const GravityLoadedFont* f,
                                  float font_size_px,
                                  uint16_t font_weight,
                                  const char* font_family_utf8,
                                  size_t font_family_len,
                                  bool italic) {
    if (!font_engine_has_font(f) || font_size_px <= 0.0F) return 0.0F;
    const ThreadPrimaryMetricSlot& pm = lookup_or_compute_primary_metrics(
        f, font_weight, font_family_utf8, font_family_len, italic);
    return pm.x_height_ratio * font_size_px;
}

float font_engine_cap_height_family(const GravityLoadedFont* f,
                                    float font_size_px,
                                    uint16_t font_weight,
                                    const char* font_family_utf8,
                                    size_t font_family_len,
                                    bool italic) {
    if (!font_engine_has_font(f) || font_size_px <= 0.0F) return 0.0F;
    const ThreadPrimaryMetricSlot& pm = lookup_or_compute_primary_metrics(
        f, font_weight, font_family_utf8, font_family_len, italic);
    return pm.cap_height_ratio * font_size_px;
}

namespace {

enum class ArabicJoinType : uint8_t { NONE = 0, TRANSPARENT, RIGHT_ONLY, DUAL };

bool is_combining_mark_cp(uint32_t cp) noexcept {
    return (cp >= 0x0300U && cp <= 0x036FU) || (cp >= 0x0591U && cp <= 0x05C7U) ||
           (cp >= 0x064BU && cp <= 0x065FU) || cp == 0x0670U ||
           (cp >= 0x0900U && cp <= 0x0902U) || (cp >= 0x093CU && cp <= 0x094DU);
}

ArabicJoinType arabic_join_type(uint32_t cp) noexcept {
    if ((cp >= 0x064BU && cp <= 0x065FU) || cp == 0x0670U || cp == 0x200CU) {
        if (cp == 0x200CU) return ArabicJoinType::NONE;
        return ArabicJoinType::TRANSPARENT;
    }
    if (cp == 0x200DU) return ArabicJoinType::DUAL; /* ZWJ */
    switch (cp) {
        case 0x0622U: case 0x0623U: case 0x0624U: case 0x0625U:
        case 0x0627U: case 0x0629U: case 0x062FU: case 0x0630U:
        case 0x0631U: case 0x0632U: case 0x0648U: case 0x0649U:
            return ArabicJoinType::RIGHT_ONLY;
        default:
            break;
    }
    if ((cp >= 0x0626U && cp <= 0x064AU) || cp == 0x067EU || cp == 0x0686U ||
        cp == 0x0698U || cp == 0x06AFU || cp == 0x06CCU) {
        return ArabicJoinType::DUAL;
    }
    return ArabicJoinType::NONE;
}

/* Presentation Form-B base mapping (isol, fina, init, medi) per Unicode Arabic Presentation Forms-B */
uint32_t arabic_pres_b_form(uint32_t cp, int form_idx) noexcept {
    struct Row { uint32_t base; uint32_t iso; uint32_t fin; uint32_t ini; uint32_t med; };
    static constexpr Row kTable[] = {
        {0x0622U, 0xFE81U, 0xFE82U, 0x0000U, 0x0000U},
        {0x0623U, 0xFE83U, 0xFE84U, 0x0000U, 0x0000U},
        {0x0624U, 0xFE85U, 0xFE86U, 0x0000U, 0x0000U},
        {0x0625U, 0xFE87U, 0xFE88U, 0x0000U, 0x0000U},
        {0x0626U, 0xFE89U, 0xFE8AU, 0xFE8BU, 0xFE8CU},
        {0x0627U, 0xFE8DU, 0xFE8EU, 0x0000U, 0x0000U},
        {0x0628U, 0xFE8FU, 0xFE90U, 0xFE91U, 0xFE92U},
        {0x0629U, 0xFE93U, 0xFE94U, 0x0000U, 0x0000U},
        {0x062AU, 0xFE95U, 0xFE96U, 0xFE97U, 0xFE98U},
        {0x062BU, 0xFE99U, 0xFE9AU, 0xFE9BU, 0xFE9CU},
        {0x062CU, 0xFE9DU, 0xFE9EU, 0xFE9FU, 0xFEA0U},
        {0x062DU, 0xFEA1U, 0xFEA2U, 0xFEA3U, 0xFEA4U},
        {0x062EU, 0xFEA5U, 0xFEA6U, 0xFEA7U, 0xFEA8U},
        {0x062FU, 0xFEA9U, 0xFEAAU, 0x0000U, 0x0000U},
        {0x0630U, 0xFEABU, 0xFEACU, 0x0000U, 0x0000U},
        {0x0631U, 0xFEADU, 0xFEAEU, 0x0000U, 0x0000U},
        {0x0632U, 0xFEAFU, 0xFEB0U, 0x0000U, 0x0000U},
        {0x0633U, 0xFEB1U, 0xFEB2U, 0xFEB3U, 0xFEB4U},
        {0x0634U, 0xFEB5U, 0xFEB6U, 0xFEB7U, 0xFEB8U},
        {0x0635U, 0xFEB9U, 0xFEBAU, 0xFEBBU, 0xFEBCU},
        {0x0636U, 0xFEBDU, 0xFEBEU, 0xFEBFU, 0xFEC0U},
        {0x0637U, 0xFEC1U, 0xFEC2U, 0xFEC3U, 0xFEC4U},
        {0x0638U, 0xFEC5U, 0xFEC6U, 0xFEC7U, 0xFEC8U},
        {0x0639U, 0xFEC9U, 0xFECAU, 0xFECBU, 0xFECCU},
        {0x063AU, 0xFECDU, 0xFECEU, 0xFECFU, 0xFED0U},
        {0x0641U, 0xFED1U, 0xFED2U, 0xFED3U, 0xFED4U},
        {0x0642U, 0xFED5U, 0xFED6U, 0xFED7U, 0xFED8U},
        {0x0643U, 0xFED9U, 0xFEDAU, 0xFEDBU, 0xFEDCU},
        {0x0644U, 0xFEDDU, 0xFEDEU, 0xFEDFU, 0xFEE0U},
        {0x0645U, 0xFEE1U, 0xFEE2U, 0xFEE3U, 0xFEE4U},
        {0x0646U, 0xFEE5U, 0xFEE6U, 0xFEE7U, 0xFEE8U},
        {0x0647U, 0xFEE9U, 0xFEEAU, 0xFEEBU, 0xFEECU},
        {0x0648U, 0xFEEDU, 0xFEEEU, 0x0000U, 0x0000U},
        {0x0649U, 0xFEEFU, 0xFEF0U, 0x0000U, 0x0000U},
        {0x064AU, 0xFEF1U, 0xFEF2U, 0xFEF3U, 0xFEF4U},
    };
    for (const auto& r : kTable) {
        if (r.base == cp) {
            if (form_idx == 1) return r.fin;
            if (form_idx == 2) return r.ini;
            if (form_idx == 3) return r.med;
            return r.iso;
        }
    }
    return 0U;
}

} /* namespace */

struct ShapedGlyphSlot {
    size_t face_idx = 0U;
    uint16_t gid = 0U;
    uint32_t cp = 0U;
    float advance_px = 0.0F;
    float x_offset_px = 0.0F;
    float y_offset_px = 0.0F;
    bool is_mark = false;
    bool synth_bold = false;
    bool has_gpos_offset = false;
};

/* CSS Inline Layout 3 §2.2 & OpenType 1.9: align the glyph alphabetic baseline with Blink/DirectWrite
   integer-rounded font metrics (asc + floor(gap/2) vs desc + ceil(gap/2)) relative to the rasterizer's
   GRAVITY_LAYOUT_ASCENT_NUM/DEN (0.80) baseline convention. Zero-shift invariant for Ahem. */
int32_t compute_rasterizer_baseline_adj_px(const ParsedTrueTypeFont& pf, float fs) noexcept {
    if (pf.units_per_em == 0U || pf.metric_ascent <= 0 || !std::isfinite(fs) || !(fs > 0.0F)) {
        return 0;
    }
    constexpr float kMaxMetricFontSizePx = 65536.0F;
    const float clamped_fs = std::min(fs, kMaxMetricFontSizePx);
    constexpr float kRasterizerAscentRatio =
        static_cast<float>(GRAVITY_LAYOUT_ASCENT_NUM) /
        static_cast<float>(GRAVITY_LAYOUT_ASCENT_DEN);
    const float inv_upem = 1.0F / static_cast<float>(pf.units_per_em);
    const float asc_px = std::round(static_cast<float>(pf.metric_ascent) * inv_upem * clamped_fs);
    const float desc_px =
        std::round(std::fabs(static_cast<float>(pf.metric_descent)) * inv_upem * clamped_fs);
    const float gap_px = std::round(static_cast<float>(pf.metric_line_gap) * inv_upem * clamped_fs);
    const float top_gap_px = std::floor(gap_px * kHalf);
    const float bot_gap_px = gap_px - top_gap_px;
    const float blink_mid_px = ((asc_px + top_gap_px) - (desc_px + bot_gap_px)) * kHalf;
    const float raster_mid_px = (kRasterizerAscentRatio - kHalf) * clamped_fs;
    /* Paired with std::floor(baseline_y) in rasterizer.cpp so even/odd line-box heights preserve
       exact Blink integer half-leading parity without double-rounding (+0px across Segoe UI, Verdana,
       Arial, Times, Noto Sans, Open Sauce One, and Ahem). */
    const float delta = std::floor(blink_mid_px) - std::floor(raster_mid_px);
    constexpr float kMaxBaselineAdjPx = 1048576.0F;
    if (!std::isfinite(delta)) return 0;
    return static_cast<int32_t>(std::clamp(delta, -kMaxBaselineAdjPx, kMaxBaselineAdjPx));
}

struct ShapedRunToken {
    std::vector<GravityShapedGlyph> glyphs;
    std::vector<uint8_t> alpha_buf;
    std::vector<size_t> alpha_offsets;
};

void shape_utf8_run_internal(const GravityLoadedFont* f,
                             const char* utf8,
                             size_t len,
                             float font_size_px,
                             uint16_t font_weight,
                             GravityCssDirection dir,
                             const char* font_family_utf8,
                             size_t font_family_len,
                             bool italic,
                             std::vector<ShapedGlyphSlot>& out_slots) {
    out_slots.clear();
    if (!font_engine_has_font(f) || utf8 == nullptr || len == 0U) return;

    std::vector<std::string> fam_tmp;
    const std::vector<std::string>* fam_ptr =
        (font_family_utf8 != nullptr && font_family_len > 0U)
            ? lookup_or_expand_css_family_candidates(
                  std::string_view(font_family_utf8, font_family_len), fam_tmp)
            : nullptr;

    const float fs = font_size_px > 0.0F ? font_size_px
                                         : static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    const uint16_t target_w = font_weight > 0U
                                  ? font_weight
                                  : static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_NORMAL);

    thread_local std::vector<uint32_t> cps;
    cps.clear();
    size_t i = 0U;
    bool has_rtl_script = false;
    while (i < len) {
        uint32_t cp = decode_utf8_step(utf8, len, i);
        if (is_bidi_format_skip_cp(cp) || is_non_rendering_control_cp(cp)) continue;
        /* CSS Text 3 §4.1.2 / Unicode FAQ: render U+2028/U+2029 separators as U+0020 SPACE. */
        if (cp == kUnicodeLineSeparator || cp == kUnicodeParagraphSeparator) {
            cp = static_cast<uint32_t>(GRAVITY_UNICODE_SPACE);
        }
        if (is_rtl_script_cp(cp)) has_rtl_script = true;
        cps.push_back(cp);
    }
    if (cps.empty()) return;

    /* Indic (Devanagari) short-i (U+093F) visual reordering before Halant (U+094D) consonant cluster */
    for (size_t k = 1U; k < cps.size(); ++k) {
        if (cps[k] == 0x093FU) {
            size_t base = k - 1U;
            while (base >= 2U && cps[base - 1U] == 0x094DU) {
                base -= 2U;
            }
            const uint32_t matra = cps[k];
            for (size_t s = k; s > base; --s) cps[s] = cps[s - 1U];
            cps[base] = matra;
        }
    }

    const bool run_is_rtl = (dir == GRAVITY_DIRECTION_RTL) || has_rtl_script;

    /* Build shaped glyph slots with per-codepoint face fallback + Arabic joining + Lam-Alef + GSUB */
    std::vector<ShapedGlyphSlot> slots;
    slots.reserve(cps.size());
    for (size_t k = 0U; k < cps.size(); ++k) {
        uint32_t cp = cps[k];
        if (cp == 0x200CU || cp == 0x200DU) continue;
        if (run_is_rtl && has_rtl_script) {
            cp = mirror_rtl_bracket(cp);
        }

        /* Mandatory Lam + Alef ligature check */
        if (cp == 0x0644U && k + 1U < cps.size()) {
            const uint32_t nxt = cps[k + 1U];
            uint32_t lig_cp = 0U;
            if (nxt == 0x0622U) lig_cp = 0xFEF5U;
            else if (nxt == 0x0623U) lig_cp = 0xFEF7U;
            else if (nxt == 0x0625U) lig_cp = 0xFEF9U;
            else if (nxt == 0x0627U) lig_cp = 0xFEFBU;
            if (lig_cp != 0U) {
                bool join_prev = false;
                for (size_t p = k; p > 0U; --p) {
                    const ArabicJoinType jt = arabic_join_type(cps[p - 1U]);
                    if (jt == ArabicJoinType::TRANSPARENT) continue;
                    join_prev = (jt == ArabicJoinType::DUAL);
                    break;
                }
                const uint32_t chosen_lig = join_prev ? (lig_cp + 1U) : lig_cp;
                uint16_t lgid = 0U;
                bool lsynth = false;
                const size_t lfi = select_face_for_cp_family(f, chosen_lig, target_w, fam_ptr, italic, lgid, lsynth);
                if (lgid != 0U) {
                    slots.push_back(ShapedGlyphSlot{lfi, lgid, chosen_lig, 0.0F, 0.0F, 0.0F, false, lsynth});
                    ++k;
                    continue;
                }
            }
        }

        uint16_t gid = 0U;
        bool synth_bold = false;
        const size_t fi = select_face_for_cp_family(f, cp, target_w, fam_ptr, italic, gid, synth_bold);
        const ParsedTrueTypeFont& pf = f->faces[fi]->font;
        const ArabicJoinType self_jt = arabic_join_type(cp);
        if (self_jt == ArabicJoinType::DUAL || self_jt == ArabicJoinType::RIGHT_ONLY) {
            bool join_prev = false;
            for (size_t p = k; p > 0U; --p) {
                const ArabicJoinType pjt = arabic_join_type(cps[p - 1U]);
                if (pjt == ArabicJoinType::TRANSPARENT) continue;
                join_prev = (pjt == ArabicJoinType::DUAL);
                break;
            }
            bool join_next = false;
            if (self_jt == ArabicJoinType::DUAL) {
                for (size_t q = k + 1U; q < cps.size(); ++q) {
                    const ArabicJoinType njt = arabic_join_type(cps[q]);
                    if (njt == ArabicJoinType::TRANSPARENT) continue;
                    join_next = (njt == ArabicJoinType::DUAL || njt == ArabicJoinType::RIGHT_ONLY);
                    break;
                }
            }
            const int form_idx = (join_prev && join_next) ? 3 : (join_prev ? 1 : (join_next ? 2 : 0));
            const char* feat_tag =
                (form_idx == 3) ? "medi" : (form_idx == 1 ? "fina" : (form_idx == 2 ? "init" : "isol"));
            const uint16_t gsub_g = lookup_gsub_feature_single(pf.shaping, gid, feat_tag);
            if (gsub_g != gid && gsub_g != 0U) {
                gid = gsub_g;
            } else {
                const uint32_t pres_cp = arabic_pres_b_form(cp, form_idx);
                if (pres_cp != 0U) {
                    const uint16_t pg = lookup_glyph_index(pf, pres_cp);
                    if (pg != 0U) gid = pg;
                }
            }
        }
        if (!pf.shaping.single_substs.empty()) {
            /* CSS Fonts 3 §7.1 / OpenType 1.9: default always-on GSUB SingleSubst features. */
            static constexpr std::array<const char*, kDefaultGsubSingleTagCount> kDefaultGsubSingleTags = {
                "ccmp", "rlig", "liga", "clig", "calt", "mark", "mkmk"};
            for (const char* tag : kDefaultGsubSingleTags) {
                const uint16_t sub_g = lookup_gsub_feature_single(pf.shaping, gid, tag);
                if (sub_g != gid && sub_g != 0U) {
                    gid = sub_g;
                }
            }
        }
        slots.push_back(ShapedGlyphSlot{fi, gid, cp, 0.0F, 0.0F, 0.0F, is_combining_mark_cp(cp), synth_bold});
    }

    /* Apply GSUB ligatures on contiguous spans sharing the same font face */
    size_t span_start = 0U;
    while (span_start < slots.size()) {
        const size_t fi = slots[span_start].face_idx;
        size_t span_end = span_start + 1U;
        while (span_end < slots.size() && slots[span_end].face_idx == fi) ++span_end;
        if (span_end - span_start > 1U) {
            thread_local std::vector<uint16_t> span_gids;
            span_gids.clear();
            span_gids.reserve(span_end - span_start);
            for (size_t s = span_start; s < span_end; ++s) span_gids.push_back(slots[s].gid);
            apply_gsub_ligatures(f->faces[fi]->font.shaping, span_gids);
            if (span_gids.size() < span_end - span_start) {
                for (size_t s = 0U; s < span_gids.size(); ++s) {
                    slots[span_start + s].gid = span_gids[s];
                }
                slots.erase(slots.begin() + static_cast<ptrdiff_t>(span_start + span_gids.size()),
                            slots.begin() + static_cast<ptrdiff_t>(span_end));
                span_end = span_start + span_gids.size();
            }
        }
        span_start = span_end;
    }

    /* Compute exact advances (+ OpenType HVAR variable deltas) + kerning in logical shaping order.
       CSS Text 3 / Blink CachingWordShaper: do not apply pairwise kerning across ASCII word
       separators so multi-word max-content measurement is strictly additive with per-word wrapping. */
    auto is_word_sep_cp = [](uint32_t cp) noexcept -> bool {
        return cp == static_cast<uint32_t>(GRAVITY_UNICODE_SPACE) ||
               cp == static_cast<uint32_t>(GRAVITY_UNICODE_TAB) ||
               cp == static_cast<uint32_t>(GRAVITY_UNICODE_LF) ||
               cp == static_cast<uint32_t>(GRAVITY_UNICODE_CR);
    };
    for (size_t k = 0U; k < slots.size(); ++k) {
        const ParsedTrueTypeFont& pf = f->faces[slots[k].face_idx]->font;
        const float scale = fs / static_cast<float>(pf.units_per_em);
        const bool suppress_mark = (k > 0U && slots[k].is_mark);
        const float var_delta = suppress_mark
            ? 0.0F
            : lookup_hvar_advance_delta(pf.shaping, slots[k].gid, fs, target_w);
        float adv = suppress_mark
            ? 0.0F
            : ((glyph_advance_units(pf, slots[k].gid) + var_delta) * scale);
        if (!suppress_mark && slots[k].synth_bold) {
            const float extra = static_cast<float>(std::clamp<int>(
                static_cast<int>(std::lround(fs * 0.04F)), 1, 2));
            adv += extra * kHalf;
        }
        if (k > 0U && slots[k - 1U].face_idx == slots[k].face_idx &&
            !is_word_sep_cp(slots[k - 1U].cp) && !is_word_sep_cp(slots[k].cp)) {
            const float kern = static_cast<float>(
                lookup_kern_delta(pf.shaping, slots[k - 1U].gid, slots[k].gid)) * scale;
            slots[k - 1U].advance_px = std::max(0.0F, slots[k - 1U].advance_px + kern);
        }
        slots[k].advance_px = std::max(0.0F, adv);
    }

    /* OpenType 1.9 GPOS Cursive (LookupType 3), MarkToBase (LookupType 4) & MarkToMark (LookupType 6). */
    size_t last_base_idx = SIZE_MAX;
    size_t last_mark_idx = SIZE_MAX;
    for (size_t k = 0U; k < slots.size(); ++k) {
        const ParsedTrueTypeFont& pf = f->faces[slots[k].face_idx]->font;
        const float scale = fs / static_cast<float>(pf.units_per_em);
        const GposExtendedTable* gext = pf.gpos_ext.get();
        bool positioned_as_mark = false;

        if (gext != nullptr) {
            if (last_mark_idx != SIZE_MAX && slots[last_mark_idx].face_idx == slots[k].face_idx) {
                int16_t dx_u = 0;
                int16_t dy_u = 0;
                if (lookup_gpos_mark_to_mark(gext, slots[last_mark_idx].gid, slots[k].gid, dx_u, dy_u)) {
                    slots[k].x_offset_px =
                        slots[last_mark_idx].x_offset_px + static_cast<float>(dx_u) * scale;
                    slots[k].y_offset_px =
                        slots[last_mark_idx].y_offset_px + static_cast<float>(dy_u) * scale;
                    slots[k].advance_px = 0.0F;
                    slots[k].is_mark = true;
                    slots[k].has_gpos_offset = true;
                    last_mark_idx = k;
                    positioned_as_mark = true;
                }
            }
            if (!positioned_as_mark && last_base_idx != SIZE_MAX &&
                slots[last_base_idx].face_idx == slots[k].face_idx) {
                int16_t dx_u = 0;
                int16_t dy_u = 0;
                if (lookup_gpos_mark_to_base(gext, slots[last_base_idx].gid, slots[k].gid, dx_u, dy_u)) {
                    slots[k].x_offset_px = slots[last_base_idx].x_offset_px +
                                           static_cast<float>(dx_u) * scale -
                                           slots[last_base_idx].advance_px;
                    slots[k].y_offset_px =
                        slots[last_base_idx].y_offset_px + static_cast<float>(dy_u) * scale;
                    slots[k].advance_px = 0.0F;
                    slots[k].is_mark = true;
                    slots[k].has_gpos_offset = true;
                    last_mark_idx = k;
                    positioned_as_mark = true;
                }
            }
            if (!positioned_as_mark && !slots[k].is_mark && last_base_idx != SIZE_MAX &&
                slots[last_base_idx].face_idx == slots[k].face_idx) {
                int16_t ex = 0;
                int16_t ey = 0;
                int16_t nx = 0;
                int16_t ny = 0;
                if (lookup_gpos_cursive(gext, slots[last_base_idx].gid, slots[k].gid, ex, ey, nx, ny)) {
                    const float ex_px = static_cast<float>(ex) * scale;
                    const float ey_px = static_cast<float>(ey) * scale;
                    const float nx_px = static_cast<float>(nx) * scale;
                    const float ny_px = static_cast<float>(ny) * scale;
                    slots[k].y_offset_px += slots[last_base_idx].y_offset_px + (ey_px - ny_px);
                    if (!run_is_rtl) {
                        slots[last_base_idx].advance_px = std::max(0.0F, ex_px);
                        slots[k].x_offset_px -= nx_px;
                        slots[k].advance_px = std::max(0.0F, slots[k].advance_px - nx_px);
                    } else {
                        const float dx_px = (ex_px - nx_px) - slots[last_base_idx].advance_px;
                        slots[k].x_offset_px += dx_px;
                    }
                    slots[k].has_gpos_offset = true;
                }
            }
        }
        if (!positioned_as_mark && !slots[k].is_mark) {
            last_base_idx = k;
            last_mark_idx = SIZE_MAX;
        } else if (slots[k].is_mark && !positioned_as_mark) {
            last_mark_idx = k;
        }
    }

    /* Reverse RTL glyph clusters visually while keeping combining marks attached after their base */
    if (run_is_rtl && has_rtl_script && slots.size() > 1U) {
        struct Cluster {
            size_t start;
            size_t count;
        };
        std::vector<Cluster> clusters;
        size_t p = 0U;
        while (p < slots.size()) {
            const size_t st = p++;
            while (p < slots.size() && slots[p].is_mark) ++p;
            clusters.push_back(Cluster{st, p - st});
        }
        out_slots.reserve(slots.size());
        for (size_t ci = clusters.size(); ci > 0U; --ci) {
            const Cluster& cl = clusters[ci - 1U];
            for (size_t m = 0U; m < cl.count; ++m) {
                out_slots.push_back(slots[cl.start + m]);
            }
        }
    } else {
        out_slots = std::move(slots);
    }
}

bool font_engine_rasterize_shaped_run_subpixel(GravityLoadedFont* f,
                                               const char* utf8,
                                               size_t utf8_len,
                                               float fs,
                                               uint16_t weight,
                                               uint8_t direction,
                                               const char* font_family_utf8,
                                               size_t font_family_len,
                                               bool italic,
                                               float origin_x_subpixel,
                                               const GravityShapedGlyph** out_glyphs,
                                               size_t* out_count,
                                               void** out_run_token) {
    if (!font_engine_has_font(f) || utf8 == nullptr || utf8_len == 0U ||
        out_glyphs == nullptr || out_count == nullptr || out_run_token == nullptr) {
        return false;
    }
    *out_glyphs = nullptr;
    *out_count = 0U;
    *out_run_token = nullptr;

    std::vector<ShapedGlyphSlot> slots;
    shape_utf8_run_internal(f, utf8, utf8_len, fs, weight,
                            static_cast<GravityCssDirection>(direction),
                            font_family_utf8, font_family_len, italic, slots);
    if (slots.empty()) return true;

    auto tok = std::make_unique<ShapedRunToken>();
    tok->glyphs.reserve(slots.size());
    tok->alpha_offsets.reserve(slots.size());
    float pen_x = std::isfinite(origin_x_subpixel) ? origin_x_subpixel : 0.0F;
    float last_base_x = pen_x;
    float last_base_adv = 0.0F;
    const float phase_count_f = static_cast<float>(GRAVITY_FONT_SUBPIXEL_PHASE_COUNT);
    for (size_t slot_i = 0U; slot_i < slots.size(); ++slot_i) {
        const ShapedGlyphSlot& sl = slots[slot_i];
        const bool is_attached_mark = (sl.is_mark && slot_i > 0U);
        const float draw_x = is_attached_mark ? last_base_x : pen_x;
        const float gpos_dx = sl.has_gpos_offset
                                  ? (is_attached_mark ? (sl.x_offset_px + last_base_adv)
                                                      : sl.x_offset_px)
                                  : 0.0F;
        const float gpos_dy = sl.has_gpos_offset ? sl.y_offset_px : 0.0F;
        const float exact_x = draw_x + gpos_dx;
        const float exact_floor = std::floor(exact_x);
        const float draw_floor = std::floor(draw_x);
        const float frac = exact_x - exact_floor;
        const int q_raw = static_cast<int>(std::floor(frac * phase_count_f + kHalf));
        const uint8_t phase = static_cast<uint8_t>(
            q_raw & static_cast<int>(GRAVITY_FONT_SUBPIXEL_PHASE_MASK));
        const int32_t carry_px =
            (q_raw >= static_cast<int>(GRAVITY_FONT_SUBPIXEL_PHASE_COUNT)) ? 1 : 0;
        constexpr float kMaxGlyphOffsetPx = 1048576.0F;
        const float raw_dx = exact_floor - draw_floor;
        const int32_t int_dx =
            std::isfinite(raw_dx)
                ? static_cast<int32_t>(std::clamp(raw_dx, -kMaxGlyphOffsetPx, kMaxGlyphOffsetPx))
                : 0;
        const int32_t int_gpos_dy =
            std::isfinite(gpos_dy)
                ? static_cast<int32_t>(std::lround(std::clamp(gpos_dy, -kMaxGlyphOffsetPx, kMaxGlyphOffsetPx)))
                : 0;

        const bool synth_italic = (italic && !f->faces[sl.face_idx]->font.is_italic);
        const CachedGlyph& cg = get_or_rasterize_gid(
            *f->faces[sl.face_idx], sl.gid, fs, sl.synth_bold, weight, phase, synth_italic);
        const int32_t baseline_adj =
            compute_rasterizer_baseline_adj_px(f->faces[sl.face_idx]->font, fs);
        tok->alpha_offsets.push_back(tok->alpha_buf.size());
        if (!cg.alpha.empty()) {
            tok->alpha_buf.insert(tok->alpha_buf.end(), cg.alpha.begin(), cg.alpha.end());
        }
        GravityShapedGlyph sg{};
        sg.bearing_x = cg.bearing_x + carry_px + int_dx;
        sg.bearing_y = cg.bearing_y - baseline_adj + int_gpos_dy;
        sg.width = cg.width;
        sg.height = cg.height;
        sg.advance_px = sl.advance_px;
        sg.alpha_coverage = nullptr;
        sg.codepoint = sl.cp;
        sg.is_mark = sl.is_mark;
        sg.x_offset_px = sl.x_offset_px;
        sg.y_offset_px = sl.y_offset_px;
        sg.subpixel_phase = phase;
        tok->glyphs.push_back(sg);
        if (!sl.is_mark) {
            last_base_x = pen_x;
            last_base_adv = sl.advance_px;
        }
        if (!is_attached_mark) {
            pen_x += sl.advance_px;
        }
    }
    for (size_t i = 0U; i < tok->glyphs.size(); ++i) {
        if (tok->glyphs[i].width > 0U && tok->glyphs[i].height > 0U) {
            tok->glyphs[i].alpha_coverage = tok->alpha_buf.data() + tok->alpha_offsets[i];
        }
    }
    *out_glyphs = tok->glyphs.data();
    *out_count = tok->glyphs.size();
    *out_run_token = tok.release();
    return true;
}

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
                                             void** out_run_token) {
    if (!font_engine_has_font(f) || utf8 == nullptr || utf8_len == 0U ||
        out_glyphs == nullptr || out_count == nullptr || out_run_token == nullptr) {
        return false;
    }
    *out_glyphs = nullptr;
    *out_count = 0U;
    *out_run_token = nullptr;

    std::vector<ShapedGlyphSlot> slots;
    shape_utf8_run_internal(f, utf8, utf8_len, fs, weight,
                            static_cast<GravityCssDirection>(direction),
                            font_family_utf8, font_family_len, italic, slots);
    if (slots.empty()) return true;

    auto tok = std::make_unique<ShapedRunToken>();
    tok->glyphs.reserve(slots.size());
    tok->alpha_offsets.reserve(slots.size());
    float last_base_adv = 0.0F;
    for (size_t slot_i = 0U; slot_i < slots.size(); ++slot_i) {
        const ShapedGlyphSlot& sl = slots[slot_i];
        const bool synth_italic = (italic && !f->faces[sl.face_idx]->font.is_italic);
        const CachedGlyph& cg = get_or_rasterize_gid(
            *f->faces[sl.face_idx], sl.gid, fs, sl.synth_bold, weight, 0U, synth_italic);
        const int32_t baseline_adj =
            compute_rasterizer_baseline_adj_px(f->faces[sl.face_idx]->font, fs);
        const float gpos_dx = sl.has_gpos_offset
                                  ? ((sl.is_mark && slot_i > 0U)
                                         ? (sl.x_offset_px + last_base_adv)
                                         : sl.x_offset_px)
                                  : 0.0F;
        const float gpos_dy = sl.has_gpos_offset ? sl.y_offset_px : 0.0F;
        const int32_t int_gpos_dx =
            std::isfinite(gpos_dx)
                ? static_cast<int32_t>(std::lround(std::clamp(gpos_dx, -kMaxGlyphCoordPx, kMaxGlyphCoordPx)))
                : 0;
        const int32_t int_gpos_dy =
            std::isfinite(gpos_dy)
                ? static_cast<int32_t>(std::lround(std::clamp(gpos_dy, -kMaxGlyphCoordPx, kMaxGlyphCoordPx)))
                : 0;
        tok->alpha_offsets.push_back(tok->alpha_buf.size());
        if (!cg.alpha.empty()) {
            tok->alpha_buf.insert(tok->alpha_buf.end(), cg.alpha.begin(), cg.alpha.end());
        }
        GravityShapedGlyph sg{};
        sg.bearing_x = cg.bearing_x + int_gpos_dx;
        sg.bearing_y = cg.bearing_y - baseline_adj + int_gpos_dy;
        sg.width = cg.width;
        sg.height = cg.height;
        sg.advance_px = sl.advance_px;
        sg.alpha_coverage = nullptr;
        sg.codepoint = sl.cp;
        sg.is_mark = sl.is_mark;
        sg.x_offset_px = sl.x_offset_px;
        sg.y_offset_px = sl.y_offset_px;
        sg.subpixel_phase = 0U;
        tok->glyphs.push_back(sg);
        if (!sl.is_mark) {
            last_base_adv = sl.advance_px;
        }
    }
    for (size_t i = 0U; i < tok->glyphs.size(); ++i) {
        if (tok->glyphs[i].width > 0U && tok->glyphs[i].height > 0U) {
            tok->glyphs[i].alpha_coverage = tok->alpha_buf.data() + tok->alpha_offsets[i];
        }
    }
    *out_glyphs = tok->glyphs.data();
    *out_count = tok->glyphs.size();
    *out_run_token = tok.release();
    return true;
}

bool font_engine_rasterize_shaped_run(GravityLoadedFont* f,
                                      const char* utf8,
                                      size_t utf8_len,
                                      float fs,
                                      uint16_t weight,
                                      uint8_t direction,
                                      const GravityShapedGlyph** out_glyphs,
                                      size_t* out_count,
                                      void** out_run_token) {
    return font_engine_rasterize_shaped_run_family(
        f, utf8, utf8_len, fs, weight, direction, nullptr, 0U, false,
        out_glyphs, out_count, out_run_token);
}

void font_engine_free_shaped_run(void* run_token) {
    delete static_cast<ShapedRunToken*>(run_token);
}

void font_engine_shape_run_family(const GravityLoadedFont* f,
                                  const char* utf8,
                                  size_t len,
                                  float font_size_px,
                                  uint16_t font_weight,
                                  GravityCssDirection dir,
                                  const char* font_family_utf8,
                                  size_t font_family_len,
                                  bool italic,
                                  float* out_width_px) {
    if (out_width_px == nullptr) return;
    *out_width_px = 0.0F;
    if (!font_engine_has_font(f) || utf8 == nullptr || len == 0U) return;

    const float eff_fs = font_size_px > 0.0F ? font_size_px
                                             : static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    const uint16_t eff_w = font_weight > 0U
                               ? font_weight
                               : static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_NORMAL);
    const size_t eff_fam_len = (font_family_utf8 != nullptr) ? font_family_len : 0U;
    const bool can_cache = (len <= kShapeWidthMaxTextBytes && eff_fam_len <= kShapeWidthMaxFamilyBytes);
    uint32_t fs_bits = 0U;
    std::memcpy(&fs_bits, &eff_fs, sizeof(fs_bits));
    ThreadShapeWidthSlot* cache_slot = nullptr;
    if (can_cache) {
        uint64_t h = kShapeWidthFnvOffset;
        h = fnv1a_mix_u64(h, f->instance_id);
        h = fnv1a_mix_u64(h, f->faces_version);
        constexpr unsigned int kStylePackFontSizeShift = 32U;
        constexpr unsigned int kStylePackWeightShift = 16U;
        constexpr unsigned int kStylePackDirShift = 8U;
        const uint64_t style_packed =
            (static_cast<uint64_t>(fs_bits) << kStylePackFontSizeShift) |
            (static_cast<uint64_t>(eff_w) << kStylePackWeightShift) |
            (static_cast<uint64_t>(static_cast<uint8_t>(dir)) << kStylePackDirShift) |
            static_cast<uint64_t>(italic ? 1U : 0U);
        h = fnv1a_mix_u64(h, style_packed);
        h = fnv1a_mix_bytes(h, utf8, len);
        if (eff_fam_len > 0U) h = fnv1a_mix_bytes(h, font_family_utf8, eff_fam_len);
        auto& table = thread_shape_width_cache().ensure();
        cache_slot = &table[static_cast<size_t>(h) & kShapeWidthCacheMask];
        if (cache_slot->valid &&
            cache_slot->font_id == f->instance_id &&
            cache_slot->font_ver == f->faces_version &&
            cache_slot->font_size_bits == fs_bits &&
            cache_slot->weight == eff_w &&
            cache_slot->dir == static_cast<uint8_t>(dir) &&
            cache_slot->italic == static_cast<uint8_t>(italic ? 1U : 0U) &&
            cache_slot->text_len == static_cast<uint8_t>(len) &&
            cache_slot->fam_len == static_cast<uint8_t>(eff_fam_len) &&
            std::memcmp(cache_slot->text, utf8, len) == 0 &&
            (eff_fam_len == 0U || std::memcmp(cache_slot->fam, font_family_utf8, eff_fam_len) == 0)) {
            *out_width_px = cache_slot->width_px;
            return;
        }
    }

    thread_local std::vector<ShapedGlyphSlot> slots;
    slots.clear();
    shape_utf8_run_internal(f, utf8, len, font_size_px, font_weight, dir,
                            font_family_utf8, font_family_len, italic, slots);
    float total_w = 0.0F;
    for (const ShapedGlyphSlot& sl : slots) {
        total_w += sl.advance_px;
    }
    const float result_w = std::max(0.0F, total_w);
    if (cache_slot != nullptr) {
        cache_slot->font_id = f->instance_id;
        cache_slot->font_ver = f->faces_version;
        cache_slot->font_size_bits = fs_bits;
        cache_slot->weight = eff_w;
        cache_slot->dir = static_cast<uint8_t>(dir);
        cache_slot->italic = static_cast<uint8_t>(italic ? 1U : 0U);
        cache_slot->text_len = static_cast<uint8_t>(len);
        cache_slot->fam_len = static_cast<uint8_t>(eff_fam_len);
        std::memcpy(cache_slot->text, utf8, len);
        if (eff_fam_len > 0U) std::memcpy(cache_slot->fam, font_family_utf8, eff_fam_len);
        cache_slot->width_px = result_w;
        cache_slot->valid = true;
    }
    *out_width_px = result_w;
}

void font_engine_shape_run(const GravityLoadedFont* f,
                           const char* utf8,
                           size_t len,
                           float font_size_px,
                           uint16_t font_weight,
                           GravityCssDirection dir,
                           float* out_width_px) {
    font_engine_shape_run_family(f, utf8, len, font_size_px, font_weight, dir,
                                 nullptr, 0U, false, out_width_px);
}

} /* namespace gravity::codecs_internal */
