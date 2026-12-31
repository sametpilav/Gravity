#include "layout_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <unordered_set>

extern "C" {
bool gravity_css_display_is_flow_root_list_item(const GravityStyleTree* tree, GravityNodeId node);
bool gravity_css_display_is_inline_list_item(const GravityStyleTree* tree, GravityNodeId node);
bool gravity_css_continue_is_discard(const GravityStyleTree* tree, GravityNodeId node);
const GravityComputedStyleExt* gravity_css_marker_ext_for_node(const GravityStyleTree* tree,
                                                               GravityNodeId node);
const GravityComputedStyleExt* gravity_css_first_letter_ext_for_node(const GravityStyleTree* tree,
                                                                     GravityNodeId node);
const GravityComputedStyleExt* gravity_css_fallback_style_ext(const GravityStyleTree* tree);
const char* gravity_css_list_style_type_string_for_node(const GravityStyleTree* tree,
                                                        GravityNodeId node,
                                                        size_t* out_len);
bool gravity_css_marker_meta_for_node(const GravityStyleTree* tree,
                                      GravityNodeId node,
                                      uint8_t* out_content_mode,
                                      const char** out_text,
                                      size_t* out_text_len,
                                      const char** out_li_spec,
                                      size_t* out_li_spec_len,
                                      bool* out_explicit_ws,
                                      bool* out_explicit_ub,
                                      bool* out_has_url);
bool gravity_css_eval_pseudo_quote_content(const GravityStyleTree* tree,
                                           const GravityDocument* doc,
                                           GravityNodeId node,
                                           uint8_t pseudo_kind,
                                           int quote_depth,
                                           int* out_depth_delta,
                                           char* out_buf,
                                           size_t out_cap,
                                           size_t* out_len);
void gravity_css_eval_scoped_counters_for_doc(
    const GravityStyleTree* tree,
    const GravityDocument* doc,
    void (*emit_cb)(void* ctx, GravityNodeId node, uint8_t pseudo_kind, const char* text, size_t len),
    void* user_ctx);
}

namespace gravity::layout_internal {
GravityTextMetrics measure_text(const GravityLayoutOptions& opts,
                                std::string_view text,
                                float font_size_px,
                                uint16_t font_weight,
                                float letter_spacing_px,
                                float word_spacing_px,
                                bool force_default_metrics,
                                float override_advance_em) noexcept;

namespace {

constexpr float kPercentDiv = 100.0F;
constexpr float kBoldScaleNum = 108.0F;
constexpr float kBoldScaleDen = 100.0F;
constexpr float kMinWeightBold = 600.0F;
constexpr uint8_t kSyntheticInsideMarkerPseudoKind = 253U;
constexpr uint8_t kSyntheticOutsideMarkerPseudoKind = 254U;
constexpr uint8_t kSyntheticHiddenSvgPseudoKind = 255U;
constexpr uint32_t kScopedPseudoKeyShift = 8U;
constexpr uint8_t kMarkerContentNormal = 0U;
constexpr uint8_t kMarkerContentNone = 1U;
constexpr uint8_t kMarkerContentExplicit = 2U;

bool is_table_internal_box_record(const BoxRecord& cb) noexcept {
    const GravityCssDisplay d = cb.style.display;
    return cb.kind == GRAVITY_BOX_TABLE_ROW || cb.kind == GRAVITY_BOX_TABLE_CELL ||
           d == GRAVITY_DISPLAY_TABLE_ROW_GROUP || d == GRAVITY_DISPLAY_TABLE_HEADER_GROUP ||
           d == GRAVITY_DISPLAY_TABLE_FOOTER_GROUP || d == GRAVITY_DISPLAY_TABLE_CAPTION ||
           d == GRAVITY_DISPLAY_TABLE_COLUMN || d == GRAVITY_DISPLAY_TABLE_COLUMN_GROUP;
}

bool is_ascii_space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

/* CSS Text 3 §3 / Unicode General Category Zs (excluding U+0020 ASCII space & U+00A0 NBSP):
 * other space separators that do not collapse but hang at line ends unless break-spaces. */
bool is_other_space_separator_cp(uint32_t cp) noexcept {
    static constexpr uint32_t kOghamSpaceMark = 0x1680U;
    static constexpr uint32_t kEnQuad = 0x2000U;
    static constexpr uint32_t kHairSpace = 0x200AU;
    static constexpr uint32_t kNarrowNoBreakSpace = 0x202FU;
    static constexpr uint32_t kMediumMathSpace = 0x205FU;
    return cp == kOghamSpaceMark || (cp >= kEnQuad && cp <= kHairSpace) ||
           cp == kNarrowNoBreakSpace || cp == kMediumMathSpace ||
           cp == static_cast<uint32_t>(GRAVITY_UNICODE_IDEOGRAPHIC_SPACE);
}

/* UAX #14 Glue (GL) characters that prohibit line breaks both before and after. */
bool is_uax14_glue_box_cp(uint32_t cp) noexcept {
    static constexpr uint32_t kNbsp = 0x00A0U;
    static constexpr uint32_t kNonBreakingHyphen = 0x2011U;
    static constexpr uint32_t kNarrowNoBreakSpace = 0x202FU;
    static constexpr uint32_t kWordJoiner = 0x2060U;
    static constexpr uint32_t kZwnbsp = 0xFEFFU;
    return cp == kNbsp || cp == kNonBreakingHyphen || cp == kNarrowNoBreakSpace ||
           cp == kWordJoiner || cp == kZwnbsp;
}

/* RFC 3629 UTF-8 decoding constants and helpers. */
constexpr uint8_t kBoxUtf8AsciiMax = 0x80U;
constexpr uint8_t kBoxUtf8ContMask = 0xC0U;
constexpr uint8_t kBoxUtf8ContTag = 0x80U;
constexpr uint8_t kBoxUtf8ContDataMask = 0x3FU;
constexpr uint8_t kBoxUtf8Lead2Mask = 0xE0U;
constexpr uint8_t kBoxUtf8Lead2Tag = 0xC0U;
constexpr uint8_t kBoxUtf8Lead2DataMask = 0x1FU;
constexpr uint8_t kBoxUtf8Lead3Mask = 0xF0U;
constexpr uint8_t kBoxUtf8Lead3Tag = 0xE0U;
constexpr uint8_t kBoxUtf8Lead3DataMask = 0x0FU;
constexpr uint8_t kBoxUtf8Lead4Mask = 0xF8U;
constexpr uint8_t kBoxUtf8Lead4Tag = 0xF0U;
constexpr uint8_t kBoxUtf8Lead4DataMask = 0x07U;
constexpr uint32_t kBoxUtf8Shift1 = 6U;
constexpr uint32_t kBoxUtf8Shift2 = 12U;
constexpr uint32_t kBoxUtf8Shift3 = 18U;
constexpr size_t kBoxUtf8Seq3Len = 3U;
constexpr size_t kBoxUtf8Seq4Len = 4U;

constexpr uint32_t kCjkRadicalsStart = 0x2E80U;
constexpr uint32_t kCjkUnifiedEnd = 0x9FFFU;
constexpr uint32_t kCjkCompatStart = 0xF900U;
constexpr uint32_t kCjkCompatEnd = 0xFAFFU;
constexpr uint32_t kCjkCompatFormsStart = 0xFE30U;
constexpr uint32_t kCjkCompatFormsEnd = 0xFE4FU;
constexpr uint32_t kFullwidthStart = 0xFF00U;
constexpr uint32_t kFullwidthEnd = 0xFF60U;
constexpr uint32_t kHalfwidthKatakanaStart = 0xFF65U;
constexpr uint32_t kHalfwidthKatakanaEnd = 0xFF9FU;
constexpr uint32_t kCjkExtBStart = 0x20000U;
constexpr uint32_t kCjkCompatIdeographSupEnd = 0x2FA1FU;

bool is_box_utf8_cont(char c) noexcept {
    return (static_cast<uint8_t>(c) & kBoxUtf8ContMask) == kBoxUtf8ContTag;
}

uint32_t decode_box_utf8(std::string_view sv, size_t at, size_t* out_step = nullptr) noexcept {
    if (at >= sv.size()) {
        if (out_step != nullptr) *out_step = 0U;
        return 0U;
    }
    const uint8_t b0 = static_cast<uint8_t>(sv[at]);
    if (b0 < kBoxUtf8AsciiMax) {
        if (out_step != nullptr) *out_step = 1U;
        return b0;
    }
    if ((b0 & kBoxUtf8Lead2Mask) == kBoxUtf8Lead2Tag && at + 1U < sv.size()) {
        if (out_step != nullptr) *out_step = 2U;
        return ((static_cast<uint32_t>(b0) & kBoxUtf8Lead2DataMask) << kBoxUtf8Shift1) |
               (static_cast<uint32_t>(static_cast<uint8_t>(sv[at + 1U])) & kBoxUtf8ContDataMask);
    }
    if ((b0 & kBoxUtf8Lead3Mask) == kBoxUtf8Lead3Tag && at + 2U < sv.size()) {
        if (out_step != nullptr) *out_step = kBoxUtf8Seq3Len;
        return ((static_cast<uint32_t>(b0) & kBoxUtf8Lead3DataMask) << kBoxUtf8Shift2) |
               ((static_cast<uint32_t>(static_cast<uint8_t>(sv[at + 1U])) & kBoxUtf8ContDataMask) << kBoxUtf8Shift1) |
               (static_cast<uint32_t>(static_cast<uint8_t>(sv[at + 2U])) & kBoxUtf8ContDataMask);
    }
    if ((b0 & kBoxUtf8Lead4Mask) == kBoxUtf8Lead4Tag && at + kBoxUtf8Seq3Len < sv.size()) {
        if (out_step != nullptr) *out_step = kBoxUtf8Seq4Len;
        return ((static_cast<uint32_t>(b0) & kBoxUtf8Lead4DataMask) << kBoxUtf8Shift3) |
               ((static_cast<uint32_t>(static_cast<uint8_t>(sv[at + 1U])) & kBoxUtf8ContDataMask) << kBoxUtf8Shift2) |
               ((static_cast<uint32_t>(static_cast<uint8_t>(sv[at + 2U])) & kBoxUtf8ContDataMask) << kBoxUtf8Shift1) |
               (static_cast<uint32_t>(static_cast<uint8_t>(sv[at + kBoxUtf8Seq3Len])) & kBoxUtf8ContDataMask);
    }
    if (out_step != nullptr) *out_step = 1U;
    return b0;
}

size_t trim_trailing_hanging_spaces_len(std::string_view sv, bool include_ascii) noexcept {
    size_t end = sv.size();
    bool saw_other_sep = false;
    while (end > 0U) {
        size_t pos = end - 1U;
        while (pos > 0U && is_box_utf8_cont(sv[pos])) --pos;
        const uint8_t b0 = static_cast<uint8_t>(sv[pos]);
        if (b0 < kBoxUtf8AsciiMax) {
            if (include_ascii && saw_other_sep && (b0 == ' ' || b0 == '\t')) {
                end = pos;
                continue;
            }
            break;
        }
        const uint32_t cp = decode_box_utf8(sv.substr(0U, end), pos);
        if (is_other_space_separator_cp(cp)) {
            saw_other_sep = true;
            end = pos;
            continue;
        }
        break;
    }
    return end;
}

bool is_cjk_segbreak_trim_cp(uint32_t cp) noexcept {
    /* CSS Text 3 §4.1.2: CJK ideographs, Hiragana, Katakana, and CJK symbols/punctuation
     * drop collapsible segment breaks (Hangul preserves them as spaces). */
    return (cp >= kCjkRadicalsStart && cp <= kCjkUnifiedEnd) ||
           (cp >= kCjkCompatStart && cp <= kCjkCompatEnd) ||
           (cp >= kCjkCompatFormsStart && cp <= kCjkCompatFormsEnd) ||
           (cp >= kFullwidthStart && cp <= kFullwidthEnd) ||
           (cp >= kHalfwidthKatakanaStart && cp <= kHalfwidthKatakanaEnd) ||
           (cp >= kCjkExtBStart && cp <= kCjkCompatIdeographSupEnd);
}

bool ws_preserves_spaces(GravityCssWhiteSpace ws, GravityCssWhiteSpaceCollapse wsc) noexcept {
    if (wsc != GRAVITY_WS_COLLAPSE_INHERIT_SHORTHAND) {
        return wsc == GRAVITY_WS_COLLAPSE_PRESERVE ||
               wsc == GRAVITY_WS_COLLAPSE_PRESERVE_SPACES ||
               wsc == GRAVITY_WS_COLLAPSE_BREAK_SPACES;
    }
    return ws == GRAVITY_WHITE_SPACE_PRE || ws == GRAVITY_WHITE_SPACE_PRE_WRAP;
}

bool ws_preserves_breaks(GravityCssWhiteSpace ws, GravityCssWhiteSpaceCollapse wsc) noexcept {
    if (wsc != GRAVITY_WS_COLLAPSE_INHERIT_SHORTHAND) {
        return wsc == GRAVITY_WS_COLLAPSE_PRESERVE ||
               wsc == GRAVITY_WS_COLLAPSE_PRESERVE_BREAKS ||
               wsc == GRAVITY_WS_COLLAPSE_BREAK_SPACES;
    }
    return ws == GRAVITY_WHITE_SPACE_PRE || ws == GRAVITY_WHITE_SPACE_PRE_WRAP ||
           ws == GRAVITY_WHITE_SPACE_PRE_LINE;
}

std::string collapse_text_whitespace(std::string_view raw,
                                     GravityCssWhiteSpace ws,
                                     GravityCssWhiteSpaceCollapse wsc = GRAVITY_WS_COLLAPSE_INHERIT_SHORTHAND) {
    const bool keep_spaces = ws_preserves_spaces(ws, wsc);
    const bool keep_breaks = ws_preserves_breaks(ws, wsc);
    if (keep_spaces) {
        std::string out;
        out.reserve(raw.size());
        for (size_t i = 0U; i < raw.size(); ++i) {
            const char ch = raw[i];
            if (ch == '\r') {
                if (i + 1U < raw.size() && raw[i + 1U] == '\n') ++i;
                out.push_back(keep_breaks ? '\n' : ' ');
            } else if (ch == '\n') {
                out.push_back(keep_breaks ? '\n' : ' ');
            } else {
                out.push_back(ch);
            }
        }
        return out;
    }
    auto last_cp_of = [](const std::string& s) noexcept -> uint32_t {
        if (s.empty()) return 0U;
        size_t p = s.size() - 1U;
        while (p > 0U && is_box_utf8_cont(s[p])) --p;
        return decode_box_utf8(s, p);
    };
    auto decode_cp_at = [](std::string_view sv, size_t idx) noexcept -> uint32_t {
        return decode_box_utf8(sv, idx);
    };
    std::string out;
    out.reserve(raw.size());
    bool prev_space = false;
    for (size_t i = 0U; i < raw.size(); ++i) {
        const char ch = raw[i];
        if (ch == '\r' || ch == '\n') {
            if (ch == '\r' && i + 1U < raw.size() && raw[i + 1U] == '\n') ++i;
            if (keep_breaks) {
                while (!out.empty() && out.back() == ' ') out.pop_back();
                out.push_back('\n');
                prev_space = true;
            } else {
                /* CSS Text 3 §4.1.2: strip spaces/tabs around segment break; discard break
                 * between CJK characters instead of inserting a space. */
                const bool had_trailing_sp = (!out.empty() && out.back() == ' ');
                while (!out.empty() && out.back() == ' ') out.pop_back();
                size_t next_i = i + 1U;
                while (next_i < raw.size() && is_ascii_space(raw[next_i])) ++next_i;
                const uint32_t prev_cp = last_cp_of(out);
                const uint32_t next_cp = (next_i < raw.size()) ? decode_cp_at(raw, next_i) : 0U;
                const bool adj_ideographic_sp =
                    (prev_cp == static_cast<uint32_t>(GRAVITY_UNICODE_IDEOGRAPHIC_SPACE) ||
                     next_cp == static_cast<uint32_t>(GRAVITY_UNICODE_IDEOGRAPHIC_SPACE));
                const bool drop_cjk_break =
                    !out.empty() && next_i < raw.size() &&
                    (adj_ideographic_sp ||
                     (is_cjk_segbreak_trim_cp(prev_cp) && is_cjk_segbreak_trim_cp(next_cp)));
                if (drop_cjk_break) {
                    i = next_i - 1U;
                    prev_space = false;
                } else if (!prev_space || had_trailing_sp) {
                    out.push_back(' ');
                    prev_space = true;
                }
            }
            continue;
        }
        if (is_ascii_space(ch)) {
            if (!prev_space) {
                out.push_back(' ');
                prev_space = true;
            }
        } else {
            out.push_back(ch);
            prev_space = false;
        }
    }
    return out;
}

GravityBoxKind kind_for_display(GravityCssDisplay d) noexcept {
    switch (d) {
        case GRAVITY_DISPLAY_INLINE: return GRAVITY_BOX_INLINE;
        case GRAVITY_DISPLAY_INLINE_BLOCK: return GRAVITY_BOX_INLINE_BLOCK;
        case GRAVITY_DISPLAY_FLEX:
        case GRAVITY_DISPLAY_INLINE_FLEX: return GRAVITY_BOX_FLEX;
        case GRAVITY_DISPLAY_GRID:
        case GRAVITY_DISPLAY_INLINE_GRID: return GRAVITY_BOX_GRID;
        case GRAVITY_DISPLAY_TABLE:
        case GRAVITY_DISPLAY_INLINE_TABLE: return GRAVITY_BOX_TABLE;
        case GRAVITY_DISPLAY_TABLE_ROW: return GRAVITY_BOX_TABLE_ROW;
        case GRAVITY_DISPLAY_TABLE_CELL: return GRAVITY_BOX_TABLE_CELL;
        case GRAVITY_DISPLAY_TABLE_HEADER_GROUP:
        case GRAVITY_DISPLAY_TABLE_ROW_GROUP:
        case GRAVITY_DISPLAY_TABLE_FOOTER_GROUP:
        case GRAVITY_DISPLAY_TABLE_CAPTION:
        case GRAVITY_DISPLAY_TABLE_COLUMN:
        case GRAVITY_DISPLAY_TABLE_COLUMN_GROUP:
        case GRAVITY_DISPLAY_FLOW_ROOT: return GRAVITY_BOX_BLOCK;
        case GRAVITY_DISPLAY_NONE:
        case GRAVITY_DISPLAY_CONTENTS: return GRAVITY_BOX_NONE;
        default: return GRAVITY_BOX_BLOCK;
    }
}

std::string ascii_lower_str(std::string_view sv) {
    std::string out(sv);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return out;
}

bool get_dom_attr_ci(const GravityDocument* doc,
                     GravityNodeId node,
                     std::string_view attr_name,
                     std::string_view& out_val) noexcept {
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return false;
    const size_t n = gravity_dom_element_attr_count(doc, node);
    for (size_t i = 0U; i < n; ++i) {
        GravityAttrView av{};
        if (gravity_dom_element_attr_at(doc, node, i, &av) &&
            gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{attr_name.data(), attr_name.size()})) {
            out_val = av.value.data != nullptr ? std::string_view{av.value.data, av.value.length}
                                               : std::string_view{};
            return true;
        }
    }
    return false;
}

bool parse_svg_len_attr(std::string_view s, float& out_px) noexcept {
    if (s.empty()) return false;
    std::string buf(s);
    char* ep = nullptr;
    const double v = std::strtod(buf.c_str(), &ep);
    if (ep == buf.c_str() || v <= 0.0) return false;
    out_px = static_cast<float>(v);
    return true;
}

bool compute_svg_intrinsic_dims(bool has_w,
                                float init_w,
                                bool has_h,
                                float init_h,
                                bool has_vb,
                                std::string_view vb,
                                float& out_w,
                                float& out_h,
                                bool& out_has_ratio,
                                bool& out_ratio_only) {
    float w = has_w ? init_w : static_cast<float>(GRAVITY_LAYOUT_SVG_DEFAULT_WIDTH);
    float h = has_h ? init_h : static_cast<float>(GRAVITY_LAYOUT_SVG_DEFAULT_HEIGHT);
    if (has_vb) {
        constexpr size_t kViewBoxNums = 4U;
        float nums[kViewBoxNums]{};
        size_t cnt = 0U;
        size_t p = 0U;
        std::string vbs(vb);
        while (p < vbs.size() && cnt < kViewBoxNums) {
            while (p < vbs.size() && (vbs[p] == ' ' || vbs[p] == ',' || vbs[p] == '\t')) ++p;
            if (p >= vbs.size()) break;
            char* ep = nullptr;
            const double dv = std::strtod(vbs.c_str() + p, &ep);
            if (ep == vbs.c_str() + p) break;
            nums[cnt++] = static_cast<float>(dv);
            p = static_cast<size_t>(ep - vbs.c_str());
        }
        if (cnt == kViewBoxNums && nums[2] > 0.0F && nums[3] > 0.0F) {
            out_has_ratio = true;
            if (!has_w && !has_h) {
                w = nums[2];
                h = nums[3];
                out_ratio_only = true;
            } else if (has_w && !has_h) {
                h = w * (nums[3] / nums[2]);
            } else if (!has_w && has_h) {
                w = h * (nums[2] / nums[3]);
            }
        }
    }
    if (!out_has_ratio && has_w && has_h && w > 0.0F && h > 0.0F) {
        out_has_ratio = true;
    }
    out_w = w;
    out_h = h;
    return true;
}

int hex_nibble_val(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

std::string percent_decode_str(std::string_view in) {
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0U; i < in.size(); ++i) {
        if (in[i] == '%' && i + 2U < in.size()) {
            const int hi = hex_nibble_val(in[i + 1U]);
            const int lo = hex_nibble_val(in[i + 2U]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2U;
                continue;
            }
        }
        out.push_back(in[i]);
    }
    return out;
}

int base64_sextet(unsigned char c) noexcept {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return 26 + (c - 'a');
    if (c >= '0' && c <= '9') return 52 + (c - '0');
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

std::string decode_base64_str(std::string_view in) {
    std::string out;
    uint32_t acc = 0U;
    int bits = -8;
    for (unsigned char c : in) {
        if (c == '=') break;
        const int v = base64_sextet(c);
        if (v < 0) continue;
        acc = (acc << 6U) | static_cast<uint32_t>(v);
        bits += 6;
        if (bits >= 0) {
            out.push_back(static_cast<char>((acc >> static_cast<unsigned>(bits)) & 0xFFU));
            bits -= 8;
        }
    }
    return out;
}

bool extract_xml_tag_attr(std::string_view tag_src,
                          std::string_view attr_name,
                          std::string_view& out_val) noexcept {
    size_t i = 0U;
    while (i < tag_src.size()) {
        while (i < tag_src.size() &&
               (tag_src[i] == ' ' || tag_src[i] == '\t' || tag_src[i] == '\r' || tag_src[i] == '\n')) {
            ++i;
        }
        const size_t ns = i;
        while (i < tag_src.size() && tag_src[i] != '=' && tag_src[i] != ' ' &&
               tag_src[i] != '\t' && tag_src[i] != '\r' && tag_src[i] != '\n' &&
               tag_src[i] != '>' && tag_src[i] != '/') {
            ++i;
        }
        const std::string_view key = tag_src.substr(ns, i - ns);
        while (i < tag_src.size() && (tag_src[i] == ' ' || tag_src[i] == '\t')) ++i;
        std::string_view val;
        if (i < tag_src.size() && tag_src[i] == '=') {
            ++i;
            while (i < tag_src.size() && (tag_src[i] == ' ' || tag_src[i] == '\t')) ++i;
            if (i < tag_src.size() && (tag_src[i] == '\'' || tag_src[i] == '"')) {
                const char q = tag_src[i++];
                const size_t vs = i;
                while (i < tag_src.size() && tag_src[i] != q) ++i;
                val = tag_src.substr(vs, i - vs);
                if (i < tag_src.size()) ++i;
            } else {
                const size_t vs = i;
                while (i < tag_src.size() && tag_src[i] != ' ' && tag_src[i] != '>' && tag_src[i] != '/') {
                    ++i;
                }
                val = tag_src.substr(vs, i - vs);
            }
        }
        if (!key.empty() &&
            gravity_str_eq_ascii_ci(GravityStrSpan{key.data(), key.size()},
                                    GravityStrSpan{attr_name.data(), attr_name.size()})) {
            out_val = val;
            return true;
        }
        if (i == ns) ++i;
    }
    return false;
}

bool parse_svg_data_uri(std::string_view src,
                        float& out_w,
                        float& out_h,
                        bool& out_has_ratio,
                        bool& out_ratio_only) {
    constexpr std::string_view kSvgPrefix = "data:image/svg+xml";
    if (src.size() < kSvgPrefix.size()) return false;
    const std::string prefix_low = ascii_lower_str(src.substr(0U, kSvgPrefix.size()));
    if (prefix_low != kSvgPrefix) return false;
    const size_t comma = src.find(',', kSvgPrefix.size());
    if (comma == std::string_view::npos) return false;
    const std::string meta = ascii_lower_str(src.substr(kSvgPrefix.size(), comma - kSvgPrefix.size()));
    const std::string_view raw_payload = src.substr(comma + 1U);
    const std::string xml = (meta.find(";base64") != std::string::npos)
                                ? decode_base64_str(percent_decode_str(raw_payload))
                                : percent_decode_str(raw_payload);
    const std::string xml_low = ascii_lower_str(xml);
    const size_t svg_pos = xml_low.find("<svg");
    if (svg_pos == std::string::npos) return false;
    const size_t tag_start = svg_pos + 4U;
    const size_t tag_end = xml.find('>', tag_start);
    if (tag_end == std::string::npos) return false;
    const std::string_view tag_attrs(xml.data() + tag_start, tag_end - tag_start);
    float w = 0.0F, h = 0.0F;
    std::string_view ws, hs, vb;
    const bool has_w = extract_xml_tag_attr(tag_attrs, "width", ws) &&
                       ws.find('%') == std::string_view::npos && parse_svg_len_attr(ws, w);
    const bool has_h = extract_xml_tag_attr(tag_attrs, "height", hs) &&
                       hs.find('%') == std::string_view::npos && parse_svg_len_attr(hs, h);
    const bool has_vb = extract_xml_tag_attr(tag_attrs, "viewBox", vb);
    if (!has_w && !has_h && !has_vb) return false;
    return compute_svg_intrinsic_dims(has_w, w, has_h, h, has_vb, vb,
                                      out_w, out_h, out_has_ratio, out_ratio_only);
}

bool parse_nonneg_uint_attr(std::string_view s, float& out_v) noexcept {
    constexpr uint64_t kDecimalBase = 10ULL;
    constexpr uint64_t kMaxUnsignedAttr = static_cast<uint64_t>(std::numeric_limits<int32_t>::max());
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\n' ||
                          s.front() == '\r' || s.front() == '\f')) {
        s.remove_prefix(1U);
    }
    if (s.empty() || s.front() < '0' || s.front() > '9') return false;
    uint64_t acc = 0ULL;
    while (!s.empty() && s.front() >= '0' && s.front() <= '9') {
        acc = acc * kDecimalBase + static_cast<uint64_t>(s.front() - '0');
        if (acc > kMaxUnsignedAttr) acc = kMaxUnsignedAttr;
        s.remove_prefix(1U);
    }
    out_v = static_cast<float>(acc);
    return true;
}

bool detect_builtin_intrinsic_size_ctx(const GravityDocument* doc,
                                       GravityNodeId dom_node,
                                       const GravityLayoutOptions* opts,
                                       const GravityComputedStyle* eff_st,
                                       const GravityComputedStyleExt* ex,
                                       float& out_w,
                                       float& out_h,
                                       bool& out_has_ratio,
                                       bool& out_ratio_only) {
    out_has_ratio = false;
    out_ratio_only = false;
    if (doc == nullptr || dom_node == GRAVITY_NODE_INVALID) return false;
    const GravityStrSpan tsp = gravity_dom_node_tag_name(doc, dom_node);
    const std::string tag = ascii_lower_str(
        tsp.data != nullptr ? std::string_view{tsp.data, tsp.length} : std::string_view{});
    if (tag == "svg") {
        float w = static_cast<float>(GRAVITY_LAYOUT_SVG_DEFAULT_WIDTH);
        float h = static_cast<float>(GRAVITY_LAYOUT_SVG_DEFAULT_HEIGHT);
        std::string_view ws, hs, vb;
        const bool has_w = get_dom_attr_ci(doc, dom_node, "width", ws) &&
                           ws.find('%') == std::string_view::npos && parse_svg_len_attr(ws, w);
        const bool has_h = get_dom_attr_ci(doc, dom_node, "height", hs) &&
                           hs.find('%') == std::string_view::npos && parse_svg_len_attr(hs, h);
        const bool has_vb = get_dom_attr_ci(doc, dom_node, "viewBox", vb);
        return compute_svg_intrinsic_dims(has_w, w, has_h, h, has_vb, vb,
                                          out_w, out_h, out_has_ratio, out_ratio_only);
    }
    if (tag == "canvas") {
        float w = static_cast<float>(GRAVITY_LAYOUT_CANVAS_DEFAULT_WIDTH);
        float h = static_cast<float>(GRAVITY_LAYOUT_CANVAS_DEFAULT_HEIGHT);
        std::string_view ws, hs;
        if (get_dom_attr_ci(doc, dom_node, "width", ws)) {
            float pw = 0.0F;
            if (parse_nonneg_uint_attr(ws, pw)) w = pw;
        }
        if (get_dom_attr_ci(doc, dom_node, "height", hs)) {
            float ph = 0.0F;
            if (parse_nonneg_uint_attr(hs, ph)) h = ph;
        }
        out_w = w;
        out_h = h;
        out_has_ratio = (w > 0.0F && h > 0.0F);
        return true;
    }
    if (tag == "input") {
        std::string_view tp;
        std::string tl;
        if (get_dom_attr_ci(doc, dom_node, "type", tp)) {
            tl = ascii_lower_str(tp);
            if (tl == "checkbox" || tl == "radio") {
                out_w = static_cast<float>(GRAVITY_LAYOUT_CHECKBOX_DEFAULT_SIZE);
                out_h = static_cast<float>(GRAVITY_LAYOUT_CHECKBOX_DEFAULT_SIZE);
                return true;
            }
            if (tl == "hidden") return false;
        }
        const bool vert = (ex != nullptr && is_vertical_writing_mode(ex->writing_mode));
        if (tl == "button" || tl == "submit" || tl == "reset") {
            std::string_view label;
            std::string_view val_sp;
            if (get_dom_attr_ci(doc, dom_node, "value", val_sp)) {
                label = val_sp;
            } else if (tl == "submit") {
                label = "Submit";
            } else if (tl == "reset") {
                label = "Reset";
            }
            const float fsz = (eff_st != nullptr && eff_st->font_size_px > 0.0F)
                                  ? eff_st->font_size_px
                                  : static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
            const uint16_t fw = (eff_st != nullptr) ? eff_st->font_weight : GRAVITY_CSS_FONT_WEIGHT_NORMAL;
            const float lh = (eff_st != nullptr && eff_st->line_height_px > 0.0F)
                                 ? eff_st->line_height_px
                                 : static_cast<float>(GRAVITY_LAYOUT_INPUT_DEFAULT_HEIGHT);
            float il_w = 0.0F;
            float blk_h = lh;
            if (!label.empty() && opts != nullptr) {
                const float tls = (ex != nullptr) ? ex->letter_spacing_px : 0.0F;
                const float tws = (ex != nullptr) ? ex->word_spacing_px : 0.0F;
                const GravityTextMetrics tm =
                    gravity::layout_internal::measure_text(*opts, label, fsz, fw, tls, tws, false);
                il_w = std::max(0.0F, tm.width_px);
                blk_h = std::max(lh, tm.ascent_px + tm.descent_px);
            } else if (!label.empty()) {
                il_w = static_cast<float>(label.size()) * fsz;
            }
            out_w = vert ? blk_h : il_w;
            out_h = vert ? il_w : blk_h;
            return true;
        }
        const float def_il = static_cast<float>(GRAVITY_LAYOUT_INPUT_DEFAULT_WIDTH);
        const float def_blk = static_cast<float>(GRAVITY_LAYOUT_INPUT_DEFAULT_HEIGHT);
        out_w = vert ? def_blk : def_il;
        out_h = vert ? def_il : def_blk;
        return true;
    }
    if (tag == "textarea") {
        out_w = static_cast<float>(GRAVITY_LAYOUT_TEXTAREA_DEFAULT_WIDTH);
        out_h = static_cast<float>(GRAVITY_LAYOUT_TEXTAREA_DEFAULT_HEIGHT);
        return true;
    }
    if (tag == "select") {
        out_w = static_cast<float>(GRAVITY_LAYOUT_INPUT_DEFAULT_WIDTH);
        out_h = static_cast<float>(GRAVITY_LAYOUT_INPUT_DEFAULT_HEIGHT);
        std::string_view mult_v;
        std::string_view sz_v;
        const bool has_mult = get_dom_attr_ci(doc, dom_node, "multiple", mult_v);
        int parsed_sz = 0;
        bool has_sz_gt1 = false;
        if (get_dom_attr_ci(doc, dom_node, "size", sz_v) && !sz_v.empty()) {
            constexpr int kMaxSelectRows = 10000;
            constexpr int kDecimalMul = 10;
            int parsed = 0;
            bool ok = true;
            for (char ch : sz_v) {
                if (ch >= '0' && ch <= '9' && parsed < kMaxSelectRows) {
                    parsed = parsed * kDecimalMul + (ch - '0');
                } else if (ch != ' ' && ch != '\t') {
                    ok = false;
                    break;
                }
            }
            if (ok && parsed > 0) {
                parsed_sz = parsed;
                has_sz_gt1 = (parsed > 1);
            }
        }
        if (has_mult || has_sz_gt1) {
            constexpr int kDefaultMultipleSelectRows = 4;
            const int rows = (parsed_sz > 0) ? parsed_sz : kDefaultMultipleSelectRows;
            const float row_h = (eff_st != nullptr && eff_st->line_height_px > 0.0F)
                                    ? eff_st->line_height_px
                                    : static_cast<float>(GRAVITY_LAYOUT_INPUT_DEFAULT_HEIGHT);
            out_h = static_cast<float>(rows) * row_h;
        }
        return true;
    }
    if (tag == "iframe" || tag == "object" || tag == "embed") {
        if (tag == "object") {
            std::string_view dv;
            if (!get_dom_attr_ci(doc, dom_node, "data", dv) || dv.empty()) return false;
        }
        if (tag == "embed") {
            std::string_view src;
            if (get_dom_attr_ci(doc, dom_node, "src", src) &&
                parse_svg_data_uri(src, out_w, out_h, out_has_ratio, out_ratio_only)) {
                return true;
            }
        }
        out_w = static_cast<float>(GRAVITY_IFRAME_DEFAULT_WIDTH_PX);
        out_h = static_cast<float>(GRAVITY_IFRAME_DEFAULT_HEIGHT_PX);
        return true;
    }
    if (tag == "img") {
        float w = 0.0F;
        float h = 0.0F;
        std::string_view ws, hs, src;
        const bool has_w = get_dom_attr_ci(doc, dom_node, "width", ws) &&
                           ws.find('%') == std::string_view::npos && parse_svg_len_attr(ws, w);
        const bool has_h = get_dom_attr_ci(doc, dom_node, "height", hs) &&
                           hs.find('%') == std::string_view::npos && parse_svg_len_attr(hs, h);
        if (has_w || has_h) {
            if (get_dom_attr_ci(doc, dom_node, "src", src)) {
                float svg_w = 0.0F, svg_h = 0.0F;
                bool svg_ratio = false, svg_ro = false;
                if (parse_svg_data_uri(src, svg_w, svg_h, svg_ratio, svg_ro) && svg_w > 0.0F && svg_h > 0.0F) {
                    if (has_w && !has_h) h = w * (svg_h / svg_w);
                    else if (!has_w && has_h) w = h * (svg_w / svg_h);
                }
            }
            out_w = w;
            out_h = h;
            out_has_ratio = has_w && has_h && w > 0.0F && h > 0.0F;
            return true;
        }
        if (get_dom_attr_ci(doc, dom_node, "src", src) &&
            parse_svg_data_uri(src, out_w, out_h, out_has_ratio, out_ratio_only)) {
            return true;
        }
    }
    return false;
}

bool detect_builtin_intrinsic_size(const GravityDocument* doc,
                                   GravityNodeId dom_node,
                                   float& out_w,
                                   float& out_h,
                                   bool& out_has_ratio,
                                   bool& out_ratio_only) {
    return detect_builtin_intrinsic_size_ctx(doc, dom_node, nullptr, nullptr, nullptr,
                                             out_w, out_h, out_has_ratio, out_ratio_only);
}

GravityBoxId create_box(GravityLayoutTree* tree, GravityBoxKind kind, GravityNodeId dom_node) {
    const GravityBoxId id = static_cast<GravityBoxId>(tree->boxes.size());
    BoxRecord rec;
    rec.kind = kind;
    rec.dom_node = dom_node;
    tree->boxes.push_back(std::move(rec));
    if (dom_node != GRAVITY_NODE_INVALID && dom_node < tree->node_to_box.size() &&
        tree->node_to_box[dom_node] == GRAVITY_BOX_INVALID) {
        tree->node_to_box[dom_node] = id;
    }
    return id;
}

void append_box_child(GravityLayoutTree* tree, GravityBoxId parent, GravityBoxId child) noexcept {
    if (parent == GRAVITY_BOX_INVALID || child == GRAVITY_BOX_INVALID) return;
    BoxRecord& p = tree->boxes[parent];
    BoxRecord& c = tree->boxes[child];
    c.parent = parent;
    c.next_sibling = GRAVITY_BOX_INVALID;
    if (p.last_child != GRAVITY_BOX_INVALID) {
        tree->boxes[p.last_child].next_sibling = child;
    } else {
        p.first_child = child;
    }
    p.last_child = child;
}

constexpr uint32_t kUnicodeAsciiLowerA = 0x0061U;
constexpr uint32_t kUnicodeAsciiLowerZ = 0x007AU;
constexpr uint32_t kUnicodeAsciiUpperA = 0x0041U;
constexpr uint32_t kUnicodeAsciiUpperZ = 0x005AU;
constexpr uint32_t kUnicodeAsciiCaseDelta = 0x0020U;
constexpr uint32_t kUnicodeAsciiSpace = 0x0020U;
constexpr uint32_t kUnicodeAsciiBang = 0x0021U;
constexpr uint32_t kUnicodeAsciiTilde = 0x007EU;
constexpr uint32_t kUnicodeIdeographicSpace = 0x3000U;
constexpr uint32_t kUnicodeFullwidthOffset = 0xFEE0U;
constexpr uint32_t kUnicodeLatin1SharpS = 0x00DFU;
constexpr uint32_t kUnicodeLatin1LowerAgrave = 0x00E0U;
constexpr uint32_t kUnicodeLatin1LowerThorn = 0x00FEU;
constexpr uint32_t kUnicodeLatin1DivSign = 0x00F7U;
constexpr uint32_t kUnicodeLatin1LowerYDiaeresis = 0x00FFU;
constexpr uint32_t kUnicodeLatin1UpperYDiaeresis = 0x0178U;
constexpr uint32_t kUnicodeLatin1UpperAgrave = 0x00C0U;
constexpr uint32_t kUnicodeLatin1UpperThorn = 0x00DEU;
constexpr uint32_t kUnicodeLatin1MulSign = 0x00D7U;
constexpr uint32_t kUnicodeGreekUpperAlpha = 0x0391U;
constexpr uint32_t kUnicodeGreekUpperOmega = 0x03A9U;
constexpr uint32_t kUnicodeGreekUpperSigma = 0x03A3U;
constexpr uint32_t kUnicodeGreekLowerFinalSigma = 0x03C2U;
constexpr uint32_t kUnicodeGreekLowerAlpha = 0x03B1U;
constexpr uint32_t kUnicodeGreekLowerOmega = 0x03C9U;
constexpr uint32_t kUnicodeCyrillicUpperA = 0x0410U;
constexpr uint32_t kUnicodeCyrillicUpperYa = 0x042FU;
constexpr uint32_t kUnicodeCyrillicLowerA = 0x0430U;
constexpr uint32_t kUnicodeCyrillicLowerYa = 0x044FU;
constexpr uint32_t kUnicodeCyrillicExtUpperIo = 0x0400U;
constexpr uint32_t kUnicodeCyrillicExtUpperDzhe = 0x040FU;
constexpr uint32_t kUnicodeCyrillicExtLowerIo = 0x0450U;
constexpr uint32_t kUnicodeCyrillicExtLowerDzhe = 0x045FU;
constexpr uint32_t kUnicodeCyrillicExtCaseDelta = 0x0050U;

uint32_t decode_utf8_cp(std::string_view sv, size_t& i) noexcept {
    if (i >= sv.size()) return 0U;
    const uint8_t b0 = static_cast<uint8_t>(sv[i]);
    if (b0 < 0x80U) {
        ++i;
        return b0;
    }
    if ((b0 & 0xE0U) == 0xC0U && i + 1U < sv.size()) {
        const uint32_t cp = ((static_cast<uint32_t>(b0) & 0x1FU) << 6U) |
                            (static_cast<uint32_t>(static_cast<uint8_t>(sv[i + 1U])) & 0x3FU);
        i += 2U;
        return cp;
    }
    if ((b0 & 0xF0U) == 0xE0U && i + 2U < sv.size()) {
        const uint32_t cp = ((static_cast<uint32_t>(b0) & 0x0FU) << 12U) |
                            ((static_cast<uint32_t>(static_cast<uint8_t>(sv[i + 1U])) & 0x3FU) << 6U) |
                            (static_cast<uint32_t>(static_cast<uint8_t>(sv[i + 2U])) & 0x3FU);
        i += 3U;
        return cp;
    }
    if ((b0 & 0xF8U) == 0xF0U && i + 3U < sv.size()) {
        const uint32_t cp = ((static_cast<uint32_t>(b0) & 0x07U) << 18U) |
                            ((static_cast<uint32_t>(static_cast<uint8_t>(sv[i + 1U])) & 0x3FU) << 12U) |
                            ((static_cast<uint32_t>(static_cast<uint8_t>(sv[i + 2U])) & 0x3FU) << 6U) |
                            (static_cast<uint32_t>(static_cast<uint8_t>(sv[i + 3U])) & 0x3FU);
        i += 4U;
        return cp;
    }
    ++i;
    return b0;
}

void append_utf8_cp(std::string& out, uint32_t cp) {
    if (cp < 0x80U) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800U) {
        out.push_back(static_cast<char>(0xC0U | (cp >> 6U)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else if (cp < 0x10000U) {
        out.push_back(static_cast<char>(0xE0U | (cp >> 12U)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    } else {
        out.push_back(static_cast<char>(0xF0U | (cp >> 18U)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
    }
}

uint32_t unicode_to_upper_single(uint32_t cp) noexcept {
    if (cp >= kUnicodeAsciiLowerA && cp <= kUnicodeAsciiLowerZ) return cp - kUnicodeAsciiCaseDelta;
    if (cp >= kUnicodeLatin1LowerAgrave && cp <= kUnicodeLatin1LowerThorn && cp != kUnicodeLatin1DivSign) {
        return cp - kUnicodeAsciiCaseDelta;
    }
    if (cp == kUnicodeLatin1LowerYDiaeresis) return kUnicodeLatin1UpperYDiaeresis;
    if (cp == 0x0131U) return 'I';
    if (cp >= 0x0101U && cp <= 0x012FU && (cp & 1U) == 1U) return cp - 1U;
    if (cp >= 0x0133U && cp <= 0x0137U && (cp & 1U) == 1U) return cp - 1U;
    if (cp >= 0x013AU && cp <= 0x0148U && (cp & 1U) == 0U) return cp - 1U;
    if (cp >= 0x014BU && cp <= 0x0177U && (cp & 1U) == 1U) return cp - 1U;
    if (cp >= 0x017AU && cp <= 0x017EU && (cp & 1U) == 0U) return cp - 1U;
    if (cp == kUnicodeGreekLowerFinalSigma) return kUnicodeGreekUpperSigma;
    if (cp >= kUnicodeGreekLowerAlpha && cp <= kUnicodeGreekLowerOmega) return cp - kUnicodeAsciiCaseDelta;
    if (cp >= kUnicodeCyrillicLowerA && cp <= kUnicodeCyrillicLowerYa) return cp - kUnicodeAsciiCaseDelta;
    if (cp >= kUnicodeCyrillicExtLowerIo && cp <= kUnicodeCyrillicExtLowerDzhe) {
        return cp - kUnicodeCyrillicExtCaseDelta;
    }
    return cp;
}

uint32_t unicode_to_lower_single(uint32_t cp) noexcept {
    if (cp >= kUnicodeAsciiUpperA && cp <= kUnicodeAsciiUpperZ) return cp + kUnicodeAsciiCaseDelta;
    if (cp >= kUnicodeLatin1UpperAgrave && cp <= kUnicodeLatin1UpperThorn && cp != kUnicodeLatin1MulSign) {
        return cp + kUnicodeAsciiCaseDelta;
    }
    if (cp == kUnicodeLatin1UpperYDiaeresis) return kUnicodeLatin1LowerYDiaeresis;
    if (cp == 0x0130U) return 'i';
    if (cp >= 0x0100U && cp <= 0x012EU && (cp & 1U) == 0U) return cp + 1U;
    if (cp >= 0x0132U && cp <= 0x0136U && (cp & 1U) == 0U) return cp + 1U;
    if (cp >= 0x0139U && cp <= 0x0147U && (cp & 1U) == 1U) return cp + 1U;
    if (cp >= 0x014AU && cp <= 0x0176U && (cp & 1U) == 0U) return cp + 1U;
    if (cp >= 0x0179U && cp <= 0x017DU && (cp & 1U) == 1U) return cp + 1U;
    if (cp >= kUnicodeGreekUpperAlpha && cp <= kUnicodeGreekUpperOmega && cp != 0x03A2U) {
        return cp + kUnicodeAsciiCaseDelta;
    }
    if (cp >= kUnicodeCyrillicUpperA && cp <= kUnicodeCyrillicUpperYa) return cp + kUnicodeAsciiCaseDelta;
    if (cp >= kUnicodeCyrillicExtUpperIo && cp <= kUnicodeCyrillicExtUpperDzhe) {
        return cp + kUnicodeCyrillicExtCaseDelta;
    }
    return cp;
}

uint32_t map_full_size_kana(uint32_t cp) noexcept {
    /* CSS Text 3 Appendix G: small kana -> full-size kana */
    switch (cp) {
        case 0x3041U: return 0x3042U; case 0x3043U: return 0x3044U; case 0x3045U: return 0x3046U;
        case 0x3047U: return 0x3048U; case 0x3049U: return 0x304AU; case 0x3063U: return 0x3064U;
        case 0x3083U: return 0x3084U; case 0x3085U: return 0x3086U; case 0x3087U: return 0x3088U;
        case 0x308EU: return 0x308FU; case 0x3095U: return 0x304BU; case 0x3096U: return 0x3051U;
        case 0x30A1U: return 0x30A2U; case 0x30A3U: return 0x30A4U; case 0x30A5U: return 0x30A6U;
        case 0x30A7U: return 0x30A8U; case 0x30A9U: return 0x30AAU; case 0x30C3U: return 0x30C4U;
        case 0x30E3U: return 0x30E4U; case 0x30E5U: return 0x30E6U; case 0x30E7U: return 0x30E8U;
        case 0x30EEU: return 0x30EFU; case 0x30F5U: return 0x30ABU; case 0x30F6U: return 0x30B1U;
        case 0x31F0U: return 0x30AFU; case 0x31F1U: return 0x30B7U; case 0x31F2U: return 0x30B9U;
        case 0x31F3U: return 0x30C8U; case 0x31F4U: return 0x30CCU; case 0x31F5U: return 0x30CFU;
        case 0x31F6U: return 0x30D2U; case 0x31F7U: return 0x30D5U; case 0x31F8U: return 0x30D8U;
        case 0x31F9U: return 0x30DBU; case 0x31FAU: return 0x30E0U; case 0x31FBU: return 0x30E9U;
        case 0x31FCU: return 0x30EAU; case 0x31FDU: return 0x30EBU; case 0x31FEU: return 0x30ECU;
        case 0x31FFU: return 0x30EDU;
        case 0xFF67U: return 0xFF71U; case 0xFF68U: return 0xFF72U; case 0xFF69U: return 0xFF73U;
        case 0xFF6AU: return 0xFF74U; case 0xFF6BU: return 0xFF75U; case 0xFF6CU: return 0xFF94U;
        case 0xFF6DU: return 0xFF95U; case 0xFF6EU: return 0xFF96U; case 0xFF6FU: return 0xFF82U;
        default: return cp;
    }
}

bool is_word_letter_or_digit_cp(uint32_t cp) noexcept {
    if ((cp >= '0' && cp <= '9') || (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z')) return true;
    if (cp >= 0x00C0U && cp <= 0x024FU && cp != kUnicodeLatin1MulSign && cp != kUnicodeLatin1DivSign) return true;
    if ((cp >= 0x0370U && cp <= 0x052FU) || cp >= 0x0530U) return cp != kUnicodeIdeographicSpace;
    return false;
}

std::string apply_css_text_transform(std::string_view utf8, GravityCssTextTransform mode) {
    if (mode == GRAVITY_TEXT_TRANSFORM_NONE || utf8.empty()) {
        return std::string(utf8);
    }
    std::string out;
    out.reserve(utf8.size());
    bool at_word_start = true;
    size_t i = 0U;
    while (i < utf8.size()) {
        const uint32_t cp = decode_utf8_cp(utf8, i);
        switch (mode) {
            case GRAVITY_TEXT_TRANSFORM_UPPERCASE:
                if (cp == kUnicodeLatin1SharpS) {
                    out.append("SS");
                } else {
                    append_utf8_cp(out, unicode_to_upper_single(cp));
                }
                break;
            case GRAVITY_TEXT_TRANSFORM_LOWERCASE:
                append_utf8_cp(out, unicode_to_lower_single(cp));
                break;
            case GRAVITY_TEXT_TRANSFORM_CAPITALIZE: {
                const bool is_word_ch = is_word_letter_or_digit_cp(cp);
                if (is_word_ch && at_word_start) {
                    if (cp == kUnicodeLatin1SharpS) out.append("Ss");
                    else append_utf8_cp(out, unicode_to_upper_single(cp));
                    at_word_start = false;
                } else {
                    append_utf8_cp(out, cp);
                    if (!is_word_ch && cp != '\'' && cp != 0x2019U) {
                        at_word_start = true;
                    }
                }
                break;
            }
            case GRAVITY_TEXT_TRANSFORM_FULL_WIDTH:
                if (cp == kUnicodeAsciiSpace) {
                    append_utf8_cp(out, kUnicodeIdeographicSpace);
                } else if (cp >= kUnicodeAsciiBang && cp <= kUnicodeAsciiTilde) {
                    append_utf8_cp(out, cp + kUnicodeFullwidthOffset);
                } else {
                    append_utf8_cp(out, cp);
                }
                break;
            case GRAVITY_TEXT_TRANSFORM_FULL_SIZE_KANA:
                append_utf8_cp(out, map_full_size_kana(cp));
                break;
            case GRAVITY_TEXT_TRANSFORM_NONE:
            default:
                append_utf8_cp(out, cp);
                break;
        }
    }
    return out;
}

void append_pseudo_box(GravityLayoutTree* tree,
                       GravityBoxId parent_box,
                       GravityNodeId host_node,
                       uint8_t pseudo_kind,
                       const GravityComputedStyle* pstyle,
                       GravityStrSpan content) {
    if (pstyle == nullptr || pstyle->display == GRAVITY_DISPLAY_NONE) return;
    bool has_intr_size = false;
    float intr_w = 0.0F;
    float intr_h = 0.0F;
    if (host_node != GRAVITY_NODE_INVALID && tree->options.intrinsic_sizes != nullptr &&
        tree->options.intrinsic_size_count > 0U) {
        for (size_t ii = 0U; ii < tree->options.intrinsic_size_count; ++ii) {
            if (tree->options.intrinsic_sizes[ii].dom_node == host_node &&
                tree->options.intrinsic_sizes[ii].pseudo_kind == pseudo_kind) {
                has_intr_size = true;
                intr_w = tree->options.intrinsic_sizes[ii].width_px;
                intr_h = tree->options.intrinsic_sizes[ii].height_px;
                break;
            }
        }
    }
    GravityComputedStyle eff_st = *pstyle;
    if (has_intr_size && eff_st.display == GRAVITY_DISPLAY_INLINE) {
        eff_st.display = GRAVITY_DISPLAY_INLINE_BLOCK;
    }
    const GravityBoxKind pk = kind_for_display(eff_st.display);
    if (eff_st.display == GRAVITY_DISPLAY_CONTENTS) {
        /* CSS Display 3 §2.7: display: contents on ::before/::after generates no principal box,
         * emitting its text children directly into parent_box while retaining computed style. */
        if (content.data != nullptr && content.length > 0U) {
            const GravityComputedStyleExt* pseudo_ext =
                (pseudo_kind == static_cast<uint8_t>(GRAVITY_NODE_IMAGE_BEFORE))
                    ? gravity_css_before_style_ext_for_node(tree->styles, host_node)
                    : (pseudo_kind == static_cast<uint8_t>(GRAVITY_NODE_IMAGE_AFTER))
                          ? gravity_css_after_style_ext_for_node(tree->styles, host_node)
                          : nullptr;
            const GravityBoxId tbox = create_box(tree, GRAVITY_BOX_TEXT, GRAVITY_NODE_INVALID);
            tree->boxes[tbox].style = *pstyle;
            tree->boxes[tbox].style.display = GRAVITY_DISPLAY_INLINE;
            GravityCssTextTransform ptt = GRAVITY_TEXT_TRANSFORM_NONE;
            if (pseudo_ext != nullptr) {
                ptt = pseudo_ext->text_transform;
                tree->synthetic_exts[tbox] = *pseudo_ext;
            } else if (const GravityComputedStyleExt* pex = box_ext(tree, parent_box)) {
                ptt = pex->text_transform;
                const GravityComputedStyleExt* base_ext =
                    gravity_css_style_ext_for_node(tree->styles, GRAVITY_NODE_INVALID);
                auto syn = std::make_unique<GravityComputedStyleExt>(
                    (base_ext != nullptr) ? *base_ext : GravityComputedStyleExt{});
                syn->writing_mode = pex->writing_mode;
                syn->text_orientation = pex->text_orientation;
                syn->letter_spacing_px = pex->letter_spacing_px;
                syn->word_spacing_px = pex->word_spacing_px;
                syn->font_italic = pex->font_italic;
                std::memcpy(syn->font_family, pex->font_family, sizeof(syn->font_family));
                syn->text_transform = pex->text_transform;
                syn->text_wrap = pex->text_wrap;
                syn->line_height_number = pex->line_height_number;
                tree->synthetic_exts[tbox] = *syn;
            }
            tree->boxes[tbox].text = apply_css_text_transform(
                std::string_view(content.data, content.length), ptt);
            append_box_child(tree, parent_box, tbox);
        }
        return;
    }
    if (pk == GRAVITY_BOX_NONE) return;
    const GravityBoxId pbox = create_box(tree, pk, GRAVITY_NODE_INVALID);
    tree->boxes[pbox].style = eff_st;
    tree->boxes[pbox].pseudo_kind = pseudo_kind;
    tree->boxes[pbox].pseudo_host_node = host_node;
    if (has_intr_size) {
        tree->boxes[pbox].has_intrinsic_hint = true;
        tree->boxes[pbox].has_intrinsic_ratio = (intr_w > 0.0F && intr_h > 0.0F);
        tree->boxes[pbox].intrinsic_hint_w = intr_w;
        tree->boxes[pbox].intrinsic_hint_h = intr_h;
    }
    append_box_child(tree, parent_box, pbox);
    const GravityComputedStyleExt* pseudo_ext =
        (pseudo_kind == static_cast<uint8_t>(GRAVITY_NODE_IMAGE_BEFORE))
            ? gravity_css_before_style_ext_for_node(tree->styles, host_node)
            : (pseudo_kind == static_cast<uint8_t>(GRAVITY_NODE_IMAGE_AFTER))
                  ? gravity_css_after_style_ext_for_node(tree->styles, host_node)
                  : nullptr;
    if (pseudo_ext != nullptr) {
        tree->synthetic_exts[pbox] = *pseudo_ext;
    } else if (const GravityComputedStyleExt* pex = box_ext(tree, parent_box)) {
        const GravityComputedStyleExt* base_ext =
            gravity_css_style_ext_for_node(tree->styles, GRAVITY_NODE_INVALID);
        auto [sit, sins] = tree->synthetic_exts.try_emplace(pbox);
        (void)sins;
        GravityComputedStyleExt& syn = sit->second;
        if (base_ext != nullptr) syn = *base_ext;
        syn.writing_mode = pex->writing_mode;
        syn.text_orientation = pex->text_orientation;
        syn.letter_spacing_px = pex->letter_spacing_px;
        syn.word_spacing_px = pex->word_spacing_px;
        syn.font_italic = pex->font_italic;
        std::memcpy(syn.font_family, pex->font_family, sizeof(syn.font_family));
        syn.unicode_bidi_override = pex->unicode_bidi_override;
        syn.text_indent = pex->text_indent;
        syn.text_transform = pex->text_transform;
        syn.caption_side_bottom = pex->caption_side_bottom;
        syn.empty_cells_hide = pex->empty_cells_hide;
        syn.text_wrap = pex->text_wrap;
        syn.line_height_number = pex->line_height_number;
    }
    if (content.data != nullptr && content.length > 0U) {
        const GravityBoxId tbox = create_box(tree, GRAVITY_BOX_TEXT, GRAVITY_NODE_INVALID);
        tree->boxes[tbox].style = *pstyle;
        /* CSS Position 3: generated text runs inside ::before/::after are static inline text,
         * never duplicating the pseudo-element's own relative offset or box edges. */
        tree->boxes[tbox].style.position = GRAVITY_POSITION_STATIC;
        tree->boxes[tbox].style.margin = GravityCssEdges{};
        tree->boxes[tbox].style.padding = GravityCssEdges{};
        tree->boxes[tbox].style.border_width = GravityCssEdges{};
        GravityCssTextTransform ptt = GRAVITY_TEXT_TRANSFORM_NONE;
        if (const auto pit = tree->synthetic_exts.find(pbox); pit != tree->synthetic_exts.end()) {
            const GravityComputedStyleExt* psrc = &pit->second;
            ptt = psrc->text_transform;
            tree->synthetic_exts[tbox] = *psrc;
        }
        tree->boxes[tbox].text = apply_css_text_transform(
            std::string_view(content.data, content.length), ptt);
        append_box_child(tree, pbox, tbox);
    }
}

constexpr uint8_t kUtf8ContMask = 0xC0U;
constexpr uint8_t kUtf8ContVal = 0x80U;
constexpr uint8_t kUtf8AsciiMax = 0x80U;
constexpr uint8_t kUtf8Mask3 = 0xE0U;
constexpr uint8_t kUtf8Lead2 = 0xC0U;
constexpr uint8_t kUtf8Mask4 = 0xF0U;
constexpr uint8_t kUtf8Lead3 = 0xE0U;
constexpr uint8_t kUtf8Mask5 = 0xF8U;
constexpr uint8_t kUtf8Lead4 = 0xF0U;
constexpr size_t kUtf8Len2 = 2U;
constexpr size_t kUtf8Len3 = 3U;
constexpr size_t kUtf8Len4 = 4U;

size_t utf8_char_len(std::string_view sv, size_t i) noexcept {
    if (i >= sv.size()) return 0U;
    const auto b = static_cast<uint8_t>(sv[i]);
    if (b < kUtf8AsciiMax) return 1U;
    if ((b & kUtf8Mask3) == kUtf8Lead2 && i + 1U < sv.size()) return kUtf8Len2;
    if ((b & kUtf8Mask4) == kUtf8Lead3 && i + 2U < sv.size()) return kUtf8Len3;
    if ((b & kUtf8Mask5) == kUtf8Lead4 && i + 3U < sv.size()) return kUtf8Len4;
    size_t len = 1U;
    while (i + len < sv.size() && (static_cast<uint8_t>(sv[i + len]) & kUtf8ContMask) == kUtf8ContVal) {
        ++len;
    }
    return len;
}

bool is_unicode_combining_mark_cp(uint32_t cp) noexcept {
    /* Unicode General Categories Mn / Mc / Me combining mark blocks (UAX #29 Extend subset). */
    static constexpr uint32_t kCombDiacMin = 0x0300U;
    static constexpr uint32_t kCombDiacMax = 0x036FU;
    static constexpr uint32_t kCombCyrMin = 0x0483U;
    static constexpr uint32_t kCombCyrMax = 0x0489U;
    static constexpr uint32_t kCombHebMin = 0x0591U;
    static constexpr uint32_t kCombHebMax = 0x05BDU;
    static constexpr uint32_t kCombArabMin = 0x064BU;
    static constexpr uint32_t kCombArabMax = 0x065FU;
    static constexpr uint32_t kCombExtMin = 0x1AB0U;
    static constexpr uint32_t kCombExtMax = 0x1AFFU;
    static constexpr uint32_t kCombSupMin = 0x1DC0U;
    static constexpr uint32_t kCombSupMax = 0x1DFFU;
    static constexpr uint32_t kCombSymMin = 0x20D0U;
    static constexpr uint32_t kCombSymMax = 0x20FFU;
    static constexpr uint32_t kVarSelMin = 0xFE00U;
    static constexpr uint32_t kVarSelMax = 0xFE0FU;
    static constexpr uint32_t kCombHalfMin = 0xFE20U;
    static constexpr uint32_t kCombHalfMax = 0xFE2FU;
    return (cp >= kCombDiacMin && cp <= kCombDiacMax) ||
           (cp >= kCombCyrMin && cp <= kCombCyrMax) ||
           (cp >= kCombHebMin && cp <= kCombHebMax) ||
           (cp >= kCombArabMin && cp <= kCombArabMax) ||
           (cp >= kCombExtMin && cp <= kCombExtMax) ||
           (cp >= kCombSupMin && cp <= kCombSupMax) ||
           (cp >= kCombSymMin && cp <= kCombSymMax) ||
           (cp >= kVarSelMin && cp <= kVarSelMax) ||
           (cp >= kCombHalfMin && cp <= kCombHalfMax);
}

/* CSS Pseudo-Elements 4 §2.2: Unicode Punctuation (P*) classification with Ps (Open) and Pd (Dash) distinguished. */
bool is_unicode_punct_open_or_dash_cp(uint32_t cp) noexcept {
    static constexpr uint32_t kHyphenMin = 0x2010U;
    static constexpr uint32_t kHyphenMax = 0x2015U;
    static constexpr uint32_t kLeftSubParen = 0x207DU;
    static constexpr uint32_t kLeftSub2Paren = 0x208DU;
    static constexpr uint32_t kLeftAngle = 0x2329U;
    static constexpr uint32_t kCjkOpenMin = 0x3008U;
    static constexpr uint32_t kCjkOpenMax = 0x301DU;
    static constexpr uint32_t kFullwidthOpenParen = 0xFF08U;
    static constexpr uint32_t kFullwidthOpenBrack = 0xFF3BU;
    static constexpr uint32_t kFullwidthOpenBrace = 0xFF5BU;
    static constexpr uint32_t kFullwidthHyphen = 0xFF0DU;
    if (cp == '(' || cp == '[' || cp == '{' || cp == '-') return true;
    if (cp >= kHyphenMin && cp <= kHyphenMax) return true;
    if (cp == kLeftSubParen || cp == kLeftSub2Paren || cp == kLeftAngle) return true;
    if (cp == kFullwidthOpenParen || cp == kFullwidthOpenBrack ||
        cp == kFullwidthOpenBrace || cp == kFullwidthHyphen) {
        return true;
    }
    if (cp >= kCjkOpenMin && cp <= kCjkOpenMax) {
        /* Odd/even CJK opening brackets: U+3008,300A,300C,300E,3010,3014,3016,3018,301A,301D */
        static constexpr uint32_t kCjkOpenBrackets[] = {
            0x3008U, 0x300AU, 0x300CU, 0x300EU, 0x3010U,
            0x3014U, 0x3016U, 0x3018U, 0x301AU, 0x301DU};
        for (const uint32_t b : kCjkOpenBrackets) {
            if (cp == b) return true;
        }
        return false;
    }
    return false;
}

bool is_unicode_punct_general_cp(uint32_t cp) noexcept {
    if (is_unicode_punct_open_or_dash_cp(cp)) return true;
    /* ASCII P* punctuation: ! " # % & ' ) * , . / : ; ? @ \ ] _ } */
    if (cp == '!' || cp == '"' || cp == '#' || cp == '%' || cp == '&' || cp == '\'' ||
        cp == ')' || cp == '*' || cp == ',' || cp == '.' || cp == '/' || cp == ':' ||
        cp == ';' || cp == '?' || cp == '@' || cp == '\\' || cp == ']' || cp == '_' ||
        cp == '}') {
        return true;
    }
    /* Latin-1 punctuation: ¡ § « ¶ · » ¿ */
    static constexpr uint32_t kLatin1PunctChars[] = {
        0x00A1U, 0x00A7U, 0x00ABU, 0x00B6U, 0x00B7U, 0x00BBU, 0x00BFU};
    for (const uint32_t lp : kLatin1PunctChars) {
        if (cp == lp) return true;
    }
    /* Myanmar punctuation (e.g. U+104A..U+104F, including U+104E) */
    static constexpr uint32_t kMyanmarPunctMin = 0x104AU;
    static constexpr uint32_t kMyanmarPunctMax = 0x104FU;
    /* General Punctuation quotes/daggers/bullets/ellipsis/primes/guillemets (U+2016..U+205E) */
    static constexpr uint32_t kGenPunctMin = 0x2016U;
    static constexpr uint32_t kGenPunctMax = 0x205EU;
    /* CJK Symbols & Punctuation (U+3001..U+3003, U+3009..U+301F, U+3030) */
    static constexpr uint32_t kCjkPunctMin = 0x3001U;
    static constexpr uint32_t kCjkPunctMax = 0x301FU;
    /* Aegean word separators (U+10100..U+10102) */
    static constexpr uint32_t kAegeanPunctMin = 0x10100U;
    static constexpr uint32_t kAegeanPunctMax = 0x10102U;
    /* Fullwidth ASCII punctuation */
    static constexpr uint32_t kFullwidthPunctMin = 0xFF01U;
    static constexpr uint32_t kFullwidthPunctMax = 0xFF0FU;
    static constexpr uint32_t kFullwidthColonMin = 0xFF1AU;
    static constexpr uint32_t kFullwidthColonMax = 0xFF1FU;
    /* Excluded non-punctuation code points inside contiguous Unicode blocks */
    static constexpr uint32_t kUnicodeLineSep = 0x2028U;
    static constexpr uint32_t kUnicodeParaSep = 0x2029U;
    static constexpr uint32_t kBidiEmbedMin = 0x202AU;
    static constexpr uint32_t kBidiEmbedMax = 0x202EU;
    static constexpr uint32_t kNarrowNbsp = 0x202FU;
    static constexpr uint32_t kCjkIdeogSymMin = 0x3004U;
    static constexpr uint32_t kCjkIdeogSymMax = 0x3007U;
    static constexpr uint32_t kFullwidthDollar = 0xFF04U;
    static constexpr uint32_t kFullwidthPlus = 0xFF0BU;
    static constexpr uint32_t kFullwidthLt = 0xFF1CU;
    static constexpr uint32_t kFullwidthEq = 0xFF1DU;
    static constexpr uint32_t kFullwidthGt = 0xFF1EU;
    if ((cp >= kMyanmarPunctMin && cp <= kMyanmarPunctMax) ||
        (cp >= kGenPunctMin && cp <= kGenPunctMax && cp != kUnicodeLineSep &&
         cp != kUnicodeParaSep && cp != kNarrowNbsp &&
         !(cp >= kBidiEmbedMin && cp <= kBidiEmbedMax)) ||
        (cp >= kCjkPunctMin && cp <= kCjkPunctMax &&
         !(cp >= kCjkIdeogSymMin && cp <= kCjkIdeogSymMax)) ||
        (cp >= kAegeanPunctMin && cp <= kAegeanPunctMax) ||
        (cp >= kFullwidthPunctMin && cp <= kFullwidthPunctMax &&
         cp != kFullwidthDollar && cp != kFullwidthPlus) ||
        (cp >= kFullwidthColonMin && cp <= kFullwidthColonMax &&
         cp != kFullwidthLt && cp != kFullwidthEq && cp != kFullwidthGt)) {
        return true;
    }
    return false;
}

bool is_flet_trailing_punct_cp(uint32_t cp) noexcept {
    return is_unicode_punct_general_cp(cp) && !is_unicode_punct_open_or_dash_cp(cp);
}

bool is_flet_leading_space_cp(uint32_t cp) noexcept {
    static constexpr uint32_t kNbsp = 0x00A0U;
    return cp == kNbsp || is_other_space_separator_cp(cp);
}

bool is_flet_trailing_non_word_space_cp(uint32_t cp) noexcept {
    /* CSS Pseudo-Elements 4 §2.2 & CSS Text 3 §4.1: non-word-separator typographic spaces
     * (excluding ASCII space U+0020 and NBSP U+00A0 word separators) bridge to trailing punctuation. */
    return is_other_space_separator_cp(cp);
}

uint32_t decode_utf8_cp_at(std::string_view sv, size_t pos, size_t& out_len) noexcept {
    out_len = utf8_char_len(sv, pos);
    if (out_len == 0U || pos >= sv.size()) return 0U;
    const uint8_t b0 = static_cast<uint8_t>(sv[pos]);
    if (out_len == 1U) return b0;
    if (out_len == kUtf8Len2 && pos + 1U < sv.size()) {
        return ((b0 & 0x1FU) << 6U) | (static_cast<uint8_t>(sv[pos + 1U]) & 0x3FU);
    }
    if (out_len == kUtf8Len3 && pos + 2U < sv.size()) {
        return ((b0 & 0x0FU) << 12U) |
               ((static_cast<uint8_t>(sv[pos + 1U]) & 0x3FU) << 6U) |
               (static_cast<uint8_t>(sv[pos + 2U]) & 0x3FU);
    }
    if (out_len == kUtf8Len4 && pos + 3U < sv.size()) {
        return ((b0 & 0x07U) << 18U) |
               ((static_cast<uint8_t>(sv[pos + 1U]) & 0x3FU) << 12U) |
               ((static_cast<uint8_t>(sv[pos + 2U]) & 0x3FU) << 6U) |
               (static_cast<uint8_t>(sv[pos + 3U]) & 0x3FU);
    }
    return 0U;
}

bool is_regional_indicator_cp(uint32_t cp) noexcept {
    return cp >= GRAVITY_UNICODE_REGIONAL_IND_MIN && cp <= GRAVITY_UNICODE_REGIONAL_IND_MAX;
}

size_t advance_combining_marks(std::string_view sv, size_t pos) noexcept {
    while (pos < sv.size()) {
        size_t clen = 0U;
        const uint32_t ccp = decode_utf8_cp_at(sv, pos, clen);
        if (clen == 0U || !is_unicode_combining_mark_cp(ccp)) break;
        pos += clen;
    }
    return pos;
}

bool is_dutch_lang_for_node(const GravityDocument* doc, GravityNodeId node) noexcept {
    if (doc == nullptr) return false;
    for (GravityNodeId cur = node; cur != GRAVITY_NODE_INVALID;
         cur = gravity_dom_node_parent(doc, cur)) {
        if (gravity_dom_node_kind(doc, cur) != GRAVITY_NODE_ELEMENT) continue;
        std::string_view lv;
        if (get_dom_attr_ci(doc, cur, "lang", lv) && !lv.empty()) {
            const std::string low = ascii_lower_str(lv);
            return low == "nl" || low.rfind("nl-", 0U) == 0U;
        }
    }
    return false;
}

size_t advance_first_letter_cluster(std::string_view sv, size_t pos, bool dutch_lang) noexcept {
    size_t len1 = 0U;
    const uint32_t cp1 = decode_utf8_cp_at(sv, pos, len1);
    if (len1 == 0U) return pos;
    size_t next = advance_combining_marks(sv, pos + len1);
    /* UAX #29 GB12/GB13: keep a pair of Regional Indicator symbols as one flag symbol */
    if (is_regional_indicator_cp(cp1) && next < sv.size()) {
        size_t len2 = 0U;
        const uint32_t cp2 = decode_utf8_cp_at(sv, next, len2);
        if (is_regional_indicator_cp(cp2) && len2 > 0U) {
            next = advance_combining_marks(sv, next + len2);
        }
    } else if (dutch_lang && (cp1 == 'I' || cp1 == 'i') && next < sv.size()) {
        /* CSS Pseudo-Elements 4 §2.2: Dutch "IJ" / "ij" (same case) forms one typographic letter unit. */
        size_t len2 = 0U;
        const uint32_t cp2 = decode_utf8_cp_at(sv, next, len2);
        if ((cp1 == 'I' && cp2 == 'J') || (cp1 == 'i' && cp2 == 'j')) {
            next = advance_combining_marks(sv, next + len2);
        }
    }
    return next;
}

void apply_first_letter_pseudo(GravityLayoutTree* tree,
                               const GravityStyleTree* styles,
                               GravityNodeId owner_dom_node,
                               GravityBoxId container_box,
                               const GravityComputedStyle* flet_style) {
    if (tree == nullptr || container_box == GRAVITY_BOX_INVALID || flet_style == nullptr ||
        flet_style->display == GRAVITY_DISPLAY_NONE) {
        return;
    }
    const GravityComputedStyleExt* flet_ext =
        (styles != nullptr && owner_dom_node != GRAVITY_NODE_INVALID)
            ? gravity_css_first_letter_ext_for_node(styles, owner_dom_node)
            : nullptr;
    std::vector<GravityBoxId> stk;
    std::vector<GravityBoxId> rev;
    for (GravityBoxId ch = tree->boxes[container_box].first_child; ch != GRAVITY_BOX_INVALID;
         ch = tree->boxes[ch].next_sibling) {
        rev.push_back(ch);
    }
    for (size_t i = rev.size(); i > 0U; --i) stk.push_back(rev[i - 1U]);

    while (!stk.empty()) {
        const GravityBoxId cur = stk.back();
        stk.pop_back();
        const BoxRecord& cb = tree->boxes[cur];
        if (is_out_of_flow(cb) || cb.style.float_mode != GRAVITY_FLOAT_NONE) continue;
        /* CSS Pseudo-Elements 4 §2.2: ::marker pseudo-elements are excluded from ::first-letter. */
        if (cb.pseudo_kind == kSyntheticInsideMarkerPseudoKind ||
            cb.pseudo_kind == kSyntheticOutsideMarkerPseudoKind) {
            continue;
        }
        if (cb.kind == GRAVITY_BOX_FLEX || cb.kind == GRAVITY_BOX_GRID ||
            cb.kind == GRAVITY_BOX_TABLE || cb.kind == GRAVITY_BOX_INLINE_BLOCK) {
            return;
        }
        if (cb.kind == GRAVITY_BOX_TEXT) {
            const bool preserve_nl =
                (cb.style.white_space == GRAVITY_WHITE_SPACE_PRE ||
                 cb.style.white_space == GRAVITY_WHITE_SPACE_PRE_WRAP ||
                 cb.style.white_space == GRAVITY_WHITE_SPACE_PRE_LINE);
            size_t pos = 0U;
            while (pos < cb.text.size() && is_ascii_space(cb.text[pos])) {
                if (preserve_nl && cb.text[pos] == '\n') {
                    /* CSS Pseudo-Elements 4 §2.2: a preserved forced line break before any
                     * typographic letter leaves the first formatted line empty of letters. */
                    return;
                }
                ++pos;
            }
            if (pos >= cb.text.size()) continue;

            GravityNodeId lang_dom = owner_dom_node;
            for (GravityBoxId lb = cb.parent; lb != GRAVITY_BOX_INVALID; lb = tree->boxes[lb].parent) {
                if (tree->boxes[lb].dom_node != GRAVITY_NODE_INVALID) {
                    lang_dom = tree->boxes[lb].dom_node;
                    break;
                }
            }
            const bool dutch_lang = is_dutch_lang_for_node(tree->document, lang_dom);

            size_t end_pos = pos;
            bool saw_lead_punct = false;
            while (end_pos < cb.text.size()) {
                size_t plen = 0U;
                const uint32_t pcp = decode_utf8_cp_at(cb.text, end_pos, plen);
                if (plen == 0U) break;
                if (is_unicode_punct_general_cp(pcp)) {
                    saw_lead_punct = true;
                    end_pos = advance_combining_marks(cb.text, end_pos + plen);
                    continue;
                }
                if (saw_lead_punct && is_flet_leading_space_cp(pcp)) {
                    size_t probe = end_pos + plen;
                    while (probe < cb.text.size()) {
                        size_t slen = 0U;
                        const uint32_t scp = decode_utf8_cp_at(cb.text, probe, slen);
                        if (slen == 0U || !is_flet_leading_space_cp(scp)) break;
                        probe += slen;
                    }
                    if (probe < cb.text.size()) {
                        end_pos = probe;
                        continue;
                    }
                }
                break;
            }
            if (end_pos < cb.text.size()) {
                end_pos = advance_first_letter_cluster(cb.text, end_pos, dutch_lang);
                /* Trailing P* punctuation excluding Ps (Open) and Pd (Dash), with bridging
                 * non-word-separator typographic spaces only when followed by eligible punctuation. */
                while (end_pos < cb.text.size()) {
                    size_t tlen = 0U;
                    const uint32_t tcp = decode_utf8_cp_at(cb.text, end_pos, tlen);
                    if (tlen == 0U) break;
                    if (is_flet_trailing_punct_cp(tcp)) {
                        end_pos = advance_combining_marks(cb.text, end_pos + tlen);
                        continue;
                    }
                    if (is_flet_trailing_non_word_space_cp(tcp)) {
                        size_t probe = end_pos + tlen;
                        while (probe < cb.text.size()) {
                            size_t slen = 0U;
                            const uint32_t scp = decode_utf8_cp_at(cb.text, probe, slen);
                            if (slen == 0U || !is_flet_trailing_non_word_space_cp(scp)) break;
                            probe += slen;
                        }
                        if (probe < cb.text.size()) {
                            size_t nlen = 0U;
                            const uint32_t ncp = decode_utf8_cp_at(cb.text, probe, nlen);
                            if (nlen > 0U && is_flet_trailing_punct_cp(ncp)) {
                                end_pos = advance_combining_marks(cb.text, probe + nlen);
                                continue;
                            }
                        }
                    }
                    break;
                }
            } else {
                end_pos = advance_first_letter_cluster(cb.text, pos, dutch_lang);
            }
            if (end_pos <= pos) return;

            const GravityBoxId parent = cb.parent;
            if (parent == GRAVITY_BOX_INVALID) return;
            const std::string flet_str = cb.text.substr(pos, end_pos - pos);
            const std::string ws_prefix =
                (pos > 0U && (cb.style.white_space == GRAVITY_WHITE_SPACE_PRE ||
                              cb.style.white_space == GRAVITY_WHITE_SPACE_PRE_WRAP))
                    ? cb.text.substr(0U, pos)
                    : std::string{};
            const GravityComputedStyle orig_cb_style = cb.style;
            tree->boxes[cur].text = cb.text.substr(end_pos);
            const bool cur_empty = tree->boxes[cur].text.empty();

            if (!ws_prefix.empty()) {
                const GravityBoxId ws_box = create_synthetic_box(tree, GRAVITY_BOX_TEXT, orig_cb_style);
                tree->boxes[ws_box].text = ws_prefix;
                insert_box_before(tree, parent, cur, ws_box);
            }

            /* CSS Pseudo-Elements 4 §2.2: ::first-letter inherits unspecified typography from
             * its enclosing inline element (orig_cb_style), while applying properties explicitly
             * changed on ::first-letter relative to the owning block container. */
            const GravityComputedStyle owner_st = tree->boxes[container_box].style;
            GravityComputedStyle eff_flet = orig_cb_style;
            auto color_diff = [](GravityCssColor a, GravityCssColor b) noexcept {
                return a.r != b.r || a.g != b.g || a.b != b.b || a.a != b.a;
            };
            static constexpr float kFletEps = 1e-3F;
            if (color_diff(flet_style->color, owner_st.color)) eff_flet.color = flet_style->color;
            if (std::fabs(flet_style->font_size_px - owner_st.font_size_px) > kFletEps) {
                eff_flet.font_size_px = flet_style->font_size_px;
            }
            if (std::fabs(flet_style->line_height_px - owner_st.line_height_px) > kFletEps) {
                eff_flet.line_height_px = flet_style->line_height_px;
            }
            if (flet_style->font_weight != owner_st.font_weight) {
                eff_flet.font_weight = flet_style->font_weight;
            }
            eff_flet.background_color = flet_style->background_color;
            eff_flet.opacity = flet_style->opacity;
            eff_flet.float_mode = flet_style->float_mode;
            eff_flet.margin = flet_style->margin;
            eff_flet.padding = flet_style->padding;
            eff_flet.border_width = flet_style->border_width;
            eff_flet.border_radius = flet_style->border_radius;
            eff_flet.border_top_color = flet_style->border_top_color;
            eff_flet.border_right_color = flet_style->border_right_color;
            eff_flet.border_bottom_color = flet_style->border_bottom_color;
            eff_flet.border_left_color = flet_style->border_left_color;
            static constexpr size_t kBorderEdgeCount = 4U;
            for (size_t e = 0U; e < kBorderEdgeCount; ++e) eff_flet.border_style[e] = flet_style->border_style[e];
            eff_flet.display = flet_style->display;

            const GravityBoxKind fl_kind =
                (eff_flet.float_mode != GRAVITY_FLOAT_NONE) ? GRAVITY_BOX_INLINE_BLOCK : GRAVITY_BOX_INLINE;
            const GravityBoxId flet_box = create_synthetic_box(tree, fl_kind, eff_flet);
            const GravityBoxId flet_text = create_synthetic_box(tree, GRAVITY_BOX_TEXT, eff_flet);
            if (flet_ext != nullptr) {
                tree->synthetic_exts[flet_box] = *flet_ext;
                tree->synthetic_exts[flet_text] = *flet_ext;
            }
            tree->boxes[flet_text].text = flet_str;
            append_box_child(tree, flet_box, flet_text);
            insert_box_before(tree, parent, cur, flet_box);
            if (cur_empty) {
                remove_box_from_parent(tree, parent, cur);
            }
            return;
        }
        if (cb.kind == GRAVITY_BOX_INLINE || cb.kind == GRAVITY_BOX_BLOCK ||
            cb.kind == GRAVITY_BOX_ANONYMOUS_BLOCK) {
            rev.clear();
            for (GravityBoxId ch = cb.first_child; ch != GRAVITY_BOX_INVALID;
                 ch = tree->boxes[ch].next_sibling) {
                rev.push_back(ch);
            }
            for (size_t i = rev.size(); i > 0U; --i) stk.push_back(rev[i - 1U]);
        }
    }
}

struct ListCounterScope {
    int32_t value = 0;
    int32_t step = 1;
};

struct DomBuildState {
    int quote_depth = 0;
    std::vector<ListCounterScope> list_scopes;
    std::unordered_map<uint64_t, std::string> scoped_pseudo_text;
};

uint64_t make_scoped_pseudo_key(GravityNodeId node, uint8_t pseudo_kind) noexcept {
    return (static_cast<uint64_t>(node) << kScopedPseudoKeyShift) | static_cast<uint64_t>(pseudo_kind);
}

std::string format_list_counter_value(int32_t val, std::string_view style_kw) {
    if (style_kw == "none") return {};
    if (style_kw == "decimal-leading-zero") {
        static constexpr int32_t kDlzSingleDigitLimit = 10;
        if (val >= 0 && val < kDlzSingleDigitLimit) return "0" + std::to_string(val);
        if (val > -kDlzSingleDigitLimit && val < 0) return "-0" + std::to_string(-val);
        return std::to_string(val);
    }
    if (style_kw == "lower-alpha" || style_kw == "lower-latin" ||
        style_kw == "upper-alpha" || style_kw == "upper-latin") {
        if (val <= 0) return std::to_string(val);
        const bool upper = (style_kw[0] == 'u');
        uint32_t num = static_cast<uint32_t>(val);
        std::string res;
        static constexpr uint32_t kAlphaBase = 26U;
        while (num > 0U) {
            --num;
            res.push_back(static_cast<char>((upper ? 'A' : 'a') + (num % kAlphaBase)));
            num /= kAlphaBase;
        }
        std::reverse(res.begin(), res.end());
        return res;
    }
    if (style_kw == "lower-roman" || style_kw == "upper-roman") {
        static constexpr int32_t kMaxRoman = 3999;
        if (val <= 0 || val > kMaxRoman) return std::to_string(val);
        const bool upper = (style_kw[0] == 'u');
        uint32_t num = static_cast<uint32_t>(val);
        static constexpr size_t kRomanTableLen = 13U;
        static constexpr uint32_t kVals[kRomanTableLen] = {
            1000U, 900U, 500U, 400U, 100U, 90U, 50U, 40U, 10U, 9U, 5U, 4U, 1U};
        static constexpr const char* kUp[kRomanTableLen] = {
            "M", "CM", "D", "CD", "C", "XC", "L", "XL", "X", "IX", "V", "IV", "I"};
        static constexpr const char* kLo[kRomanTableLen] = {
            "m", "cm", "d", "cd", "c", "xc", "l", "xl", "x", "ix", "v", "iv", "i"};
        std::string res;
        for (size_t ri = 0U; ri < kRomanTableLen; ++ri) {
            while (num >= kVals[ri]) {
                res.append(upper ? kUp[ri] : kLo[ri]);
                num -= kVals[ri];
            }
        }
        return res;
    }
    return std::to_string(val);
}

bool parse_signed_int_attr(std::string_view sv, int32_t& out) noexcept {
    while (!sv.empty() && is_ascii_space(sv.front())) sv.remove_prefix(1U);
    if (sv.empty()) return false;
    bool neg = false;
    if (sv.front() == '-') {
        neg = true;
        sv.remove_prefix(1U);
    } else if (sv.front() == '+') {
        sv.remove_prefix(1U);
    }
    if (sv.empty() || sv.front() < '0' || sv.front() > '9') return false;
    int64_t acc = 0;
    static constexpr int64_t kMaxListOrdinal = 1000000000LL;
    static constexpr int64_t kDecimalRadix = 10LL;
    for (const char c : sv) {
        if (c < '0' || c > '9') break;
        acc = acc * kDecimalRadix + static_cast<int64_t>(c - '0');
        if (acc > kMaxListOrdinal) {
            acc = kMaxListOrdinal;
            break;
        }
    }
    out = static_cast<int32_t>(neg ? -acc : acc);
    return true;
}

void append_marker_box_for_list_item(GravityLayoutTree* tree,
                                     const GravityStyleTree* styles,
                                     GravityNodeId dom_node,
                                     GravityBoxId li_box,
                                     bool is_inline_li,
                                     const GravityComputedStyle& li_style,
                                     const std::vector<ListCounterScope>& list_scopes) {
    if (tree == nullptr || styles == nullptr || li_box == GRAVITY_BOX_INVALID) return;
    const GravityComputedStyleExt* li_ext = gravity_css_style_ext_for_node(styles, dom_node);
    const GravityComputedStyle* mk_st_ptr =
        gravity_css_marker_style_for_node(styles, dom_node, nullptr);
    const GravityComputedStyleExt* mk_ext_ptr = gravity_css_marker_ext_for_node(styles, dom_node);

    uint8_t content_mode = kMarkerContentNormal;
    const char* raw_mk_text = nullptr;
    size_t raw_mk_text_len = 0U;
    const char* li_spec = nullptr;
    size_t li_spec_len = 0U;
    bool explicit_ws = false;
    bool explicit_ub = false;
    bool has_url = false;
    const bool has_marker_rule = gravity_css_marker_meta_for_node(
        styles, dom_node, &content_mode, &raw_mk_text, &raw_mk_text_len,
        &li_spec, &li_spec_len, &explicit_ws, &explicit_ub, &has_url);
    (void)explicit_ub;
    (void)has_url;

    size_t lst_str_len = 0U;
    const char* lst_str = gravity_css_list_style_type_string_for_node(styles, dom_node, &lst_str_len);
    const bool is_inside = (li_ext != nullptr && li_ext->list_style_inside);
    const GravityCssListStyleType lst = (li_ext != nullptr) ? li_ext->list_style_type : GRAVITY_LIST_DISC;
    const bool is_symbol_type =
        (lst_str == nullptr &&
         (lst == GRAVITY_LIST_DISC || lst == GRAVITY_LIST_CIRCLE || lst == GRAVITY_LIST_SQUARE));

    auto suppress_hardcoded_marker = [&]() {
        if (li_ext != nullptr) {
            tree->synthetic_exts[li_box] = *li_ext;
            tree->synthetic_exts[li_box].list_style_type = GRAVITY_LIST_NONE;
        }
    };

    /* CSS Lists 3 §3.1: content: none or normal with list-style-type: none suppresses marker box. */
    if (content_mode == kMarkerContentNone) {
        suppress_hardcoded_marker();
        return;
    }
    if (content_mode == kMarkerContentNormal && lst == GRAVITY_LIST_NONE && lst_str == nullptr) {
        return;
    }
    /* Multicol list-items with unstyled outside symbol bullets delegate to display_list's
     * marker pass so column projection clips do not cut off outside bullets. */
    if (content_mode == kMarkerContentNormal && !is_inside && is_symbol_type && !has_marker_rule &&
        li_ext != nullptr &&
        (li_ext->column_count > 1U ||
         (li_ext->column_width.unit == GRAVITY_LEN_PX && li_ext->column_width.value > 0.0F))) {
        return;
    }
    (void)is_inline_li;

    suppress_hardcoded_marker();

    const int32_t ordinal = list_scopes.empty() ? 1 : list_scopes.back().value;
    std::string marker_str;
    if (content_mode == kMarkerContentExplicit) {
        if (raw_mk_text != nullptr && raw_mk_text_len > 0U) {
            marker_str.assign(raw_mk_text, raw_mk_text_len);
        }
        if (li_spec != nullptr && li_spec_len > 0U) {
            const std::string_view spec_sv(li_spec, li_spec_len);
            const size_t p1 = spec_sv.find('|');
            const size_t p2 = (p1 != std::string_view::npos) ? spec_sv.find('|', p1 + 1U) : std::string_view::npos;
            const size_t p3 = (p2 != std::string_view::npos) ? spec_sv.find('|', p2 + 1U) : std::string_view::npos;
            if (p1 != std::string_view::npos && p2 != std::string_view::npos && p3 != std::string_view::npos) {
                const bool is_counters = (spec_sv[0] == 'S');
                int32_t pref_i = 0;
                (void)parse_signed_int_attr(spec_sv.substr(p1 + 1U, p2 - p1 - 1U), pref_i);
                const size_t pref_pos = (pref_i > 0) ? static_cast<size_t>(pref_i) : 0U;
                const std::string_view style_kw = spec_sv.substr(p2 + 1U, p3 - p2 - 1U);
                std::string_view sep_sv = spec_sv.substr(p3 + 1U);
                bool pad_trailing_dlz = false;
                static constexpr std::string_view kDlzSuffixTag = "|dlz";
                if (sep_sv.size() >= kDlzSuffixTag.size() &&
                    sep_sv.substr(sep_sv.size() - kDlzSuffixTag.size()) == kDlzSuffixTag) {
                    pad_trailing_dlz = true;
                    sep_sv = sep_sv.substr(0U, sep_sv.size() - kDlzSuffixTag.size());
                }
                std::string formatted;
                if (is_counters && !list_scopes.empty()) {
                    for (size_t si = 0U; si < list_scopes.size(); ++si) {
                        if (si > 0U) formatted.append(sep_sv);
                        formatted.append(format_list_counter_value(list_scopes[si].value, style_kw));
                    }
                } else {
                    formatted = format_list_counter_value(ordinal, style_kw);
                }
                if (pref_pos < marker_str.size() && marker_str[pref_pos] == '0') {
                    marker_str.replace(pref_pos, 1U, formatted);
                    if (pad_trailing_dlz) {
                        const size_t tail_pos = pref_pos + formatted.size();
                        if (tail_pos + 1U == marker_str.size() &&
                            marker_str[tail_pos] >= '0' && marker_str[tail_pos] <= '9') {
                            marker_str.insert(tail_pos, 1U, '0');
                        }
                    }
                }
            }
        }
    } else if (lst_str != nullptr) {
        marker_str.assign(lst_str, lst_str_len);
    } else if (is_symbol_type) {
        if (lst == GRAVITY_LIST_CIRCLE) marker_str = "\xE2\x97\xA6 ";
        else if (lst == GRAVITY_LIST_SQUARE) marker_str = "\xE2\x96\xAA ";
        else marker_str = "\xE2\x80\xA2 ";
    } else {
        std::string_view kw = "decimal";
        if (lst == GRAVITY_LIST_LOWER_ALPHA) kw = "lower-alpha";
        else if (lst == GRAVITY_LIST_UPPER_ALPHA) kw = "upper-alpha";
        else if (lst == GRAVITY_LIST_LOWER_ROMAN) kw = "lower-roman";
        else if (lst == GRAVITY_LIST_UPPER_ROMAN) kw = "upper-roman";
        marker_str = format_list_counter_value(ordinal, kw);
        marker_str.append(". ");
    }

    GravityComputedStyle mk_style{};
    if (has_marker_rule && mk_st_ptr != nullptr) {
        mk_style = *mk_st_ptr;
    } else {
        mk_style = li_style;
        mk_style.background_color = GravityCssColor{0U, 0U, 0U, 0U};
        mk_style.opacity = 1.0F;
        mk_style.margin = GravityCssEdges{};
        mk_style.padding = GravityCssEdges{};
        mk_style.border_width = GravityCssEdges{};
        static constexpr size_t kBorderEdgeCount = 4U;
        for (size_t e = 0U; e < kBorderEdgeCount; ++e) mk_style.border_style[e] = GRAVITY_BORDER_NONE;
        mk_style.width = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
        mk_style.height = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
        mk_style.min_width = GravityCssLength{GRAVITY_LEN_PX, 0.0F, 0.0F};
        mk_style.min_height = GravityCssLength{GRAVITY_LEN_PX, 0.0F, 0.0F};
        mk_style.max_width = GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F};
        mk_style.max_height = GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F};
        mk_style.overflow_x = GRAVITY_OVERFLOW_VISIBLE;
        mk_style.overflow_y = GRAVITY_OVERFLOW_VISIBLE;
        mk_style.transform = {};
    }
    mk_style.display = is_inside ? GRAVITY_DISPLAY_INLINE : GRAVITY_DISPLAY_BLOCK;
    mk_style.position = GRAVITY_POSITION_STATIC;
    mk_style.float_mode = GRAVITY_FLOAT_NONE;
    mk_style.clear_mode = GRAVITY_CLEAR_NONE;
    if (!is_inside && !explicit_ws && mk_style.white_space == GRAVITY_WHITE_SPACE_NORMAL) {
        /* CSS Lists 3 §3.1.2: outside markers preserve trailing space (e.g. "1. "). */
        mk_style.white_space = GRAVITY_WHITE_SPACE_PRE;
    }

    auto mk_ext_uptr = std::make_unique<GravityComputedStyleExt>();
    if (const GravityComputedStyleExt* fb_ext = gravity_css_fallback_style_ext(styles);
        fb_ext != nullptr) {
        *mk_ext_uptr = *fb_ext;
    }
    if (has_marker_rule && mk_ext_ptr != nullptr) {
        *mk_ext_uptr = *mk_ext_ptr;
    } else if (li_ext != nullptr) {
        std::memcpy(mk_ext_uptr->font_family, li_ext->font_family, sizeof(mk_ext_uptr->font_family));
        mk_ext_uptr->font_italic = li_ext->font_italic;
        mk_ext_uptr->loaded_font_ch_ratio = li_ext->loaded_font_ch_ratio;
        mk_ext_uptr->letter_spacing_px = li_ext->letter_spacing_px;
        mk_ext_uptr->word_spacing_px = li_ext->word_spacing_px;
        mk_ext_uptr->text_shadow = li_ext->text_shadow;
        mk_ext_uptr->word_break = li_ext->word_break;
        mk_ext_uptr->word_break_break_all = li_ext->word_break_break_all;
        mk_ext_uptr->overflow_wrap = li_ext->overflow_wrap;
        mk_ext_uptr->hyphens = li_ext->hyphens;
        mk_ext_uptr->writing_mode = li_ext->writing_mode;
        mk_ext_uptr->text_orientation = li_ext->text_orientation;
        mk_ext_uptr->text_decoration_line = li_ext->text_decoration_line;
        mk_ext_uptr->text_decoration_color = li_ext->text_decoration_color;
        mk_ext_uptr->unicode_bidi_override = li_ext->unicode_bidi_override;
        mk_ext_uptr->white_space_collapse = li_ext->white_space_collapse;
        mk_ext_uptr->text_wrap = li_ext->text_wrap;
        mk_ext_uptr->has_tab_size = li_ext->has_tab_size;
        mk_ext_uptr->tab_size_is_px = li_ext->tab_size_is_px;
        mk_ext_uptr->tab_size_value = li_ext->tab_size_value;
        mk_ext_uptr->text_transform = li_ext->text_transform;
    }
    mk_ext_uptr->list_style_type = GRAVITY_LIST_NONE;
    /* CSS Pseudo-Elements 4 §3.2: text-indent and text-align* neither apply nor inherit to ::marker. */
    mk_ext_uptr->text_indent = GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F};
    mk_ext_uptr->text_indent_hanging = false;
    mk_ext_uptr->text_indent_each_line = false;
    mk_ext_uptr->text_align_last = GRAVITY_TEXT_ALIGN_LAST_AUTO;
    mk_style.text_align = (mk_style.direction == GRAVITY_DIRECTION_RTL)
                              ? GRAVITY_TEXT_ALIGN_LEFT
                              : GRAVITY_TEXT_ALIGN_RIGHT;
    if (content_mode == kMarkerContentNormal && is_symbol_type && !is_inside) {
        /* Render styled/aligned outside disc/circle/square with exact geometric dimensions
         * matching display_list's vector bullet painter. */
        static constexpr float kBulletDiaRatio = 0.34F;
        static constexpr float kBulletGapRatio = 0.72F;
        static constexpr float kBulletCircleStrokeRatio = 0.075F;
        static constexpr float kBulletHalf = 0.5F;
        static constexpr float kBulletMinDiaPx = 3.0F;
        static constexpr float kBulletMinStrokePx = 1.0F;
        const float fs = (mk_style.font_size_px > 0.0F)
                             ? mk_style.font_size_px
                             : static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
        const float dia = std::max(kBulletMinDiaPx, std::round(fs * kBulletDiaRatio));
        const float gap = fs * kBulletGapRatio;
        const bool is_rtl_mk = (li_style.direction == GRAVITY_DIRECTION_RTL);
        mk_style.width = GravityCssLength{GRAVITY_LEN_PX, dia, 0.0F};
        mk_style.height = GravityCssLength{GRAVITY_LEN_PX, dia, 0.0F};
        mk_style.box_sizing = GRAVITY_BOX_SIZING_BORDER_BOX;
        if (is_rtl_mk) mk_style.margin.left = GravityCssLength{GRAVITY_LEN_PX, gap, 0.0F};
        else mk_style.margin.right = GravityCssLength{GRAVITY_LEN_PX, gap, 0.0F};
        if (lst == GRAVITY_LIST_CIRCLE) {
            const float sw = std::max(kBulletMinStrokePx, std::round(fs * kBulletCircleStrokeRatio));
            mk_style.background_color = GravityCssColor{0U, 0U, 0U, 0U};
            mk_style.border_width = GravityCssEdges{
                GravityCssLength{GRAVITY_LEN_PX, sw, 0.0F}, GravityCssLength{GRAVITY_LEN_PX, sw, 0.0F},
                GravityCssLength{GRAVITY_LEN_PX, sw, 0.0F}, GravityCssLength{GRAVITY_LEN_PX, sw, 0.0F}};
            static constexpr size_t kBulletBorderEdges = 4U;
            for (size_t e = 0U; e < kBulletBorderEdges; ++e) {
                mk_style.border_style[e] = GRAVITY_BORDER_SOLID;
            }
            mk_style.border_top_color = mk_style.color;
            mk_style.border_right_color = mk_style.color;
            mk_style.border_bottom_color = mk_style.color;
            mk_style.border_left_color = mk_style.color;
            const float rad = dia * kBulletHalf;
            mk_style.border_radius = GravityCssCornerRadii{rad, rad, rad, rad};
        } else {
            mk_style.background_color = mk_style.color;
            if (lst == GRAVITY_LIST_DISC) {
                const float rad = dia * kBulletHalf;
                mk_style.border_radius = GravityCssCornerRadii{rad, rad, rad, rad};
            }
        }
        const GravityBoxId mk_box = create_synthetic_box(tree, GRAVITY_BOX_BLOCK, mk_style);
        tree->boxes[mk_box].pseudo_kind = kSyntheticOutsideMarkerPseudoKind;
        tree->boxes[mk_box].pseudo_host_node = GRAVITY_NODE_INVALID;
        tree->synthetic_exts[mk_box] = *mk_ext_uptr;
        append_box_child(tree, li_box, mk_box);
        return;
    }
    if (content_mode == kMarkerContentNormal && is_symbol_type) {
        /* CSS Lists 3 §3.1.2: default symbol bullets (disc/circle/square) are atomic glyphs
         * unaffected by letter-spacing, word-spacing, or intraword line-breaking properties. */
        mk_ext_uptr->letter_spacing_px = 0.0F;
        mk_ext_uptr->word_spacing_px = 0.0F;
        mk_ext_uptr->word_break = GRAVITY_WORD_BREAK_NORMAL;
        mk_ext_uptr->word_break_break_all = false;
        mk_ext_uptr->overflow_wrap = GRAVITY_OVERFLOW_WRAP_NORMAL;
        mk_style.white_space = GRAVITY_WHITE_SPACE_NOWRAP;
    }
    if (!is_inside && mk_style.white_space == GRAVITY_WHITE_SPACE_PRE) {
        mk_ext_uptr->white_space_collapse = GRAVITY_WS_COLLAPSE_PRESERVE;
    }
    if (!marker_str.empty() && mk_ext_uptr->text_transform != GRAVITY_TEXT_TRANSFORM_NONE &&
        !(content_mode == kMarkerContentNormal && is_symbol_type)) {
        marker_str = apply_css_text_transform(marker_str, mk_ext_uptr->text_transform);
    }

    const GravityBoxKind mk_kind = is_inside ? GRAVITY_BOX_INLINE : GRAVITY_BOX_BLOCK;
    const GravityBoxId mk_box = create_synthetic_box(tree, mk_kind, mk_style);
    tree->boxes[mk_box].pseudo_kind =
        is_inside ? kSyntheticInsideMarkerPseudoKind : kSyntheticOutsideMarkerPseudoKind;
    tree->boxes[mk_box].pseudo_host_node = GRAVITY_NODE_INVALID;
    tree->synthetic_exts[mk_box] = *mk_ext_uptr;
    if (!marker_str.empty()) {
        GravityComputedStyle mt_style = mk_style;
        mt_style.display = GRAVITY_DISPLAY_INLINE;
        mt_style.background_color = GravityCssColor{0U, 0U, 0U, 0U};
        mt_style.margin = GravityCssEdges{};
        mt_style.padding = GravityCssEdges{};
        mt_style.border_width = GravityCssEdges{};
        const GravityBoxId mt_box = create_synthetic_box(tree, GRAVITY_BOX_TEXT, mt_style);
        tree->boxes[mt_box].pseudo_kind = kSyntheticInsideMarkerPseudoKind;
        tree->boxes[mt_box].pseudo_host_node = GRAVITY_NODE_INVALID;
        tree->boxes[mt_box].text = std::move(marker_str);
        tree->synthetic_exts[mt_box] = *mk_ext_uptr;
        append_box_child(tree, mk_box, mt_box);
    }
    append_box_child(tree, li_box, mk_box);
}

void maybe_append_quote_pseudo_box(GravityLayoutTree* tree,
                                   const GravityDocument* doc,
                                   const GravityStyleTree* styles,
                                   GravityNodeId dom_node,
                                   GravityBoxId target_parent,
                                   uint8_t pseudo_kind,
                                   const GravityComputedStyle& host_style,
                                   int& quote_depth) {
    if (tree == nullptr || doc == nullptr || styles == nullptr ||
        target_parent == GRAVITY_BOX_INVALID) {
        return;
    }
    static constexpr size_t kQuoteContentBufCap = 256U;
    static constexpr size_t kQuoteBorderEdges = 4U;
    char qbuf[kQuoteContentBufCap];
    size_t qlen = 0U;
    int delta = 0;
    if (!gravity_css_eval_pseudo_quote_content(styles, doc, dom_node, pseudo_kind, quote_depth,
                                               &delta, qbuf, sizeof(qbuf), &qlen)) {
        return;
    }
    quote_depth = std::max(0, quote_depth + delta);
    if (qlen == 0U) return;
    GravityComputedStyle qst = host_style;
    qst.display = GRAVITY_DISPLAY_INLINE;
    qst.position = GRAVITY_POSITION_STATIC;
    qst.float_mode = GRAVITY_FLOAT_NONE;
    qst.background_color = GravityCssColor{0U, 0U, 0U, 0U};
    qst.margin = GravityCssEdges{};
    qst.padding = GravityCssEdges{};
    qst.border_width = GravityCssEdges{};
    for (size_t e = 0U; e < kQuoteBorderEdges; ++e) qst.border_style[e] = GRAVITY_BORDER_NONE;
    qst.width = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
    qst.height = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
    const GravityStrSpan qspan{qbuf, std::min(qlen, sizeof(qbuf))};
    append_pseudo_box(tree, target_parent, dom_node, pseudo_kind, &qst, qspan);
}

void build_boxes_from_dom(GravityLayoutTree* tree,
                          const GravityDocument* doc,
                          const GravityStyleTree* styles,
                          GravityNodeId dom_node,
                          GravityBoxId parent_box,
                          size_t depth,
                          DomBuildState& state) {
    constexpr size_t kMaxSafeDomBuildDepth = 192U;
    const size_t safe_dom_depth = std::min(tree->options.max_layout_depth, kMaxSafeDomBuildDepth);
    if (dom_node == GRAVITY_NODE_INVALID || depth > safe_dom_depth) return;
    const GravityNodeKind kind = gravity_dom_node_kind(doc, dom_node);

    if (kind == GRAVITY_NODE_DOCUMENT) {
        for (GravityNodeId ch = gravity_dom_node_first_child(doc, dom_node);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_next_sibling(doc, ch)) {
            build_boxes_from_dom(tree, doc, styles, ch, parent_box, depth + 1U, state);
        }
        return;
    }
    if (kind == GRAVITY_NODE_TEXT) {
        const GravityStrSpan sp = gravity_dom_node_text(doc, dom_node);
        if (sp.data == nullptr || sp.length == 0U) return;
        const GravityComputedStyle* st = gravity_css_style_for_node(styles, dom_node);
        const GravityNodeId dom_parent = gravity_dom_node_parent(doc, dom_node);
        const GravityComputedStyleExt* dom_pex =
            (dom_parent != GRAVITY_NODE_INVALID) ? gravity_css_style_ext_for_node(styles, dom_parent) : nullptr;
        const GravityComputedStyleExt* tex =
            (dom_pex != nullptr)
                ? dom_pex
                : ((parent_box != GRAVITY_BOX_INVALID) ? box_ext(tree, parent_box)
                                                       : gravity_css_style_ext_for_node(styles, dom_node));
        const GravityCssWhiteSpaceCollapse wsc =
            (tex != nullptr) ? tex->white_space_collapse : GRAVITY_WS_COLLAPSE_INHERIT_SHORTHAND;
        std::string text = collapse_text_whitespace(std::string_view(sp.data, sp.length),
                                                    st->white_space, wsc);
        bool only_space = true;
        for (const char ch : text) {
            if (!is_ascii_space(ch)) {
                only_space = false;
                break;
            }
        }
        if (only_space && parent_box != GRAVITY_BOX_INVALID) {
            const BoxRecord& pb = tree->boxes[parent_box];
            const GravityBoxKind pk = pb.kind;
            const bool keep_ws = ws_preserves_spaces(st->white_space, wsc);
            auto is_inline_or_text_or_contents_sib = [&](GravityNodeId s) -> bool {
                if (s == GRAVITY_NODE_INVALID) return false;
                const GravityNodeKind sk = gravity_dom_node_kind(doc, s);
                if (sk == GRAVITY_NODE_TEXT) return true;
                if (sk == GRAVITY_NODE_ELEMENT) {
                    const GravityComputedStyle* sst = gravity_css_style_for_node(styles, s);
                    return sst != nullptr &&
                           (is_inline_display(sst->display) || sst->display == GRAVITY_DISPLAY_CONTENTS);
                }
                return false;
            };
            const GravityNodeId prev_s = gravity_dom_node_prev_sibling(doc, dom_node);
            const GravityNodeId next_s = gravity_dom_node_next_sibling(doc, dom_node);
            if (!keep_ws && (pk == GRAVITY_BOX_FLEX || pk == GRAVITY_BOX_GRID)) {
                /* CSS Flexbox §4 / Grid §4: keep inter-inline whitespace inside contiguous text/contents runs;
                 * wrap_mixed_inline_runs drops pure whitespace runs between block flex/grid items. */
                if (!is_inline_or_text_or_contents_sib(prev_s) ||
                    !is_inline_or_text_or_contents_sib(next_s)) {
                    return;
                }
            }
            const bool in_table_container =
                (pk == GRAVITY_BOX_TABLE || pk == GRAVITY_BOX_TABLE_ROW ||
                 pb.style.display == GRAVITY_DISPLAY_TABLE_ROW_GROUP ||
                 pb.style.display == GRAVITY_DISPLAY_TABLE_HEADER_GROUP ||
                 pb.style.display == GRAVITY_DISPLAY_TABLE_FOOTER_GROUP);
            if (!keep_ws && !in_table_container && pk == GRAVITY_BOX_BLOCK) {
                /* Collapse stray inter-block whitespace in pure block parents when neither side is inline/contents */
                if (!is_inline_or_text_or_contents_sib(prev_s) &&
                    !is_inline_or_text_or_contents_sib(next_s)) {
                    return;
                }
            }
        }
        const GravityBoxId b = create_box(tree, GRAVITY_BOX_TEXT, dom_node);
        tree->boxes[b].style = *st;
        const GravityComputedStyle* dp_st =
            (dom_parent != GRAVITY_NODE_INVALID) ? gravity_css_style_for_node(styles, dom_parent)
                                                 : nullptr;
        const bool dom_parent_is_contents =
            (dp_st != nullptr && dp_st->display == GRAVITY_DISPLAY_CONTENTS);
        if (tex != nullptr &&
            (dom_parent_is_contents ||
             tex->white_space_collapse != GRAVITY_WS_COLLAPSE_INHERIT_SHORTHAND ||
             tex->word_break != GRAVITY_WORD_BREAK_NORMAL ||
             tex->overflow_wrap != GRAVITY_OVERFLOW_WRAP_NORMAL ||
             tex->hyphens != GRAVITY_HYPHENS_MANUAL ||
             tex->has_tab_size ||
             tex->text_align_last != GRAVITY_TEXT_ALIGN_LAST_AUTO ||
             tex->hanging_punctuation_flags != GRAVITY_HANGING_PUNCT_NONE ||
             tex->letter_spacing_px != 0.0F ||
             tex->word_spacing_px != 0.0F)) {
            const GravityComputedStyleExt* base_tex = gravity_css_style_ext_for_node(styles, dom_node);
            GravityComputedStyleExt& syn_tex = tree->synthetic_exts[b];
            if (base_tex != nullptr) syn_tex = *base_tex;
            syn_tex.white_space_collapse = tex->white_space_collapse;
            syn_tex.word_break = tex->word_break;
            syn_tex.word_break_break_all = tex->word_break_break_all;
            syn_tex.overflow_wrap = tex->overflow_wrap;
            syn_tex.hyphens = tex->hyphens;
            syn_tex.has_tab_size = tex->has_tab_size;
            syn_tex.tab_size_is_px = tex->tab_size_is_px;
            syn_tex.tab_size_value = tex->tab_size_value;
            syn_tex.text_align_last = tex->text_align_last;
            syn_tex.hanging_punctuation_flags = tex->hanging_punctuation_flags;
            syn_tex.letter_spacing_px = tex->letter_spacing_px;
            syn_tex.word_spacing_px = tex->word_spacing_px;
            syn_tex.font_italic = tex->font_italic;
            std::memcpy(syn_tex.font_family, tex->font_family, sizeof(syn_tex.font_family));
            syn_tex.text_wrap = tex->text_wrap;
            syn_tex.text_transform = tex->text_transform;
            syn_tex.line_height_number = tex->line_height_number;
            syn_tex.loaded_font_ch_ratio = tex->loaded_font_ch_ratio;
            syn_tex.unicode_bidi_override = tex->unicode_bidi_override;
            syn_tex.writing_mode = tex->writing_mode;
            syn_tex.text_orientation = tex->text_orientation;
        }
        if (tex != nullptr && tex->text_transform != GRAVITY_TEXT_TRANSFORM_NONE) {
            text = apply_css_text_transform(text, tex->text_transform);
        }
        tree->boxes[b].text = std::move(text);
        append_box_child(tree, parent_box, b);
        return;
    }
    if (kind != GRAVITY_NODE_ELEMENT) return;

    const GravityComputedStyle* st = gravity_css_style_for_node(styles, dom_node);
    GravityComputedStyle eff_st = *st;
    if (eff_st.display == GRAVITY_DISPLAY_CONTENTS) {
        /* CSS Display 3 Appendix B: replaced/unboxable elements with display: contents behave as display: none. */
        const GravityStrSpan ctsp = gravity_dom_node_tag_name(doc, dom_node);
        const std::string ctag = ascii_lower_str(
            ctsp.data != nullptr ? std::string_view{ctsp.data, ctsp.length} : std::string_view{});
        const bool is_unboxable_contents =
            (ctag == "br" || ctag == "wbr" || ctag == "meter" || ctag == "progress" ||
             ctag == "canvas" || ctag == "embed" || ctag == "object" || ctag == "audio" ||
             ctag == "iframe" || ctag == "img" || ctag == "video" || ctag == "frame" ||
             ctag == "frameset" || ctag == "input" || ctag == "textarea" || ctag == "select" ||
             ctag == "svg");
        if (is_unboxable_contents) return;

        if (parent_box != GRAVITY_BOX_INVALID) {
            GravityStrSpan cb_text{};
            const GravityComputedStyle* cb_style =
                gravity_css_before_style_for_node(styles, dom_node, &cb_text);
            if (cb_style != nullptr) {
                const auto oit = state.scoped_pseudo_text.find(
                    make_scoped_pseudo_key(dom_node, static_cast<uint8_t>(GRAVITY_NODE_IMAGE_BEFORE)));
                if (oit != state.scoped_pseudo_text.end()) {
                    cb_text = GravityStrSpan{oit->second.data(), oit->second.size()};
                }
                append_pseudo_box(tree, parent_box, dom_node,
                                  static_cast<uint8_t>(GRAVITY_NODE_IMAGE_BEFORE), cb_style, cb_text);
            } else {
                maybe_append_quote_pseudo_box(tree, doc, styles, dom_node, parent_box,
                                              static_cast<uint8_t>(GRAVITY_NODE_IMAGE_BEFORE),
                                              eff_st, state.quote_depth);
            }
        }
        GravityNodeId* flat_kids = nullptr;
        size_t flat_cnt = 0U;
        if (gravity_dom_flat_children(doc, dom_node, tree->allocator, &flat_kids, &flat_cnt) ==
                GRAVITY_OK &&
            flat_kids != nullptr) {
            for (size_t fi = 0U; fi < flat_cnt; ++fi) {
                build_boxes_from_dom(tree, doc, styles, flat_kids[fi], parent_box, depth + 1U, state);
            }
            gravity_dom_flat_children_free(tree->allocator, flat_kids);
        }
        if (parent_box != GRAVITY_BOX_INVALID) {
            GravityStrSpan ca_text{};
            const GravityComputedStyle* ca_style =
                gravity_css_after_style_for_node(styles, dom_node, &ca_text);
            if (ca_style != nullptr) {
                const auto oit = state.scoped_pseudo_text.find(
                    make_scoped_pseudo_key(dom_node, static_cast<uint8_t>(GRAVITY_NODE_IMAGE_AFTER)));
                if (oit != state.scoped_pseudo_text.end()) {
                    ca_text = GravityStrSpan{oit->second.data(), oit->second.size()};
                }
                append_pseudo_box(tree, parent_box, dom_node,
                                  static_cast<uint8_t>(GRAVITY_NODE_IMAGE_AFTER), ca_style, ca_text);
            } else {
                maybe_append_quote_pseudo_box(tree, doc, styles, dom_node, parent_box,
                                              static_cast<uint8_t>(GRAVITY_NODE_IMAGE_AFTER),
                                              eff_st, state.quote_depth);
            }
        }
        return;
    }
    bool has_intr_size = false;
    bool has_intr_ratio = false;
    bool has_intr_ratio_only = false;
    float intr_w = 0.0F;
    float intr_h = 0.0F;
    if (tree->options.intrinsic_sizes != nullptr && tree->options.intrinsic_size_count > 0U) {
        for (size_t ii = 0U; ii < tree->options.intrinsic_size_count; ++ii) {
            if (tree->options.intrinsic_sizes[ii].dom_node == dom_node &&
                tree->options.intrinsic_sizes[ii].pseudo_kind ==
                    static_cast<uint8_t>(GRAVITY_NODE_IMAGE_CONTENT)) {
                has_intr_size = true;
                has_intr_ratio = true;
                intr_w = tree->options.intrinsic_sizes[ii].width_px;
                intr_h = tree->options.intrinsic_sizes[ii].height_px;
                break;
            }
        }
    }
    const GravityComputedStyleExt* self_ex =
        gravity_css_style_ext_for_node(styles, dom_node);
    if (!has_intr_size && eff_st.display != GRAVITY_DISPLAY_NONE) {
        has_intr_size = detect_builtin_intrinsic_size_ctx(
            doc, dom_node, &tree->options, &eff_st, self_ex,
            intr_w, intr_h, has_intr_ratio, has_intr_ratio_only);
    }
    if (self_ex != nullptr && eff_st.display != GRAVITY_DISPLAY_NONE) {
        const bool c_size = (self_ex->contain_flags & GRAVITY_CONTAIN_SIZE) != 0U;
        const bool c_inline = (self_ex->contain_flags & (GRAVITY_CONTAIN_SIZE | GRAVITY_CONTAIN_INLINE_SIZE)) != 0U;
        const bool c_vert = is_vertical_writing_mode(self_ex->writing_mode);
        if (c_size) {
            /* CSS Containment 2 §3.1: size-contained replaced elements have 0 intrinsic dimensions
             * and no intrinsic aspect ratio unless contain-intrinsic-size overrides them. */
            intr_w = 0.0F;
            intr_h = 0.0F;
            has_intr_ratio = false;
            has_intr_ratio_only = false;
        } else if (c_inline) {
            if (c_vert) intr_h = 0.0F;
            else intr_w = 0.0F;
            has_intr_ratio = false;
            has_intr_ratio_only = false;
        }
        if (c_inline && self_ex->contain_intrinsic_width.unit == GRAVITY_LEN_PX) {
            intr_w = self_ex->contain_intrinsic_width.value;
            has_intr_size = true;
        }
        if (c_size && self_ex->contain_intrinsic_height.unit == GRAVITY_LEN_PX) {
            intr_h = self_ex->contain_intrinsic_height.value;
            has_intr_size = true;
        }
    }
    if (has_intr_size && !(self_ex != nullptr &&
                           (self_ex->contain_flags & (GRAVITY_CONTAIN_SIZE | GRAVITY_CONTAIN_INLINE_SIZE)) != 0U)) {
        const GravityStrSpan tsp = gravity_dom_node_tag_name(doc, dom_node);
        const std::string tag = ascii_lower_str(
            tsp.data != nullptr ? std::string_view{tsp.data, tsp.length} : std::string_view{});
        if (tag == "svg") {
            float dw = 0.0F, dh = 0.0F;
            (void)detect_builtin_intrinsic_size(doc, dom_node, dw, dh, has_intr_ratio, has_intr_ratio_only);
        } else if (tag == "img") {
            std::string_view src_sv;
            if (get_dom_attr_ci(doc, dom_node, "src", src_sv)) {
                const std::string src_low = ascii_lower_str(src_sv);
                if (src_low.find("image/svg+xml") != std::string::npos) {
                    float dw = 0.0F, dh = 0.0F;
                    if (!parse_svg_data_uri(src_sv, dw, dh, has_intr_ratio, has_intr_ratio_only)) {
                        has_intr_ratio = (src_low.find("viewbox") != std::string::npos);
                    }
                } else {
                    const size_t q = src_low.find('?');
                    const std::string_view path_v =
                        (q == std::string::npos) ? std::string_view(src_low)
                                                 : std::string_view(src_low).substr(0U, q);
                    if (path_v.ends_with(".svg") && intr_w > 0.0F && intr_h > 0.0F) {
                        has_intr_ratio = true;
                    }
                }
            }
        }
    }
    const GravityCssDisplay raw_disp = eff_st.display;
    const bool is_tbl_internal_or_outer =
        (raw_disp == GRAVITY_DISPLAY_TABLE || raw_disp == GRAVITY_DISPLAY_INLINE_TABLE ||
         raw_disp == GRAVITY_DISPLAY_TABLE_ROW || raw_disp == GRAVITY_DISPLAY_TABLE_CELL ||
         raw_disp == GRAVITY_DISPLAY_TABLE_HEADER_GROUP ||
         raw_disp == GRAVITY_DISPLAY_TABLE_ROW_GROUP ||
         raw_disp == GRAVITY_DISPLAY_TABLE_FOOTER_GROUP ||
         raw_disp == GRAVITY_DISPLAY_TABLE_CAPTION ||
         raw_disp == GRAVITY_DISPLAY_TABLE_COLUMN ||
         raw_disp == GRAVITY_DISPLAY_TABLE_COLUMN_GROUP);
    if (is_tbl_internal_or_outer) {
        const GravityStrSpan r_tsp = gravity_dom_node_tag_name(doc, dom_node);
        const std::string r_tag = ascii_lower_str(
            r_tsp.data != nullptr ? std::string_view{r_tsp.data, r_tsp.length} : std::string_view{});
        const bool is_replaced =
            has_intr_size || r_tag == "img" || r_tag == "input" || r_tag == "select" ||
            r_tag == "textarea" || r_tag == "canvas" || r_tag == "video" || r_tag == "audio" ||
            r_tag == "iframe" || r_tag == "embed" || r_tag == "object" || r_tag == "svg";
        if (is_replaced) {
            eff_st.display = (raw_disp == GRAVITY_DISPLAY_TABLE) ? GRAVITY_DISPLAY_BLOCK
                                                                 : GRAVITY_DISPLAY_INLINE_BLOCK;
        }
    }
    if (has_intr_size && eff_st.display != GRAVITY_DISPLAY_NONE) {
        if (eff_st.display == GRAVITY_DISPLAY_INLINE) eff_st.display = GRAVITY_DISPLAY_INLINE_BLOCK;
    }
    /* HTML Living Standard §15.5.4 / §15.5.5: <button> and <fieldset> with display:inline still form
       atomic inline-level boxes so dimensions, padding, border, and vertical-align apply. */
    const GravityAtom inline_block_host_atom = gravity_dom_node_local_name(doc, dom_node);
    if (eff_st.display == GRAVITY_DISPLAY_INLINE &&
        (inline_block_host_atom == GRAVITY_ATOM_BUTTON ||
         inline_block_host_atom == GRAVITY_ATOM_FIELDSET)) {
        eff_st.display = GRAVITY_DISPLAY_INLINE_BLOCK;
    }
    if (eff_st.display == GRAVITY_DISPLAY_INLINE && parent_box != GRAVITY_BOX_INVALID &&
        gravity_dom_node_local_name(doc, dom_node) != GRAVITY_ATOM_BR) {
        const GravityComputedStyleExt* child_ex = gravity_css_style_ext_for_node(styles, dom_node);
        GravityBoxId anc = parent_box;
        while (anc != GRAVITY_BOX_INVALID && tree->boxes[anc].kind == GRAVITY_BOX_INLINE) {
            anc = tree->boxes[anc].parent;
        }
        const GravityComputedStyleExt* anc_ex =
            (anc != GRAVITY_BOX_INVALID) ? box_ext(tree, anc) : nullptr;
        const bool child_vert =
            (child_ex != nullptr && is_vertical_writing_mode(child_ex->writing_mode));
        const bool anc_vert =
            (anc_ex != nullptr && is_vertical_writing_mode(anc_ex->writing_mode));
        if (child_vert != anc_vert) {
            eff_st.display = GRAVITY_DISPLAY_INLINE_BLOCK;
        }
    }
    /* CSS Display 3 §2.7 / Grid 1 §4 / Flexbox 1 §4: blockify inline-level items whose
       layout parent is a grid or flex container (including children promoted via display: contents). */
    if (parent_box != GRAVITY_BOX_INVALID &&
        (tree->boxes[parent_box].kind == GRAVITY_BOX_GRID ||
         tree->boxes[parent_box].kind == GRAVITY_BOX_FLEX)) {
        if (eff_st.display == GRAVITY_DISPLAY_INLINE ||
            eff_st.display == GRAVITY_DISPLAY_INLINE_BLOCK) {
            eff_st.display = GRAVITY_DISPLAY_BLOCK;
        } else if (eff_st.display == GRAVITY_DISPLAY_INLINE_FLEX) {
            eff_st.display = GRAVITY_DISPLAY_FLEX;
        } else if (eff_st.display == GRAVITY_DISPLAY_INLINE_GRID) {
            eff_st.display = GRAVITY_DISPLAY_GRID;
        } else if (eff_st.display == GRAVITY_DISPLAY_INLINE_TABLE) {
            eff_st.display = GRAVITY_DISPLAY_TABLE;
        }
    }
    const bool is_list_item_elem = (eff_st.display == GRAVITY_DISPLAY_LIST_ITEM);
    const bool is_inline_li =
        is_list_item_elem && gravity_css_display_is_inline_list_item(styles, dom_node);
    const bool is_flow_root_li =
        is_list_item_elem && gravity_css_display_is_flow_root_list_item(styles, dom_node);
    if (is_inline_li) {
        eff_st.display = is_flow_root_li ? GRAVITY_DISPLAY_INLINE_BLOCK : GRAVITY_DISPLAY_INLINE;
    }
    const GravityBoxKind bkind = kind_for_display(eff_st.display);
    if (bkind == GRAVITY_BOX_NONE) return;

    const GravityAtom local_atom = gravity_dom_node_local_name(doc, dom_node);
    std::string_view multi_attr_sv;
    std::string_view sel_size_sv;
    bool select_is_listbox = false;
    if (local_atom == GRAVITY_ATOM_SELECT) {
        if (get_dom_attr_ci(doc, dom_node, "multiple", multi_attr_sv)) {
            select_is_listbox = true;
        } else if (get_dom_attr_ci(doc, dom_node, "size", sel_size_sv) && !sel_size_sv.empty()) {
            float sz_val = 0.0F;
            if (parse_nonneg_uint_attr(sel_size_sv, sz_val) && sz_val > 1.0F) {
                select_is_listbox = true;
            }
        }
    }
    const bool is_single_select = (local_atom == GRAVITY_ATOM_SELECT && !select_is_listbox);
    if (local_atom == GRAVITY_ATOM_INPUT) {
        if (eff_st.overflow_x == GRAVITY_OVERFLOW_VISIBLE) eff_st.overflow_x = GRAVITY_OVERFLOW_HIDDEN;
        if (eff_st.overflow_y == GRAVITY_OVERFLOW_VISIBLE) eff_st.overflow_y = GRAVITY_OVERFLOW_HIDDEN;
    }

    const GravityBoxId box = create_box(tree, bkind, dom_node);
    tree->boxes[box].style = eff_st;
    tree->boxes[box].has_intrinsic_hint = has_intr_size;
    tree->boxes[box].has_intrinsic_ratio = has_intr_ratio;
    tree->boxes[box].has_intrinsic_ratio_only = has_intr_ratio_only;
    tree->boxes[box].intrinsic_hint_w = intr_w;
    tree->boxes[box].intrinsic_hint_h = intr_h;
    if (local_atom == GRAVITY_ATOM_SVG && self_ex != nullptr &&
        self_ex->content_visibility == GRAVITY_CONTENT_VISIBILITY_HIDDEN &&
        (self_ex->contain_flags & GRAVITY_CONTAIN_SIZE) != 0U) {
        /* CSS Contain 2 §4: root <svg> with content-visibility: hidden skips painting SVG contents. */
        tree->boxes[box].pseudo_kind = kSyntheticHiddenSvgPseudoKind;
        tree->boxes[box].pseudo_host_node = GRAVITY_NODE_INVALID;
    }
    if (parent_box == GRAVITY_BOX_INVALID) {
        tree->root_box = box;
    } else {
        append_box_child(tree, parent_box, box);
    }

    const GravityStrSpan skip_tsp = gravity_dom_node_tag_name(doc, dom_node);
    const std::string skip_tag_l =
        (skip_tsp.data != nullptr)
            ? ascii_lower_str(std::string_view{skip_tsp.data, skip_tsp.length})
            : std::string{};

    /* CSS Lists 3 §4 / HTML §4.4.5: maintain list-item counter scope & contain: style scoping. */
    const GravityComputedStyleExt* self_build_ext = gravity_css_style_ext_for_node(styles, dom_node);
    const bool has_style_contain =
        (self_build_ext != nullptr && (self_build_ext->contain_flags & GRAVITY_CONTAIN_STYLE) != 0U);
    if (is_list_item_elem) {
        if (state.list_scopes.empty()) state.list_scopes.push_back(ListCounterScope{0, 1});
        std::string_view val_sv;
        int32_t expl_val = 0;
        if (skip_tag_l == "li" && get_dom_attr_ci(doc, dom_node, "value", val_sv) &&
            parse_signed_int_attr(val_sv, expl_val)) {
            state.list_scopes.back().value = expl_val;
        } else {
            state.list_scopes.back().value += state.list_scopes.back().step;
        }
        append_marker_box_for_list_item(tree, styles, dom_node, box, is_inline_li, eff_st,
                                        state.list_scopes);
    }

    const int saved_quote_depth = state.quote_depth;
    const size_t saved_list_depth = state.list_scopes.size();
    const bool pushed_list_container = (skip_tag_l == "ol" || skip_tag_l == "ul" || skip_tag_l == "menu");
    if (has_style_contain) {
        /* CSS Contain 2 §3.3: quotes inherit enclosing depth inside contain: style and restore on exit;
         * list-item counter scopes to the contained subtree without mutating outer scopes. */
        if (!pushed_list_container) {
            state.list_scopes.push_back(ListCounterScope{0, 1});
        }
    }
    if (pushed_list_container) {
        int32_t init_v = 0;
        int32_t step = 1;
        if (skip_tag_l == "ol") {
            std::string_view rev_sv;
            const bool is_rev = get_dom_attr_ci(doc, dom_node, "reversed", rev_sv);
            step = is_rev ? -1 : 1;
            std::string_view start_sv;
            int32_t start_v = 0;
            if (get_dom_attr_ci(doc, dom_node, "start", start_sv) &&
                parse_signed_int_attr(start_sv, start_v)) {
                init_v = start_v - step;
            } else if (is_rev) {
                int32_t li_cnt = 0;
                for (GravityNodeId c = gravity_dom_node_first_child(doc, dom_node);
                     c != GRAVITY_NODE_INVALID;
                     c = gravity_dom_node_next_sibling(doc, c)) {
                    if (gravity_dom_node_kind(doc, c) != GRAVITY_NODE_ELEMENT) continue;
                    const GravityComputedStyle* cst = gravity_css_style_for_node(styles, c);
                    if (cst != nullptr && cst->display == GRAVITY_DISPLAY_LIST_ITEM) ++li_cnt;
                }
                init_v = li_cnt + 1;
            }
        }
        state.list_scopes.push_back(ListCounterScope{init_v, step});
    }

    GravityStrSpan before_text{};
    const GravityComputedStyle* before_style =
        gravity_css_before_style_for_node(styles, dom_node, &before_text);
    if (before_style != nullptr) {
        const auto oit = state.scoped_pseudo_text.find(
            make_scoped_pseudo_key(dom_node, static_cast<uint8_t>(GRAVITY_NODE_IMAGE_BEFORE)));
        if (oit != state.scoped_pseudo_text.end()) {
            before_text = GravityStrSpan{oit->second.data(), oit->second.size()};
        }
        append_pseudo_box(tree, box, dom_node, static_cast<uint8_t>(GRAVITY_NODE_IMAGE_BEFORE),
                          before_style, before_text);
    } else {
        maybe_append_quote_pseudo_box(tree, doc, styles, dom_node, box,
                                      static_cast<uint8_t>(GRAVITY_NODE_IMAGE_BEFORE),
                                      eff_st, state.quote_depth);
    }

    /* WHATWG HTML §4.8.11: <iframe>, <video>, and <audio> children are fallback content, not rendered boxes. */
    const bool is_replaced_fallback_host =
        (skip_tag_l == "iframe" || skip_tag_l == "video" || skip_tag_l == "audio");
    std::string_view details_open_sv;
    const bool is_closed_details =
        (skip_tag_l == "details" && !get_dom_attr_ci(doc, dom_node, "open", details_open_sv));
    if (local_atom != GRAVITY_ATOM_SVG && !is_replaced_fallback_host && !is_single_select &&
        !select_is_listbox) {
        if (is_closed_details) {
            /* HTML Living Standard §15.5.11: a closed <details> only renders its first direct <summary>
             * element child; non-summary children (even with display: contents) remain suppressed. */
            for (GravityNodeId c = gravity_dom_node_first_child(doc, dom_node);
                 c != GRAVITY_NODE_INVALID;
                 c = gravity_dom_node_next_sibling(doc, c)) {
                if (gravity_dom_node_kind(doc, c) != GRAVITY_NODE_ELEMENT) continue;
                const GravityStrSpan ctsp = gravity_dom_node_tag_name(doc, c);
                const std::string ctag =
                    (ctsp.data != nullptr)
                        ? ascii_lower_str(std::string_view{ctsp.data, ctsp.length})
                        : std::string{};
                if (ctag == "summary") {
                    build_boxes_from_dom(tree, doc, styles, c, box, depth + 1U, state);
                    break;
                }
            }
        } else {
            GravityNodeId* flat_kids = nullptr;
            size_t flat_cnt = 0U;
            if (gravity_dom_flat_children(doc, dom_node, tree->allocator, &flat_kids, &flat_cnt) ==
                    GRAVITY_OK &&
                flat_kids != nullptr) {
                for (size_t fi = 0U; fi < flat_cnt; ++fi) {
                    build_boxes_from_dom(tree, doc, styles, flat_kids[fi], box, depth + 1U, state);
                }
                gravity_dom_flat_children_free(tree->allocator, flat_kids);
            }
        }
    } else if (select_is_listbox) {
        /* HTML §4.10.7: listbox <select> only renders non-display:none <option>/<optgroup> children. */
        for (GravityNodeId c = gravity_dom_node_first_child(doc, dom_node);
             c != GRAVITY_NODE_INVALID;
             c = gravity_dom_node_next_sibling(doc, c)) {
            if (gravity_dom_node_kind(doc, c) != GRAVITY_NODE_ELEMENT) continue;
            const GravityAtom ca = gravity_dom_node_local_name(doc, c);
            if (ca != GRAVITY_ATOM_OPTION && ca != GRAVITY_ATOM_OPTGROUP) continue;
            const GravityComputedStyle* cst = gravity_css_style_for_node(styles, c);
            if (cst == nullptr || cst->display == GRAVITY_DISPLAY_NONE) continue;
            build_boxes_from_dom(tree, doc, styles, c, box, depth + 1U, state);
        }
    }

    if (is_single_select) {
        std::string first_label;
        std::string selected_label;
        bool has_selected = false;
        std::vector<GravityNodeId> opt_stk;
        for (GravityNodeId c = gravity_dom_node_first_child(doc, dom_node);
             c != GRAVITY_NODE_INVALID;
             c = gravity_dom_node_next_sibling(doc, c)) {
            opt_stk.push_back(c);
        }
        std::reverse(opt_stk.begin(), opt_stk.end());
        while (!opt_stk.empty()) {
            const GravityNodeId on = opt_stk.back();
            opt_stk.pop_back();
            if (gravity_dom_node_kind(doc, on) != GRAVITY_NODE_ELEMENT) continue;
            const GravityComputedStyle* ost = gravity_css_style_for_node(styles, on);
            if (ost != nullptr && ost->display == GRAVITY_DISPLAY_NONE) continue;
            const GravityAtom oa = gravity_dom_node_local_name(doc, on);
            if (oa == GRAVITY_ATOM_OPTGROUP) {
                std::vector<GravityNodeId> sub;
                for (GravityNodeId c = gravity_dom_node_first_child(doc, on);
                     c != GRAVITY_NODE_INVALID;
                     c = gravity_dom_node_next_sibling(doc, c)) {
                    sub.push_back(c);
                }
                for (size_t si = sub.size(); si > 0U; --si) opt_stk.push_back(sub[si - 1U]);
                continue;
            }
            if (oa != GRAVITY_ATOM_OPTION) continue;
            std::string lbl;
            for (GravityNodeId t = gravity_dom_node_first_child(doc, on);
                 t != GRAVITY_NODE_INVALID;
                 t = gravity_dom_node_next_sibling(doc, t)) {
                if (gravity_dom_node_kind(doc, t) == GRAVITY_NODE_TEXT) {
                    const GravityStrSpan ts = gravity_dom_node_text(doc, t);
                    if (ts.data != nullptr && ts.length > 0U) lbl.append(ts.data, ts.length);
                }
            }
            lbl = collapse_text_whitespace(lbl, GRAVITY_WHITE_SPACE_NORMAL);
            while (!lbl.empty() && is_ascii_space(lbl.front())) lbl.erase(lbl.begin());
            while (!lbl.empty() && is_ascii_space(lbl.back())) lbl.pop_back();
            if (first_label.empty() && !lbl.empty()) first_label = lbl;
            std::string_view sel_attr;
            if (get_dom_attr_ci(doc, on, "selected", sel_attr)) {
                selected_label = lbl;
                has_selected = true;
            }
        }
        std::string shown = has_selected ? std::move(selected_label) : std::move(first_label);
        if (!shown.empty()) {
            shown.append(" \xE2\x96\xBE");
            GravityComputedStyle t_style = eff_st;
            t_style.display = GRAVITY_DISPLAY_INLINE;
            t_style.white_space = GRAVITY_WHITE_SPACE_NOWRAP;
            const GravityBoxId tbox = create_synthetic_box(tree, GRAVITY_BOX_TEXT, t_style);
            tree->boxes[tbox].text = std::move(shown);
            append_box_child(tree, box, tbox);
        }
    }

    if (local_atom == GRAVITY_ATOM_INPUT) {
        std::string_view tp_sv;
        std::string tl;
        if (get_dom_attr_ci(doc, dom_node, "type", tp_sv)) {
            tl = ascii_lower_str(tp_sv);
        }
        const bool non_text_input =
            (tl == "checkbox" || tl == "radio" || tl == "hidden" || tl == "file" ||
             tl == "image" || tl == "range" || tl == "color");
        if (!non_text_input) {
            std::string_view val_sv;
            bool is_placeholder = false;
            std::string display_text;
            if (get_dom_attr_ci(doc, dom_node, "value", val_sv) && !val_sv.empty()) {
                display_text.assign(val_sv.data(), val_sv.size());
            } else if (tl == "submit") {
                display_text = "Submit";
            } else if (tl == "reset") {
                display_text = "Reset";
            } else if (tl != "button" &&
                       get_dom_attr_ci(doc, dom_node, "placeholder", val_sv) &&
                       !val_sv.empty()) {
                display_text.assign(val_sv.data(), val_sv.size());
                is_placeholder = true;
            }
            if (!display_text.empty() && tl == "password" && !is_placeholder) {
                std::string masked;
                size_t pos = 0U;
                while (pos < display_text.size()) {
                    const uint8_t b0 = static_cast<uint8_t>(display_text[pos]);
                    const size_t step = (b0 < 0x80U) ? 1U : ((b0 & 0xE0U) == 0xC0U) ? 2U
                                      : ((b0 & 0xF0U) == 0xE0U) ? 3U : 4U;
                    pos = std::min(display_text.size(), pos + step);
                    masked.append("\xE2\x80\xA2");
                }
                display_text = std::move(masked);
            }
            if (!display_text.empty()) {
                GravityComputedStyle t_style = eff_st;
                t_style.display = GRAVITY_DISPLAY_INLINE;
                t_style.white_space = GRAVITY_WHITE_SPACE_NOWRAP;
                if (is_placeholder) {
                    t_style.color.a = static_cast<uint8_t>(t_style.color.a / 2U);
                }
                if (tl == "button" || tl == "submit" || tl == "reset") {
                    tree->boxes[box].style.text_align = GRAVITY_TEXT_ALIGN_CENTER;
                }
                const GravityBoxId tbox = create_synthetic_box(tree, GRAVITY_BOX_TEXT, t_style);
                tree->boxes[tbox].text = std::move(display_text);
                append_box_child(tree, box, tbox);
            }
        }
    }

    GravityStrSpan after_text{};
    const GravityComputedStyle* after_style =
        gravity_css_after_style_for_node(styles, dom_node, &after_text);
    if (after_style != nullptr) {
        const auto oit = state.scoped_pseudo_text.find(
            make_scoped_pseudo_key(dom_node, static_cast<uint8_t>(GRAVITY_NODE_IMAGE_AFTER)));
        if (oit != state.scoped_pseudo_text.end()) {
            after_text = GravityStrSpan{oit->second.data(), oit->second.size()};
        }
        append_pseudo_box(tree, box, dom_node, static_cast<uint8_t>(GRAVITY_NODE_IMAGE_AFTER),
                          after_style, after_text);
    } else {
        maybe_append_quote_pseudo_box(tree, doc, styles, dom_node, box,
                                      static_cast<uint8_t>(GRAVITY_NODE_IMAGE_AFTER),
                                      eff_st, state.quote_depth);
    }

    if (bkind == GRAVITY_BOX_BLOCK || bkind == GRAVITY_BOX_INLINE_BLOCK ||
        bkind == GRAVITY_BOX_TABLE_CELL) {
        const GravityComputedStyle* flet_style =
            gravity_css_first_letter_style_for_node(styles, dom_node);
        if (flet_style != nullptr) {
            apply_first_letter_pseudo(tree, styles, dom_node, box, flet_style);
        }
    }

    if (state.list_scopes.size() > saved_list_depth) {
        state.list_scopes.resize(saved_list_depth);
    }
    if (has_style_contain) {
        state.quote_depth = saved_quote_depth;
    }
}

void resolve_run_in_boxes(GravityLayoutTree* tree, GravityBoxId root_box) {
    /* CSS 2.1 §9.2.3 / CSS Display 3 §2.2: iteratively resolve display: run-in boxes bottom-up.
     * A run-in box containing no in-flow block-level boxes runs into a following in-flow block
     * sibling (skipping floats, out-of-flow boxes, and collapsible whitespace) as its first inline
     * child, propagating clear onto the target block while retaining DOM-inherited computed styles. */
    if (tree == nullptr || root_box == GRAVITY_BOX_INVALID) return;
    std::vector<GravityBoxId> post_order;
    {
        std::vector<std::pair<GravityBoxId, bool>> stk{{root_box, false}};
        while (!stk.empty()) {
            const auto [cur, expanded] = stk.back();
            stk.pop_back();
            if (cur == GRAVITY_BOX_INVALID || cur >= tree->boxes.size()) continue;
            if (expanded) {
                post_order.push_back(cur);
                continue;
            }
            stk.emplace_back(cur, true);
            for (GravityBoxId ch = tree->boxes[cur].first_child;
                 ch != GRAVITY_BOX_INVALID;
                 ch = tree->boxes[ch].next_sibling) {
                stk.emplace_back(ch, false);
            }
        }
    }

    auto is_ws_only_text = [&](GravityBoxId cid) noexcept -> bool {
        const BoxRecord& cb = tree->boxes[cid];
        if (cb.kind != GRAVITY_BOX_TEXT) return false;
        if (cb.style.white_space == GRAVITY_WHITE_SPACE_PRE ||
            cb.style.white_space == GRAVITY_WHITE_SPACE_PRE_WRAP) {
            return false;
        }
        for (const char c : cb.text) {
            if (!is_ascii_space(c)) return false;
        }
        return true;
    };

    auto contains_in_flow_block = [&](GravityBoxId run_in_id) -> bool {
        std::vector<GravityBoxId> sub;
        for (GravityBoxId ch = tree->boxes[run_in_id].first_child;
             ch != GRAVITY_BOX_INVALID;
             ch = tree->boxes[ch].next_sibling) {
            sub.push_back(ch);
        }
        while (!sub.empty()) {
            const GravityBoxId cur = sub.back();
            sub.pop_back();
            const BoxRecord& cb = tree->boxes[cur];
            if (is_out_of_flow(cb) || cb.style.float_mode != GRAVITY_FLOAT_NONE) continue;
            if (cb.kind == GRAVITY_BOX_TEXT || is_inline_display(cb.style.display) ||
                is_table_internal_box_record(cb)) {
                for (GravityBoxId gch = cb.first_child; gch != GRAVITY_BOX_INVALID;
                     gch = tree->boxes[gch].next_sibling) {
                    sub.push_back(gch);
                }
                continue;
            }
            return true;
        }
        return false;
    };

    auto merge_clear = [](GravityCssClear a, GravityCssClear b) noexcept -> GravityCssClear {
        if (a == GRAVITY_CLEAR_NONE) return b;
        if (b == GRAVITY_CLEAR_NONE) return a;
        if (a == b) return a;
        return GRAVITY_CLEAR_BOTH;
    };

    for (const GravityBoxId parent : post_order) {
        std::vector<GravityBoxId> kids;
        for (GravityBoxId ch = tree->boxes[parent].first_child;
             ch != GRAVITY_BOX_INVALID;
             ch = tree->boxes[ch].next_sibling) {
            kids.push_back(ch);
        }
        if (kids.size() < 2U) continue;
        bool any_run_in = false;
        for (const GravityBoxId k : kids) {
            const GravityComputedStyleExt* kex = box_ext(tree, k);
            if (kex != nullptr && kex->display_run_in) {
                any_run_in = true;
                break;
            }
        }
        if (!any_run_in) continue;

        std::unordered_set<GravityBoxId> received_run_in;
        std::vector<bool> removed(kids.size(), false);
        for (size_t idx = kids.size(); idx > 0U; --idx) {
            const size_t i = idx - 1U;
            const GravityBoxId r = kids[i];
            const BoxRecord& rb = tree->boxes[r];
            const GravityComputedStyleExt* rex = box_ext(tree, r);
            if (rex == nullptr || !rex->display_run_in) continue;
            if (is_out_of_flow(rb) || rb.style.float_mode != GRAVITY_FLOAT_NONE) continue;
            if (rb.kind != GRAVITY_BOX_BLOCK) continue;
            if (contains_in_flow_block(r)) continue;

            size_t target_idx = kids.size();
            for (size_t j = i + 1U; j < kids.size(); ++j) {
                if (removed[j]) continue;
                const GravityBoxId cand = kids[j];
                const BoxRecord& cb = tree->boxes[cand];
                if (is_out_of_flow(cb) || cb.style.float_mode != GRAVITY_FLOAT_NONE ||
                    is_ws_only_text(cand)) {
                    continue;
                }
                const GravityComputedStyleExt* cex = box_ext(tree, cand);
                if (cb.kind == GRAVITY_BOX_BLOCK &&
                    !is_inline_display(cb.style.display) &&
                    (cex == nullptr || !cex->display_run_in) &&
                    !received_run_in.contains(cand)) {
                    target_idx = j;
                }
                break;
            }
            if (target_idx >= kids.size()) continue;

            const GravityBoxId target = kids[target_idx];
            remove_box_from_parent(tree, parent, r);
            removed[i] = true;
            for (size_t w = i + 1U; w < target_idx; ++w) {
                if (!removed[w] && is_ws_only_text(kids[w])) {
                    remove_box_from_parent(tree, parent, kids[w]);
                    removed[w] = true;
                }
            }
            BoxRecord& rmut = tree->boxes[r];
            const bool is_replaced_run_in = rmut.has_intrinsic_hint;
            rmut.kind = is_replaced_run_in ? GRAVITY_BOX_INLINE_BLOCK : GRAVITY_BOX_INLINE;
            rmut.style.display =
                is_replaced_run_in ? GRAVITY_DISPLAY_INLINE_BLOCK : GRAVITY_DISPLAY_INLINE;
            if (rmut.style.clear_mode != GRAVITY_CLEAR_NONE) {
                tree->boxes[target].style.clear_mode =
                    merge_clear(tree->boxes[target].style.clear_mode, rmut.style.clear_mode);
                rmut.style.clear_mode = GRAVITY_CLEAR_NONE;
            }
            const GravityBoxId first_ch = tree->boxes[target].first_child;
            insert_box_before(tree, target, first_ch, r);
            received_run_in.insert(target);
        }
    }
}

void wrap_mixed_inline_runs_node(GravityLayoutTree* tree,
                                 GravityBoxId box,
                                 std::vector<GravityBoxId>& extra_work) {
    if (box == GRAVITY_BOX_INVALID) return;

    const GravityBoxKind pk = tree->boxes[box].kind;
    auto inherit_syn_ext = [&](GravityBoxId syn_id, GravityBoxId src_box) {
        const GravityComputedStyleExt* pex = box_ext(tree, src_box);
        if (pex == nullptr) return;
        const GravityComputedStyleExt* base_ext =
            gravity_css_style_ext_for_node(tree->styles, GRAVITY_NODE_INVALID);
        auto [sit, sins] = tree->synthetic_exts.try_emplace(syn_id);
        (void)sins;
        GravityComputedStyleExt& syn = sit->second;
        if (base_ext != nullptr) syn = *base_ext;
        syn.writing_mode = pex->writing_mode;
        syn.text_orientation = pex->text_orientation;
        syn.letter_spacing_px = pex->letter_spacing_px;
        syn.word_spacing_px = pex->word_spacing_px;
        syn.font_italic = pex->font_italic;
        std::memcpy(syn.font_family, pex->font_family, sizeof(syn.font_family));
        syn.unicode_bidi_override = pex->unicode_bidi_override;
        syn.text_indent = pex->text_indent;
        syn.text_indent_hanging = pex->text_indent_hanging;
        syn.text_indent_each_line = pex->text_indent_each_line;
        syn.text_transform = pex->text_transform;
        syn.caption_side_bottom = pex->caption_side_bottom;
        syn.empty_cells_hide = pex->empty_cells_hide;
        syn.text_wrap = pex->text_wrap;
        syn.line_height_number = pex->line_height_number;
        syn.loaded_font_ch_ratio = pex->loaded_font_ch_ratio;
        syn.white_space_collapse = pex->white_space_collapse;
        syn.word_break = pex->word_break;
        syn.word_break_break_all = pex->word_break_break_all;
        syn.overflow_wrap = pex->overflow_wrap;
        syn.hyphens = pex->hyphens;
        syn.text_align_last = pex->text_align_last;
        syn.has_tab_size = pex->has_tab_size;
        syn.tab_size_is_px = pex->tab_size_is_px;
        syn.tab_size_value = pex->tab_size_value;
        syn.hanging_punctuation_flags = pex->hanging_punctuation_flags;
    };
    auto make_anon_style = [](const GravityComputedStyle& src, GravityCssDisplay disp) {
        GravityComputedStyle s = gravity_css_initial_computed_style(src.font_size_px);
        s.display = disp;
        s.visibility = src.visibility;
        s.color = src.color;
        s.direction = src.direction;
        s.border_collapse = src.border_collapse;
        s.border_spacing_x_px = src.border_spacing_x_px;
        s.border_spacing_y_px = src.border_spacing_y_px;
        s.font_size_px = src.font_size_px;
        s.line_height_px = src.line_height_px;
        s.font_weight = src.font_weight;
        s.text_align = src.text_align;
        s.white_space = src.white_space;
        return s;
    };
    auto create_anon_child = [&](GravityBoxKind akind, GravityBoxId attach_parent,
                                 GravityCssDisplay disp) -> GravityBoxId {
        const GravityBoxId syn = create_box(tree, akind, GRAVITY_NODE_INVALID);
        tree->boxes[syn].style = make_anon_style(tree->boxes[box].style, disp);
        append_box_child(tree, attach_parent, syn);
        inherit_syn_ext(syn, box);
        return syn;
    };

    const GravityCssDisplay pdisp = tree->boxes[box].style.display;
    const bool is_row_group = (pdisp == GRAVITY_DISPLAY_TABLE_ROW_GROUP ||
                               pdisp == GRAVITY_DISPLAY_TABLE_HEADER_GROUP ||
                               pdisp == GRAVITY_DISPLAY_TABLE_FOOTER_GROUP);
    if (pk == GRAVITY_BOX_TABLE || is_row_group || pk == GRAVITY_BOX_TABLE_ROW) {
        auto is_ws_text = [&](GravityBoxId cid) -> bool {
            const BoxRecord& cb = tree->boxes[cid];
            if (cb.kind != GRAVITY_BOX_TEXT) return false;
            if (cb.style.white_space == GRAVITY_WHITE_SPACE_PRE ||
                cb.style.white_space == GRAVITY_WHITE_SPACE_PRE_WRAP) {
                return false;
            }
            for (const char c : cb.text) {
                if (!is_ascii_space(c)) return false;
            }
            return true;
        };
        auto is_table_internal = [&](GravityBoxId cid) -> bool {
            return is_table_internal_box_record(tree->boxes[cid]);
        };
        std::vector<GravityBoxId> old_children;
        for (GravityBoxId ch = tree->boxes[box].first_child;
             ch != GRAVITY_BOX_INVALID;
             ch = tree->boxes[ch].next_sibling) {
            old_children.push_back(ch);
        }
        /* Step 1 (CSS Tables §2.1): discard misparented whitespace directly in table containers */
        std::vector<GravityBoxId> filtered;
        filtered.reserve(old_children.size());
        for (size_t i = 0U; i < old_children.size(); ++i) {
            const GravityBoxId cid = old_children[i];
            if (is_ws_text(cid)) {
                GravityBoxId prev_nf = GRAVITY_BOX_INVALID;
                for (size_t p = i; p > 0U; --p) {
                    const GravityBoxId cand = old_children[p - 1U];
                    if (!is_out_of_flow(tree->boxes[cand]) && !is_ws_text(cand)) {
                        prev_nf = cand;
                        break;
                    }
                }
                GravityBoxId next_nf = GRAVITY_BOX_INVALID;
                for (size_t n = i + 1U; n < old_children.size(); ++n) {
                    const GravityBoxId cand = old_children[n];
                    if (!is_out_of_flow(tree->boxes[cand]) && !is_ws_text(cand)) {
                        next_nf = cand;
                        break;
                    }
                }
                const bool prev_bnd = (prev_nf == GRAVITY_BOX_INVALID || is_table_internal(prev_nf));
                const bool next_bnd = (next_nf == GRAVITY_BOX_INVALID || is_table_internal(next_nf));
                if (prev_bnd || next_bnd) continue;
            }
            filtered.push_back(cid);
        }

        tree->boxes[box].first_child = GRAVITY_BOX_INVALID;
        tree->boxes[box].last_child = GRAVITY_BOX_INVALID;

        GravityBoxId active_row = GRAVITY_BOX_INVALID;
        GravityBoxId active_cell = GRAVITY_BOX_INVALID;
        std::vector<GravityBoxId> new_cells;

        for (const GravityBoxId ch : filtered) {
            tree->boxes[ch].next_sibling = GRAVITY_BOX_INVALID;
            const BoxRecord& cb = tree->boxes[ch];
            if (is_out_of_flow(cb)) {
                append_box_child(tree, box, ch);
                continue;
            }
            if (pk == GRAVITY_BOX_TABLE_ROW) {
                if (cb.kind == GRAVITY_BOX_TABLE_CELL) {
                    active_cell = GRAVITY_BOX_INVALID;
                    append_box_child(tree, box, ch);
                } else {
                    if (active_cell == GRAVITY_BOX_INVALID) {
                        active_cell = create_anon_child(GRAVITY_BOX_TABLE_CELL, box,
                                                        GRAVITY_DISPLAY_TABLE_CELL);
                        new_cells.push_back(active_cell);
                    }
                    append_box_child(tree, active_cell, ch);
                }
            } else {
                const GravityCssDisplay cd = cb.style.display;
                const bool child_is_row = (cb.kind == GRAVITY_BOX_TABLE_ROW);
                const bool child_is_group =
                    (cd == GRAVITY_DISPLAY_TABLE_ROW_GROUP ||
                     cd == GRAVITY_DISPLAY_TABLE_HEADER_GROUP ||
                     cd == GRAVITY_DISPLAY_TABLE_FOOTER_GROUP);
                const bool child_is_table_misc =
                    (cd == GRAVITY_DISPLAY_TABLE_CAPTION ||
                     cd == GRAVITY_DISPLAY_TABLE_COLUMN ||
                     cd == GRAVITY_DISPLAY_TABLE_COLUMN_GROUP);
                const bool proper = (pk == GRAVITY_BOX_TABLE)
                                        ? (child_is_row || child_is_group || child_is_table_misc)
                                        : child_is_row;
                if (proper) {
                    active_row = GRAVITY_BOX_INVALID;
                    active_cell = GRAVITY_BOX_INVALID;
                    append_box_child(tree, box, ch);
                } else if (cb.kind == GRAVITY_BOX_TABLE_CELL) {
                    if (active_row == GRAVITY_BOX_INVALID) {
                        active_row = create_anon_child(GRAVITY_BOX_TABLE_ROW, box,
                                                       GRAVITY_DISPLAY_TABLE_ROW);
                    }
                    active_cell = GRAVITY_BOX_INVALID;
                    append_box_child(tree, active_row, ch);
                } else {
                    if (active_row == GRAVITY_BOX_INVALID) {
                        active_row = create_anon_child(GRAVITY_BOX_TABLE_ROW, box,
                                                       GRAVITY_DISPLAY_TABLE_ROW);
                    }
                    if (active_cell == GRAVITY_BOX_INVALID) {
                        active_cell = create_anon_child(GRAVITY_BOX_TABLE_CELL, active_row,
                                                        GRAVITY_DISPLAY_TABLE_CELL);
                        new_cells.push_back(active_cell);
                    }
                    append_box_child(tree, active_cell, ch);
                }
            }
        }
        for (const GravityBoxId nc : new_cells) {
            extra_work.push_back(nc);
        }
        return;
    }

    if (pk == GRAVITY_BOX_FLEX || pk == GRAVITY_BOX_GRID) {
        /* CSS Flexbox §4 / CSS Grid §4: wrap contiguous in-flow inline/text runs into anonymous
         * flex/grid items; out-of-flow boxes split runs and whitespace-only runs are suppressed. */
        bool any_inline = false;
        for (GravityBoxId ch = tree->boxes[box].first_child;
             ch != GRAVITY_BOX_INVALID;
             ch = tree->boxes[ch].next_sibling) {
            const BoxRecord& cb = tree->boxes[ch];
            if (is_out_of_flow(cb)) continue;
            if (cb.kind == GRAVITY_BOX_TEXT || cb.kind == GRAVITY_BOX_INLINE) {
                any_inline = true;
                break;
            }
        }
        if (!any_inline) return;

        std::vector<GravityBoxId> old_children;
        for (GravityBoxId ch = tree->boxes[box].first_child;
             ch != GRAVITY_BOX_INVALID;
             ch = tree->boxes[ch].next_sibling) {
            old_children.push_back(ch);
        }
        tree->boxes[box].first_child = GRAVITY_BOX_INVALID;
        tree->boxes[box].last_child = GRAVITY_BOX_INVALID;

        auto is_ascii_ws_only_text = [](const BoxRecord& b) noexcept -> bool {
            if (b.kind != GRAVITY_BOX_TEXT) return false;
            for (const char c : b.text) {
                if (c != ' ' && c != '\t' && c != '\n' && c != '\r' && c != '\f') {
                    return false;
                }
            }
            return true;
        };

        std::vector<GravityBoxId> pending_inline;
        auto flush_pending = [&]() {
            if (pending_inline.empty()) return;
            bool all_ws_text = true;
            for (const GravityBoxId pid : pending_inline) {
                if (!is_ascii_ws_only_text(tree->boxes[pid])) {
                    all_ws_text = false;
                    break;
                }
            }
            if (all_ws_text) {
                pending_inline.clear();
                return;
            }
            const GravityBoxId anon_id =
                create_anon_child(GRAVITY_BOX_ANONYMOUS_BLOCK, box, GRAVITY_DISPLAY_BLOCK);
            for (const GravityBoxId pid : pending_inline) {
                append_box_child(tree, anon_id, pid);
            }
            pending_inline.clear();
        };

        for (const GravityBoxId ch : old_children) {
            tree->boxes[ch].next_sibling = GRAVITY_BOX_INVALID;
            const BoxRecord& cb = tree->boxes[ch];
            if (is_out_of_flow(cb) || (cb.kind != GRAVITY_BOX_TEXT && cb.kind != GRAVITY_BOX_INLINE)) {
                flush_pending();
                append_box_child(tree, box, ch);
            } else {
                pending_inline.push_back(ch);
            }
        }
        flush_pending();
        return;
    }

    /* CSS 2.2 §17.2.1 Stage 2: wrap contiguous misparented table-internal children in anon table */
    if (pdisp != GRAVITY_DISPLAY_TABLE_COLUMN_GROUP) {
        auto is_ws_text_box = [&](GravityBoxId cid) noexcept -> bool {
            const BoxRecord& cb = tree->boxes[cid];
            if (cb.kind != GRAVITY_BOX_TEXT) return false;
            if (cb.style.white_space == GRAVITY_WHITE_SPACE_PRE ||
                cb.style.white_space == GRAVITY_WHITE_SPACE_PRE_WRAP) {
                return false;
            }
            for (const char c : cb.text) {
                if (!is_ascii_space(c)) return false;
            }
            return true;
        };
        bool has_misparented_table = false;
        for (GravityBoxId ch = tree->boxes[box].first_child;
             ch != GRAVITY_BOX_INVALID;
             ch = tree->boxes[ch].next_sibling) {
            const BoxRecord& cb = tree->boxes[ch];
            if (!is_out_of_flow(cb) && is_table_internal_box_record(cb)) {
                has_misparented_table = true;
                break;
            }
        }
        if (has_misparented_table) {
            std::vector<GravityBoxId> children_snapshot;
            for (GravityBoxId ch = tree->boxes[box].first_child;
                 ch != GRAVITY_BOX_INVALID;
                 ch = tree->boxes[ch].next_sibling) {
                children_snapshot.push_back(ch);
            }
            tree->boxes[box].first_child = GRAVITY_BOX_INVALID;
            tree->boxes[box].last_child = GRAVITY_BOX_INVALID;

            const GravityCssDisplay anon_tbl_disp =
                is_inline_display(tree->boxes[box].style.display) ? GRAVITY_DISPLAY_INLINE_TABLE
                                                                  : GRAVITY_DISPLAY_TABLE;
            std::vector<GravityBoxId> new_tables;
            GravityBoxId active_tbl = GRAVITY_BOX_INVALID;
            for (size_t i = 0U; i < children_snapshot.size(); ++i) {
                const GravityBoxId ch = children_snapshot[i];
                tree->boxes[ch].next_sibling = GRAVITY_BOX_INVALID;
                const BoxRecord& cb = tree->boxes[ch];
                if (is_out_of_flow(cb)) {
                    append_box_child(tree, box, ch);
                    continue;
                }
                if (is_table_internal_box_record(cb)) {
                    if (active_tbl == GRAVITY_BOX_INVALID) {
                        active_tbl = create_anon_child(GRAVITY_BOX_TABLE, box, anon_tbl_disp);
                        new_tables.push_back(active_tbl);
                    }
                    append_box_child(tree, active_tbl, ch);
                    continue;
                }
                if (active_tbl != GRAVITY_BOX_INVALID && is_ws_text_box(ch)) {
                    bool followed_by_tbl = false;
                    for (size_t j = i + 1U; j < children_snapshot.size(); ++j) {
                        const GravityBoxId nch = children_snapshot[j];
                        if (is_out_of_flow(tree->boxes[nch]) || is_ws_text_box(nch)) continue;
                        followed_by_tbl = is_table_internal_box_record(tree->boxes[nch]);
                        break;
                    }
                    if (followed_by_tbl) {
                        append_box_child(tree, active_tbl, ch);
                        continue;
                    }
                }
                active_tbl = GRAVITY_BOX_INVALID;
                append_box_child(tree, box, ch);
            }
            for (const GravityBoxId nt : new_tables) {
                extra_work.push_back(nt);
            }
        }
    }

    if (pk != GRAVITY_BOX_BLOCK && pk != GRAVITY_BOX_ANONYMOUS_BLOCK &&
        pk != GRAVITY_BOX_INLINE_BLOCK && pk != GRAVITY_BOX_TABLE_CELL) {
        return;
    }
    auto is_collapsible_ws_box = [&](GravityBoxId cid) noexcept -> bool {
        const BoxRecord& cb = tree->boxes[cid];
        if (cb.kind != GRAVITY_BOX_TEXT) return false;
        if (cb.style.white_space == GRAVITY_WHITE_SPACE_PRE ||
            cb.style.white_space == GRAVITY_WHITE_SPACE_PRE_WRAP) {
            return false;
        }
        for (const char c : cb.text) {
            if (!is_ascii_space(c)) return false;
        }
        return true;
    };

    bool has_block = false;
    bool has_inline = false;
    for (GravityBoxId ch = tree->boxes[box].first_child;
         ch != GRAVITY_BOX_INVALID;
         ch = tree->boxes[ch].next_sibling) {
        const BoxRecord& cb = tree->boxes[ch];
        if (is_out_of_flow(cb) || cb.style.float_mode != GRAVITY_FLOAT_NONE ||
            cb.pseudo_kind == kSyntheticOutsideMarkerPseudoKind) {
            continue;
        }
        if (cb.kind == GRAVITY_BOX_TEXT || is_inline_display(cb.style.display)) {
            if (!is_collapsible_ws_box(ch)) has_inline = true;
        } else {
            has_block = true;
        }
    }
    if (!has_block) return;

    /* Detach children; drop pure collapsible-whitespace runs between blocks, wrap real inline runs */
    std::vector<GravityBoxId> old_children;
    for (GravityBoxId ch = tree->boxes[box].first_child;
         ch != GRAVITY_BOX_INVALID;
         ch = tree->boxes[ch].next_sibling) {
        old_children.push_back(ch);
    }
    tree->boxes[box].first_child = GRAVITY_BOX_INVALID;
    tree->boxes[box].last_child = GRAVITY_BOX_INVALID;

    if (!has_inline) {
        for (const GravityBoxId ch : old_children) {
            tree->boxes[ch].next_sibling = GRAVITY_BOX_INVALID;
            if (!is_collapsible_ws_box(ch)) {
                append_box_child(tree, box, ch);
            }
        }
        return;
    }

    std::vector<GravityBoxId> run;
    auto flush_inline_run = [&]() {
        bool only_ws = true;
        for (const GravityBoxId id : run) {
            if (!is_collapsible_ws_box(id)) {
                only_ws = false;
                break;
            }
        }
        if (!only_ws && !run.empty()) {
            const GravityBoxId anon =
                create_anon_child(GRAVITY_BOX_ANONYMOUS_BLOCK, box, GRAVITY_DISPLAY_BLOCK);
            for (const GravityBoxId id : run) append_box_child(tree, anon, id);
        }
        run.clear();
    };
    for (const GravityBoxId ch : old_children) {
        tree->boxes[ch].next_sibling = GRAVITY_BOX_INVALID;
        const BoxRecord& cb = tree->boxes[ch];
        if (cb.pseudo_kind == kSyntheticOutsideMarkerPseudoKind) {
            append_box_child(tree, box, ch);
            continue;
        }
        const bool is_block_level =
            !is_out_of_flow(cb) && cb.style.float_mode == GRAVITY_FLOAT_NONE &&
            cb.kind != GRAVITY_BOX_TEXT && !is_inline_display(cb.style.display);
        if (is_block_level) {
            flush_inline_run();
            append_box_child(tree, box, ch);
        } else if (is_out_of_flow(cb)) {
            if (!is_inline_display(cb.style.display)) flush_inline_run();
            append_box_child(tree, box, ch);
        } else {
            run.push_back(ch);
        }
    }
    flush_inline_run();
}

void wrap_mixed_inline_runs(GravityLayoutTree* tree, GravityBoxId root_box) {
    if (tree == nullptr || root_box == GRAVITY_BOX_INVALID) return;
    /* Iterative post-order traversal avoids stack overflow on arbitrarily deep DOM trees. */
    std::vector<GravityBoxId> order;
    order.reserve(tree->boxes.size());
    order.push_back(root_box);
    for (size_t oi = 0U; oi < order.size(); ++oi) {
        const GravityBoxId cur = order[oi];
        if (cur == GRAVITY_BOX_INVALID || cur >= tree->boxes.size()) continue;
        for (GravityBoxId ch = tree->boxes[cur].first_child;
             ch != GRAVITY_BOX_INVALID;
             ch = tree->boxes[ch].next_sibling) {
            order.push_back(ch);
        }
    }
    std::vector<GravityBoxId> extra_work;
    for (size_t ri = order.size(); ri > 0U; --ri) {
        wrap_mixed_inline_runs_node(tree, order[ri - 1U], extra_work);
        while (!extra_work.empty()) {
            const GravityBoxId next_box = extra_work.back();
            extra_work.pop_back();
            wrap_mixed_inline_runs_node(tree, next_box, extra_work);
        }
    }
}

struct HitOrder {
    int32_t stack_z = 0;
    uint32_t tree_order = 0U;
};

constexpr float kHitFilterUnitEps = 1.0F / static_cast<float>(GRAVITY_CSS_CHANNEL_MAX);
constexpr float kHitHalf = 0.5F;
constexpr float kHitClipDiagSqrt2 = 1.41421356F;

bool hit_point_in_rect(float x, float y, const GravityRect& r) noexcept {
    return x >= r.x && x <= r.x + r.width && y >= r.y && y <= r.y + r.height;
}

GravityRect hit_padding_box(const BoxRecord& b) noexcept {
    return GravityRect{
        b.border_box.x + b.border.left,
        b.border_box.y + b.border.top,
        std::max(0.0F, b.border_box.width - b.border.left - b.border.right),
        std::max(0.0F, b.border_box.height - b.border.top - b.border.bottom)};
}

GravityRect hit_overflow_clip_rect(const GravityLayoutTree* tree,
                                   GravityBoxId bid,
                                   const BoxRecord& b) noexcept {
    GravityRect r = hit_padding_box(b);
    const GravityComputedStyleExt* ex = box_ext(tree, bid);
    const bool uses_clip =
        (b.style.overflow_x == GRAVITY_OVERFLOW_CLIP || b.style.overflow_y == GRAVITY_OVERFLOW_CLIP ||
         (ex != nullptr && (ex->overflow_x == GRAVITY_OVERFLOW_CLIP || ex->overflow_y == GRAVITY_OVERFLOW_CLIP)));
    if (uses_clip && ex != nullptr && ex->has_overflow_clip_margin) {
        if (ex->overflow_clip_margin_box == GRAVITY_BOX_AREA_CONTENT_BOX) {
            r = b.content_box;
        } else if (ex->overflow_clip_margin_box == GRAVITY_BOX_AREA_BORDER_BOX) {
            r = b.border_box;
        }
        const float m = std::max(0.0F, ex->overflow_clip_margin_px);
        if (m > 0.0F) {
            r.x -= m;
            r.y -= m;
            r.width += m * 2.0F;
            r.height += m * 2.0F;
        }
    }
    return r;
}

bool hit_is_filter_active(const GravityCssFilter& f) noexcept {
    return f.blur_px > 0.0F || std::fabs(f.brightness - 1.0F) > kHitFilterUnitEps ||
           std::fabs(f.contrast - 1.0F) > kHitFilterUnitEps || f.grayscale > 0.0F ||
           std::fabs(f.opacity - 1.0F) > kHitFilterUnitEps || f.has_drop_shadow;
}

bool hit_is_stacking_context(const GravityLayoutTree* tree, GravityBoxId box) noexcept {
    const BoxRecord& b = tree->boxes[box];
    if (b.parent == GRAVITY_BOX_INVALID) return true;
    if (b.style.position == GRAVITY_POSITION_FIXED || b.style.position == GRAVITY_POSITION_STICKY) return true;
    if (b.style.position != GRAVITY_POSITION_STATIC && b.style.has_z_index) return true;
    if (b.parent != GRAVITY_BOX_INVALID) {
        const GravityBoxKind pk = tree->boxes[b.parent].kind;
        if ((pk == GRAVITY_BOX_FLEX || pk == GRAVITY_BOX_GRID) && b.style.has_z_index) return true;
    }
    if (b.style.opacity < 1.0F || b.style.transform.has_transform) return true;
    const GravityComputedStyleExt* ext =
        (tree->styles != nullptr) ? gravity_css_style_ext_for_node(tree->styles, b.dom_node) : nullptr;
    if (ext != nullptr) {
        if (ext->transform_3d.has_3d || ext->mix_blend_mode != GRAVITY_BLEND_NORMAL ||
            ext->isolate || ext->clip_path.kind != GRAVITY_CLIP_PATH_NONE ||
            ext->has_mask_gradient || hit_is_filter_active(ext->filter)) {
            return true;
        }
    }
    return false;
}

bool hit_point_in_clip_path(float x, float y, const GravityRect& r, const GravityCssClipPath& cp) noexcept {
    if (cp.kind == GRAVITY_CLIP_PATH_NONE) return true;
    if (r.width <= 0.0F || r.height <= 0.0F) return false;
    auto resolve_dim = [](float v, float basis) noexcept -> float {
        return v < 0.0F ? -v : (v * basis);
    };
    if (cp.kind == GRAVITY_CLIP_PATH_CIRCLE) {
        const float cx = r.x + cp.params[0] * r.width;
        const float cy = r.y + cp.params[1] * r.height;
        const float diag = std::hypot(r.width, r.height) / kHitClipDiagSqrt2;
        const float rad = resolve_dim(cp.params[2], diag);
        const float dx = x - cx;
        const float dy = y - cy;
        return (dx * dx + dy * dy) <= (rad * rad);
    }
    if (cp.kind == GRAVITY_CLIP_PATH_ELLIPSE) {
        const float cx = r.x + cp.params[0] * r.width;
        const float cy = r.y + cp.params[1] * r.height;
        const float rx = std::max(kHitFilterUnitEps, resolve_dim(cp.params[2], r.width));
        const float ry = std::max(kHitFilterUnitEps, resolve_dim(cp.params[3], r.height));
        const float nx = (x - cx) / rx;
        const float ny = (y - cy) / ry;
        return (nx * nx + ny * ny) <= 1.0F;
    }
    if (cp.kind == GRAVITY_CLIP_PATH_INSET) {
        const float top = resolve_dim(cp.params[0], r.height);
        const float right = resolve_dim(cp.params[1], r.width);
        const float bottom = resolve_dim(cp.params[2], r.height);
        const float left = resolve_dim(cp.params[3], r.width);
        const GravityRect inner{r.x + left, r.y + top, std::max(0.0F, r.width - left - right),
                                std::max(0.0F, r.height - top - bottom)};
        return hit_point_in_rect(x, y, inner);
    }
    if (cp.kind == GRAVITY_CLIP_PATH_POLYGON && cp.point_count >= 3U) {
        bool inside = false;
        const size_t n = cp.point_count;
        for (size_t i = 0U, j = n - 1U; i < n; j = i++) {
            const float xi = r.x + resolve_dim(cp.poly_xy[i * 2U + 0U], r.width);
            const float yi = r.y + resolve_dim(cp.poly_xy[i * 2U + 1U], r.height);
            const float xj = r.x + resolve_dim(cp.poly_xy[j * 2U + 0U], r.width);
            const float yj = r.y + resolve_dim(cp.poly_xy[j * 2U + 1U], r.height);
            const bool crosses = ((yi > y) != (yj > y));
            if (crosses) {
                const float x_int = xj + (y - yj) * (xi - xj) / ((yi - yj) != 0.0F ? (yi - yj) : kHitHalf);
                if (x < x_int) inside = !inside;
            }
        }
        return inside;
    }
    return true;
}

void hit_test_walk(const GravityLayoutTree* tree,
                   GravityBoxId root_box,
                   float x,
                   float y,
                   int32_t inherited_stack_z,
                   uint32_t& order_counter,
                   HitOrder& best_order,
                   GravityNodeId& best_node) noexcept {
    (void)inherited_stack_z;
    (void)order_counter;
    (void)best_order;
    if (tree == nullptr || root_box == GRAVITY_BOX_INVALID) return;

    struct HitWork {
        bool is_stacking_ctx = false;
        GravityBoxId box = GRAVITY_BOX_INVALID;
        GravityNodeId dom_node = GRAVITY_NODE_INVALID;
    };
    struct ScanFrame {
        GravityBoxId box = GRAVITY_BOX_INVALID;
        uint8_t lane = 0U; /* 0 = normal flow, 1 = float subtree, 2 = layer0 positioned subtree */
        size_t clip_depth = 0U;
    };
    struct ActiveClip {
        GravityRect rect{};
        bool is_positioned_cb = false;
    };
    struct SortItem {
        int32_t z = 0;
        uint32_t order = 0U;
        GravityBoxId box = GRAVITY_BOX_INVALID;
    };

    std::vector<HitWork> work_stack;
    work_stack.push_back(HitWork{true, root_box, GRAVITY_NODE_INVALID});

    while (!work_stack.empty()) {
        const HitWork top = work_stack.back();
        work_stack.pop_back();
        if (!top.is_stacking_ctx) {
            if (top.dom_node != GRAVITY_NODE_INVALID) {
                best_node = top.dom_node;
            }
            continue;
        }

        const BoxRecord& ctx = tree->boxes[top.box];
        if (ctx.kind == GRAVITY_BOX_NONE) continue;
        const GravityComputedStyleExt* ctx_ext =
            (tree->styles != nullptr) ? gravity_css_style_ext_for_node(tree->styles, ctx.dom_node) : nullptr;
        if (ctx_ext != nullptr && !hit_point_in_clip_path(x, y, ctx.border_box, ctx_ext->clip_path)) {
            continue;
        }

        const bool ctx_hit =
            (ctx.style.visibility == GRAVITY_VISIBILITY_VISIBLE && ctx.dom_node != GRAVITY_NODE_INVALID &&
             ctx.kind != GRAVITY_BOX_TEXT && hit_point_in_rect(x, y, ctx.border_box));

        const bool ctx_clips_overflow =
            (ctx.style.overflow_x != GRAVITY_OVERFLOW_VISIBLE ||
             ctx.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE);
        const bool point_inside_ctx_overflow =
            !ctx_clips_overflow || hit_point_in_rect(x, y, hit_overflow_clip_rect(tree, top.box, ctx));

        std::vector<SortItem> neg_z;
        std::vector<GravityNodeId> flow_hits;
        std::vector<GravityNodeId> float_hits;
        std::vector<HitWork> atomic_items;
        std::vector<HitWork> layer0_items;
        std::vector<SortItem> pos_z;
        std::vector<ActiveClip> clips;

        auto sort_hit_children_by_order = [&](GravityBoxKind parent_kind,
                                              std::vector<GravityBoxId>& kids) {
            if (parent_kind != GRAVITY_BOX_FLEX && parent_kind != GRAVITY_BOX_GRID) return;
            std::vector<size_t> flow_slots;
            std::vector<GravityBoxId> flow_ids;
            for (size_t i = 0U; i < kids.size(); ++i) {
                const BoxRecord& kr = tree->boxes[kids[i]];
                if (kr.style.position != GRAVITY_POSITION_ABSOLUTE &&
                    kr.style.position != GRAVITY_POSITION_FIXED) {
                    flow_slots.push_back(i);
                    flow_ids.push_back(kids[i]);
                }
            }
            if (flow_ids.size() <= 1U) return;
            std::stable_sort(flow_ids.begin(), flow_ids.end(), [&](GravityBoxId a, GravityBoxId b) {
                return tree->boxes[a].style.order < tree->boxes[b].style.order;
            });
            for (size_t i = 0U; i < flow_slots.size(); ++i) {
                kids[flow_slots[i]] = flow_ids[i];
            }
        };

        std::vector<GravityBoxId> ctx_direct_children;
        for (GravityBoxId ch = ctx.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
            ctx_direct_children.push_back(ch);
        }
        sort_hit_children_by_order(ctx.kind, ctx_direct_children);

        std::vector<ScanFrame> scan;
        for (size_t i = ctx_direct_children.size(); i > 0U; --i) {
            scan.push_back(ScanFrame{ctx_direct_children[i - 1U], 0U, 0U});
        }

        uint32_t seq = 0U;
        while (!scan.empty()) {
            const ScanFrame fr = scan.back();
            scan.pop_back();
            while (clips.size() > fr.clip_depth) {
                clips.pop_back();
            }

            const BoxRecord& b = tree->boxes[fr.box];
            if (b.kind == GRAVITY_BOX_NONE) continue;
            const uint32_t my_seq = ++seq;

            auto box_clipped_out = [&](const BoxRecord& rec) noexcept -> bool {
                if (!point_inside_ctx_overflow && rec.style.position != GRAVITY_POSITION_FIXED) {
                    return true;
                }
                if (rec.style.position == GRAVITY_POSITION_FIXED) return false;
                size_t start_idx = 0U;
                if (rec.style.position == GRAVITY_POSITION_ABSOLUTE) {
                    for (size_t ci = clips.size(); ci > 0U; --ci) {
                        if (clips[ci - 1U].is_positioned_cb) {
                            start_idx = ci - 1U;
                            break;
                        }
                    }
                    if (start_idx == 0U && !clips.empty() && !clips[0].is_positioned_cb) {
                        start_idx = clips.size();
                    }
                }
                for (size_t ci = start_idx; ci < clips.size(); ++ci) {
                    if (!hit_point_in_rect(x, y, clips[ci].rect)) return true;
                }
                return false;
            };

            const bool is_clipped_out = box_clipped_out(b);

            const bool is_atomic_flex_grid_item =
                (b.parent != GRAVITY_BOX_INVALID &&
                 (tree->boxes[b.parent].kind == GRAVITY_BOX_GRID ||
                  tree->boxes[b.parent].kind == GRAVITY_BOX_FLEX) &&
                 b.style.position != GRAVITY_POSITION_ABSOLUTE &&
                 b.style.position != GRAVITY_POSITION_FIXED);
            if (hit_is_stacking_context(tree, fr.box)) {
                if (!is_clipped_out) {
                    if (b.style.has_z_index && b.style.z_index < 0) {
                        neg_z.push_back(SortItem{b.style.z_index, my_seq, fr.box});
                    } else if (b.style.has_z_index && b.style.z_index > 0) {
                        pos_z.push_back(SortItem{b.style.z_index, my_seq, fr.box});
                    } else {
                        layer0_items.push_back(HitWork{true, fr.box, GRAVITY_NODE_INVALID});
                    }
                }
                continue;
            }
            if (is_atomic_flex_grid_item) {
                /* CSS Grid §5.5 / Flexbox §5.4: non-positioned grid/flex items paint
                 * atomically above floats and below positioned z-index:auto descendants. */
                if (!is_clipped_out) {
                    if (b.style.position != GRAVITY_POSITION_STATIC) {
                        layer0_items.push_back(HitWork{true, fr.box, GRAVITY_NODE_INVALID});
                    } else {
                        atomic_items.push_back(HitWork{true, fr.box, GRAVITY_NODE_INVALID});
                    }
                }
                continue;
            }

            uint8_t next_lane = fr.lane;
            if (fr.lane == 0U) {
                if (b.style.position != GRAVITY_POSITION_STATIC) {
                    next_lane = 2U;
                } else if (b.style.float_mode != GRAVITY_FLOAT_NONE) {
                    next_lane = 1U;
                }
            } else if (fr.lane == 1U && b.style.position != GRAVITY_POSITION_STATIC) {
                next_lane = 2U;
            }

            if (!is_clipped_out && b.style.visibility == GRAVITY_VISIBILITY_VISIBLE &&
                b.dom_node != GRAVITY_NODE_INVALID && b.kind != GRAVITY_BOX_TEXT &&
                hit_point_in_rect(x, y, b.border_box)) {
                if (next_lane == 2U) {
                    layer0_items.push_back(HitWork{false, GRAVITY_BOX_INVALID, b.dom_node});
                } else if (next_lane == 1U) {
                    float_hits.push_back(b.dom_node);
                } else {
                    flow_hits.push_back(b.dom_node);
                }
            }

            const bool child_clips =
                (b.style.overflow_x != GRAVITY_OVERFLOW_VISIBLE ||
                 b.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE);
            if (child_clips) {
                clips.push_back(ActiveClip{hit_overflow_clip_rect(tree, fr.box, b),
                                           b.style.position != GRAVITY_POSITION_STATIC});
            }
            const size_t child_clip_depth = clips.size();

            std::vector<GravityBoxId> children;
            for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
                children.push_back(ch);
            }
            sort_hit_children_by_order(b.kind, children);
            for (size_t i = children.size(); i > 0U; --i) {
                scan.push_back(ScanFrame{children[i - 1U], next_lane, child_clip_depth});
            }
        }

        auto cmp_desc = [](const SortItem& a, const SortItem& b) {
            if (a.z != b.z) return a.z > b.z;
            return a.order > b.order;
        };
        std::stable_sort(neg_z.begin(), neg_z.end(), cmp_desc);
        std::stable_sort(pos_z.begin(), pos_z.end(), cmp_desc);

        /* Push onto LIFO work stack in REVERSE CSS 2.2 Appendix E order */
        for (const auto& it : pos_z) {
            work_stack.push_back(HitWork{true, it.box, GRAVITY_NODE_INVALID});
        }
        for (size_t i = layer0_items.size(); i > 0U; --i) {
            work_stack.push_back(layer0_items[i - 1U]);
        }
        for (size_t i = atomic_items.size(); i > 0U; --i) {
            work_stack.push_back(atomic_items[i - 1U]);
        }
        for (size_t i = float_hits.size(); i > 0U; --i) {
            work_stack.push_back(HitWork{false, GRAVITY_BOX_INVALID, float_hits[i - 1U]});
        }
        for (size_t i = flow_hits.size(); i > 0U; --i) {
            work_stack.push_back(HitWork{false, GRAVITY_BOX_INVALID, flow_hits[i - 1U]});
        }
        for (const auto& it : neg_z) {
            work_stack.push_back(HitWork{true, it.box, GRAVITY_NODE_INVALID});
        }
        if (ctx_hit) {
            work_stack.push_back(HitWork{false, GRAVITY_BOX_INVALID, ctx.dom_node});
        }
    }
}

} /* namespace */

const GravityComputedStyleExt* box_ext(const GravityLayoutTree* tree, GravityBoxId box) noexcept {
    if (tree == nullptr || tree->styles == nullptr || box == GRAVITY_BOX_INVALID ||
        box >= tree->boxes.size()) {
        return nullptr;
    }
    if (!tree->synthetic_exts.empty()) {
        const auto sit = tree->synthetic_exts.find(box);
        if (sit != tree->synthetic_exts.end()) return &sit->second;
    }
    const GravityNodeId dn = tree->boxes[box].dom_node;
    if (dn == GRAVITY_NODE_INVALID) {
        return nullptr;
    }
    return gravity_css_style_ext_for_node(tree->styles, dn);
}

bool is_inline_display(GravityCssDisplay d) noexcept {
    return d == GRAVITY_DISPLAY_INLINE || d == GRAVITY_DISPLAY_INLINE_BLOCK ||
           d == GRAVITY_DISPLAY_INLINE_FLEX || d == GRAVITY_DISPLAY_INLINE_GRID ||
           d == GRAVITY_DISPLAY_INLINE_TABLE;
}

bool is_out_of_flow(const BoxRecord& b) noexcept {
    return b.style.position == GRAVITY_POSITION_ABSOLUTE ||
           b.style.position == GRAVITY_POSITION_FIXED;
}

bool establishes_bfc(const GravityLayoutTree* tree, const BoxRecord& b) noexcept {
    if (b.parent == GRAVITY_BOX_INVALID) return true;
    const GravityBoxId self_id =
        (tree != nullptr && !tree->boxes.empty() &&
         &b >= tree->boxes.data() && &b < tree->boxes.data() + tree->boxes.size())
            ? static_cast<GravityBoxId>(&b - tree->boxes.data())
            : GRAVITY_BOX_INVALID;
    const GravityComputedStyleExt* ex =
        (tree != nullptr && self_id != GRAVITY_BOX_INVALID)
            ? box_ext(tree, self_id)
            : ((tree != nullptr && tree->styles != nullptr && b.dom_node != GRAVITY_NODE_INVALID)
                   ? gravity_css_style_ext_for_node(tree->styles, b.dom_node)
                   : nullptr);
    /* CSS Contain 2 §3.2 / §3.4: layout and paint containment establish an independent BFC. */
    if (ex != nullptr &&
        (ex->contain_flags & (GRAVITY_CONTAIN_LAYOUT | GRAVITY_CONTAIN_PAINT)) != 0U) {
        return true;
    }
    /* CSS Display 3 §2: display: flow-root list-item establishes an independent BFC. */
    if (b.style.display == GRAVITY_DISPLAY_LIST_ITEM && tree != nullptr && tree->styles != nullptr &&
        b.dom_node != GRAVITY_NODE_INVALID &&
        gravity_css_display_is_flow_root_list_item(tree->styles, b.dom_node)) {
        return true;
    }
    /* CSS Box Alignment 3 §5.1: non-normal align-content establishes a BFC on block containers. */
    if (ex != nullptr && b.dom_node != GRAVITY_NODE_INVALID &&
        (b.kind == GRAVITY_BOX_BLOCK || b.kind == GRAVITY_BOX_INLINE_BLOCK) &&
        (ex->align_content_flags & GRAVITY_ALIGN_FLAG_NORMAL) == 0U) {
        return true;
    }
    /* CSS Multicol 1 §2 & §6.1: multi-column containers and column-span: all elements establish BFCs. */
    const bool is_multicol_box =
        (ex != nullptr &&
         (ex->column_count > 0U ||
          (ex->column_width.unit == GRAVITY_LEN_PX && ex->column_width.value > 0.0F)));
    if (ex != nullptr && (is_multicol_box || ex->column_span_all)) {
        return true;
    }
    /* CSS Overflow 4 §5.1: non-none line-clamp (on non-multicol block containers) and
     * continue: discard establish an independent BFC (flow-root), containing child margins. */
    if (!is_multicol_box &&
        (b.kind == GRAVITY_BOX_BLOCK || b.kind == GRAVITY_BOX_INLINE_BLOCK ||
         b.kind == GRAVITY_BOX_ANONYMOUS_BLOCK) &&
        ((ex != nullptr && ex->line_clamp > 0U) ||
         (tree != nullptr && tree->styles != nullptr && b.dom_node != GRAVITY_NODE_INVALID &&
          gravity_css_continue_is_discard(tree->styles, b.dom_node)))) {
        return true;
    }
    if (tree != nullptr && b.parent < tree->boxes.size()) {
        const GravityBoxKind pk = tree->boxes[b.parent].kind;
        if (pk == GRAVITY_BOX_FLEX || pk == GRAVITY_BOX_GRID) {
            return true;
        }
        /* CSS Writing Modes 4 §7.3: orthogonal flow roots establish an independent BFC. */
        const GravityComputedStyleExt* pex = box_ext(tree, b.parent);
        const bool self_vert = (ex != nullptr && is_vertical_writing_mode(ex->writing_mode));
        const bool par_vert = (pex != nullptr && is_vertical_writing_mode(pex->writing_mode));
        if (self_vert != par_vert) {
            return true;
        }
    }
    bool body_overflow_to_viewport = false;
    if (tree != nullptr && tree->document != nullptr && b.dom_node != GRAVITY_NODE_INVALID &&
        gravity_dom_node_local_name(tree->document, b.dom_node) == GRAVITY_ATOM_BODY &&
        b.parent < tree->boxes.size()) {
        const BoxRecord& pb = tree->boxes[b.parent];
        const GravityComputedStyleExt* pex = box_ext(tree, b.parent);
        const bool html_ov_vis =
            (pb.style.overflow_x == GRAVITY_OVERFLOW_VISIBLE &&
             pb.style.overflow_y == GRAVITY_OVERFLOW_VISIBLE &&
             (pex == nullptr || (pex->overflow_x == GRAVITY_OVERFLOW_VISIBLE &&
                                 pex->overflow_y == GRAVITY_OVERFLOW_VISIBLE)));
        if (html_ov_vis) body_overflow_to_viewport = true;
    }
    if (b.style.float_mode != GRAVITY_FLOAT_NONE || is_out_of_flow(b) ||
        (!body_overflow_to_viewport &&
         (b.style.overflow_x != GRAVITY_OVERFLOW_VISIBLE ||
          b.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE ||
          (ex != nullptr && (ex->overflow_x != GRAVITY_OVERFLOW_VISIBLE ||
                             ex->overflow_y != GRAVITY_OVERFLOW_VISIBLE)))) ||
        b.kind == GRAVITY_BOX_INLINE_BLOCK || b.kind == GRAVITY_BOX_FLEX ||
        b.kind == GRAVITY_BOX_GRID || b.kind == GRAVITY_BOX_TABLE ||
        b.kind == GRAVITY_BOX_TABLE_CELL ||
        b.style.display == GRAVITY_DISPLAY_INLINE_BLOCK ||
        b.style.display == GRAVITY_DISPLAY_FLOW_ROOT ||
        b.style.display == GRAVITY_DISPLAY_INLINE_FLEX ||
        b.style.display == GRAVITY_DISPLAY_INLINE_GRID ||
        b.style.display == GRAVITY_DISPLAY_INLINE_TABLE ||
        is_fieldset_element(tree, b.dom_node != GRAVITY_NODE_INVALID
                                      ? static_cast<GravityBoxId>(&b - tree->boxes.data())
                                      : GRAVITY_BOX_INVALID)) {
        return true;
    }
    return false;
}

GravityBoxId create_synthetic_box(GravityLayoutTree* tree,
                                  GravityBoxKind kind,
                                  const GravityComputedStyle& style) {
    const GravityBoxId id = create_box(tree, kind, GRAVITY_NODE_INVALID);
    tree->boxes[id].style = style;
    return id;
}

void insert_box_before(GravityLayoutTree* tree,
                       GravityBoxId parent,
                       GravityBoxId sibling_after,
                       GravityBoxId new_box) noexcept {
    if (tree == nullptr || parent == GRAVITY_BOX_INVALID || new_box == GRAVITY_BOX_INVALID) return;
    if (sibling_after == GRAVITY_BOX_INVALID) {
        append_box_child(tree, parent, new_box);
        return;
    }
    BoxRecord& p = tree->boxes[parent];
    if (p.first_child == sibling_after) {
        tree->boxes[new_box].parent = parent;
        tree->boxes[new_box].next_sibling = p.first_child;
        p.first_child = new_box;
        if (p.last_child == GRAVITY_BOX_INVALID) p.last_child = new_box;
        return;
    }
    GravityBoxId prev = p.first_child;
    while (prev != GRAVITY_BOX_INVALID && tree->boxes[prev].next_sibling != sibling_after) {
        prev = tree->boxes[prev].next_sibling;
    }
    if (prev == GRAVITY_BOX_INVALID) {
        append_box_child(tree, parent, new_box);
        return;
    }
    tree->boxes[new_box].parent = parent;
    tree->boxes[new_box].next_sibling = sibling_after;
    tree->boxes[prev].next_sibling = new_box;
}

void remove_box_from_parent(GravityLayoutTree* tree,
                            GravityBoxId parent,
                            GravityBoxId target) noexcept {
    if (tree == nullptr || parent == GRAVITY_BOX_INVALID || target == GRAVITY_BOX_INVALID) return;
    BoxRecord& p = tree->boxes[parent];
    GravityBoxId prev = GRAVITY_BOX_INVALID;
    for (GravityBoxId ch = p.first_child; ch != GRAVITY_BOX_INVALID;
         ch = tree->boxes[ch].next_sibling) {
        if (ch == target) {
            const GravityBoxId next = tree->boxes[ch].next_sibling;
            if (prev == GRAVITY_BOX_INVALID) {
                p.first_child = next;
            } else {
                tree->boxes[prev].next_sibling = next;
            }
            if (p.last_child == target) p.last_child = prev;
            tree->boxes[target].parent = GRAVITY_BOX_INVALID;
            tree->boxes[target].next_sibling = GRAVITY_BOX_INVALID;
            return;
        }
        prev = ch;
    }
}

float resolve_box_prop_px(const GravityLayoutTree* tree,
                          GravityBoxId box,
                          std::string_view prop_name,
                          GravityCssLength len,
                          float basis_px,
                          float fallback_px) noexcept {
    if (len.unit == GRAVITY_LEN_CALC && tree != nullptr && tree->styles != nullptr &&
        box != GRAVITY_BOX_INVALID && box < tree->boxes.size() &&
        tree->boxes[box].dom_node != GRAVITY_NODE_INVALID && basis_px >= 0.0F) {
        GravityCssCalcContext cctx{};
        cctx.viewport_width_px = tree->options.viewport_width_px;
        cctx.viewport_height_px = tree->options.viewport_height_px;
        cctx.font_px = tree->boxes[box].style.font_size_px;
        cctx.percentage_basis_px = basis_px;
        GravityCssLength eval_res{};
        if (gravity_css_eval_calc_for_property(tree->styles, tree->boxes[box].dom_node,
                                               prop_name.data(), prop_name.size(),
                                               &cctx, &eval_res) &&
            eval_res.unit == GRAVITY_LEN_PX) {
            return eval_res.value;
        }
    }
    return resolve_length_px(len, basis_px, fallback_px);
}

float resolve_length_px(GravityCssLength len, float basis_px, float fallback_px) noexcept {
    switch (len.unit) {
        case GRAVITY_LEN_PX: return len.value;
        case GRAVITY_LEN_PERCENT: return (len.value / kPercentDiv) * basis_px;
        case GRAVITY_LEN_CALC: return len.value + (len.percent / kPercentDiv) * basis_px;
        default: return fallback_px;
    }
}

float clamp_dimension_box(const GravityLayoutTree* tree,
                          GravityBoxId box,
                          bool is_width,
                          float val,
                          GravityCssLength min_l,
                          GravityCssLength max_l,
                          float basis_px,
                          const IntrinsicSizes* intr_opt) noexcept {
    IntrinsicSizes local_intr{};
    const IntrinsicSizes* intr = intr_opt;
    auto ensure_intr = [&]() {
        if (intr == nullptr && tree != nullptr && box != GRAVITY_BOX_INVALID) {
            local_intr = compute_intrinsic_sizes(tree, box, tree->options, true, false);
            intr = &local_intr;
        }
    };
    const float axis_chrome =
        (tree != nullptr && box != GRAVITY_BOX_INVALID &&
         tree->boxes[box].style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
            ? (is_width ? (tree->boxes[box].padding.left + tree->boxes[box].padding.right +
                           tree->boxes[box].border.left + tree->boxes[box].border.right)
                        : (tree->boxes[box].padding.top + tree->boxes[box].padding.bottom +
                           tree->boxes[box].border.top + tree->boxes[box].border.bottom))
            : 0.0F;
    const float raw_chrome =
        (tree != nullptr && box != GRAVITY_BOX_INVALID)
            ? (is_width ? (tree->boxes[box].padding.left + tree->boxes[box].border.left +
                           tree->boxes[box].padding.right + tree->boxes[box].border.right)
                        : (tree->boxes[box].padding.top + tree->boxes[box].border.top +
                           tree->boxes[box].padding.bottom + tree->boxes[box].border.bottom))
            : 0.0F;
    const GravityComputedStyleExt* ex =
        (tree != nullptr && box != GRAVITY_BOX_INVALID) ? box_ext(tree, box) : nullptr;
    const uint8_t min_slot = is_width ? static_cast<uint8_t>(GRAVITY_CALCSIZE_SLOT_MIN_WIDTH)
                                      : static_cast<uint8_t>(GRAVITY_CALCSIZE_SLOT_MIN_HEIGHT);
    const uint8_t max_slot = is_width ? static_cast<uint8_t>(GRAVITY_CALCSIZE_SLOT_MAX_WIDTH)
                                      : static_cast<uint8_t>(GRAVITY_CALCSIZE_SLOT_MAX_HEIGHT);
    const bool has_cs_min =
        (ex != nullptr && tree->styles != nullptr && tree->boxes[box].dom_node != GRAVITY_NODE_INVALID &&
         (ex->calc_size_mask & static_cast<uint8_t>(1U << min_slot)) != 0U);
    const bool has_cs_max =
        (ex != nullptr && tree->styles != nullptr && tree->boxes[box].dom_node != GRAVITY_NODE_INVALID &&
         (ex->calc_size_mask & static_cast<uint8_t>(1U << max_slot)) != 0U);
    auto eval_lim = [&](GravityCssLength l, std::string_view prop, float cur_val, bool has_cs, uint8_t cs_slot) {
        constexpr float kClampPctEps = 1e-4F;
        float content_res = cur_val;
        if (l.unit == GRAVITY_LEN_PX ||
            (l.unit == GRAVITY_LEN_CALC && basis_px >= 0.0F) ||
            (l.unit == GRAVITY_LEN_CALC && std::fabs(l.percent) <= kClampPctEps) ||
            (l.unit == GRAVITY_LEN_PERCENT && basis_px >= 0.0F)) {
            const float resolved = resolve_box_prop_px(tree, box, prop, l, basis_px, cur_val);
            content_res = std::max(0.0F, resolved - axis_chrome);
        } else if (l.unit == GRAVITY_LEN_MIN_CONTENT) {
            if (is_width) ensure_intr();
            content_res = (intr != nullptr)
                              ? std::max(0.0F, intr->min_content_width - raw_chrome)
                              : cur_val;
        } else if (l.unit == GRAVITY_LEN_MAX_CONTENT) {
            if (is_width) ensure_intr();
            content_res = (intr != nullptr)
                              ? std::max(0.0F, intr->max_content_width - raw_chrome)
                              : cur_val;
        } else if (l.unit == GRAVITY_LEN_FIT_CONTENT) {
            if (is_width) ensure_intr();
            if (intr != nullptr) {
                const float min_v = std::max(0.0F, intr->min_content_width - raw_chrome);
                const float max_v = std::max(min_v, intr->max_content_width - raw_chrome);
                float avail_v =
                    (basis_px > 0.0F)
                        ? std::max(0.0F, basis_px - raw_chrome -
                                             (is_width ? (tree->boxes[box].margin.left +
                                                          tree->boxes[box].margin.right)
                                                       : (tree->boxes[box].margin.top +
                                                          tree->boxes[box].margin.bottom)))
                        : max_v;
                GravityCssLength fc_lim{};
                if (tree != nullptr && tree->styles != nullptr &&
                    tree->boxes[box].dom_node != GRAVITY_NODE_INVALID &&
                    gravity_css_fit_content_limit(tree->styles, tree->boxes[box].dom_node, cs_slot,
                                                  &fc_lim)) {
                    const float lim_px =
                        resolve_box_prop_px(tree, box, prop, fc_lim, basis_px, max_v);
                    avail_v = std::max(0.0F, lim_px - axis_chrome);
                }
                content_res = std::max(min_v, std::min(max_v, avail_v));
            }
        } else if (l.unit == GRAVITY_LEN_STRETCH || (has_cs && l.unit == GRAVITY_LEN_AUTO)) {
            if (basis_px > 0.0F && tree != nullptr && box != GRAVITY_BOX_INVALID) {
                const BoxRecord& b = tree->boxes[box];
                float eff_ms = is_width ? b.margin.left : b.margin.top;
                float eff_me = is_width ? b.margin.right : b.margin.bottom;
                if (l.unit == GRAVITY_LEN_STRETCH) {
                    compute_stretch_effective_margins(tree, box, is_width, eff_ms, eff_me, eff_ms, eff_me);
                }
                const float pad_brd_mrg =
                    is_width ? (b.padding.left + b.padding.right + b.border.left + b.border.right +
                                eff_ms + eff_me)
                             : (b.padding.top + b.padding.bottom + b.border.top + b.border.bottom +
                                eff_ms + eff_me);
                content_res = std::max(0.0F, basis_px - pad_brd_mrg);
            } else if (l.unit == GRAVITY_LEN_AUTO) {
                if (is_width) ensure_intr();
                content_res = (intr != nullptr)
                                  ? std::max(0.0F, intr->max_content_width - raw_chrome)
                                  : cur_val;
            }
        }
        if (has_cs) {
            const float basis_in = content_res + axis_chrome;
            float cs_out = basis_in;
            if (gravity_css_eval_calc_size_slot(tree->styles, tree->boxes[box].dom_node, cs_slot,
                                                basis_in, std::max(0.0F, basis_px), &cs_out)) {
                return std::max(0.0F, cs_out - axis_chrome);
            }
        }
        return content_res;
    };
    if (has_cs_max ||
        (max_l.unit != GRAVITY_LEN_NONE && max_l.unit != GRAVITY_LEN_AUTO &&
         (is_width || basis_px > 0.0F ||
          (max_l.unit != GRAVITY_LEN_PERCENT && max_l.unit != GRAVITY_LEN_CALC)))) {
        val = std::min(val, eval_lim(max_l, is_width ? "max-width" : "max-height", val, has_cs_max, max_slot));
    }
    if (has_cs_min || (min_l.unit != GRAVITY_LEN_NONE && min_l.unit != GRAVITY_LEN_AUTO)) {
        val = std::max(val, eval_lim(min_l, is_width ? "min-width" : "min-height", val, has_cs_min, min_slot));
    }
    return std::max(0.0F, val);
}

float clamp_dimension(float val, GravityCssLength min_l, GravityCssLength max_l, float basis_px) noexcept {
    return clamp_dimension_box(nullptr, GRAVITY_BOX_INVALID, true, val, min_l, max_l, basis_px,
                               nullptr);
}

GravityEdgeSizes resolve_edges_px(const GravityCssEdges& edges, float basis_px) noexcept {
    GravityEdgeSizes out{};
    out.top = resolve_length_px(edges.top, basis_px, 0.0F);
    out.right = resolve_length_px(edges.right, basis_px, 0.0F);
    out.bottom = resolve_length_px(edges.bottom, basis_px, 0.0F);
    out.left = resolve_length_px(edges.left, basis_px, 0.0F);
    return out;
}

/* CSS Sizing 4 §4.1.2: along the containing block's block axis, child margins that collapse
   through a non-BFC parent's zero-border/zero-padding edges do not reduce stretch-fit size. */
void compute_stretch_effective_margins(const GravityLayoutTree* tree,
                                       GravityBoxId box,
                                       bool is_width,
                                       float raw_m_start,
                                       float raw_m_end,
                                       float& out_m_start,
                                       float& out_m_end) noexcept {
    out_m_start = raw_m_start;
    out_m_end = raw_m_end;
    if (tree == nullptr || box == GRAVITY_BOX_INVALID || box >= tree->boxes.size()) return;
    const BoxRecord& b = tree->boxes[box];
    if (is_out_of_flow(b) || b.style.float_mode != GRAVITY_FLOAT_NONE) return;
    if (b.parent == GRAVITY_BOX_INVALID || b.parent >= tree->boxes.size()) return;
    const BoxRecord& par = tree->boxes[b.parent];
    if (par.kind != GRAVITY_BOX_BLOCK ||
        is_out_of_flow(par) ||
        par.style.float_mode != GRAVITY_FLOAT_NONE ||
        par.style.display == GRAVITY_DISPLAY_FLOW_ROOT ||
        par.style.display == GRAVITY_DISPLAY_INLINE_BLOCK ||
        par.style.display == GRAVITY_DISPLAY_FLEX ||
        par.style.display == GRAVITY_DISPLAY_INLINE_FLEX ||
        par.style.display == GRAVITY_DISPLAY_GRID ||
        par.style.display == GRAVITY_DISPLAY_INLINE_GRID ||
        par.style.overflow_x != GRAVITY_OVERFLOW_VISIBLE ||
        par.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE) {
        return;
    }
    const GravityComputedStyleExt* pex = box_ext(tree, b.parent);
    const GravityCssWritingMode par_wm =
        (pex != nullptr) ? pex->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
    const bool par_vert = is_vertical_writing_mode(par_wm);
    /* Block-axis margin collapsing only applies on the parent's block axis! */
    if (is_width != par_vert) return;

    /* Check whether `box` is first / last in-flow child of `par`. */
    bool is_first = true;
    bool is_last = true;
    bool seen_self = false;
    for (GravityBoxId ch = par.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
        const BoxRecord& cb = tree->boxes[ch];
        if (is_out_of_flow(cb) || cb.style.float_mode != GRAVITY_FLOAT_NONE ||
            cb.style.display == GRAVITY_DISPLAY_NONE) {
            continue;
        }
        if (ch == box) {
            seen_self = true;
        } else if (!seen_self) {
            is_first = false;
        } else {
            is_last = false;
            break;
        }
    }
    if (!seen_self) return;

    if (!par_vert) {
        /* horizontal-tb: block-start = top (raw_m_start), block-end = bottom (raw_m_end). */
        if (is_first && par.border.top <= 0.0F && par.padding.top <= 0.0F) out_m_start = 0.0F;
        if (is_last && par.border.bottom <= 0.0F && par.padding.bottom <= 0.0F) out_m_end = 0.0F;
    } else if (is_vertical_rl_order(par_wm)) {
        /* vertical-rl / sideways-rl: block-start = right (raw_m_end), block-end = left (raw_m_start). */
        if (is_first && par.border.right <= 0.0F && par.padding.right <= 0.0F) out_m_end = 0.0F;
        if (is_last && par.border.left <= 0.0F && par.padding.left <= 0.0F) out_m_start = 0.0F;
    } else {
        /* vertical-lr / sideways-lr: block-start = left (raw_m_start), block-end = right (raw_m_end). */
        if (is_first && par.border.left <= 0.0F && par.padding.left <= 0.0F) out_m_start = 0.0F;
        if (is_last && par.border.right <= 0.0F && par.padding.right <= 0.0F) out_m_end = 0.0F;
    }
}

/* CSS Overflow 3 §2.2: include transformed child bounding boxes and clip unreachable
   scrollable overflow opposite the container's scroll-origin direction. */
void apply_transformed_scrollable_overflow(GravityLayoutTree* tree,
                                           GravityBoxId container,
                                           float content_width,
                                           float content_height,
                                           bool is_flex_container) noexcept {
    if (tree == nullptr || container == GRAVITY_BOX_INVALID || container >= tree->boxes.size()) return;
    BoxRecord& cbox = tree->boxes[container];
    if (cbox.style.overflow_x == GRAVITY_OVERFLOW_VISIBLE &&
        cbox.style.overflow_y == GRAVITY_OVERFLOW_VISIBLE) {
        return;
    }
    bool any_transformed_child = false;
    for (GravityBoxId ch = cbox.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
        const BoxRecord& cb = tree->boxes[ch];
        if (cb.style.display == GRAVITY_DISPLAY_NONE) continue;
        const GravityComputedStyleExt* cex = box_ext(tree, ch);
        if (cb.style.transform.has_transform ||
            (cex != nullptr && (cex->transform_3d.has_3d || cex->has_scale || cex->has_rotate ||
                                cex->transform_3d.has_pct_translate))) {
            any_transformed_child = true;
            break;
        }
    }
    if (!any_transformed_child) return;

    const GravityComputedStyleExt* pex = box_ext(tree, container);
    const GravityCssWritingMode wm =
        (pex != nullptr) ? pex->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
    const bool vertical = is_vertical_writing_mode(wm);
    const bool rtl = (cbox.style.direction == GRAVITY_DIRECTION_RTL);
    bool scroll_to_top = vertical && ((wm == GRAVITY_WM_SIDEWAYS_LR) ? !rtl : rtl);
    bool scroll_to_left = (!vertical && rtl) || is_vertical_rl_order(wm);
    if (is_flex_container) {
        const bool fd_is_row = (cbox.style.flex_direction == GRAVITY_FLEX_ROW ||
                                cbox.style.flex_direction == GRAVITY_FLEX_ROW_REVERSE);
        const bool fd_rev = (cbox.style.flex_direction == GRAVITY_FLEX_ROW_REVERSE ||
                             cbox.style.flex_direction == GRAVITY_FLEX_COLUMN_REVERSE);
        const bool flex_main_vert = (fd_is_row == vertical);
        if (fd_rev) {
            if (flex_main_vert) scroll_to_top = !scroll_to_top;
            else scroll_to_left = !scroll_to_left;
        }
        if (cbox.style.flex_wrap == GRAVITY_FLEX_WRAP_REVERSE) {
            if (flex_main_vert) scroll_to_left = !scroll_to_left;
            else scroll_to_top = !scroll_to_top;
        }
    }

    const float px0 = cbox.content_box.x - cbox.padding.left;
    const float py0 = cbox.content_box.y - cbox.padding.top;
    const float pad_w = content_width + cbox.padding.left + cbox.padding.right;
    const float pad_h = content_height + cbox.padding.top + cbox.padding.bottom;
    const float px1 = px0 + pad_w;
    const float py1 = py0 + pad_h;

    float reach_w = pad_w;
    float reach_h = pad_h;
    for (GravityBoxId ch = cbox.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
        const BoxRecord& cb = tree->boxes[ch];
        if (cb.style.display == GRAVITY_DISPLAY_NONE) continue;
        const GravityRect& r = cb.border_box;
        float min_x = r.x, max_x = r.x + r.width;
        float min_y = r.y, max_y = r.y + r.height;
        if (cb.style.transform.has_transform) {
            const GravityCssTransform2D& tf = cb.style.transform;
            const GravityComputedStyleExt* cex = box_ext(tree, ch);
            constexpr float kDefaultTransformOriginRatio = 0.5F;
            const float ox = r.x + ((cex != nullptr && cex->has_transform_origin)
                                        ? (cex->transform_origin_x_px + r.width * cex->transform_origin_x_pct)
                                        : (r.width * kDefaultTransformOriginRatio));
            const float oy = r.y + ((cex != nullptr && cex->has_transform_origin)
                                        ? (cex->transform_origin_y_px + r.height * cex->transform_origin_y_pct)
                                        : (r.height * kDefaultTransformOriginRatio));
            const float xs[2] = {r.x - ox, (r.x + r.width) - ox};
            const float ys[2] = {r.y - oy, (r.y + r.height) - oy};
            min_x = 1.0e30F;
            max_x = -1.0e30F;
            min_y = 1.0e30F;
            max_y = -1.0e30F;
            for (int ix = 0; ix < 2; ++ix) {
                for (int iy = 0; iy < 2; ++iy) {
                    const float tx = ox + tf.a * xs[ix] + tf.c * ys[iy] + tf.tx;
                    const float ty = oy + tf.b * xs[ix] + tf.d * ys[iy] + tf.ty;
                    min_x = std::min(min_x, tx);
                    max_x = std::max(max_x, tx);
                    min_y = std::min(min_y, ty);
                    max_y = std::max(max_y, ty);
                }
            }
        }
        if (scroll_to_left) {
            reach_w = std::max(reach_w, px1 - min_x);
        } else {
            reach_w = std::max(reach_w, max_x - px0);
        }
        if (scroll_to_top) {
            reach_h = std::max(reach_h, py1 - min_y);
        } else {
            reach_h = std::max(reach_h, max_y - py0);
        }
    }
    cbox.scroll_width = std::max(content_width, reach_w);
    cbox.scroll_height = std::max(content_height, reach_h);
}

GravityEdgeSizes resolve_box_edges_px(const GravityLayoutTree* tree,
                                      GravityBoxId box,
                                      bool is_margin,
                                      float basis_px) noexcept {
    if (tree == nullptr || box == GRAVITY_BOX_INVALID || box >= tree->boxes.size()) {
        return GravityEdgeSizes{};
    }
    const GravityCssEdges& edges =
        is_margin ? tree->boxes[box].style.margin : tree->boxes[box].style.padding;
    GravityEdgeSizes out{};
    out.top = resolve_box_prop_px(tree, box, is_margin ? "margin-top" : "padding-top",
                                  edges.top, basis_px, 0.0F);
    out.right = resolve_box_prop_px(tree, box, is_margin ? "margin-right" : "padding-right",
                                    edges.right, basis_px, 0.0F);
    out.bottom = resolve_box_prop_px(tree, box, is_margin ? "margin-bottom" : "padding-bottom",
                                     edges.bottom, basis_px, 0.0F);
    out.left = resolve_box_prop_px(tree, box, is_margin ? "margin-left" : "padding-left",
                                   edges.left, basis_px, 0.0F);
    return out;
}

void update_border_box_from_content(BoxRecord& b) noexcept {
    b.border_box.x = b.content_box.x - b.padding.left - b.border.left;
    b.border_box.y = b.content_box.y - b.padding.top - b.border.top;
    b.border_box.width =
        b.content_box.width + b.padding.left + b.padding.right + b.border.left + b.border.right;
    b.border_box.height =
        b.content_box.height + b.padding.top + b.padding.bottom + b.border.top + b.border.bottom;
}

void shift_box_subtree(GravityLayoutTree* tree, GravityBoxId root_box, float dx, float dy) noexcept {
    if (tree == nullptr || root_box == GRAVITY_BOX_INVALID || (dx == 0.0F && dy == 0.0F)) return;
    /* Iterative subtree shift avoids stack overflow on arbitrarily deep box trees while using
     * an inline fixed buffer fast-path and exception-guarded heap spill for noexcept safety. */
    constexpr size_t kInlineShiftStackCap = 64U;
    std::array<GravityBoxId, kInlineShiftStackCap> inline_stk{};
    size_t inline_top = 0U;
    std::vector<GravityBoxId> spill_stk;
    inline_stk[inline_top++] = root_box;
    while (inline_top > 0U || !spill_stk.empty()) {
        GravityBoxId box = GRAVITY_BOX_INVALID;
        if (!spill_stk.empty()) {
            box = spill_stk.back();
            spill_stk.pop_back();
        } else {
            box = inline_stk[--inline_top];
        }
        if (box == GRAVITY_BOX_INVALID || box >= tree->boxes.size()) continue;
        BoxRecord& b = tree->boxes[box];
        b.content_box.x += dx;
        b.content_box.y += dy;
        b.border_box.x += dx;
        b.border_box.y += dy;
        if (b.has_static_pos) {
            b.static_pos_x += dx;
            b.static_pos_y += dy;
        }
        if (b.has_inline_frags) {
            b.inline_first_frag.x += dx;
            b.inline_first_frag.y += dy;
            b.inline_last_frag.x += dx;
            b.inline_last_frag.y += dy;
        }
        for (GravityRect& ifr : b.inline_line_frags) {
            ifr.x += dx;
            ifr.y += dy;
        }
        if (b.has_oof_cb_override) {
            b.oof_cb_rect.x += dx;
            b.oof_cb_rect.y += dy;
        }
        if (b.has_oof_align_rect) {
            b.oof_align_rect.x += dx;
            b.oof_align_rect.y += dy;
        }
        for (auto& tf : b.text_line_frags) {
            tf.content_box.x += dx;
            tf.content_box.y += dy;
        }
        if (!tree->multicol_projections.empty()) {
            auto mcit = tree->multicol_projections.find(box);
            if (mcit != tree->multicol_projections.end() && mcit->second.active) {
                mcit->second.content_rect.x += dx;
                mcit->second.content_rect.y += dy;
                mcit->second.strip_origin_b += (mcit->second.is_vert ? dx : dy);
                mcit->second.col_start_b += (mcit->second.is_vert ? dx : dy);
            }
        }
        for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
            if (inline_top < kInlineShiftStackCap) {
                inline_stk[inline_top++] = ch;
            } else {
                try {
                    spill_stk.push_back(ch);
                } catch (...) {
                    return;
                }
            }
        }
    }
}

/* CSS Text 3 §4.1.2 / §8.2 & Unicode General Category Cf/Cc: zero-width default-ignorable
 * format controls and non-whitespace control characters contribute 0 advance and 0 spacing units. */
bool is_zero_width_format_box_cp(uint32_t cp) noexcept {
    constexpr uint32_t kAsciiSpaceCp = 0x0020U;
    constexpr uint32_t kAsciiDelCp = 0x007FU;
    constexpr uint32_t kC1ControlEndCp = 0x009FU;
    constexpr uint32_t kSoftHyphenCp = 0x00ADU;
    constexpr uint32_t kArabicLetterMarkCp = 0x061CU;
    constexpr uint32_t kZwFormatStartCp = 0x200BU;
    constexpr uint32_t kZwFormatEndCp = 0x200FU;
    constexpr uint32_t kBidiEmbedStartCp = 0x202AU;
    constexpr uint32_t kBidiEmbedEndCp = 0x202EU;
    constexpr uint32_t kWordJoinerStartCp = 0x2060U;
    constexpr uint32_t kWordJoinerEndCp = 0x206FU;
    constexpr uint32_t kBomCp = 0xFEFFU;
    constexpr uint32_t kInterlinearStartCp = 0xFFF9U;
    constexpr uint32_t kInterlinearEndCp = 0xFFFBU;
    if (cp < kAsciiSpaceCp) {
        return cp != static_cast<uint32_t>('\t') && cp != static_cast<uint32_t>('\n') &&
               cp != static_cast<uint32_t>('\f') && cp != static_cast<uint32_t>('\r');
    }
    if (cp >= kAsciiDelCp && cp <= kC1ControlEndCp) return true;
    return cp == kSoftHyphenCp || cp == kArabicLetterMarkCp ||
           (cp >= kZwFormatStartCp && cp <= kZwFormatEndCp) ||
           (cp >= kBidiEmbedStartCp && cp <= kBidiEmbedEndCp) ||
           (cp >= kWordJoinerStartCp && cp <= kWordJoinerEndCp) ||
           cp == kBomCp ||
           (cp >= kInterlinearStartCp && cp <= kInterlinearEndCp);
}

bool text_has_visible_ls_cp(std::string_view sv) noexcept {
    size_t i = 0U;
    while (i < sv.size()) {
        size_t step = 1U;
        const uint32_t cp = decode_box_utf8(sv, i, &step);
        if (!is_zero_width_format_box_cp(cp) && !is_unicode_combining_mark_cp(cp)) {
            return true;
        }
        i += step;
    }
    return false;
}

bool font_is_explicit_non_ahem(const GravityComputedStyleExt* ex) noexcept {
    if (ex == nullptr || ex->font_family[0] == '\0') return true;
    constexpr float kAhemSquarePitchMinRatio = 0.95F;
    if (ex->loaded_font_ch_ratio > 0.0F) {
        return ex->loaded_font_ch_ratio < kAhemSquarePitchMinRatio;
    }
    const std::string low = ascii_lower_str(std::string_view(ex->font_family));
    return low.find("ahem") == std::string::npos;
}

GravityTextMetrics measure_text(const GravityLayoutOptions& opts,
                                std::string_view text,
                                float font_size_px,
                                uint16_t font_weight,
                                float letter_spacing_px,
                                float word_spacing_px,
                                bool force_default_metrics,
                                float override_advance_em,
                                const GravityComputedStyleExt* style_ext) noexcept {
    GravityTextMetrics tm{};
    constexpr float kAhemSquarePitchMinRatio = 0.95F;
    bool use_default_for_non_ahem = false;
    const bool has_family_port = (opts.text_port.measure_text_family != nullptr);
    /* Only apply monospace ch-ratio override when no family-aware port is active or font is Ahem-pitch. */
    if (override_advance_em > 0.0F && (!has_family_port || override_advance_em >= kAhemSquarePitchMinRatio)) {
        auto is_eaw = [](uint32_t cp) noexcept -> bool {
            return (cp >= 0x1100U && cp <= 0x115FU) ||
                   (cp >= 0x2E80U && cp <= 0x303EU) ||
                   (cp >= 0x3040U && cp <= 0xA4CFU) ||
                   (cp >= 0xAC00U && cp <= 0xD7A3U) ||
                   (cp >= 0xF900U && cp <= 0xFAFFU) ||
                   (cp >= 0xFE10U && cp <= 0xFE19U) ||
                   (cp >= 0xFE30U && cp <= 0xFE6FU) ||
                   (cp >= 0xFF01U && cp <= 0xFF60U) ||
                   (cp >= 0xFFE0U && cp <= 0xFFE6U) ||
                   (cp >= 0x20000U && cp <= 0x2FFFDU) ||
                   (cp >= 0x30000U && cp <= 0x3FFFDU);
        };
        float em_total = 0.0F;
        for (size_t i = 0U; i < text.size();) {
            const uint8_t b = static_cast<uint8_t>(text[i]);
            uint32_t cp = b;
            size_t step = 1U;
            if ((b & 0x80U) == 0U) {
                step = 1U;
            } else if ((b & 0xE0U) == 0xC0U && i + 1U < text.size()) {
                cp = (static_cast<uint32_t>(b & 0x1FU) << 6U) |
                     static_cast<uint32_t>(static_cast<uint8_t>(text[i + 1U]) & 0x3FU);
                step = 2U;
            } else if ((b & 0xF0U) == 0xE0U && i + 2U < text.size()) {
                cp = (static_cast<uint32_t>(b & 0x0FU) << 12U) |
                     (static_cast<uint32_t>(static_cast<uint8_t>(text[i + 1U]) & 0x3FU) << 6U) |
                     static_cast<uint32_t>(static_cast<uint8_t>(text[i + 2U]) & 0x3FU);
                step = 3U;
            } else if ((b & 0xF8U) == 0xF0U && i + 3U < text.size()) {
                cp = (static_cast<uint32_t>(b & 0x07U) << 18U) |
                     (static_cast<uint32_t>(static_cast<uint8_t>(text[i + 1U]) & 0x3FU) << 12U) |
                     (static_cast<uint32_t>(static_cast<uint8_t>(text[i + 2U]) & 0x3FU) << 6U) |
                     static_cast<uint32_t>(static_cast<uint8_t>(text[i + 3U]) & 0x3FU);
                step = 4U;
            }
            if (!is_zero_width_format_box_cp(cp) && !is_unicode_combining_mark_cp(cp)) {
                em_total += is_eaw(cp) ? 1.0F : override_advance_em;
            }
            i += step;
        }
        const float bold_scale = (font_weight >= static_cast<uint16_t>(kMinWeightBold))
                                     ? (kBoldScaleNum / kBoldScaleDen)
                                     : 1.0F;
        tm.width_px = em_total * font_size_px * bold_scale;
        tm.ascent_px = font_size_px * static_cast<float>(GRAVITY_AHEM_ASCENT_NUM) /
                       static_cast<float>(GRAVITY_AHEM_ASCENT_DEN);
        tm.descent_px = font_size_px - tm.ascent_px;
    } else {
        std::string stripped_buf;
        std::string_view measure_sv = text;
        bool maybe_has_zw = false;
        for (const char ch : text) {
            const auto ub = static_cast<uint8_t>(ch);
            if ((ub < static_cast<uint8_t>(' ') && ch != '\t' && ch != '\n' && ch != '\f' && ch != '\r') ||
                ub >= static_cast<uint8_t>(0x7FU)) {
                maybe_has_zw = true;
                break;
            }
        }
        if (maybe_has_zw) {
            bool any_stripped = false;
            size_t si = 0U;
            while (si < text.size()) {
                size_t step = 1U;
                const uint32_t cp = decode_box_utf8(text, si, &step);
                if (is_zero_width_format_box_cp(cp)) {
                    if (!any_stripped) {
                        stripped_buf.reserve(text.size());
                        stripped_buf.append(text.data(), si);
                        any_stripped = true;
                    }
                } else if (any_stripped) {
                    stripped_buf.append(text.data() + si, step);
                }
                si += step;
            }
            if (any_stripped) {
                measure_sv = stripped_buf;
            }
        }
        if (force_default_metrics && opts.text_port.measure_text != nullptr) {
            constexpr float kProbeFontPx = 10.0F;
            constexpr char kProbeChar = 'a';
            const GravityTextMetrics probe = opts.text_port.measure_text(
                &kProbeChar, 1U, kProbeFontPx, GRAVITY_CSS_FONT_WEIGHT_NORMAL, opts.text_port.user_ctx);
            use_default_for_non_ahem = (probe.width_px >= kProbeFontPx * kAhemSquarePitchMinRatio);
        }
        if (!use_default_for_non_ahem && opts.text_port.measure_text_family != nullptr) {
            const char* fam = (style_ext != nullptr && style_ext->font_family[0] != '\0')
                                  ? style_ext->font_family
                                  : nullptr;
            const size_t fam_len = (fam != nullptr) ? std::strlen(fam) : 0U;
            const bool ital = (style_ext != nullptr && style_ext->font_italic);
            tm = opts.text_port.measure_text_family(measure_sv.data(), measure_sv.size(), font_size_px,
                                                    font_weight, fam, fam_len, ital, opts.text_port.user_ctx);
        } else if (!use_default_for_non_ahem && opts.text_port.measure_text != nullptr) {
            tm = opts.text_port.measure_text(measure_sv.data(), measure_sv.size(), font_size_px, font_weight,
                                             opts.text_port.user_ctx);
        } else {
            tm = gravity_layout_default_measure_text(measure_sv.data(), measure_sv.size(), font_size_px, font_weight);
        }
    }
    if (letter_spacing_px != 0.0F || word_spacing_px != 0.0F) {
        size_t cp_count = 0U;
        size_t space_count = 0U;
        for (size_t i = 0U; i < text.size();) {
            size_t step = 1U;
            const uint32_t cp = decode_box_utf8(text, i, &step);
            if (cp == static_cast<uint32_t>(' ') || cp == static_cast<uint32_t>('\t')) ++space_count;
            if (!is_zero_width_format_box_cp(cp) && !is_unicode_combining_mark_cp(cp)) {
                ++cp_count;
            }
            i += step;
        }
        if (cp_count > 1U && letter_spacing_px != 0.0F) {
            tm.width_px += letter_spacing_px * static_cast<float>(cp_count - 1U);
        }
        if (space_count > 0U && word_spacing_px != 0.0F) {
            tm.width_px += word_spacing_px * static_cast<float>(space_count);
        }
    }
    return tm;
}

/* Resolves the percentage containing-block height from a pre-resolved ancestor (e.g. stretched flex cross size). */
float resolve_pre_resolved_anc_height_pct_base(const GravityLayoutTree* tree, GravityBoxId leaf) noexcept {
    float mult = 1.0F;
    for (GravityBoxId anc = tree->boxes[leaf].parent; anc != GRAVITY_BOX_INVALID;
         anc = tree->boxes[anc].parent) {
        const BoxRecord& ab = tree->boxes[anc];
        if (ab.oof_height_pre_resolved && ab.style.height.unit == GRAVITY_LEN_PX) {
            const GravityEdgeSizes ap = resolve_edges_px(ab.style.padding, 0.0F);
            const GravityEdgeSizes abr = resolve_edges_px(ab.style.border_width, 0.0F);
            float ch = ab.style.height.value;
            if (ab.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
                ch = std::max(0.0F, ch - (ap.top + ap.bottom + abr.top + abr.bottom));
            }
            return std::max(0.0F, ch * mult);
        }
        if (ab.style.height.unit == GRAVITY_LEN_PERCENT) {
            mult *= (ab.style.height.value / kPercentDiv);
            continue;
        }
        break;
    }
    return -1.0F;
}

constexpr size_t kMaxIntrinsicRecursionDepth = 128U;

IntrinsicSizes compute_intrinsic_sizes_impl(const GravityLayoutTree* tree,
                                            GravityBoxId box,
                                            const GravityLayoutOptions& opts,
                                            bool ignore_specified_width,
                                            bool clamp_root_min_max,
                                            size_t depth) {
    IntrinsicSizes res{};
    if (tree == nullptr || box == GRAVITY_BOX_INVALID || depth > kMaxIntrinsicRecursionDepth) return res;
    const BoxRecord& b = tree->boxes[box];
    const GravityComputedStyleExt* ex = box_ext(tree, box);
    const float ls = ex != nullptr ? ex->letter_spacing_px : 0.0F;
    const float ws = ex != nullptr ? ex->word_spacing_px : 0.0F;

    if (b.kind == GRAVITY_BOX_TEXT) {
        if (ex != nullptr && is_vertical_writing_mode(ex->writing_mode)) {
            const float lw = std::max(0.0F, b.style.line_height_px);
            float avail_vert_h = 0.0F;
            for (GravityBoxId anc = b.parent; anc != GRAVITY_BOX_INVALID; anc = tree->boxes[anc].parent) {
                const BoxRecord& ab = tree->boxes[anc];
                if (ab.kind == GRAVITY_BOX_INLINE) continue;
                const GravityComputedStyleExt* aex = box_ext(tree, anc);
                if (aex == nullptr || !is_vertical_writing_mode(aex->writing_mode)) break;
                const GravityEdgeSizes apad = resolve_edges_px(ab.style.padding, 0.0F);
                const GravityEdgeSizes abrd = resolve_edges_px(ab.style.border_width, 0.0F);
                const float v_pad = apad.top + apad.bottom + abrd.top + abrd.bottom;
                if (ab.style.height.unit == GRAVITY_LEN_PX) {
                    avail_vert_h = std::max(
                        1.0F, ab.style.height.value -
                                  ((ab.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) ? v_pad : 0.0F));
                } else if (ab.style.height.unit == GRAVITY_LEN_PERCENT ||
                           ab.style.height.unit == GRAVITY_LEN_CALC) {
                    float pct_basis = -1.0F;
                    if (is_out_of_flow(ab)) {
                        if (ab.has_oof_cb_override && ab.oof_cb_rect.height > 0.0F) {
                            pct_basis = ab.oof_cb_rect.height;
                        } else if (ab.style.position == GRAVITY_POSITION_FIXED) {
                            pct_basis = opts.viewport_height_px;
                        } else {
                            bool found_cb = false;
                            for (GravityBoxId cb_id = ab.parent; cb_id != GRAVITY_BOX_INVALID;
                                 cb_id = tree->boxes[cb_id].parent) {
                                const BoxRecord& cbr = tree->boxes[cb_id];
                                if (cbr.style.position == GRAVITY_POSITION_STATIC &&
                                    !cbr.style.transform.has_transform) {
                                    continue;
                                }
                                found_cb = true;
                                if (cbr.style.height.unit == GRAVITY_LEN_PX) {
                                    const GravityEdgeSizes cp = resolve_edges_px(cbr.style.padding, 0.0F);
                                    const GravityEdgeSizes cb_b = resolve_edges_px(cbr.style.border_width, 0.0F);
                                    const float cbh =
                                        (cbr.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                            ? std::max(0.0F, cbr.style.height.value - cb_b.top - cb_b.bottom)
                                            : (cbr.style.height.value + cp.top + cp.bottom);
                                    pct_basis = std::max(0.0F, cbh);
                                } else if (cbr.border_box.height > 0.0F) {
                                    pct_basis = std::max(0.0F, cbr.border_box.height - cbr.border.top - cbr.border.bottom);
                                }
                                break;
                            }
                            if (!found_cb) {
                                pct_basis = opts.viewport_height_px;
                            }
                        }
                    } else {
                        pct_basis = resolve_pre_resolved_anc_height_pct_base(tree, anc);
                        if (pct_basis < 0.0F) {
                            float mult = 1.0F;
                            for (GravityBoxId cb_id = ab.parent; cb_id != GRAVITY_BOX_INVALID;
                                 cb_id = tree->boxes[cb_id].parent) {
                                const BoxRecord& cbr = tree->boxes[cb_id];
                                if (cbr.style.height.unit == GRAVITY_LEN_PX) {
                                    const GravityEdgeSizes cp = resolve_edges_px(cbr.style.padding, 0.0F);
                                    const GravityEdgeSizes cb_b = resolve_edges_px(cbr.style.border_width, 0.0F);
                                    float cbh = cbr.style.height.value;
                                    if (cbr.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
                                        cbh = std::max(0.0F, cbh - cp.top - cp.bottom - cb_b.top - cb_b.bottom);
                                    }
                                    pct_basis = std::max(0.0F, cbh * mult);
                                    break;
                                }
                                if (cbr.style.height.unit == GRAVITY_LEN_PERCENT) {
                                    mult *= (cbr.style.height.value / kPercentDiv);
                                    if (cbr.parent == GRAVITY_BOX_INVALID) {
                                        pct_basis = std::max(0.0F, opts.viewport_height_px * mult);
                                        break;
                                    }
                                    continue;
                                }
                                break;
                            }
                        }
                    }
                    if (pct_basis > 0.0F) {
                        const float raw_h =
                            (ab.style.height.unit == GRAVITY_LEN_PERCENT)
                                ? (pct_basis * (ab.style.height.value / kPercentDiv))
                                : (ab.style.height.value + pct_basis * (ab.style.height.percent / kPercentDiv));
                        avail_vert_h = std::max(
                            1.0F, raw_h - ((ab.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) ? v_pad : 0.0F));
                    }
                } else if (ab.style.position == GRAVITY_POSITION_ABSOLUTE &&
                           ab.style.inset.top.unit == GRAVITY_LEN_PX &&
                           ab.style.inset.bottom.unit == GRAVITY_LEN_PX &&
                           ab.has_oof_cb_override && ab.oof_cb_rect.height > 0.0F) {
                    avail_vert_h = std::max(1.0F, ab.oof_cb_rect.height - ab.style.inset.top.value -
                                                      ab.style.inset.bottom.value - v_pad);
                }
                break;
            }
            if (avail_vert_h > 0.0F && !b.text.empty()) {
                const bool non_ahem = font_is_explicit_non_ahem(ex);
                size_t cols = 1U;
                float cur_len = 0.0F;
                size_t ti = 0U;
                constexpr float kVertWrapEps = 1.0e-3F;
                while (ti < b.text.size()) {
                    const bool had_sp = (ti > 0U && is_ascii_space(b.text[ti]));
                    while (ti < b.text.size() && is_ascii_space(b.text[ti])) ++ti;
                    const size_t s = ti;
                    while (ti < b.text.size() && !is_ascii_space(b.text[ti])) ++ti;
                    if (ti > s) {
                        const std::string_view word(b.text.data() + s, ti - s);
                        const float ww =
                            measure_text(opts, word, b.style.font_size_px, b.style.font_weight, ls, ws, non_ahem,
                                         ex != nullptr ? ex->loaded_font_ch_ratio : 0.0F, ex)
                                .width_px;
                        const float sp_w =
                            (cur_len > 0.0F && had_sp)
                                ? measure_text(opts, " ", b.style.font_size_px, b.style.font_weight, ls, 0.0F,
                                               non_ahem, ex != nullptr ? ex->loaded_font_ch_ratio : 0.0F, ex)
                                      .width_px
                                : 0.0F;
                        if (cur_len > 0.0F && cur_len + sp_w + ww > avail_vert_h + kVertWrapEps) {
                            ++cols;
                            cur_len = ww;
                        } else {
                            cur_len += sp_w + ww;
                        }
                    }
                }
                const float tot_lw = lw * static_cast<float>(cols);
                return IntrinsicSizes{tot_lw, tot_lw};
            }
            return IntrinsicSizes{lw, lw};
        }
        const bool non_ahem = font_is_explicit_non_ahem(ex);
        const float wf_ch = (ex != nullptr) ? ex->loaded_font_ch_ratio : 0.0F;
        const bool break_all = (ex != nullptr &&
                                (ex->word_break_break_all ||
                                 ex->word_break == GRAVITY_WORD_BREAK_BREAK_ALL ||
                                 ex->word_break == GRAVITY_WORD_BREAK_BREAK_WORD ||
                                 ex->overflow_wrap == GRAVITY_OVERFLOW_WRAP_ANYWHERE));
        const bool keep_all = (ex != nullptr && ex->word_break == GRAVITY_WORD_BREAK_KEEP_ALL);
        const bool allow_shy = (ex == nullptr || ex->hyphens != GRAVITY_HYPHENS_NONE);
        const bool no_soft_wrap =
            (b.style.white_space == GRAVITY_WHITE_SPACE_NOWRAP ||
             b.style.white_space == GRAVITY_WHITE_SPACE_PRE ||
             (ex != nullptr && ex->text_wrap == GRAVITY_TEXT_WRAP_NOWRAP));
        const GravityCssWhiteSpaceCollapse intr_wsc =
            (ex != nullptr) ? ex->white_space_collapse : GRAVITY_WS_COLLAPSE_INHERIT_SHORTHAND;
        const bool is_break_sp = (intr_wsc == GRAVITY_WS_COLLAPSE_BREAK_SPACES);
        const bool hang_other_sp = !no_soft_wrap && !is_break_sp;
        /* CSS Text 3 §4.1.3: under collapsible white-space (normal/pre-line), trailing collapsible
         * ASCII spaces and Zs separators hang/trim together; under pre-wrap, preserved ASCII spaces
         * before forced breaks/end-of-block hang conditionally and ARE included in max-content. */
        const bool trim_ascii_in_max_content = !ws_preserves_spaces(b.style.white_space, intr_wsc);
        auto measure_line_excluding_hanging = [&](std::string_view sv) -> float {
            const size_t vis_len = hang_other_sp
                                       ? trim_trailing_hanging_spaces_len(sv, trim_ascii_in_max_content)
                                       : sv.size();
            return (vis_len > 0U)
                       ? measure_text(opts, sv.substr(0U, vis_len), b.style.font_size_px,
                                      b.style.font_weight, ls, ws, non_ahem, wf_ch, ex)
                             .width_px
                       : 0.0F;
        };
        const float full_w = measure_line_excluding_hanging(b.text);
        res.max_content_width = full_w;
        if (b.style.white_space == GRAVITY_WHITE_SPACE_PRE ||
            b.style.white_space == GRAVITY_WHITE_SPACE_PRE_WRAP ||
            b.style.white_space == GRAVITY_WHITE_SPACE_PRE_LINE) {
            float max_line_w = 0.0F;
            size_t ls_pos = 0U;
            while (ls_pos <= b.text.size()) {
                const size_t nl = b.text.find('\n', ls_pos);
                const size_t le = (nl == std::string::npos) ? b.text.size() : nl;
                const float lw = measure_line_excluding_hanging(
                    std::string_view(b.text.data() + ls_pos, le - ls_pos));
                max_line_w = std::max(max_line_w, lw);
                if (nl == std::string::npos) break;
                ls_pos = nl + 1U;
            }
            res.max_content_width = max_line_w;
            if (b.style.white_space == GRAVITY_WHITE_SPACE_PRE || no_soft_wrap) {
                res.min_content_width = max_line_w;
                return res;
            }
        }
        if (no_soft_wrap) {
            /* CSS Text 3 §4.1.1 / CSS Sizing 3 §5.1: white-space:nowrap collapses and trims leading/trailing
               spaces at line/block boundaries; min-content width excludes outer trimmable spaces so
               shrink-to-fit inline-blocks (e.g. <button>) maintain min_content_width <= max_content_width. */
            size_t lead_nw = 0U;
            while (lead_nw < b.text.size() && is_ascii_space(b.text[lead_nw])) ++lead_nw;
            size_t trail_nw = b.text.size();
            while (trail_nw > lead_nw && is_ascii_space(b.text[trail_nw - 1U])) --trail_nw;
            res.min_content_width =
                (trail_nw > lead_nw)
                    ? measure_text(opts, std::string_view(b.text.data() + lead_nw, trail_nw - lead_nw),
                                   b.style.font_size_px, b.style.font_weight, ls, ws, non_ahem, wf_ch, ex)
                          .width_px
                    : 0.0F;
            if (trim_ascii_in_max_content && (ls != 0.0F || ws != 0.0F)) {
                res.max_content_width = res.min_content_width;
            }
            return res;
        }
        float max_word = 0.0F;
        size_t i = 0U;
        while (i < b.text.size()) {
            while (i < b.text.size() && is_ascii_space(b.text[i])) ++i;
            const size_t s = i;
            bool ended_shy = false;
            while (i < b.text.size() && !is_ascii_space(b.text[i])) {
                const uint8_t ch = static_cast<uint8_t>(b.text[i]);
                if (break_all) {
                    if (i > s) break;
                    size_t step = 1U;
                    uint32_t cur_cp = decode_box_utf8(b.text, i, &step);
                    i += step;
                    while (i < b.text.size() && !is_ascii_space(b.text[i])) {
                        size_t nstep = 1U;
                        const uint32_t ncp = decode_box_utf8(b.text, i, &nstep);
                        if (!is_uax14_glue_box_cp(cur_cp) && !is_uax14_glue_box_cp(ncp)) break;
                        i += nstep;
                        cur_cp = ncp;
                    }
                    break;
                }
                if (ch == '-') {
                    ++i;
                    break;
                }
                size_t cp_step = 1U;
                const uint32_t cp = decode_box_utf8(b.text, i, &cp_step);
                if (allow_shy && cp == static_cast<uint32_t>(GRAVITY_UNICODE_SOFT_HYPHEN)) {
                    i += cp_step;
                    ended_shy = true;
                    break;
                }
                if (!keep_all && cp >= kCjkRadicalsStart && cp <= kCjkCompatEnd) {
                    if (i > s) break;
                    i += cp_step;
                    break;
                }
                i += cp_step;
            }
            if (i > s) {
                float ww =
                    measure_text(opts, std::string_view(b.text).substr(s, i - s),
                                 b.style.font_size_px, b.style.font_weight, ls, ws, non_ahem, wf_ch, ex)
                        .width_px;
                if (ended_shy) {
                    ww += measure_text(opts, "-", b.style.font_size_px, b.style.font_weight,
                                       ls, ws, non_ahem, wf_ch, ex)
                              .width_px;
                }
                max_word = std::max(max_word, ww);
            }
        }
        res.min_content_width = max_word;
        return res;
    }

    const GravityEdgeSizes pad = resolve_edges_px(b.style.padding, 0.0F);
    const GravityEdgeSizes brd = resolve_edges_px(b.style.border_width, 0.0F);
    const float chrome = (b.kind == GRAVITY_BOX_TABLE && b.style.border_collapse == GRAVITY_BORDER_COLLAPSE_COLLAPSE)
                             ? (brd.left + brd.right)
                             : (pad.left + pad.right + brd.left + brd.right);
    constexpr float kIntrinsicCalcEps = 1e-4F;
    auto eval_nonpct_min_width_bound = [&](GravityCssLength l, float fallback_val) noexcept -> float {
        if (l.unit == GRAVITY_LEN_PX ||
            (l.unit == GRAVITY_LEN_CALC && std::fabs(l.percent) <= kIntrinsicCalcEps)) {
            const float px = std::max(0.0F, l.value);
            return (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) ? px : (px + chrome);
        }
        return fallback_val;
    };
    auto eval_nonpct_max_width_bound = [&](GravityCssLength l, float fallback_val) noexcept -> float {
        if (l.unit == GRAVITY_LEN_PX) {
            const float px = std::max(0.0F, l.value);
            return (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) ? px : (px + chrome);
        }
        return fallback_val;
    };
    const float min_bw = eval_nonpct_min_width_bound(b.style.min_width, chrome);
    const float max_bw =
        std::max(min_bw, eval_nonpct_max_width_bound(b.style.max_width, std::numeric_limits<float>::infinity()));

    const bool has_cs_width =
        (ex != nullptr && tree->styles != nullptr && b.dom_node != GRAVITY_NODE_INVALID &&
         b.style.width.unit != GRAVITY_LEN_NONE &&
         (ex->calc_size_mask & static_cast<uint8_t>(1U << GRAVITY_CALCSIZE_SLOT_WIDTH)) != 0U);
    auto apply_calc_size_and_clamp_width = [&](IntrinsicSizes cur_res) noexcept -> IntrinsicSizes {
        if (ignore_specified_width || b.kind == GRAVITY_BOX_TABLE_CELL) return cur_res;
        const bool is_bb = (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX);
        auto eval_slot_bw = [&](uint8_t cs_slot, float intr_border_min, float intr_border_max,
                                bool& out_applied, float& out_border_w) noexcept {
            out_applied = false;
            if (ex == nullptr || tree->styles == nullptr || b.dom_node == GRAVITY_NODE_INVALID ||
                (ex->calc_size_mask & static_cast<uint8_t>(1U << cs_slot)) == 0U) {
                return;
            }
            GravityCssLength raw_bw{};
            bool raw_any = false;
            if (!gravity_css_calc_size_basis(tree->styles, b.dom_node, cs_slot, &raw_bw, &raw_any)) {
                return;
            }
            float basis_px = 0.0F;
            if (!raw_any) {
                const bool use_min = (raw_bw.unit == GRAVITY_LEN_MIN_CONTENT);
                const float intr_b = use_min ? intr_border_min : intr_border_max;
                const float intr_box = is_bb ? intr_b : std::max(0.0F, intr_b - chrome);
                if (raw_bw.unit == GRAVITY_LEN_PX ||
                    (raw_bw.unit == GRAVITY_LEN_CALC && std::fabs(raw_bw.percent) <= kIntrinsicCalcEps)) {
                    basis_px = std::max(0.0F, raw_bw.value);
                } else if (raw_bw.unit == GRAVITY_LEN_PERCENT ||
                           (raw_bw.unit == GRAVITY_LEN_CALC && std::fabs(raw_bw.percent) > kIntrinsicCalcEps)) {
                    return;
                } else {
                    basis_px = intr_box;
                }
            }
            float cs_out = basis_px;
            if (!gravity_css_eval_calc_size_slot(tree->styles, b.dom_node, cs_slot,
                                                 basis_px, 0.0F, &cs_out)) {
                return;
            }
            out_applied = true;
            out_border_w = is_bb ? std::max(chrome, cs_out) : (std::max(0.0F, cs_out) + chrome);
        };

        if (has_cs_width) {
            bool ap_min = false, ap_max = false;
            float cs_min = cur_res.min_content_width;
            float cs_max = cur_res.max_content_width;
            eval_slot_bw(static_cast<uint8_t>(GRAVITY_CALCSIZE_SLOT_WIDTH),
                         cur_res.min_content_width, cur_res.min_content_width, ap_min, cs_min);
            eval_slot_bw(static_cast<uint8_t>(GRAVITY_CALCSIZE_SLOT_WIDTH),
                         cur_res.max_content_width, cur_res.max_content_width, ap_max, cs_max);
            if (ap_min && ap_max) {
                cur_res.min_content_width = cs_min;
                cur_res.max_content_width = std::max(cs_min, cs_max);
            }
        }
        if (clamp_root_min_max) {
            float eff_min_bw = min_bw;
            if (b.style.min_width.unit == GRAVITY_LEN_MIN_CONTENT) {
                eff_min_bw = std::max(eff_min_bw, cur_res.min_content_width);
            } else if (b.style.min_width.unit == GRAVITY_LEN_MAX_CONTENT ||
                       b.style.min_width.unit == GRAVITY_LEN_FIT_CONTENT) {
                eff_min_bw = std::max(eff_min_bw, cur_res.max_content_width);
            }
            {
                bool ap_mn = false;
                float cs_mn = eff_min_bw;
                eval_slot_bw(static_cast<uint8_t>(GRAVITY_CALCSIZE_SLOT_MIN_WIDTH),
                             cur_res.min_content_width, cur_res.max_content_width, ap_mn, cs_mn);
                if (ap_mn) eff_min_bw = std::max(chrome, cs_mn);
            }
            float eff_max_bw = max_bw;
            if (b.style.max_width.unit == GRAVITY_LEN_MIN_CONTENT) {
                eff_max_bw = std::min(eff_max_bw, cur_res.min_content_width);
            } else if (b.style.max_width.unit == GRAVITY_LEN_MAX_CONTENT ||
                       b.style.max_width.unit == GRAVITY_LEN_FIT_CONTENT) {
                eff_max_bw = std::min(eff_max_bw, cur_res.max_content_width);
            }
            {
                bool ap_mx = false;
                float cs_mx = eff_max_bw;
                eval_slot_bw(static_cast<uint8_t>(GRAVITY_CALCSIZE_SLOT_MAX_WIDTH),
                             cur_res.min_content_width, cur_res.max_content_width, ap_mx, cs_mx);
                if (ap_mx) eff_max_bw = std::min(max_bw, cs_mx);
            }
            if (!has_cs_width && b.style.width.unit == GRAVITY_LEN_PX) {
                const float fixed_bw = is_bb ? b.style.width.value : (b.style.width.value + chrome);
                cur_res.min_content_width = fixed_bw;
                cur_res.max_content_width = fixed_bw;
            }
            eff_max_bw = std::max(eff_min_bw, eff_max_bw);
            cur_res.min_content_width = std::max(eff_min_bw, std::min(cur_res.min_content_width, eff_max_bw));
            cur_res.max_content_width = std::max(eff_min_bw, std::min(cur_res.max_content_width, eff_max_bw));
        }
        return cur_res;
    };

    if (b.kind == GRAVITY_BOX_TABLE) {
        IntrinsicSizes tbl_res = compute_table_intrinsic_sizes(tree, box, opts);
        if (has_cs_width || (ex != nullptr &&
            (ex->calc_size_mask & static_cast<uint8_t>((1U << GRAVITY_CALCSIZE_SLOT_MIN_WIDTH) |
                                                       (1U << GRAVITY_CALCSIZE_SLOT_MAX_WIDTH))) != 0U)) {
            return apply_calc_size_and_clamp_width(tbl_res);
        }
        if (!ignore_specified_width && clamp_root_min_max) {
            float eff_min_bw = std::max(min_bw, tbl_res.min_content_width);
            if (b.style.min_width.unit == GRAVITY_LEN_MIN_CONTENT) {
                eff_min_bw = std::max(eff_min_bw, tbl_res.min_content_width);
            } else if (b.style.min_width.unit == GRAVITY_LEN_MAX_CONTENT ||
                       b.style.min_width.unit == GRAVITY_LEN_FIT_CONTENT) {
                eff_min_bw = std::max(eff_min_bw, tbl_res.max_content_width);
            }
            const float eff_max_bw = std::max(eff_min_bw, max_bw);
            tbl_res.min_content_width = eff_min_bw;
            tbl_res.max_content_width = std::max(eff_min_bw, std::min(tbl_res.max_content_width, eff_max_bw));
        }
        return tbl_res;
    }

    if (!ignore_specified_width && !has_cs_width && b.kind != GRAVITY_BOX_TABLE_CELL &&
        b.style.width.unit == GRAVITY_LEN_PX) {
        const bool has_cs_minmax =
            (ex != nullptr &&
             (ex->calc_size_mask &
              static_cast<uint8_t>((1U << GRAVITY_CALCSIZE_SLOT_MIN_WIDTH) |
                                   (1U << GRAVITY_CALCSIZE_SLOT_MAX_WIDTH))) != 0U);
        if (!has_cs_minmax) {
            const float raw_bw = (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                     ? std::max(chrome, b.style.width.value)
                                     : (b.style.width.value + chrome);
            const float bw = clamp_root_min_max ? std::max(min_bw, std::min(raw_bw, max_bw)) : raw_bw;
            return IntrinsicSizes{bw, bw};
        }
    }
    if (b.kind == GRAVITY_BOX_GRID) {
        IntrinsicSizes g_res = compute_grid_intrinsic_sizes(tree, box, opts);
        if (!ignore_specified_width && clamp_root_min_max) {
            float eff_min_bw = min_bw;
            if (b.style.min_width.unit == GRAVITY_LEN_MIN_CONTENT) {
                eff_min_bw = std::max(eff_min_bw, g_res.min_content_width);
            } else if (b.style.min_width.unit == GRAVITY_LEN_MAX_CONTENT ||
                       b.style.min_width.unit == GRAVITY_LEN_FIT_CONTENT) {
                eff_min_bw = std::max(eff_min_bw, g_res.max_content_width);
            }
            const float eff_max_bw = std::max(eff_min_bw, max_bw);
            g_res.min_content_width = std::max(eff_min_bw, std::min(g_res.min_content_width, eff_max_bw));
            g_res.max_content_width = std::max(eff_min_bw, std::min(g_res.max_content_width, eff_max_bw));
        }
        return g_res;
    }
    if (b.has_intrinsic_hint) {
        float iw_c = b.intrinsic_hint_w;
        const float eff_ratio =
            (ex != nullptr && ex->has_aspect_ratio && ex->aspect_ratio > 0.0F)
                ? ex->aspect_ratio
                : ((b.has_intrinsic_ratio && b.intrinsic_hint_w > 0.0F && b.intrinsic_hint_h > 0.0F)
                       ? (b.intrinsic_hint_w / b.intrinsic_hint_h)
                       : 0.0F);
        const auto needs_pre_h_base = [&](GravityCssLength len) noexcept -> bool {
            return len.unit == GRAVITY_LEN_PERCENT ||
                   (len.unit == GRAVITY_LEN_CALC && std::fabs(len.percent) > kIntrinsicCalcEps);
        };
        float pre_h_pct_base = -1.0F;
        if (b.style.width.unit == GRAVITY_LEN_AUTO && eff_ratio > 0.0F &&
            (needs_pre_h_base(b.style.height) || needs_pre_h_base(b.style.min_height) ||
             needs_pre_h_base(b.style.max_height))) {
            pre_h_pct_base = resolve_pre_resolved_anc_height_pct_base(tree, box);
        }
        const auto can_resolve_pre_h = [&](GravityCssLength len) noexcept -> bool {
            return len.unit == GRAVITY_LEN_PX ||
                   (len.unit == GRAVITY_LEN_CALC && std::fabs(len.percent) <= kIntrinsicCalcEps) ||
                   (needs_pre_h_base(len) && pre_h_pct_base >= 0.0F);
        };
        if (b.style.width.unit == GRAVITY_LEN_AUTO && eff_ratio > 0.0F &&
            (can_resolve_pre_h(b.style.height) || can_resolve_pre_h(b.style.min_height) ||
             can_resolve_pre_h(b.style.max_height))) {
            const float v_pad_brd = resolve_edges_px(b.style.padding, 0.0F).top +
                                    resolve_edges_px(b.style.padding, 0.0F).bottom +
                                    resolve_edges_px(b.style.border_width, 0.0F).top +
                                    resolve_edges_px(b.style.border_width, 0.0F).bottom;
            const float resolved_pct_b = (pre_h_pct_base >= 0.0F) ? pre_h_pct_base : 0.0F;
            const bool is_bb_h = (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX);
            auto to_content_h = [&](GravityCssLength len, float fallback_h) noexcept -> float {
                if (!can_resolve_pre_h(len)) return fallback_h;
                const float raw_v = resolve_length_px(len, resolved_pct_b, fallback_h);
                return is_bb_h ? std::max(0.0F, raw_v - v_pad_brd) : std::max(0.0F, raw_v);
            };
            float h_c = can_resolve_pre_h(b.style.height)
                            ? to_content_h(b.style.height, b.intrinsic_hint_h)
                            : b.intrinsic_hint_h;
            const float max_hc = to_content_h(b.style.max_height, std::numeric_limits<float>::infinity());
            const float min_hc = to_content_h(b.style.min_height, 0.0F);
            h_c = std::max(min_hc, std::min(h_c, max_hc));
            if (can_resolve_pre_h(b.style.height) || std::fabs(h_c - b.intrinsic_hint_h) > kIntrinsicCalcEps) {
                iw_c = h_c * eff_ratio;
            }
        }
        const float raw_iw = iw_c + chrome;
        const float iw = (!has_cs_width && clamp_root_min_max)
                             ? std::max(min_bw, std::min(raw_iw, max_bw))
                             : raw_iw;
        const bool is_non_comp_input =
            (tree->document != nullptr && b.dom_node != GRAVITY_NODE_INVALID &&
             gravity_dom_node_local_name(tree->document, b.dom_node) == GRAVITY_ATOM_INPUT &&
             [&]() {
                 std::string_view tp;
                 if (!get_dom_attr_ci(tree->document, b.dom_node, "type", tp)) return false;
                 const std::string tl = ascii_lower_str(tp);
                 return tl == "button" || tl == "submit" || tl == "reset";
             }());
        const bool no_expl_min_w = (ex == nullptr || !ex->has_explicit_min_width);
        const float min_iw =
            ((!ignore_specified_width || !is_non_comp_input) &&
             !is_non_comp_input && !has_cs_width &&
             b.style.width.unit == GRAVITY_LEN_PERCENT && no_expl_min_w)
                ? min_bw
                : iw;
        return apply_calc_size_and_clamp_width(IntrinsicSizes{min_iw, iw});
    }

    if (ex != nullptr) {
        const bool is_vert_c = is_vertical_writing_mode(ex->writing_mode);
        const bool size_c = (ex->contain_flags & GRAVITY_CONTAIN_SIZE) != 0U;
        const bool inline_c = (ex->contain_flags & (GRAVITY_CONTAIN_SIZE | GRAVITY_CONTAIN_INLINE_SIZE)) != 0U;
        if ((!is_vert_c && inline_c) || (is_vert_c && size_c)) {
            const float ci_w = (ex->contain_intrinsic_width.unit == GRAVITY_LEN_PX)
                                   ? ex->contain_intrinsic_width.value
                                   : 0.0F;
            float mc_min_w = ci_w;
            float mc_max_w = ci_w;
            /* CSS Containment 2 §3.2 & CSS Multicol 1 §3.4: a size-contained multicol is sized as
             * if it had no contents, so column-width and column-gap still contribute to its
             * intrinsic inline sizes unless an explicit contain-intrinsic-width overrides them. */
            if (!is_vert_c && ex->contain_intrinsic_width.unit != GRAVITY_LEN_PX &&
                (b.kind == GRAVITY_BOX_BLOCK || b.kind == GRAVITY_BOX_INLINE_BLOCK ||
                 b.kind == GRAVITY_BOX_TABLE_CELL)) {
                const bool has_mc_cnt = (ex->column_count > 0U);
                const bool has_mc_cw =
                    (ex->column_width.unit == GRAVITY_LEN_PX && ex->column_width.value > 0.0F);
                if (has_mc_cnt || has_mc_cw) {
                    float mc_gap_px = b.style.font_size_px;
                    if (b.style.column_gap.unit == GRAVITY_LEN_PX ||
                        (b.style.column_gap.unit == GRAVITY_LEN_CALC &&
                         std::fabs(b.style.column_gap.percent) <= kIntrinsicCalcEps)) {
                        mc_gap_px = std::max(0.0F, b.style.column_gap.value);
                    }
                    if (has_mc_cnt && has_mc_cw) {
                        const float n = static_cast<float>(ex->column_count);
                        mc_max_w = n * ex->column_width.value + (n - 1.0F) * mc_gap_px;
                        mc_min_w = 0.0F;
                    } else if (has_mc_cnt) {
                        const float n = static_cast<float>(ex->column_count);
                        mc_min_w = (n - 1.0F) * mc_gap_px;
                        mc_max_w = (n - 1.0F) * mc_gap_px;
                    } else {
                        mc_max_w = ex->column_width.value;
                        mc_min_w = 0.0F;
                    }
                }
            }
            return apply_calc_size_and_clamp_width(IntrinsicSizes{chrome + mc_min_w, chrome + mc_max_w});
        }
    }

    auto eval_nonpct_margin_h = [&](const BoxRecord& cb) noexcept -> float {
        auto one = [&](GravityCssLength ml) noexcept -> float {
            if (ml.unit == GRAVITY_LEN_PX ||
                (ml.unit == GRAVITY_LEN_CALC && std::fabs(ml.percent) <= kIntrinsicCalcEps)) {
                return ml.value;
            }
            return 0.0F;
        };
        return one(cb.style.margin.left) + one(cb.style.margin.right);
    };

    if (b.kind == GRAVITY_BOX_FLEX) {
        const bool raw_flex_row = (b.style.flex_direction == GRAVITY_FLEX_ROW ||
                                   b.style.flex_direction == GRAVITY_FLEX_ROW_REVERSE);
        const bool flex_vert = (ex != nullptr && is_vertical_writing_mode(ex->writing_mode));
        const bool flex_row = (flex_vert != raw_flex_row);
        const float col_gap = resolve_length_px(b.style.column_gap, 0.0F, 0.0F);
        const float row_gap = resolve_length_px(b.style.row_gap, 0.0F, 0.0F);
        const float x_gap = flex_vert ? row_gap : col_gap;
        const float y_gap = flex_vert ? col_gap : row_gap;
        if (flex_row) {
            float flex_def_ch = -1.0F;
            if (b.style.flex_wrap == GRAVITY_FLEX_NOWRAP) {
                const GravityEdgeSizes vp = resolve_edges_px(b.style.padding, 0.0F);
                const GravityEdgeSizes vb = resolve_edges_px(b.style.border_width, 0.0F);
                const float v_chr = vp.top + vp.bottom + vb.top + vb.bottom;
                if (b.style.height.unit == GRAVITY_LEN_PX ||
                    (b.style.height.unit == GRAVITY_LEN_CALC && std::fabs(b.style.height.percent) <= kIntrinsicCalcEps)) {
                    float ch_v = std::max(0.0F, b.style.height.value);
                    if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) ch_v = std::max(0.0F, ch_v - v_chr);
                    if (b.style.max_height.unit == GRAVITY_LEN_PX) {
                        float mx = std::max(0.0F, b.style.max_height.value);
                        if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) mx = std::max(0.0F, mx - v_chr);
                        ch_v = std::min(ch_v, mx);
                    }
                    if (b.style.min_height.unit == GRAVITY_LEN_PX) {
                        float mn = std::max(0.0F, b.style.min_height.value);
                        if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) mn = std::max(0.0F, mn - v_chr);
                        ch_v = std::max(ch_v, mn);
                    }
                    flex_def_ch = std::max(0.0F, ch_v);
                }
            }
            struct FlexIntrItem {
                float base_w = 0.0F;
                float min_w = 0.0F;
                float max_w = 0.0F;
                float grow = 0.0F;
            };
            std::vector<FlexIntrItem> intr_items;
            size_t count = 0U;
            for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
                const BoxRecord& cb = tree->boxes[ch];
                if (is_out_of_flow(cb) || cb.style.visibility == GRAVITY_VISIBILITY_COLLAPSE) continue;
                const IntrinsicSizes cs_unclamped =
                    compute_intrinsic_sizes_impl(tree, ch, opts, true, false, depth + 1U);
                IntrinsicSizes cs =
                    compute_intrinsic_sizes_impl(tree, ch, opts, false, true, depth + 1U);
                const GravityEdgeSizes cpad = resolve_edges_px(cb.style.padding, 0.0F);
                const GravityEdgeSizes cbrd = resolve_edges_px(cb.style.border_width, 0.0F);
                const float ch_chr = cpad.left + cpad.right + cbrd.left + cbrd.right;
                const bool has_explicit_basis =
                    (cb.style.flex_basis.unit != GRAVITY_LEN_AUTO && cb.style.flex_basis.unit != GRAVITY_LEN_NONE);
                const GravityCssLength basis_len = has_explicit_basis ? cb.style.flex_basis : cb.style.width;
                const bool basis_fixed =
                    (basis_len.unit == GRAVITY_LEN_PX ||
                     (basis_len.unit == GRAVITY_LEN_CALC && std::fabs(basis_len.percent) <= kIntrinsicCalcEps));
                float base_outer = cs_unclamped.max_content_width;
                if (basis_fixed) {
                    const float bv = std::max(0.0F, resolve_length_px(basis_len, 0.0F, 0.0F));
                    base_outer = (cb.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                     ? std::max(ch_chr, bv)
                                     : (bv + ch_chr);
                }
                const bool w_fixed =
                    (cb.style.width.unit == GRAVITY_LEN_PX ||
                     (cb.style.width.unit == GRAVITY_LEN_CALC && std::fabs(cb.style.width.percent) <= kIntrinsicCalcEps));
                float spec_outer = -1.0F;
                if (w_fixed) {
                    const float wv = std::max(0.0F, resolve_length_px(cb.style.width, 0.0F, 0.0F));
                    spec_outer = (cb.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                     ? std::max(ch_chr, wv)
                                     : (wv + ch_chr);
                }
                /* CSS Flexbox §9.9.1: Flex item intrinsic main-size contributions */
                const bool can_grow = (cb.style.flex_grow > 0.0F);
                const bool can_shrink = (cb.style.flex_shrink > 0.0F);
                const GravityComputedStyleExt* cb_ex = box_ext(tree, ch);
                const bool has_exp_min_w = (cb_ex != nullptr && cb_ex->has_explicit_min_width);
                const bool nonscroll_intr =
                    (cb.style.overflow_x == GRAVITY_OVERFLOW_VISIBLE ||
                     cb.style.overflow_x == GRAVITY_OVERFLOW_CLIP) &&
                    (cb_ex == nullptr ||
                     cb_ex->overflow_x == GRAVITY_OVERFLOW_VISIBLE ||
                     cb_ex->overflow_x == GRAVITY_OVERFLOW_CLIP);
                float auto_min_outer = 0.0F;
                const bool skip_intr_cont_auto_min =
                    (b.style.flex_wrap == GRAVITY_FLEX_NOWRAP &&
                     (b.style.width.unit == GRAVITY_LEN_MIN_CONTENT ||
                      b.style.width.unit == GRAVITY_LEN_MAX_CONTENT));
                if (!has_exp_min_w && nonscroll_intr && !skip_intr_cont_auto_min) {
                    const float cs_min_o = cs_unclamped.min_content_width;
                    auto_min_outer =
                        (spec_outer >= 0.0F) ? std::min(cs_min_o, spec_outer) : cs_min_o;
                }
                float min_contrib = cs_unclamped.min_content_width;
                if (spec_outer >= 0.0F) min_contrib = std::max(min_contrib, spec_outer);
                if (!can_grow) {
                    min_contrib = std::max(auto_min_outer, std::min(min_contrib, base_outer));
                }
                if (!can_shrink &&
                    (basis_fixed || base_outer < static_cast<float>(GRAVITY_LAYOUT_FIXED_PCT_TABLE_PREF_BASE_PX))) {
                    min_contrib = std::max(min_contrib, base_outer);
                }
                float max_contrib = cs_unclamped.max_content_width;
                if (spec_outer >= 0.0F) max_contrib = std::max(max_contrib, spec_outer);
                if (!can_grow) max_contrib = std::min(max_contrib, base_outer);
                if (!can_shrink) max_contrib = std::max(max_contrib, base_outer);
                if (has_exp_min_w && (cb.style.min_width.unit == GRAVITY_LEN_PX ||
                    (cb.style.min_width.unit == GRAVITY_LEN_CALC && std::fabs(cb.style.min_width.percent) <= kIntrinsicCalcEps))) {
                    const float mnv = std::max(0.0F, resolve_length_px(cb.style.min_width, 0.0F, 0.0F)) +
                                      ((cb.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) ? 0.0F : ch_chr);
                    min_contrib = std::max(min_contrib, mnv);
                    max_contrib = std::max(max_contrib, mnv);
                }
                if (cb.style.max_width.unit == GRAVITY_LEN_PX ||
                    (cb.style.max_width.unit == GRAVITY_LEN_CALC && std::fabs(cb.style.max_width.percent) <= kIntrinsicCalcEps)) {
                    const float mxv = std::max(0.0F, resolve_length_px(cb.style.max_width, 0.0F, 0.0F)) +
                                      ((cb.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) ? 0.0F : ch_chr);
                    min_contrib = std::min(min_contrib, mxv);
                    max_contrib = std::min(max_contrib, mxv);
                }
                cs.min_content_width = min_contrib;
                cs.max_content_width = std::max(min_contrib, max_contrib);
                if (flex_def_ch >= 0.0F &&
                    (cb.style.flex_basis.unit == GRAVITY_LEN_AUTO || cb.style.flex_basis.unit == GRAVITY_LEN_NONE) &&
                    (cb.style.width.unit == GRAVITY_LEN_AUTO || cb.style.width.unit == GRAVITY_LEN_NONE) &&
                    (cb.style.height.unit == GRAVITY_LEN_AUTO || cb.style.height.unit == GRAVITY_LEN_NONE) &&
                    cb.style.margin.top.unit != GRAVITY_LEN_AUTO && cb.style.margin.bottom.unit != GRAVITY_LEN_AUTO) {
                    const GravityCssAlign ca = cb.style.has_align_self ? cb.style.align_self : b.style.align_items;
                    const GravityComputedStyleExt* cex = box_ext(tree, ch);
                    const float c_ratio =
                        (cex != nullptr && cex->has_aspect_ratio && cex->aspect_ratio > 0.0F)
                            ? cex->aspect_ratio
                            : ((cb.has_intrinsic_ratio && cb.intrinsic_hint_w > 0.0F && cb.intrinsic_hint_h > 0.0F)
                                   ? (cb.intrinsic_hint_w / cb.intrinsic_hint_h)
                                   : 0.0F);
                    if (ca == GRAVITY_ALIGN_STRETCH && c_ratio > 0.0F) {
                        const float cv_chr = cpad.top + cpad.bottom + cbrd.top + cbrd.bottom;
                        const float mv_t = (cb.style.margin.top.unit == GRAVITY_LEN_PX) ? cb.style.margin.top.value : 0.0F;
                        const float mv_b = (cb.style.margin.bottom.unit == GRAVITY_LEN_PX) ? cb.style.margin.bottom.value : 0.0F;
                        const float eff_ch = std::max(0.0F, flex_def_ch - mv_t - mv_b - cv_chr);
                        float transferred = eff_ch * c_ratio + ch_chr;
                        if (cb.style.max_width.unit == GRAVITY_LEN_PX) {
                            transferred = std::min(transferred, cb.style.max_width.value +
                                ((cb.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) ? 0.0F : ch_chr));
                        }
                        if (cb.style.min_width.unit == GRAVITY_LEN_PX) {
                            transferred = std::max(transferred, cb.style.min_width.value +
                                ((cb.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) ? 0.0F : ch_chr));
                        }
                        cs.min_content_width = transferred;
                        cs.max_content_width = transferred;
                    }
                }
                const float mh = eval_nonpct_margin_h(cb);
                res.min_content_width = std::max(res.min_content_width, std::max(0.0F, cs.min_content_width + mh));
                res.max_content_width += std::max(0.0F, cs.max_content_width + mh);
                if (count > 0U) res.max_content_width += x_gap;
                intr_items.push_back(FlexIntrItem{
                    base_outer + mh,
                    cs.min_content_width + mh,
                    cs.max_content_width + mh,
                    cb.style.flex_grow});
                ++count;
            }
            if (b.style.flex_wrap == GRAVITY_FLEX_NOWRAP && count > 0U) {
                const float total_gaps = x_gap * static_cast<float>(count - 1U);
                float sum_bases = total_gaps;
                float sum_grow = 0.0F;
                float sum_min = total_gaps;
                float max_grow_frac = 0.0F;
                float max_grow_max_frac = 0.0F;
                for (const FlexIntrItem& fi : intr_items) {
                    sum_bases += fi.base_w;
                    sum_min += fi.min_w;
                    sum_grow += fi.grow;
                    if (fi.grow > 0.0F) {
                        const float weight = (fi.grow < 1.0F) ? fi.grow : (1.0F / fi.grow);
                        if (fi.min_w > fi.base_w) {
                            max_grow_frac = std::max(max_grow_frac, (fi.min_w - fi.base_w) * weight);
                        }
                        if (fi.max_w > fi.base_w) {
                            max_grow_max_frac = std::max(max_grow_max_frac, (fi.max_w - fi.base_w) * weight);
                        }
                    }
                }
                if (max_grow_frac > 0.0F) {
                    res.min_content_width = std::max(0.0F, sum_bases + max_grow_frac * std::max(1.0F, sum_grow));
                } else {
                    res.min_content_width = std::max(0.0F, sum_min);
                }
                if (max_grow_max_frac > 0.0F) {
                    res.max_content_width = std::max(
                        res.max_content_width,
                        std::max(0.0F, sum_bases + max_grow_max_frac * std::max(1.0F, sum_grow)));
                }
            }
        } else {
            /* CSS Flexbox §9.9.1: column flex intrinsic cross widths (+ wrapped multi-column sum). */
            float wrap_limit_h = std::numeric_limits<float>::infinity();
            if (b.style.flex_wrap != GRAVITY_FLEX_NOWRAP) {
                const GravityEdgeSizes vp = resolve_edges_px(b.style.padding, 0.0F);
                const GravityEdgeSizes vb = resolve_edges_px(b.style.border_width, 0.0F);
                const float v_chrome = vp.top + vp.bottom + vb.top + vb.bottom;
                auto resolve_ancestor_def_h = [&](GravityBoxId start_b) noexcept -> float {
                    float scale = 1.0F;
                    for (GravityBoxId anc = tree->boxes[start_b].parent; anc != GRAVITY_BOX_INVALID;
                         anc = tree->boxes[anc].parent) {
                        const BoxRecord& ab = tree->boxes[anc];
                        const GravityCssLength ah = ab.style.height;
                        if (ah.unit == GRAVITY_LEN_PX ||
                            (ah.unit == GRAVITY_LEN_CALC && std::fabs(ah.percent) <= kIntrinsicCalcEps)) {
                            float base_h = std::max(0.0F, ah.value);
                            if (ab.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
                                const GravityEdgeSizes ap = resolve_edges_px(ab.style.padding, 0.0F);
                                const GravityEdgeSizes abr = resolve_edges_px(ab.style.border_width, 0.0F);
                                base_h = std::max(0.0F, base_h - (ap.top + ap.bottom + abr.top + abr.bottom));
                            }
                            return std::max(0.0F, base_h * scale);
                        }
                        if (ah.unit == GRAVITY_LEN_PERCENT && ah.value > 0.0F) {
                            scale *= (ah.value / kPercentDiv);
                            continue;
                        }
                        break;
                    }
                    return -1.0F;
                };
                const float anc_def_h = resolve_ancestor_def_h(box);
                auto check_v_lim = [&](GravityCssLength vl) noexcept {
                    float hv = -1.0F;
                    if (vl.unit == GRAVITY_LEN_PX ||
                        (vl.unit == GRAVITY_LEN_CALC && std::fabs(vl.percent) <= kIntrinsicCalcEps)) {
                        hv = std::max(0.0F, vl.value);
                    } else if (anc_def_h >= 0.0F &&
                               (vl.unit == GRAVITY_LEN_PERCENT || vl.unit == GRAVITY_LEN_CALC)) {
                        hv = resolve_length_px(vl, anc_def_h, -1.0F);
                    }
                    if (hv >= 0.0F) {
                        hv = std::max(0.0F, hv);
                        if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) hv = std::max(0.0F, hv - v_chrome);
                        wrap_limit_h = std::min(wrap_limit_h, hv);
                    }
                };
                check_v_lim(b.style.height);
                check_v_lim(b.style.max_height);
            }
            const bool multi_col_wrap =
                (b.style.flex_wrap != GRAVITY_FLEX_NOWRAP && std::isfinite(wrap_limit_h));
            const bool col_rtl_dir = (b.style.direction == GRAVITY_DIRECTION_RTL);
            auto col_item_base_parts = [&](GravityBoxId ch_id, const BoxRecord& cb,
                                           float c_max_w, bool& out_is_base,
                                           float& out_over, float& out_under) noexcept {
                out_is_base = false;
                out_over = 0.0F;
                out_under = 0.0F;
                const GravityCssAlign ca = cb.style.has_align_self ? cb.style.align_self : b.style.align_items;
                if (ca != GRAVITY_ALIGN_BASELINE ||
                    cb.style.margin.left.unit == GRAVITY_LEN_AUTO ||
                    cb.style.margin.right.unit == GRAVITY_LEN_AUTO) {
                    return;
                }
                const GravityComputedStyleExt* cb_ex = box_ext(tree, ch_id);
                if (cb_ex != nullptr && is_vertical_writing_mode(cb_ex->writing_mode)) return;
                out_is_base = true;
                auto one_m = [&](GravityCssLength ml) noexcept -> float {
                    return (ml.unit == GRAVITY_LEN_PX ||
                            (ml.unit == GRAVITY_LEN_CALC && std::fabs(ml.percent) <= kIntrinsicCalcEps))
                               ? ml.value
                               : 0.0F;
                };
                const float ml_v = one_m(cb.style.margin.left);
                const float mr_v = one_m(cb.style.margin.right);
                const bool from_right = (cb.style.direction == GRAVITY_DIRECTION_RTL) != col_rtl_dir;
                out_over = from_right ? mr_v : ml_v;
                out_under = std::max(0.0F, c_max_w - out_over);
            };
            float cur_col_h = 0.0F;
            float cur_col_w = 0.0F;
            float cur_col_over = 0.0F;
            float cur_col_under = 0.0F;
            bool cur_col_has_base = false;
            size_t cur_col_items = 0U;
            size_t num_cols = 0U;
            float sum_col_max_w = 0.0F;
            for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
                const BoxRecord& cb = tree->boxes[ch];
                if (is_out_of_flow(cb)) continue;
                const IntrinsicSizes cs =
                    compute_intrinsic_sizes_impl(tree, ch, opts, false, true, depth + 1U);
                const float mh = eval_nonpct_margin_h(cb);
                const float c_min_w = std::max(0.0F, cs.min_content_width + mh);
                const float c_max_w = std::max(0.0F, cs.max_content_width + mh);
                bool ibase = false;
                float iover = 0.0F;
                float iunder = 0.0F;
                col_item_base_parts(ch, cb, c_max_w, ibase, iover, iunder);
                res.min_content_width = std::max(res.min_content_width, c_min_w);
                if (!multi_col_wrap) {
                    if (ibase) {
                        cur_col_has_base = true;
                        cur_col_over = std::max(cur_col_over, iover);
                        cur_col_under = std::max(cur_col_under, iunder);
                        res.max_content_width =
                            std::max(res.max_content_width, std::max(c_max_w, cur_col_over + cur_col_under));
                    } else {
                        res.max_content_width = std::max(res.max_content_width, c_max_w);
                    }
                } else {
                    const GravityCssLength mh_l =
                        (cb.style.flex_basis.unit != GRAVITY_LEN_AUTO && cb.style.flex_basis.unit != GRAVITY_LEN_NONE)
                            ? cb.style.flex_basis
                            : cb.style.height;
                    float ih = 0.0F;
                    if (mh_l.unit == GRAVITY_LEN_PX) {
                        ih = mh_l.value;
                    } else if (mh_l.unit == GRAVITY_LEN_AUTO || mh_l.unit == GRAVITY_LEN_NONE) {
                        const GravityComputedStyleExt* cb_ex_mc = box_ext(tree, ch);
                        const float mc_ratio =
                            (cb_ex_mc != nullptr && cb_ex_mc->has_aspect_ratio && cb_ex_mc->aspect_ratio > 0.0F)
                                ? cb_ex_mc->aspect_ratio
                                : ((cb.has_intrinsic_ratio && cb.intrinsic_hint_w > 0.0F && cb.intrinsic_hint_h > 0.0F)
                                       ? (cb.intrinsic_hint_w / cb.intrinsic_hint_h)
                                       : 0.0F);
                        if (mc_ratio > 0.0F && cs.max_content_width > 0.0F) {
                            ih = cs.max_content_width / mc_ratio;
                        } else if (cb.has_intrinsic_hint) {
                            ih = cb.intrinsic_hint_h;
                        } else {
                            ih = cb.border_box.height > 0.0F ? cb.border_box.height : cb.style.line_height_px;
                        }
                    } else if (cb.has_intrinsic_hint) {
                        ih = cb.intrinsic_hint_h;
                    } else {
                        ih = cb.border_box.height > 0.0F ? cb.border_box.height : cb.style.line_height_px;
                    }
                    auto m_v = [&](GravityCssLength ml) noexcept -> float {
                        return (ml.unit == GRAVITY_LEN_PX) ? ml.value : 0.0F;
                    };
                    const float outer_h = std::max(0.0F, ih + m_v(cb.style.margin.top) + m_v(cb.style.margin.bottom));
                    const float step_h = cur_col_h + (cur_col_items > 0U ? y_gap : 0.0F) + outer_h;
                    if (cur_col_items > 0U && step_h > wrap_limit_h + kIntrinsicCalcEps) {
                        if (cur_col_has_base) cur_col_w = std::max(cur_col_w, cur_col_over + cur_col_under);
                        sum_col_max_w += cur_col_w;
                        ++num_cols;
                        cur_col_h = outer_h;
                        cur_col_w = c_max_w;
                        cur_col_over = iover;
                        cur_col_under = iunder;
                        cur_col_has_base = ibase;
                        cur_col_items = 1U;
                    } else {
                        cur_col_h = step_h;
                        cur_col_w = std::max(cur_col_w, c_max_w);
                        if (ibase) {
                            cur_col_has_base = true;
                            cur_col_over = std::max(cur_col_over, iover);
                            cur_col_under = std::max(cur_col_under, iunder);
                        }
                        ++cur_col_items;
                    }
                }
            }
            if (multi_col_wrap && cur_col_items > 0U) {
                if (cur_col_has_base) cur_col_w = std::max(cur_col_w, cur_col_over + cur_col_under);
                sum_col_max_w += cur_col_w;
                ++num_cols;
                res.max_content_width = sum_col_max_w +
                    (num_cols > 1U ? x_gap * static_cast<float>(num_cols - 1U) : 0.0F);
            }
        }
    } else if (b.kind == GRAVITY_BOX_INLINE) {
        /* CSS 2.2 §9.2.1.1: block-level children inside an inline box (IB split) and <br>
           elements break the inline line, contributing as separate max-content lines rather than
           summing onto the same line.
           CSS Text 3 §8.2: inter-piece letter-spacing also applies between adjacent text/inline
           siblings sharing the same letter-spacing scope, matching layout_flow.cpp. */
        auto inline_boundary_text_ls = [&](GravityBoxId root_id, bool from_start,
                                           float& out_ls, bool& out_has_any_child) noexcept -> bool {
            out_has_any_child = false;
            constexpr size_t kMaxInlineLsDepth = 64U;
            GravityBoxId cur = root_id;
            for (size_t d = 0U; d < kMaxInlineLsDepth && cur != GRAVITY_BOX_INVALID; ++d) {
                const BoxRecord& cr = tree->boxes[cur];
                if (cr.kind == GRAVITY_BOX_TEXT) {
                    if (cr.text.empty() || !text_has_visible_ls_cp(cr.text)) return false;
                    out_has_any_child = true;
                    const GravityComputedStyleExt* tex = box_ext(tree, cur);
                    out_ls = (tex != nullptr) ? tex->letter_spacing_px : 0.0F;
                    return true;
                }
                if (cr.kind != GRAVITY_BOX_INLINE) {
                    out_has_any_child = true;
                    return false;
                }
                GravityBoxId chosen = GRAVITY_BOX_INVALID;
                for (GravityBoxId k = cr.first_child; k != GRAVITY_BOX_INVALID; k = tree->boxes[k].next_sibling) {
                    const BoxRecord& kb = tree->boxes[k];
                    if (is_out_of_flow(kb) || kb.style.float_mode != GRAVITY_FLOAT_NONE ||
                        kb.pseudo_kind == kSyntheticOutsideMarkerPseudoKind) {
                        continue;
                    }
                    if (kb.kind == GRAVITY_BOX_TEXT && (kb.text.empty() || !text_has_visible_ls_cp(kb.text))) {
                        continue;
                    }
                    chosen = k;
                    if (from_start) break;
                }
                if (chosen == GRAVITY_BOX_INVALID) return false;
                cur = chosen;
            }
            return false;
        };
        float cur_line_max = 0.0F;
        bool prev_inl_has_text = false;
        for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
            const BoxRecord& cb = tree->boxes[ch];
            if (is_out_of_flow(cb) || cb.pseudo_kind == kSyntheticOutsideMarkerPseudoKind) continue;
            if (cb.dom_node != GRAVITY_NODE_INVALID && tree->document != nullptr &&
                gravity_dom_node_local_name(tree->document, cb.dom_node) == GRAVITY_ATOM_BR) {
                res.max_content_width = std::max(res.max_content_width, cur_line_max);
                cur_line_max = 0.0F;
                prev_inl_has_text = false;
                continue;
            }
            const IntrinsicSizes cs =
                compute_intrinsic_sizes_impl(tree, ch, opts, false, true, depth + 1U);
            const float mh = (cb.kind != GRAVITY_BOX_TEXT) ? eval_nonpct_margin_h(cb) : 0.0F;
            const float c_min = std::max(0.0F, cs.min_content_width + mh);
            const float c_max = std::max(0.0F, cs.max_content_width + mh);
            res.min_content_width = std::max(res.min_content_width, c_min);
            const bool is_ib_split_block =
                cb.kind != GRAVITY_BOX_TEXT && cb.kind != GRAVITY_BOX_INLINE &&
                !is_inline_display(cb.style.display) && cb.style.float_mode == GRAVITY_FLOAT_NONE;
            if (is_ib_split_block) {
                res.max_content_width = std::max({res.max_content_width, cur_line_max, c_max});
                cur_line_max = 0.0F;
                prev_inl_has_text = false;
            } else {
                float lead_ls = 0.0F;
                bool lead_any = false;
                const bool lead_ok = inline_boundary_text_ls(ch, true, lead_ls, lead_any);
                /* CSS Text 3 §8.2: adjacent children of `b` share `b` as nearest common ancestor. */
                if (lead_ok && prev_inl_has_text && std::fabs(ls) > kIntrinsicCalcEps) {
                    cur_line_max = std::max(0.0F, cur_line_max + ls);
                }
                cur_line_max += c_max;
                if (lead_any) {
                    float tail_ls = 0.0F;
                    bool tail_any = false;
                    prev_inl_has_text = inline_boundary_text_ls(ch, false, tail_ls, tail_any);
                }
            }
        }
        res.max_content_width = std::max(res.max_content_width, cur_line_max);
    } else if (ex != nullptr && is_vertical_writing_mode(ex->writing_mode)) {
        /* CSS Writing Modes §7.3: vertical blocks stack along physical horizontal X axis */
        float col_w_sum = 0.0F;
        bool open_inline_col = false;
        const float col_lh = std::max(0.0F, b.style.line_height_px);
        for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
            const BoxRecord& cb = tree->boxes[ch];
            if (is_out_of_flow(cb) || cb.pseudo_kind == kSyntheticOutsideMarkerPseudoKind) continue;
            if (cb.dom_node != GRAVITY_NODE_INVALID &&
                gravity_dom_node_local_name(tree->document, cb.dom_node) == GRAVITY_ATOM_BR) {
                if (!open_inline_col) {
                    col_w_sum += col_lh;
                }
                open_inline_col = false;
                continue;
            }
            const bool is_inline_child =
                (cb.kind == GRAVITY_BOX_TEXT || cb.kind == GRAVITY_BOX_INLINE ||
                 cb.kind == GRAVITY_BOX_INLINE_BLOCK ||
                 cb.style.display == GRAVITY_DISPLAY_INLINE_FLEX ||
                 cb.style.display == GRAVITY_DISPLAY_INLINE_GRID ||
                 cb.style.display == GRAVITY_DISPLAY_INLINE_TABLE) &&
                (cb.style.float_mode == GRAVITY_FLOAT_NONE);
            if (is_inline_child) {
                if (!open_inline_col) {
                    col_w_sum += col_lh;
                    open_inline_col = true;
                }
                const IntrinsicSizes cs =
                    compute_intrinsic_sizes_impl(tree, ch, opts, false, true, depth + 1U);
                col_w_sum = std::max(col_w_sum, cs.max_content_width);
            } else {
                open_inline_col = false;
                const IntrinsicSizes cs =
                    compute_intrinsic_sizes_impl(tree, ch, opts, false, true, depth + 1U);
                col_w_sum += std::max(0.0F, cs.max_content_width + eval_nonpct_margin_h(cb));
            }
        }
        res.min_content_width = col_w_sum;
        res.max_content_width = col_w_sum;
    } else {
        const bool preserve_ws = (b.style.white_space == GRAVITY_WHITE_SPACE_PRE ||
                                  b.style.white_space == GRAVITY_WHITE_SPACE_PRE_WRAP);
        float text_indent_intr = 0.0F;
        if (ex != nullptr && ex->text_indent.unit != GRAVITY_LEN_NONE &&
            ex->text_indent.unit != GRAVITY_LEN_AUTO) {
            constexpr std::string_view kIndentProp = "text-indent";
            GravityCssCalcContext cctx{};
            cctx.viewport_width_px = opts.viewport_width_px;
            cctx.viewport_height_px = opts.viewport_height_px;
            cctx.font_px = b.style.font_size_px;
            cctx.percentage_basis_px = 0.0F;
            GravityCssLength eval_res{};
            if (ex->text_indent.unit == GRAVITY_LEN_CALC && tree->styles != nullptr &&
                b.dom_node != GRAVITY_NODE_INVALID &&
                gravity_css_eval_calc_for_property(tree->styles, b.dom_node, kIndentProp.data(),
                                                   kIndentProp.size(), &cctx, &eval_res) &&
                eval_res.unit == GRAVITY_LEN_PX) {
                text_indent_intr = eval_res.value;
            } else {
                text_indent_intr = resolve_length_px(ex->text_indent, 0.0F, 0.0F);
            }
        }
        bool on_first_line = true;
        bool indent_pending_first_inline = (text_indent_intr != 0.0F);
        float run_max = 0.0F;
        float trailing_ws = 0.0F;
        float float_run_max = 0.0F;
        float unbroken_run_w = 0.0F;
        bool prev_run_has_text_ls = false;
        auto inline_edge_text_ls = [&](GravityBoxId root_id, bool from_start,
                                       bool& out_starts_ws,
                                       bool& out_has_any) noexcept -> bool {
            out_starts_ws = false;
            out_has_any = false;
            constexpr size_t kMaxInlineLsDepth = 64U;
            GravityBoxId cur = root_id;
            for (size_t d = 0U; d < kMaxInlineLsDepth && cur != GRAVITY_BOX_INVALID; ++d) {
                const BoxRecord& cr = tree->boxes[cur];
                if (cr.kind == GRAVITY_BOX_TEXT) {
                    if (cr.text.empty() || !text_has_visible_ls_cp(cr.text)) return false;
                    out_has_any = true;
                    out_starts_ws = from_start ? is_ascii_space(cr.text.front())
                                               : is_ascii_space(cr.text.back());
                    return true;
                }
                if (cr.kind != GRAVITY_BOX_INLINE) {
                    out_has_any = true;
                    return false;
                }
                GravityBoxId chosen = GRAVITY_BOX_INVALID;
                for (GravityBoxId k = cr.first_child; k != GRAVITY_BOX_INVALID; k = tree->boxes[k].next_sibling) {
                    const BoxRecord& kb = tree->boxes[k];
                    if (is_out_of_flow(kb) || kb.style.float_mode != GRAVITY_FLOAT_NONE ||
                        kb.pseudo_kind == kSyntheticOutsideMarkerPseudoKind) {
                        continue;
                    }
                    if (kb.kind == GRAVITY_BOX_TEXT && (kb.text.empty() || !text_has_visible_ls_cp(kb.text))) {
                        continue;
                    }
                    chosen = k;
                    if (from_start) break;
                }
                if (chosen == GRAVITY_BOX_INVALID) return false;
                cur = chosen;
            }
            return false;
        };
        auto apply_first_inline_indent = [&](float item_min) noexcept -> float {
            if (on_first_line && indent_pending_first_inline) {
                run_max += text_indent_intr;
                indent_pending_first_inline = false;
                return std::max(0.0F, item_min + text_indent_intr);
            }
            return item_min;
        };
        struct InlineSegSummary {
            float lead_seg = 0.0F;
            float tail_seg = 0.0F;
            bool break_before = false;
            bool break_after = false;
            bool is_all_space = false;
            bool single_solid = false;
        };
        struct InlineEdgeAnalyzer {
            const GravityLayoutTree* tree;
            const GravityLayoutOptions& opts;
            bool preserve_ws;
            float& min_w_ref;

            InlineSegSummary analyze_text(const BoxRecord& tb,
                                          const GravityComputedStyleExt* tex_in) const {
                InlineSegSummary s{};
                if (preserve_ws) {
                    s.break_before = true;
                    s.break_after = true;
                    return s;
                }
                if (tb.style.white_space == GRAVITY_WHITE_SPACE_NOWRAP) {
                    size_t lead_nw = 0U;
                    while (lead_nw < tb.text.size() && is_ascii_space(tb.text[lead_nw])) ++lead_nw;
                    size_t trail_nw = tb.text.size();
                    while (trail_nw > lead_nw && is_ascii_space(tb.text[trail_nw - 1U])) --trail_nw;
                    if (lead_nw == tb.text.size()) {
                        s.is_all_space = true;
                        s.break_before = true;
                        s.break_after = true;
                        return s;
                    }
                    const float tls = tex_in != nullptr ? tex_in->letter_spacing_px : 0.0F;
                    const float tws = tex_in != nullptr ? tex_in->word_spacing_px : 0.0F;
                    const bool non_ah = font_is_explicit_non_ahem(tex_in);
                    const float seg_w =
                        measure_text(opts, std::string_view(tb.text.data() + lead_nw, trail_nw - lead_nw),
                                     tb.style.font_size_px, tb.style.font_weight, tls, tws, non_ah,
                                     tex_in != nullptr ? tex_in->loaded_font_ch_ratio : 0.0F, tex_in)
                            .width_px;
                    min_w_ref = std::max(min_w_ref, seg_w);
                    s.lead_seg = seg_w;
                    s.tail_seg = seg_w;
                    s.break_before = (lead_nw > 0U);
                    s.break_after = (trail_nw < tb.text.size());
                    s.single_solid = (!s.break_before && !s.break_after);
                    return s;
                }
                size_t lead = 0U;
                while (lead < tb.text.size() && is_ascii_space(tb.text[lead])) ++lead;
                size_t trail = tb.text.size();
                while (trail > lead && is_ascii_space(tb.text[trail - 1U])) --trail;
                if (lead == tb.text.size()) {
                    s.is_all_space = true;
                    s.break_before = true;
                    s.break_after = true;
                    return s;
                }
                const bool break_all =
                    (tex_in != nullptr &&
                     (tex_in->word_break_break_all ||
                      tex_in->word_break == GRAVITY_WORD_BREAK_BREAK_ALL ||
                      tex_in->word_break == GRAVITY_WORD_BREAK_BREAK_WORD ||
                      tex_in->overflow_wrap == GRAVITY_OVERFLOW_WRAP_ANYWHERE));
                const float tls = tex_in != nullptr ? tex_in->letter_spacing_px : 0.0F;
                const float tws = tex_in != nullptr ? tex_in->word_spacing_px : 0.0F;
                const bool non_ah = font_is_explicit_non_ahem(tex_in);
                auto step_unit = [&](size_t pos) noexcept -> std::pair<size_t, bool> {
                    const uint8_t ch = static_cast<uint8_t>(tb.text[pos]);
                    if (break_all) {
                        size_t st = 1U;
                        if ((ch & 0xF8U) == 0xF0U && pos + 3U < trail) st = 4U;
                        else if ((ch & 0xF0U) == 0xE0U && pos + 2U < trail) st = 3U;
                        else if ((ch & 0xE0U) == 0xC0U && pos + 1U < trail) st = 2U;
                        return {pos + st, true};
                    }
                    if (ch == '-') return {pos + 1U, true};
                    if ((ch & 0xF0U) == 0xE0U && pos + 2U < trail) {
                        const uint32_t cp =
                            ((ch & 0x0FU) << 12U) |
                            ((static_cast<uint8_t>(tb.text[pos + 1U]) & 0x3FU) << 6U) |
                            (static_cast<uint8_t>(tb.text[pos + 2U]) & 0x3FU);
                        if (cp >= 0x2E80U && cp <= 0xFAFFU) return {pos + 3U, true};
                        return {pos + 3U, false};
                    }
                    return {pos + 1U, false};
                };
                size_t p = lead;
                size_t first_end = lead;
                bool first_broke = false;
                size_t last_start = lead;
                bool last_ended_break = false;
                size_t word_count = 0U;
                while (p < trail) {
                    while (p < trail && is_ascii_space(tb.text[p])) ++p;
                    const size_t ws_pos = p;
                    bool unit_brk = false;
                    while (p < trail && !is_ascii_space(tb.text[p])) {
                        const auto [np, is_brk] = step_unit(p);
                        p = np;
                        if (is_brk) {
                            unit_brk = true;
                            break;
                        }
                    }
                    if (p > ws_pos) {
                        if (word_count == 0U) {
                            first_end = p;
                            first_broke = unit_brk;
                        }
                        last_start = ws_pos;
                        last_ended_break = unit_brk;
                        ++word_count;
                    }
                }
                s.break_before = (lead > 0U);
                s.break_after = (trail < tb.text.size()) || last_ended_break;
                const float twf_ch = tex_in != nullptr ? tex_in->loaded_font_ch_ratio : 0.0F;
                s.lead_seg = measure_text(opts, std::string_view(tb.text.data() + lead, first_end - lead),
                                          tb.style.font_size_px, tb.style.font_weight, tls, tws, non_ah, twf_ch, tex_in)
                                 .width_px;
                s.tail_seg = s.break_after
                                 ? 0.0F
                                 : measure_text(opts,
                                                std::string_view(tb.text.data() + last_start, trail - last_start),
                                                tb.style.font_size_px, tb.style.font_weight, tls, tws, non_ah, twf_ch, tex_in)
                                       .width_px;
                s.single_solid = (word_count == 1U && !s.break_before && !s.break_after && !first_broke);
                return s;
            }

            InlineSegSummary analyze_box(GravityBoxId nid, size_t edge_depth = 0U) const {
                if (edge_depth > kMaxIntrinsicRecursionDepth) {
                    return InlineSegSummary{};
                }
                const BoxRecord& nb = tree->boxes[nid];
                if (nb.kind == GRAVITY_BOX_TEXT) {
                    return analyze_text(nb, box_ext(tree, nid));
                }
                if (nb.kind != GRAVITY_BOX_INLINE) {
                    InlineSegSummary at{};
                    at.break_before = true;
                    at.break_after = true;
                    return at;
                }
                const GravityEdgeSizes np = resolve_edges_px(nb.style.padding, 0.0F);
                const GravityEdgeSizes nbr = resolve_edges_px(nb.style.border_width, 0.0F);
                const float l_edge =
                    np.left + nbr.left +
                    std::max(0.0F, nb.style.margin.left.unit == GRAVITY_LEN_PX ? nb.style.margin.left.value : 0.0F);
                const float r_edge =
                    np.right + nbr.right +
                    std::max(0.0F, nb.style.margin.right.unit == GRAVITY_LEN_PX ? nb.style.margin.right.value : 0.0F);
                float cur_run = l_edge;
                bool has_first_solid = true;
                float first_solid = l_edge;
                bool decided_first = false;
                for (GravityBoxId k = nb.first_child; k != GRAVITY_BOX_INVALID; k = tree->boxes[k].next_sibling) {
                    const BoxRecord& kb = tree->boxes[k];
                    if (is_out_of_flow(kb) || kb.style.float_mode != GRAVITY_FLOAT_NONE) continue;
                    const InlineSegSummary ks = analyze_box(k, edge_depth + 1U);
                    if (ks.is_all_space) {
                        if (!decided_first) {
                            first_solid = l_edge;
                            decided_first = true;
                            has_first_solid = false;
                        }
                        cur_run = 0.0F;
                        has_first_solid = false;
                        continue;
                    }
                    if (ks.break_before) {
                        if (!decided_first) {
                            first_solid = l_edge;
                            decided_first = true;
                        }
                        has_first_solid = false;
                        cur_run = ks.break_after ? 0.0F : ks.tail_seg;
                    } else {
                        const float joined = cur_run + ks.lead_seg;
                        min_w_ref = std::max(min_w_ref, joined);
                        if (has_first_solid) first_solid = joined;
                        if (!ks.single_solid) {
                            if (!decided_first) {
                                first_solid = joined;
                                decided_first = true;
                            }
                            has_first_solid = false;
                            cur_run = ks.break_after ? 0.0F : ks.tail_seg;
                        } else {
                            cur_run = joined;
                        }
                    }
                }
                InlineSegSummary out{};
                if (has_first_solid) {
                    out.single_solid = true;
                    out.lead_seg = cur_run + r_edge;
                    out.tail_seg = out.lead_seg;
                } else {
                    out.lead_seg = first_solid;
                    out.tail_seg = cur_run + r_edge;
                }
                return out;
            }
        };
        InlineEdgeAnalyzer edge_analyzer{tree, opts, preserve_ws, res.min_content_width};
        auto apply_unbroken_summary = [&](const InlineSegSummary& seg) {
            if (seg.is_all_space) {
                unbroken_run_w = 0.0F;
                return;
            }
            if (seg.break_before) {
                unbroken_run_w = seg.break_after ? 0.0F : seg.tail_seg;
                return;
            }
            const float joined = unbroken_run_w + seg.lead_seg;
            res.min_content_width =
                std::max(res.min_content_width, apply_first_inline_indent(joined));
            unbroken_run_w = seg.single_solid ? joined : (seg.break_after ? 0.0F : seg.tail_seg);
        };
        for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
            const BoxRecord& cb = tree->boxes[ch];
            if (is_out_of_flow(cb) || cb.pseudo_kind == kSyntheticOutsideMarkerPseudoKind) continue;
            if (cb.dom_node != GRAVITY_NODE_INVALID &&
                gravity_dom_node_local_name(tree->document, cb.dom_node) == GRAVITY_ATOM_BR) {
                res.max_content_width = std::max(res.max_content_width, run_max);
                run_max = 0.0F;
                trailing_ws = 0.0F;
                float_run_max = 0.0F;
                unbroken_run_w = 0.0F;
                prev_run_has_text_ls = false;
                on_first_line = false;
                continue;
            }
            const IntrinsicSizes cs =
                compute_intrinsic_sizes_impl(tree, ch, opts, false, true, depth + 1U);
            const bool is_inline_child =
                (cb.kind == GRAVITY_BOX_TEXT || cb.kind == GRAVITY_BOX_INLINE ||
                 cb.kind == GRAVITY_BOX_INLINE_BLOCK ||
                 cb.style.display == GRAVITY_DISPLAY_INLINE_FLEX ||
                 cb.style.display == GRAVITY_DISPLAY_INLINE_GRID ||
                 cb.style.display == GRAVITY_DISPLAY_INLINE_TABLE) &&
                (cb.style.float_mode == GRAVITY_FLOAT_NONE);
            if (is_inline_child) {
                if (cb.kind == GRAVITY_BOX_TEXT && !preserve_ws) {
                    size_t lead = 0U;
                    while (lead < cb.text.size() && is_ascii_space(cb.text[lead])) ++lead;
                    size_t trail = cb.text.size();
                    while (trail > lead && is_ascii_space(cb.text[trail - 1U])) --trail;
                    if (lead == cb.text.size()) {
                        res.min_content_width = std::max(res.min_content_width, cs.min_content_width);
                        if (run_max > 0.0F) trailing_ws = std::max(trailing_ws, cs.max_content_width);
                        unbroken_run_w = 0.0F;
                    } else {
                        const GravityComputedStyleExt* tex = box_ext(tree, ch);
                        const float tls = tex != nullptr ? tex->letter_spacing_px : 0.0F;
                        const float tws = tex != nullptr ? tex->word_spacing_px : 0.0F;
                        const float lw =
                            (lead > 0U)
                                ? measure_text(opts, std::string_view(cb.text.data(), lead),
                                               cb.style.font_size_px, cb.style.font_weight, tls, tws,
                                               font_is_explicit_non_ahem(tex),
                                               tex != nullptr ? tex->loaded_font_ch_ratio : 0.0F, tex)
                                      .width_px
                                : 0.0F;
                        const float tw =
                            (trail < cb.text.size())
                                ? measure_text(opts,
                                               std::string_view(cb.text.data() + trail, cb.text.size() - trail),
                                               cb.style.font_size_px, cb.style.font_weight, tls, tws,
                                               font_is_explicit_non_ahem(tex),
                                               tex != nullptr ? tex->loaded_font_ch_ratio : 0.0F, tex)
                                      .width_px
                                : 0.0F;
                        res.min_content_width =
                            std::max(res.min_content_width, apply_first_inline_indent(cs.min_content_width));
                        const float gap_w = (run_max > 0.0F) ? std::max(trailing_ws, lw) : 0.0F;
                        const bool single_line_spaced =
                            (tls != 0.0F || tws != 0.0F) &&
                            cb.style.white_space != GRAVITY_WHITE_SPACE_PRE_LINE &&
                            cb.text.find('\n') == std::string::npos;
                        const float core_w =
                            single_line_spaced
                                ? measure_text(opts,
                                               std::string_view(cb.text.data() + lead, trail - lead),
                                               cb.style.font_size_px, cb.style.font_weight, tls, tws,
                                               font_is_explicit_non_ahem(tex),
                                               tex != nullptr ? tex->loaded_font_ch_ratio : 0.0F, tex)
                                      .width_px
                                : std::max(0.0F, cs.max_content_width - lw - tw);
                        /* CSS Text 3 §8.2: inter-piece letter-spacing across adjacent inline
                         * children uses their nearest common ancestor `b`'s letter-spacing `ls`
                         * (1*ls directly adjacent, 2*ls across a 1-codepoint collapsed space). */
                        float inter_ls_adj = 0.0F;
                        if (prev_run_has_text_ls && std::fabs(ls) > kIntrinsicCalcEps &&
                            text_has_visible_ls_cp(std::string_view(cb.text.data() + lead, trail - lead))) {
                            constexpr float kInterLsAcrossSingleSpace = 2.0F;
                            inter_ls_adj = (gap_w > 0.0F && lead <= 1U) ? (kInterLsAcrossSingleSpace * ls) : ls;
                        }
                        run_max = std::max(0.0F, run_max + gap_w + inter_ls_adj + core_w);
                        trailing_ws = tw;
                        prev_run_has_text_ls =
                            text_has_visible_ls_cp(std::string_view(cb.text.data() + lead, trail - lead));
                        res.max_content_width =
                            std::max(res.max_content_width, std::max(0.0F, run_max + float_run_max));
                        apply_unbroken_summary(edge_analyzer.analyze_text(cb, tex));
                    }
                } else {
                    const float mh = eval_nonpct_margin_h(cb);
                    const float c_min_w = std::max(0.0F, cs.min_content_width + mh);
                    res.min_content_width =
                        std::max(res.min_content_width, apply_first_inline_indent(c_min_w));
                    float inter_ls_adj = 0.0F;
                    bool lead_starts_ws = false;
                    bool lead_any = false;
                    const bool is_non_atomic_inline =
                        (cb.kind == GRAVITY_BOX_INLINE || cb.kind == GRAVITY_BOX_TEXT);
                    const bool lead_ok =
                        is_non_atomic_inline &&
                        inline_edge_text_ls(ch, true, lead_starts_ws, lead_any);
                    if (lead_ok && prev_run_has_text_ls && std::fabs(ls) > kIntrinsicCalcEps) {
                        constexpr float kInterLsAcrossSingleSpace = 2.0F;
                        inter_ls_adj = (trailing_ws > 0.0F && !lead_starts_ws)
                                           ? (kInterLsAcrossSingleSpace * ls)
                                           : ls;
                    }
                    run_max = std::max(0.0F, run_max + trailing_ws + inter_ls_adj + cs.max_content_width + mh);
                    trailing_ws = 0.0F;
                    if (!is_non_atomic_inline) {
                        prev_run_has_text_ls = false;
                    } else if (lead_any) {
                        bool tail_ends_ws = false;
                        bool tail_any = false;
                        prev_run_has_text_ls =
                            inline_edge_text_ls(ch, false, tail_ends_ws, tail_any);
                    }
                    res.max_content_width =
                        std::max(res.max_content_width, std::max(0.0F, run_max + float_run_max));
                    const bool is_quirks_cell_img =
                        (b.kind == GRAVITY_BOX_TABLE_CELL && tree->document != nullptr &&
                         gravity_document_quirks_mode(tree->document) == GRAVITY_QUIRKS_YES &&
                         cb.dom_node != GRAVITY_NODE_INVALID &&
                         gravity_dom_node_local_name(tree->document, cb.dom_node) == GRAVITY_ATOM_IMG);
                    if (cb.kind == GRAVITY_BOX_INLINE) {
                        apply_unbroken_summary(edge_analyzer.analyze_box(ch));
                    } else if (is_quirks_cell_img) {
                        unbroken_run_w += c_min_w;
                        res.min_content_width =
                            std::max(res.min_content_width, apply_first_inline_indent(unbroken_run_w));
                    } else {
                        unbroken_run_w = 0.0F;
                    }
                }
            } else if (cb.style.float_mode != GRAVITY_FLOAT_NONE) {
                /* CSS 2.1 §10.3.5 / CSS Sizing 3 §5.1: non-cleared floats share the line with inline content. */
                const float mh = eval_nonpct_margin_h(cb);
                res.min_content_width =
                    std::max(res.min_content_width, std::max(0.0F, cs.min_content_width + mh));
                if (cb.style.clear_mode != GRAVITY_CLEAR_NONE) {
                    float_run_max = 0.0F;
                    run_max = 0.0F;
                    trailing_ws = 0.0F;
                    prev_run_has_text_ls = false;
                    on_first_line = false;
                }
                float_run_max += std::max(0.0F, cs.max_content_width + mh);
                unbroken_run_w = 0.0F;
                res.max_content_width =
                    std::max(res.max_content_width, std::max(0.0F, run_max + float_run_max));
            } else {
                const float mh = eval_nonpct_margin_h(cb);
                res.min_content_width =
                    std::max(res.min_content_width, std::max(0.0F, cs.min_content_width + mh));
                run_max = 0.0F;
                trailing_ws = 0.0F;
                float_run_max = 0.0F;
                unbroken_run_w = 0.0F;
                prev_run_has_text_ls = false;
                res.max_content_width =
                    std::max(res.max_content_width, std::max(0.0F, cs.max_content_width + mh));
                on_first_line = false;
            }
        }
    }
    float ar_pre_h_val = -1.0F;
    if (ex != nullptr && ex->has_aspect_ratio && ex->aspect_ratio > 0.0F &&
        (ignore_specified_width || b.style.width.unit == GRAVITY_LEN_AUTO ||
         b.style.width.unit == GRAVITY_LEN_NONE) &&
        (b.style.height.unit == GRAVITY_LEN_PERCENT ||
         (b.style.height.unit == GRAVITY_LEN_CALC && std::fabs(b.style.height.percent) > kIntrinsicCalcEps))) {
        const float anc_h = resolve_pre_resolved_anc_height_pct_base(tree, box);
        if (anc_h >= 0.0F) {
            ar_pre_h_val = resolve_length_px(b.style.height, anc_h, 0.0F);
        }
    }
    if (ex != nullptr && ex->has_aspect_ratio && ex->aspect_ratio > 0.0F &&
        (ignore_specified_width || b.style.width.unit == GRAVITY_LEN_AUTO ||
         b.style.width.unit == GRAVITY_LEN_NONE) &&
        (ar_pre_h_val >= 0.0F || b.style.height.unit == GRAVITY_LEN_PX ||
         (b.style.height.unit == GRAVITY_LEN_CALC && std::fabs(b.style.height.percent) <= kIntrinsicCalcEps))) {
        const float v_chr = pad.top + pad.bottom + brd.top + brd.bottom;
        float h_v = std::max(0.0F, (ar_pre_h_val >= 0.0F) ? ar_pre_h_val : b.style.height.value);
        if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) h_v = std::max(0.0F, h_v - v_chr);
        if (b.style.max_height.unit == GRAVITY_LEN_PX) {
            float mx_h = std::max(0.0F, b.style.max_height.value);
            if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) mx_h = std::max(0.0F, mx_h - v_chr);
            h_v = std::min(h_v, mx_h);
        }
        if (b.style.min_height.unit == GRAVITY_LEN_PX) {
            float mn_h = std::max(0.0F, b.style.min_height.value);
            if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) mn_h = std::max(0.0F, mn_h - v_chr);
            h_v = std::max(h_v, mn_h);
        }
        float ratio_c_w = h_v * ex->aspect_ratio;
        if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
            ratio_c_w = std::max(0.0F, ratio_c_w + v_chr * ex->aspect_ratio - chrome);
        }
        res.min_content_width = std::max(res.min_content_width, ratio_c_w);
        res.max_content_width = res.min_content_width;
    }
    /* CSS Multicol 1 §3.4 & CSS Containment 2 §3.2: intrinsic inline sizes of multi-column
     * containers combine column count, column width, and column-gap unless size-contained. */
    const bool mc_size_contained =
        (ex != nullptr &&
         (ex->contain_flags & (GRAVITY_CONTAIN_SIZE | GRAVITY_CONTAIN_INLINE_SIZE)) != 0U);
    if (ex != nullptr && !mc_size_contained && !is_vertical_writing_mode(ex->writing_mode) &&
        (b.kind == GRAVITY_BOX_BLOCK || b.kind == GRAVITY_BOX_INLINE_BLOCK ||
         b.kind == GRAVITY_BOX_TABLE_CELL)) {
        const bool has_mc_cnt = (ex->column_count > 0U);
        const bool has_mc_cw = (ex->column_width.unit == GRAVITY_LEN_PX && ex->column_width.value > 0.0F);
        if (has_mc_cnt || has_mc_cw) {
            float mc_gap_px = b.style.font_size_px;
            if (b.style.column_gap.unit == GRAVITY_LEN_PX ||
                (b.style.column_gap.unit == GRAVITY_LEN_CALC &&
                 std::fabs(b.style.column_gap.percent) <= kIntrinsicCalcEps)) {
                mc_gap_px = std::max(0.0F, b.style.column_gap.value);
            }
            float spanner_min_w = 0.0F;
            float spanner_max_w = 0.0F;
            for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID;
                 ch = tree->boxes[ch].next_sibling) {
                const BoxRecord& cb = tree->boxes[ch];
                if (is_out_of_flow(cb) || cb.style.float_mode != GRAVITY_FLOAT_NONE) continue;
                const GravityComputedStyleExt* cex = box_ext(tree, ch);
                if (cex != nullptr && cex->column_span_all) {
                    const IntrinsicSizes scs =
                        compute_intrinsic_sizes_impl(tree, ch, opts, false, true, depth + 1U);
                    const float smh = eval_nonpct_margin_h(cb);
                    spanner_min_w = std::max(spanner_min_w, std::max(0.0F, scs.min_content_width + smh));
                    spanner_max_w = std::max(spanner_max_w, std::max(0.0F, scs.max_content_width + smh));
                }
            }
            const float inner_min = res.min_content_width;
            const float inner_max = res.max_content_width;
            if (has_mc_cnt && has_mc_cw) {
                const float n = static_cast<float>(ex->column_count);
                const float cw_px = ex->column_width.value;
                res.max_content_width = std::max(spanner_max_w, n * cw_px + (n - 1.0F) * mc_gap_px);
                res.min_content_width = std::max(spanner_min_w, std::min(cw_px, inner_min));
            } else if (has_mc_cnt) {
                const float n = static_cast<float>(ex->column_count);
                res.max_content_width = std::max(spanner_max_w, n * inner_max + (n - 1.0F) * mc_gap_px);
                res.min_content_width = std::max(spanner_min_w, n * inner_min + (n - 1.0F) * mc_gap_px);
            } else {
                const float cw_px = ex->column_width.value;
                res.max_content_width = std::max(spanner_max_w, std::max(cw_px, inner_max));
                res.min_content_width = std::max(spanner_min_w, std::min(cw_px, inner_min));
            }
        }
    }
    res.min_content_width += chrome;
    res.max_content_width += chrome;
    if (!ignore_specified_width && b.kind != GRAVITY_BOX_TABLE_CELL &&
        b.style.min_width.unit == GRAVITY_LEN_MAX_CONTENT) {
        res.min_content_width = std::max(res.min_content_width, res.max_content_width);
    }
    return apply_calc_size_and_clamp_width(res);
}

IntrinsicSizes compute_intrinsic_sizes(const GravityLayoutTree* tree,
                                       GravityBoxId box,
                                       const GravityLayoutOptions& opts,
                                       bool ignore_specified_width,
                                       bool clamp_root_min_max) {
    return compute_intrinsic_sizes_impl(tree, box, opts, ignore_specified_width, clamp_root_min_max, 0U);
}

} /* namespace gravity::layout_internal */

extern "C" {

GravityLayoutOptions gravity_layout_default_options(void) {
    GravityLayoutOptions opts{};
    opts.viewport_width_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_WIDTH);
    opts.viewport_height_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT);
    opts.max_layout_depth = GRAVITY_DEFAULT_LAYOUT_MAX_DEPTH;
    opts.pixel_snap = true;
    return opts;
}

GravityTextMetrics gravity_layout_default_measure_text(const char* utf8,
                                                       size_t len,
                                                       float font_size_px,
                                                       uint16_t font_weight) {
    GravityTextMetrics m{};
    if (font_size_px <= 0.0F) return m;
    const float fs = font_size_px;
    const float asc = fs * static_cast<float>(GRAVITY_LAYOUT_ASCENT_NUM) /
                      static_cast<float>(GRAVITY_LAYOUT_ASCENT_DEN);
    m.ascent_px = asc;
    m.descent_px = fs - asc;
    if (utf8 == nullptr || len == 0U) return m;

    const float base_adv = fs * static_cast<float>(GRAVITY_LAYOUT_GLYPH_ADVANCE_NUM) /
                           static_cast<float>(GRAVITY_LAYOUT_GLYPH_ADVANCE_DEN);
    const float space_adv = fs * static_cast<float>(GRAVITY_LAYOUT_SPACE_ADVANCE_NUM) /
                            static_cast<float>(GRAVITY_LAYOUT_SPACE_ADVANCE_DEN);
    const float bold_mult = (static_cast<float>(font_weight) >= gravity::layout_internal::kMinWeightBold)
                                ? (gravity::layout_internal::kBoldScaleNum /
                                   gravity::layout_internal::kBoldScaleDen)
                                : 1.0F;

    float w = 0.0F;
    size_t i = 0U;
    while (i < len) {
        const uint8_t b = static_cast<uint8_t>(utf8[i]);
        if (b < 0x80U) {
            w += (b == ' ' || b == '\t') ? space_adv : base_adv;
            ++i;
        } else if ((b & 0xE0U) == 0xC0U) {
            const uint32_t cp2 = gravity::layout_internal::decode_box_utf8(std::string_view(utf8, len), i);
            if (cp2 != static_cast<uint32_t>(GRAVITY_UNICODE_SOFT_HYPHEN)) {
                w += base_adv;
            }
            i += 2U;
        } else if ((b & 0xF0U) == 0xE0U) {
            uint32_t cp = 0U;
            if (i + 2U < len) {
                cp = (static_cast<uint32_t>(b & 0x0FU) << 12U) |
                     (static_cast<uint32_t>(static_cast<uint8_t>(utf8[i + 1U]) & 0x3FU) << 6U) |
                     static_cast<uint32_t>(static_cast<uint8_t>(utf8[i + 2U]) & 0x3FU);
            }
            const bool zero_w =
                (cp >= static_cast<uint32_t>(GRAVITY_UNICODE_ZWSP) &&
                 cp <= static_cast<uint32_t>(GRAVITY_UNICODE_RLM)) ||
                (cp >= static_cast<uint32_t>(GRAVITY_UNICODE_BIDI_LRE) &&
                 cp <= static_cast<uint32_t>(GRAVITY_UNICODE_BIDI_RLO)) ||
                cp == static_cast<uint32_t>(GRAVITY_UNICODE_WORD_JOINER) ||
                (cp >= static_cast<uint32_t>(GRAVITY_UNICODE_BIDI_LRI) &&
                 cp <= static_cast<uint32_t>(GRAVITY_UNICODE_BIDI_PDI)) ||
                cp == static_cast<uint32_t>(GRAVITY_UNICODE_BOM);
            if (!zero_w) w += fs; /* Wide / CJK / symbol glyph approximation */
            i += 3U;
        } else {
            w += fs;
            i += ((b & 0xF8U) == 0xF0U) ? 4U : 1U;
        }
    }
    m.width_px = w * bold_mult;
    return m;
}

GravityStatus gravity_layout_compute(const GravityDocument* doc,
                                     const GravityStyleTree* styles,
                                     const GravityLayoutOptions* options,
                                     const GravityAllocator* allocator,
                                     GravityLayoutTree** out_layout) {
    if (doc == nullptr || styles == nullptr || out_layout == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    *out_layout = nullptr;

    GravityLayoutOptions opts =
        options != nullptr ? *options : gravity_layout_default_options();
    const GravityNodeId doc_elem = gravity_document_element(doc);
    const GravityNodeId root_dom = (doc_elem != GRAVITY_NODE_INVALID) ? doc_elem : gravity_document_root(doc);
    float root_gutter_left_px = 0.0F;
    if (root_dom != GRAVITY_NODE_INVALID) {
        const GravityComputedStyle* rst = gravity_css_style_for_node(styles, root_dom);
        const GravityComputedStyleExt* rext = gravity_css_style_ext_for_node(styles, root_dom);
        const GravityCssOverflow root_oy =
            (rext != nullptr) ? rext->overflow_y
                              : (rst != nullptr ? rst->overflow_y : GRAVITY_OVERFLOW_VISIBLE);
        const uint8_t root_sg = (rext != nullptr) ? rext->scrollbar_gutter : 0U;
        const bool gutter_active =
            (root_sg != static_cast<uint8_t>(GRAVITY_SCROLLBAR_GUTTER_AUTO)) &&
            root_oy != GRAVITY_OVERFLOW_HIDDEN && root_oy != GRAVITY_OVERFLOW_CLIP;
        if (gutter_active) {
            const float sb_px = static_cast<float>(GRAVITY_CLASSIC_SCROLLBAR_PX);
            if (root_sg == static_cast<uint8_t>(GRAVITY_SCROLLBAR_GUTTER_STABLE_BOTH)) {
                opts.viewport_width_px = std::max(0.0F, opts.viewport_width_px - sb_px * 2.0F);
                root_gutter_left_px = sb_px;
            } else {
                opts.viewport_width_px = std::max(0.0F, opts.viewport_width_px - sb_px);
            }
        }
    }
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityLayoutTree), alignof(GravityLayoutTree));
    if (mem == nullptr) return GRAVITY_ERR_OOM;

    auto* tree = new (mem) GravityLayoutTree();
    tree->allocator = alloc;
    tree->options = opts;
    tree->document = doc;
    tree->styles = styles;
    tree->boxes.emplace_back(); /* Index 0 reserved for GRAVITY_BOX_INVALID */
    tree->node_to_box.assign(gravity_document_node_count(doc) + 1U, GRAVITY_BOX_INVALID);

    gravity::layout_internal::DomBuildState build_state{};
    {
        bool any_style_contain = false;
        const size_t n_dom = gravity_document_node_count(doc);
        for (size_t ni = 1U; ni <= n_dom; ++ni) {
            const GravityComputedStyleExt* nex =
                gravity_css_style_ext_for_node(styles, static_cast<GravityNodeId>(ni));
            if (nex != nullptr && (nex->contain_flags & GRAVITY_CONTAIN_STYLE) != 0U) {
                any_style_contain = true;
                break;
            }
        }
        if (any_style_contain) {
            auto collect_ctr_cb = [](void* ctx, GravityNodeId node, uint8_t pkind,
                                     const char* txt, size_t len) {
                auto* dst = static_cast<std::unordered_map<uint64_t, std::string>*>(ctx);
                if (dst == nullptr) return;
                (*dst)[gravity::layout_internal::make_scoped_pseudo_key(node, pkind)] =
                    (txt != nullptr && len > 0U) ? std::string(txt, len) : std::string{};
            };
            gravity_css_eval_scoped_counters_for_doc(styles, doc, collect_ctr_cb,
                                                     &build_state.scoped_pseudo_text);
        }
    }
    gravity::layout_internal::build_boxes_from_dom(tree, doc, styles, root_dom, GRAVITY_BOX_INVALID, 0U,
                                                   build_state);
    if (tree->root_box != GRAVITY_BOX_INVALID) {
        /* CSS Writing Modes 4 §8: propagate principal writing-mode & direction from HTML <body>
         * to the Initial Containing Block / root layout box without mutating StyleTree computed styles. */
        if (root_dom != GRAVITY_NODE_INVALID &&
            gravity_dom_node_local_name(doc, root_dom) == GRAVITY_ATOM_HTML) {
            GravityNodeId body_dom = GRAVITY_NODE_INVALID;
            for (GravityNodeId ch = gravity_dom_node_first_child(doc, root_dom);
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_next_sibling(doc, ch)) {
                if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_ELEMENT &&
                    gravity_dom_node_local_name(doc, ch) == GRAVITY_ATOM_BODY) {
                    body_dom = ch;
                    break;
                }
            }
            if (body_dom != GRAVITY_NODE_INVALID) {
                const GravityComputedStyle* bst = gravity_css_style_for_node(styles, body_dom);
                const GravityComputedStyleExt* bex = gravity_css_style_ext_for_node(styles, body_dom);
                const GravityComputedStyleExt* rex = gravity_css_style_ext_for_node(styles, root_dom);
                /* CSS Containment 2 §2: any containment on <html> or <body> suppresses propagation
                 * of writing-mode and direction from <body> to the Initial Containing Block / root. */
                const bool contain_blocks_prop =
                    (rex != nullptr && rex->contain_flags != 0U) ||
                    (bex != nullptr && bex->contain_flags != 0U);
                if (!contain_blocks_prop) {
                    if (bex != nullptr && rex != nullptr && bex->writing_mode != rex->writing_mode) {
                        auto [rit, rins] = tree->synthetic_exts.try_emplace(tree->root_box);
                        (void)rins;
                        rit->second = *rex;
                        rit->second.writing_mode = bex->writing_mode;
                    }
                    if (bst != nullptr && bst->direction != tree->boxes[tree->root_box].style.direction) {
                        auto& rbox = tree->boxes[tree->root_box];
                        const GravityCssDirection old_dir = rbox.style.direction;
                        rbox.style.direction = bst->direction;
                        const bool was_default_start =
                            (old_dir == GRAVITY_DIRECTION_LTR && rbox.style.text_align == GRAVITY_TEXT_ALIGN_LEFT) ||
                            (old_dir == GRAVITY_DIRECTION_RTL && rbox.style.text_align == GRAVITY_TEXT_ALIGN_RIGHT);
                        if (was_default_start) {
                            rbox.style.text_align = (bst->direction == GRAVITY_DIRECTION_RTL)
                                                        ? GRAVITY_TEXT_ALIGN_RIGHT
                                                        : GRAVITY_TEXT_ALIGN_LEFT;
                        }
                    }
                }
            }
        }
        gravity::layout_internal::resolve_run_in_boxes(tree, tree->root_box);
        gravity::layout_internal::wrap_mixed_inline_runs(tree, tree->root_box);
        if (gravity::layout_internal::is_out_of_flow(tree->boxes[tree->root_box])) {
            tree->boxes[tree->root_box].oof_queued = true;
            tree->deferred_oof_boxes.push_back(tree->root_box);
        }
        gravity::layout_internal::FloatTracker root_floats;
        gravity::layout_internal::layout_box_node(tree, styles, tree->root_box,
                                                  opts.viewport_width_px,
                                                  opts.viewport_height_px, true, opts, 0U,
                                                  &root_floats, 0.0F, nullptr);
        const auto& root_b = tree->boxes[tree->root_box];
        if (!gravity::layout_internal::is_out_of_flow(root_b)) {
            const float root_mx =
                ((root_b.kind == GRAVITY_BOX_TABLE) ? 0.0F : root_b.margin.left) + root_gutter_left_px;
            const float root_my = root_b.margin.top;
            if (root_mx != 0.0F || root_my != 0.0F) {
                gravity::layout_internal::shift_box_subtree(tree, tree->root_box, root_mx, root_my);
            }
        }
        gravity::layout_internal::position_all_out_of_flow(tree, styles, opts, 0U);
        gravity::layout_internal::apply_sticky_offsets_pass(tree, opts);
        /* CSS Contain 2 §2 / CSS Backgrounds 3 §2.11.2: any containment (including size,
         * inline-size, or style) on <html> or <body> blocks canvas background propagation.
         * Applied post-layout on root/body synthetic ext so layout & CSSOM remain untouched. */
        {
            static constexpr uint8_t kContainNonLayoutBgBlockMask = static_cast<uint8_t>(
                GRAVITY_CONTAIN_SIZE | GRAVITY_CONTAIN_INLINE_SIZE | GRAVITY_CONTAIN_STYLE);
            auto mark_root_or_body_bg_block = [&](GravityBoxId bid) {
                if (bid == GRAVITY_BOX_INVALID || bid >= tree->boxes.size()) return;
                const auto syn_it = tree->synthetic_exts.find(bid);
                if (syn_it != tree->synthetic_exts.end()) {
                    if ((syn_it->second.contain_flags & kContainNonLayoutBgBlockMask) != 0U &&
                        (syn_it->second.contain_flags & GRAVITY_CONTAIN_LAYOUT) == 0U) {
                        syn_it->second.contain_flags =
                            static_cast<uint8_t>(syn_it->second.contain_flags | GRAVITY_CONTAIN_LAYOUT);
                    }
                    return;
                }
                const GravityComputedStyleExt* cur_ex = gravity::layout_internal::box_ext(tree, bid);
                if (cur_ex != nullptr && (cur_ex->contain_flags & kContainNonLayoutBgBlockMask) != 0U &&
                    (cur_ex->contain_flags & GRAVITY_CONTAIN_LAYOUT) == 0U) {
                    /* cur_ex comes from tree->styles (disjoint from synthetic_exts), so in-place
                     * map entry assignment avoids an ~18 KiB GravityComputedStyleExt stack copy. */
                    GravityComputedStyleExt& dst = tree->synthetic_exts[bid];
                    dst = *cur_ex;
                    dst.contain_flags = static_cast<uint8_t>(dst.contain_flags | GRAVITY_CONTAIN_LAYOUT);
                }
            };
            mark_root_or_body_bg_block(tree->root_box);
            for (GravityBoxId ch = tree->boxes[tree->root_box].first_child;
                 ch != GRAVITY_BOX_INVALID;
                 ch = tree->boxes[ch].next_sibling) {
                const GravityNodeId cn = tree->boxes[ch].dom_node;
                if (cn != GRAVITY_NODE_INVALID &&
                    gravity_dom_node_local_name(doc, cn) == GRAVITY_ATOM_BODY) {
                    mark_root_or_body_bg_block(ch);
                    break;
                }
            }
        }
    }

    *out_layout = tree;
    return GRAVITY_OK;
}

void gravity_layout_destroy(GravityLayoutTree* tree) {
    if (tree == nullptr) return;
    const GravityAllocator* alloc = tree->allocator;
    tree->~GravityLayoutTree();
    gravity_free_aligned(alloc, tree, sizeof(GravityLayoutTree), alignof(GravityLayoutTree));
}

size_t gravity_layout_box_count(const GravityLayoutTree* tree) {
    return tree != nullptr && tree->boxes.size() > 1U ? tree->boxes.size() - 1U : 0U;
}

GravityBoxId gravity_layout_root_box(const GravityLayoutTree* tree) {
    return tree != nullptr ? tree->root_box : GRAVITY_BOX_INVALID;
}

bool gravity_layout_get_box(const GravityLayoutTree* tree,
                            GravityBoxId box,
                            GravityLayoutBoxView* out_view) {
    if (tree == nullptr || out_view == nullptr || box == GRAVITY_BOX_INVALID ||
        box >= tree->boxes.size()) {
        return false;
    }
    const auto& b = tree->boxes[box];
    out_view->id = box;
    out_view->kind = b.kind;
    out_view->dom_node = b.dom_node;
    out_view->parent = b.parent;
    out_view->first_child = b.first_child;
    out_view->next_sibling = b.next_sibling;
    out_view->border_box = b.border_box;
    out_view->content_box = b.content_box;
    out_view->margin = b.margin;
    out_view->padding = b.padding;
    out_view->border = b.border;
    out_view->style = b.style;
    out_view->text = GravityStrSpan{b.text.data(), b.text.size()};
    out_view->pseudo_kind = b.pseudo_kind;
    out_view->pseudo_host_node = b.pseudo_host_node;
    return true;
}

GravityBoxId gravity_layout_box_for_node(const GravityLayoutTree* tree, GravityNodeId node) {
    if (tree == nullptr || node >= tree->node_to_box.size()) return GRAVITY_BOX_INVALID;
    return tree->node_to_box[node];
}

GravityNodeId gravity_layout_hit_test(const GravityLayoutTree* tree, float x_px, float y_px) {
    if (tree == nullptr || tree->root_box == GRAVITY_BOX_INVALID) return GRAVITY_NODE_INVALID;
    gravity::layout_internal::HitOrder best_order{INT32_MIN, 0U};
    uint32_t counter = 0U;
    GravityNodeId best = GRAVITY_NODE_INVALID;
    gravity::layout_internal::hit_test_walk(tree, tree->root_box, x_px, y_px, 0, counter,
                                            best_order, best);
    return best;
}

bool gravity_layout_box_scroll_size(const GravityLayoutTree* tree,
                                    GravityBoxId box,
                                    float* out_scroll_w,
                                    float* out_scroll_h) {
    if (tree == nullptr || box == GRAVITY_BOX_INVALID || box >= tree->boxes.size()) {
        return false;
    }
    const auto& b = tree->boxes[box];
    if (out_scroll_w != nullptr) *out_scroll_w = std::max(b.content_box.width, b.scroll_width);
    if (out_scroll_h != nullptr) *out_scroll_h = std::max(b.content_box.height, b.scroll_height);
    return true;
}

bool gravity_layout_box_sticky_metrics(const GravityLayoutTree* tree,
                                       GravityBoxId box,
                                       float* out_cum_shift_x,
                                       float* out_cum_shift_y,
                                       float* out_sp_w,
                                       float* out_sp_h) {
    if (out_cum_shift_x != nullptr) *out_cum_shift_x = 0.0F;
    if (out_cum_shift_y != nullptr) *out_cum_shift_y = 0.0F;
    if (out_sp_w != nullptr) *out_sp_w = 0.0F;
    if (out_sp_h != nullptr) *out_sp_h = 0.0F;
    if (tree == nullptr || box == GRAVITY_BOX_INVALID || box >= tree->boxes.size()) {
        return false;
    }
    float cum_dx = 0.0F;
    float cum_dy = 0.0F;
    for (GravityBoxId cur = box; cur != GRAVITY_BOX_INVALID && cur < tree->boxes.size();
         cur = tree->boxes[cur].parent) {
        cum_dx += tree->boxes[cur].sticky_shift_x;
        cum_dy += tree->boxes[cur].sticky_shift_y;
    }
    if (out_cum_shift_x != nullptr) *out_cum_shift_x = cum_dx;
    if (out_cum_shift_y != nullptr) *out_cum_shift_y = cum_dy;
    const auto& self = tree->boxes[box];
    if (out_sp_w != nullptr) *out_sp_w = self.sticky_sp_w;
    if (out_sp_h != nullptr) *out_sp_h = self.sticky_sp_h;
    return self.has_sticky_sp || cum_dx != 0.0F || cum_dy != 0.0F;
}

bool gravity_layout_grid_resolved_tracks(const GravityLayoutTree* tree,
                                         GravityBoxId box,
                                         const float** out_cols,
                                         size_t* out_col_count,
                                         const float** out_rows,
                                         size_t* out_row_count) {
    if (out_cols != nullptr) *out_cols = nullptr;
    if (out_col_count != nullptr) *out_col_count = 0U;
    if (out_rows != nullptr) *out_rows = nullptr;
    if (out_row_count != nullptr) *out_row_count = 0U;
    if (tree == nullptr || box == GRAVITY_BOX_INVALID || box >= tree->boxes.size()) {
        return false;
    }
    const auto& b = tree->boxes[box];
    if (b.kind != GRAVITY_BOX_GRID) return false;
    if (out_cols != nullptr && !b.resolved_grid_cols.empty()) *out_cols = b.resolved_grid_cols.data();
    if (out_col_count != nullptr) *out_col_count = b.resolved_grid_cols.size();
    if (out_rows != nullptr && !b.resolved_grid_rows.empty()) *out_rows = b.resolved_grid_rows.data();
    if (out_row_count != nullptr) *out_row_count = b.resolved_grid_rows.size();
    return !b.resolved_grid_cols.empty() || !b.resolved_grid_rows.empty();
}

bool gravity_layout_grid_resolved_track_bounds(const GravityLayoutTree* tree,
                                               GravityBoxId box,
                                               size_t* out_col_explicit_offset,
                                               size_t* out_col_explicit_count,
                                               size_t* out_row_explicit_offset,
                                               size_t* out_row_explicit_count) {
    if (out_col_explicit_offset != nullptr) *out_col_explicit_offset = 0U;
    if (out_col_explicit_count != nullptr) *out_col_explicit_count = 0U;
    if (out_row_explicit_offset != nullptr) *out_row_explicit_offset = 0U;
    if (out_row_explicit_count != nullptr) *out_row_explicit_count = 0U;
    if (tree == nullptr || box == GRAVITY_BOX_INVALID || box >= tree->boxes.size()) {
        return false;
    }
    const auto& b = tree->boxes[box];
    if (b.kind != GRAVITY_BOX_GRID) return false;
    if (out_col_explicit_offset != nullptr) *out_col_explicit_offset = b.resolved_grid_col_explicit_offset;
    if (out_col_explicit_count != nullptr) *out_col_explicit_count = b.resolved_grid_col_explicit_count;
    if (out_row_explicit_offset != nullptr) *out_row_explicit_offset = b.resolved_grid_row_explicit_offset;
    if (out_row_explicit_count != nullptr) *out_row_explicit_count = b.resolved_grid_row_explicit_count;
    return true;
}

bool gravity_layout_viewport_size(const GravityLayoutTree* tree,
                                  float* out_width_px,
                                  float* out_height_px) {
    if (tree == nullptr) return false;
    if (out_width_px != nullptr) *out_width_px = tree->options.viewport_width_px;
    if (out_height_px != nullptr) *out_height_px = tree->options.viewport_height_px;
    return true;
}

bool gravity_layout_pixel_snap(const GravityLayoutTree* tree) {
    return tree != nullptr ? tree->options.pixel_snap : true;
}

bool gravity_layout_box_has_synthetic_clip(const GravityLayoutTree* tree, GravityBoxId box) {
    if (tree == nullptr || box == GRAVITY_BOX_INVALID || box >= tree->boxes.size()) {
        return false;
    }
    return tree->boxes[box].synthetic_clip;
}

size_t gravity_layout_collapsed_border_count(const GravityLayoutTree* tree) {
    return tree != nullptr ? tree->collapsed_border_segs.size() : 0U;
}

bool gravity_layout_collapsed_border_at(const GravityLayoutTree* tree,
                                        size_t index,
                                        GravityCollapsedBorderSeg* out_seg) {
    if (tree == nullptr || out_seg == nullptr || index >= tree->collapsed_border_segs.size()) {
        return false;
    }
    *out_seg = tree->collapsed_border_segs[index];
    return true;
}

const GravityComputedStyleExt* gravity_layout_box_style_ext(const GravityLayoutTree* tree,
                                                            GravityBoxId box) {
    if (tree == nullptr || box == GRAVITY_BOX_INVALID || box >= tree->boxes.size()) {
        return nullptr;
    }
    return gravity::layout_internal::box_ext(tree, box);
}

bool gravity_layout_box_multicol_geometry(const GravityLayoutTree* tree,
                                          GravityBoxId box,
                                          uint32_t* out_column_count,
                                          float* out_column_width_px,
                                          float* out_column_gap_px) {
    if (tree == nullptr || box == GRAVITY_BOX_INVALID || box >= tree->boxes.size()) {
        return false;
    }
    const auto& b = tree->boxes[box];
    if (b.multicol_count <= 1U || b.multicol_col_w <= 0.0F) {
        return false;
    }
    if (out_column_count != nullptr) *out_column_count = b.multicol_count;
    if (out_column_width_px != nullptr) *out_column_width_px = b.multicol_col_w;
    if (out_column_gap_px != nullptr) *out_column_gap_px = b.multicol_gap;
    return true;
}

size_t gravity_layout_box_text_fragment_count(const GravityLayoutTree* tree,
                                              GravityBoxId box) {
    if (tree == nullptr || box == GRAVITY_BOX_INVALID || box >= tree->boxes.size()) {
        return 0U;
    }
    return tree->boxes[box].text_line_frags.size();
}

bool gravity_layout_box_text_fragment_at(const GravityLayoutTree* tree,
                                         GravityBoxId box,
                                         size_t index,
                                         GravityTextLineFragmentView* out_frag) {
    if (tree == nullptr || out_frag == nullptr || box == GRAVITY_BOX_INVALID ||
        box >= tree->boxes.size()) {
        return false;
    }
    const auto& frags = tree->boxes[box].text_line_frags;
    if (index >= frags.size()) return false;
    out_frag->content_box = frags[index].content_box;
    out_frag->text = GravityStrSpan{frags[index].text.data(), frags[index].text.size()};
    return true;
}

bool gravity_layout_box_multicol_projection(const GravityLayoutTree* tree,
                                            GravityBoxId box,
                                            GravityMulticolProjectionView* out_proj) {
    if (tree == nullptr || out_proj == nullptr || box == GRAVITY_BOX_INVALID ||
        box >= tree->boxes.size()) {
        return false;
    }
    auto it = tree->multicol_projections.find(box);
    if (it == tree->multicol_projections.end() || !it->second.active) {
        return false;
    }
    const auto& src = it->second;
    out_proj->active = src.active;
    out_proj->is_vert = src.is_vert;
    out_proj->vert_rl = src.vert_rl;
    out_proj->rtl = src.rtl;
    out_proj->col_count = src.col_count;
    out_proj->page_count = src.page_count;
    out_proj->col_inline_size = src.col_inline_size;
    out_proj->col_gap = src.col_gap;
    out_proj->page_block_size = src.page_block_size;
    out_proj->strip_origin_b = src.strip_origin_b;
    out_proj->content_rect = src.content_rect;
    return true;
}

bool gravity_layout_box_multicol_page_range(const GravityLayoutTree* tree,
                                            GravityBoxId box,
                                            uint32_t page_index,
                                            float* out_start_b,
                                            float* out_end_b) {
    if (tree == nullptr || box == GRAVITY_BOX_INVALID || box >= tree->boxes.size()) {
        return false;
    }
    auto it = tree->multicol_projections.find(box);
    if (it == tree->multicol_projections.end() || !it->second.active) {
        return false;
    }
    const auto& src = it->second;
    float start_b = static_cast<float>(page_index) * src.page_block_size;
    float end_b = start_b + src.page_block_size;
    if (page_index < src.page_starts.size() && page_index < src.page_ends.size()) {
        start_b = src.page_starts[page_index];
        end_b = src.page_ends[page_index];
    }
    if (out_start_b != nullptr) *out_start_b = start_b;
    if (out_end_b != nullptr) *out_end_b = end_b;
    return true;
}

size_t gravity_layout_node_client_rects(const GravityLayoutTree* tree,
                                        GravityNodeId node,
                                        GravityRect* out_rects,
                                        size_t cap) {
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return 0U;
    std::vector<GravityRect> rects;
    for (size_t bi = 1U; bi < tree->boxes.size(); ++bi) {
        const auto& b = tree->boxes[bi];
        if (b.dom_node != node || b.pseudo_kind != 0U) continue;
        if (b.kind == GRAVITY_BOX_INLINE && !b.inline_line_frags.empty()) {
            for (const GravityRect& fr : b.inline_line_frags) rects.push_back(fr);
        } else {
            rects.push_back(b.border_box);
        }
    }
    if (out_rects != nullptr && cap > 0U) {
        const size_t n = std::min(cap, rects.size());
        for (size_t i = 0U; i < n; ++i) out_rects[i] = rects[i];
    }
    return rects.size();
}

bool gravity_layout_get_precise_height(const GravityLayoutTree* tree,
                                       GravityBoxId box,
                                       double* out_height) {
    if (tree == nullptr || box == GRAVITY_BOX_INVALID || box >= tree->boxes.size() ||
        out_height == nullptr) {
        return false;
    }
    const auto& b = tree->boxes[box];
    *out_height = (b.precise_border_h >= 0.0)
                      ? b.precise_border_h
                      : static_cast<double>(b.border_box.height);
    return true;
}

} /* extern "C" */
