#include "layout_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

extern "C" {
uint8_t gravity_css_margin_trim_mask_for_node(const GravityStyleTree* tree, GravityNodeId node);
const char* gravity_css_block_ellipsis_for_node(const GravityStyleTree* tree,
                                                GravityNodeId node,
                                                size_t* out_len);
const char* gravity_css_text_overflow_string_for_node(const GravityStyleTree* tree,
                                                      GravityNodeId node,
                                                      size_t* out_len);
bool gravity_css_unicode_bidi_is_plaintext(const GravityStyleTree* tree, GravityNodeId node);
uint8_t gravity_css_word_space_transform_for_node(const GravityStyleTree* tree, GravityNodeId node);
uint8_t gravity_css_white_space_trim_mask_for_node(const GravityStyleTree* tree, GravityNodeId node);
bool gravity_css_wrap_inside_avoid_for_node(const GravityStyleTree* tree, GravityNodeId node);
uint8_t gravity_css_text_autospace_mask_for_node(const GravityStyleTree* tree, GravityNodeId node);
uint8_t gravity_css_text_justify_for_node(const GravityStyleTree* tree, GravityNodeId node);
bool gravity_css_continue_is_discard(const GravityStyleTree* tree, GravityNodeId node);
bool gravity_css_line_clamp_has_auto_size(const GravityStyleTree* tree, GravityNodeId node);
bool gravity_css_pseudo_has_implicit_anchor(const GravityStyleTree* tree,
                                            GravityNodeId host_node,
                                            uint8_t pseudo_kind);
bool gravity_css_box_has_anchor_name(const GravityStyleTree* tree,
                                     GravityNodeId node,
                                     uint8_t pseudo_kind,
                                     const char* name);
bool gravity_css_box_has_anchor_scope_name(const GravityStyleTree* tree,
                                           GravityNodeId node,
                                           uint8_t pseudo_kind,
                                           const char* name,
                                           bool* out_scope_all);
uint8_t gravity_css_position_visibility_flags(const GravityStyleTree* tree,
                                              GravityNodeId node,
                                              uint8_t pseudo_kind);
bool gravity_css_resolve_pseudo_position_area(const GravityStyleTree* tree,
                                              GravityNodeId host_node,
                                              uint8_t pseudo_kind,
                                              GravityCssWritingMode cb_wm,
                                              GravityCssDirection cb_dir,
                                              GravityCssPositionAreaTracks* out_tracks);
bool gravity_css_eval_anchor_math_prop(const GravityStyleTree* tree,
                                       GravityNodeId node,
                                       uint8_t pseudo_kind,
                                       const char* prop_name,
                                       float cb_basis_px,
                                       float font_px,
                                       bool (*resolve_cb)(void*, bool, const GravityCssAnchorSpec*, float*),
                                       void* user_ctx,
                                       float* out_px,
                                       bool* out_has_anchor_expr,
                                       bool* out_used_default_anchor);
const GravityComputedStyleExt* gravity_css_first_line_ext_for_node(const GravityStyleTree* tree,
                                                                   GravityNodeId node);
uint8_t gravity_css_marker_line_break_mode_for_node(const GravityStyleTree* tree,
                                                    GravityNodeId node);
const GravityComputedStyleExt* gravity_css_fallback_style_ext(const GravityStyleTree* tree);
bool gravity_css_inline_border_left_em(const GravityStyleTree* tree,
                                       GravityNodeId node,
                                       float* out_em);
}

namespace gravity::layout_internal {
namespace {

constexpr float kHalf = 0.5F;
constexpr float kFlowEps = 0.01F;
constexpr float kMinFloatProbeHeightPx = 1.0F;

/* CSS 2.2 §9.5: epsilon-tolerant float band query preventing touching-edge rounding collisions
 * while accurately detecting floats overlapping any portion of [y, y + band_h]. */
void available_float_band_eps(const FloatTracker& floats,
                              float y,
                              float band_h,
                              float container_x,
                              float container_w,
                              float& out_left_x,
                              float& out_avail_w) noexcept {
    float left = container_x;
    float right = container_x + container_w;
    for (const FloatRect& f : floats.floats) {
        if (f.y < y + band_h - kFlowEps && (f.y + f.height) > y + kFlowEps) {
            if (f.side == GRAVITY_FLOAT_LEFT) {
                left = std::max(left, f.x + f.width);
            } else if (f.side == GRAVITY_FLOAT_RIGHT) {
                right = std::min(right, f.x);
            }
        }
    }
    out_left_x = left;
    out_avail_w = std::max(0.0F, right - left);
}
constexpr float kTabStopEps = 1.0e-4F;
constexpr uint32_t kLineClampAutoSentinel = UINT32_MAX;
constexpr uint8_t kSyntheticEllipsisPseudoKind = 250U;
constexpr uint8_t kSyntheticBlockEllipsisPseudoKind = 251U;
constexpr uint8_t kSyntheticWbrSpacePseudoKind = 252U;
constexpr uint8_t kSyntheticInsideMarkerPseudoKind = 253U;
constexpr uint8_t kSyntheticOutsideMarkerPseudoKind = 254U;
constexpr uint8_t kMarginTrimBlockStart = 1U << 0;
constexpr uint8_t kMarginTrimBlockEnd = 1U << 1;
constexpr uint8_t kWsTrimDiscardBefore = 1U << 0;
constexpr uint8_t kWsTrimDiscardAfter = 1U << 1;
constexpr uint8_t kWsTrimDiscardInner = 1U << 2;
constexpr uint8_t kWordSpaceTransformSpace = 1U;
constexpr uint8_t kPosVisAnchorsValid = 1U << 0;
constexpr uint8_t kPosVisAnchorsVisible = 1U << 1;
constexpr uint8_t kPosVisNoOverflow = 1U << 2;
constexpr float kPosAreaPercentDenom = 100.0F;
constexpr uint8_t kWordSpaceTransformIdeographic = 2U;
constexpr uint8_t kTextAutospaceIdeographAlpha = 1U << 0;
constexpr uint8_t kTextAutospaceIdeographNumeric = 1U << 1;
constexpr uint8_t kTextJustifyAuto = 0U;
constexpr uint8_t kTextJustifyNone = 1U;
constexpr uint8_t kTextJustifyInterChar = 3U;
constexpr uint8_t kBreakFlagInsideAvoid = 1U << 0;
constexpr uint8_t kBreakFlagBeforeForced = 1U << 1;
constexpr uint8_t kBreakFlagAfterForced = 1U << 2;
constexpr float kAhemSquareChThreshold = 0.95F;
constexpr uint8_t kOpaqueAlpha = 255U;
constexpr float kUnsetSizeSentinelPx = -1.0F;
constexpr size_t kAnchorSizeAxisCount = 2U;
constexpr uint8_t kPosAreaEndTrack = static_cast<uint8_t>(GRAVITY_CSS_POSITION_AREA_GRID_TRACKS);
constexpr size_t kPosAreaGridLineCount =
    static_cast<size_t>(GRAVITY_CSS_POSITION_AREA_GRID_TRACKS) + 1U;
constexpr size_t kSentinelFragCount = 2U;
constexpr uint8_t kFlowUtf8ContMask = 0xC0U;
constexpr uint8_t kFlowUtf8ContTag = 0x80U;
constexpr uint32_t kFlowMaxProjectedMulticolPages = 16384U;

bool is_flow_utf8_cont(char c) noexcept {
    return (static_cast<uint8_t>(c) & kFlowUtf8ContMask) == kFlowUtf8ContTag;
}

uint32_t safe_ceil_multicol_pages(float num, float denom) noexcept {
    if (!(denom > kFlowEps) || !std::isfinite(num) || !std::isfinite(denom) || num <= 0.0F) {
        return 1U;
    }
    const float q = std::ceil(num / denom);
    if (!std::isfinite(q) || q < 1.0F) return 1U;
    const float max_f = static_cast<float>(kFlowMaxProjectedMulticolPages);
    if (q >= max_f) return kFlowMaxProjectedMulticolPages;
    return static_cast<uint32_t>(q);
}
/* CSS Text 4 §2.4: automatic ideograph-alpha / ideograph-numeric spacing is 1/8em. */
constexpr float kTextAutospaceAdvanceEm = 0.125F;
constexpr uint32_t kUax14Nbsp = 0x00A0U;
constexpr uint32_t kUax14NonBreakingHyphen = 0x2011U;
constexpr uint32_t kUax14NarrowNbsp = 0x202FU;
constexpr uint32_t kUax14WordJoiner = 0x2060U;
constexpr uint32_t kUax14Zwnbsp = 0xFEFFU;
constexpr uint32_t kBidiHebrewStart = 0x0590U;
constexpr uint32_t kBidiMiscEnd = 0x08FFU;
constexpr uint32_t kBidiPresAStart = 0xFB50U;
constexpr uint32_t kBidiPresAEnd = 0xFDFFU;
constexpr uint32_t kBidiPresBStart = 0xFE70U;
constexpr uint32_t kBidiPresBEnd = 0xFEFFU;
constexpr uint32_t kCjkBreakStart = 0x2E80U;
constexpr uint32_t kCjkBreakEnd = 0xFAFFU;
constexpr uint32_t kZeroWidthSpace = 0x200BU;

/* CSS Text Level 3 §5.3: line-break character classes. */
constexpr uint8_t kLineBreakNormal = 0U;
constexpr uint8_t kLineBreakStrict = 1U;
constexpr uint8_t kLineBreakLoose = 2U;
constexpr uint8_t kLineBreakAnywhere = 3U;

bool is_conditional_japanese_starter(uint32_t cp) noexcept {
    switch (cp) {
        case 0x3041U: case 0x3043U: case 0x3045U: case 0x3047U: case 0x3049U:
        case 0x3063U: case 0x3083U: case 0x3085U: case 0x3087U: case 0x308EU:
        case 0x3095U: case 0x3096U:
        case 0x30A1U: case 0x30A3U: case 0x30A5U: case 0x30A7U: case 0x30A9U:
        case 0x30C3U: case 0x30E3U: case 0x30E5U: case 0x30E7U: case 0x30EEU:
        case 0x30F5U: case 0x30F6U: case 0x30FCU:
            return true;
        default:
            return (cp >= 0x31F0U && cp <= 0x31FFU) || (cp >= 0xFF67U && cp <= 0xFF70U);
    }
}

bool is_centered_punct_cpm(uint32_t cp) noexcept {
    switch (cp) {
        case 0x30FBU: case 0xFF1AU: case 0xFF1BU: case 0xFF65U: case 0x203CU:
        case 0x2047U: case 0x2048U: case 0x2049U: case 0xFF01U: case 0xFF1FU:
            return true;
        default: return false;
    }
}

bool is_cjk_hyphen(uint32_t cp) noexcept {
    return cp == 0x301CU || cp == 0x30A0U;
}

bool is_cjk_inseparable(uint32_t cp) noexcept {
    switch (cp) {
        case 0x2024U: case 0x2025U: case 0x2026U: case 0x22EFU: case 0xFE19U:
            return true;
        default: return false;
    }
}

bool is_cjk_iteration(uint32_t cp) noexcept {
    switch (cp) {
        case 0x3005U: case 0x303BU: case 0x309DU: case 0x309EU: case 0x30FDU: case 0x30FEU:
            return true;
        default: return false;
    }
}

bool is_cjk_postfix_po(uint32_t cp) noexcept {
    switch (cp) {
        case 0x00B0U: case 0x2030U: case 0x2032U: case 0x2033U: case 0x2035U:
        case 0x2103U: case 0x2109U: case 0xFE6AU: case 0xFF05U: case 0xFFE0U:
            return true;
        default: return false;
    }
}

bool is_cjk_prefix_pr(uint32_t cp) noexcept {
    switch (cp) {
        case 0x00B1U: case 0x20ACU: case 0x2116U: case 0xFE69U:
        case 0xFF04U: case 0xFFE1U: case 0xFFE5U: case 0xFFE6U:
            return true;
        default: return false;
    }
}

bool is_cjk_line_break_class_char(uint32_t cp) noexcept {
    return is_conditional_japanese_starter(cp) || is_centered_punct_cpm(cp) ||
           is_cjk_hyphen(cp) || is_cjk_inseparable(cp) || is_cjk_iteration(cp) ||
           is_cjk_postfix_po(cp) || is_cjk_prefix_pr(cp);
}

bool is_break_before_forbidden(uint32_t cp, uint8_t lb_mode, bool is_ja_or_zh) noexcept {
    if (lb_mode == kLineBreakAnywhere) return false;
    if (is_conditional_japanese_starter(cp)) return lb_mode == kLineBreakStrict;
    if (is_centered_punct_cpm(cp)) return !is_ja_or_zh || lb_mode != kLineBreakLoose;
    if (is_cjk_hyphen(cp)) return !is_ja_or_zh || lb_mode == kLineBreakStrict;
    if (is_cjk_inseparable(cp)) return lb_mode != kLineBreakLoose;
    if (is_cjk_iteration(cp)) return lb_mode != kLineBreakLoose;
    if (is_cjk_postfix_po(cp)) return !is_ja_or_zh || lb_mode != kLineBreakLoose;
    if (is_cjk_prefix_pr(cp)) return is_ja_or_zh && lb_mode != kLineBreakLoose;
    return false;
}

bool is_lang_ja_or_zh(const GravityDocument* doc, GravityNodeId node) noexcept {
    if (doc == nullptr) return false;
    for (GravityNodeId cur = node; cur != GRAVITY_NODE_INVALID;
         cur = gravity_dom_node_parent(doc, cur)) {
        if (gravity_dom_node_kind(doc, cur) != GRAVITY_NODE_ELEMENT) continue;
        const size_t ac = gravity_dom_element_attr_count(doc, cur);
        for (size_t ai = 0U; ai < ac; ++ai) {
            GravityAttrView av{};
            if (!gravity_dom_element_attr_at(doc, cur, ai, &av)) continue;
            if (av.name_str.length == 4U && av.name_str.data != nullptr) {
                const char* nm = av.name_str.data;
                const auto lo = [](char c) noexcept -> char {
                    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
                };
                if (lo(nm[0]) == 'l' && lo(nm[1]) == 'a' && lo(nm[2]) == 'n' && lo(nm[3]) == 'g') {
                    if (av.value.data == nullptr || av.value.length < 2U) return false;
                    const char c0 = lo(av.value.data[0]);
                    const char c1 = lo(av.value.data[1]);
                    const bool ok_sep = (av.value.length == 2U || av.value.data[2] == '-');
                    return ok_sep && ((c0 == 'j' && c1 == 'a') || (c0 == 'z' && c1 == 'h'));
                }
            }
        }
    }
    return false;
}

size_t utf8_decode_one(std::string_view s, size_t i, uint32_t& out_cp) noexcept {
    const uint8_t b = static_cast<uint8_t>(s[i]);
    if (b < 0x80U) {
        out_cp = b;
        return 1U;
    }
    if ((b & 0xE0U) == 0xC0U && i + 1U < s.size()) {
        out_cp = ((b & 0x1FU) << 6U) | (static_cast<uint8_t>(s[i + 1U]) & 0x3FU);
        return 2U;
    }
    if ((b & 0xF0U) == 0xE0U && i + 2U < s.size()) {
        out_cp = ((b & 0x0FU) << 12U) | ((static_cast<uint8_t>(s[i + 1U]) & 0x3FU) << 6U) |
                 (static_cast<uint8_t>(s[i + 2U]) & 0x3FU);
        return 3U;
    }
    if ((b & 0xF8U) == 0xF0U && i + 3U < s.size()) {
        out_cp = ((b & 0x07U) << 18U) | ((static_cast<uint8_t>(s[i + 1U]) & 0x3FU) << 12U) |
                 ((static_cast<uint8_t>(s[i + 2U]) & 0x3FU) << 6U) |
                 (static_cast<uint8_t>(s[i + 3U]) & 0x3FU);
        return 4U;
    }
    out_cp = b;
    return 1U;
}

bool is_strong_rtl_cp(uint32_t cp) noexcept {
    return (cp >= kBidiHebrewStart && cp <= kBidiMiscEnd) ||
           (cp >= kBidiPresAStart && cp <= kBidiPresAEnd) ||
           (cp >= kBidiPresBStart && cp <= kBidiPresBEnd);
}

bool is_strong_ltr_cp(uint32_t cp) noexcept {
    static constexpr uint32_t kLatin1Start = 0x00C0U;
    static constexpr uint32_t kLatin1Mul = 0x00D7U;
    static constexpr uint32_t kLatin1Div = 0x00F7U;
    static constexpr uint32_t kLatinExtEnd = 0x02AFU;
    static constexpr uint32_t kGreekCyrStart = 0x0370U;
    static constexpr uint32_t kGreekCyrEnd = 0x052FU;
    static constexpr uint32_t kHiraStart = 0x3041U;
    static constexpr uint32_t kHiraEnd = 0x3096U;
    static constexpr uint32_t kKataStart = 0x30A1U;
    static constexpr uint32_t kKataEnd = 0x30FAU;
    static constexpr uint32_t kBopoStart = 0x3105U;
    static constexpr uint32_t kBopoEnd = 0x312FU;
    static constexpr uint32_t kCjkExtAStart = 0x3400U;
    static constexpr uint32_t kCjkExtAEnd = 0x4DBFU;
    static constexpr uint32_t kCjkUnifiedStart = 0x4E00U;
    static constexpr uint32_t kCjkUnifiedEnd = 0x9FFFU;
    static constexpr uint32_t kHangulStart = 0xAC00U;
    static constexpr uint32_t kHangulEnd = 0xD7AFU;
    static constexpr uint32_t kCjkCompatStart = 0xF900U;
    static constexpr uint32_t kCjkCompatEnd = 0xFAFFU;
    static constexpr uint32_t kFullwidthUpperStart = 0xFF21U;
    static constexpr uint32_t kFullwidthUpperEnd = 0xFF3AU;
    static constexpr uint32_t kFullwidthLowerStart = 0xFF41U;
    static constexpr uint32_t kFullwidthLowerEnd = 0xFF5AU;
    static constexpr uint32_t kCjkExtBStart = 0x20000U;
    static constexpr uint32_t kCjkExtBEnd = 0x2FA1FU;
    if (cp == kLatin1Mul || cp == kLatin1Div) return false;
    return (cp >= static_cast<uint32_t>('A') && cp <= static_cast<uint32_t>('Z')) ||
           (cp >= static_cast<uint32_t>('a') && cp <= static_cast<uint32_t>('z')) ||
           (cp >= kLatin1Start && cp <= kLatinExtEnd) ||
           (cp >= kGreekCyrStart && cp <= kGreekCyrEnd) ||
           (cp >= kHiraStart && cp <= kHiraEnd) ||
           (cp >= kKataStart && cp <= kKataEnd) ||
           (cp >= kBopoStart && cp <= kBopoEnd) ||
           (cp >= kCjkExtAStart && cp <= kCjkExtAEnd) ||
           (cp >= kCjkUnifiedStart && cp <= kCjkUnifiedEnd) ||
           (cp >= kHangulStart && cp <= kHangulEnd) ||
           (cp >= kCjkCompatStart && cp <= kCjkCompatEnd) ||
           (cp >= kFullwidthUpperStart && cp <= kFullwidthUpperEnd) ||
           (cp >= kFullwidthLowerStart && cp <= kFullwidthLowerEnd) ||
           (cp >= kCjkExtBStart && cp <= kCjkExtBEnd);
}

enum class BidiClass : uint8_t {
    L = 0, R, AL, EN, ES, ET, AN, CS, NSM, BN, B, S, WS, ON,
    LRE, LRO, RLE, RLO, PDF, LRI, RLI, FSI, PDI
};

BidiClass classify_bidi_cp(uint32_t cp) noexcept {
    switch (cp) {
        case 0x202AU: return BidiClass::LRE;
        case 0x202BU: return BidiClass::RLE;
        case 0x202CU: return BidiClass::PDF;
        case 0x202DU: return BidiClass::LRO;
        case 0x202EU: return BidiClass::RLO;
        case 0x2066U: return BidiClass::LRI;
        case 0x2067U: return BidiClass::RLI;
        case 0x2068U: return BidiClass::FSI;
        case 0x2069U: return BidiClass::PDI;
        case 0x200EU: return BidiClass::L;
        case 0x200FU:
        case 0x061CU: return BidiClass::R;
        case ' ': case '\t': case '\r': case '\n': case '\f': case 0x00A0U:
            return BidiClass::WS;
        case '+': case '-': return BidiClass::ES;
        case '$': case '%': case '#': return BidiClass::ET;
        case '.': case ',': case '/': case ':': return BidiClass::CS;
        default: break;
    }
    if (cp >= '0' && cp <= '9') return BidiClass::EN;
    if ((cp >= 0x0660U && cp <= 0x0669U) || (cp >= 0x06F0U && cp <= 0x06F9U)) return BidiClass::AN;
    if ((cp >= 0x0300U && cp <= 0x036FU) || (cp >= 0x0591U && cp <= 0x05C7U) ||
        (cp >= 0x064BU && cp <= 0x065FU)) {
        return BidiClass::NSM;
    }
    if ((cp >= 0x0600U && cp <= 0x06FFU) || (cp >= 0xFB50U && cp <= 0xFDFFU) ||
        (cp >= 0xFE70U && cp <= 0xFEFFU)) {
        return BidiClass::AL;
    }
    if (is_strong_rtl_cp(cp)) return BidiClass::R;
    if (is_strong_ltr_cp(cp)) return BidiClass::L;
    return BidiClass::ON;
}

std::string mirror_rtl_brackets_utf8(std::string_view s) {
    std::string out(s);
    for (char& ch : out) {
        switch (ch) {
            case '(': ch = ')'; break;
            case ')': ch = '('; break;
            case '[': ch = ']'; break;
            case ']': ch = '['; break;
            case '{': ch = '}'; break;
            case '}': ch = '{'; break;
            case '<': ch = '>'; break;
            case '>': ch = '<'; break;
            default: break;
        }
    }
    return out;
}

uint32_t first_strong_cp(std::string_view s, BidiClass& out_cls) noexcept {
    out_cls = BidiClass::ON;
    size_t i = 0U;
    while (i < s.size()) {
        uint32_t cp = 0U;
        const size_t step = utf8_decode_one(s, i, cp);
        const BidiClass bc = classify_bidi_cp(cp);
        if (bc == BidiClass::L || bc == BidiClass::R || bc == BidiClass::AL ||
            bc == BidiClass::EN || bc == BidiClass::AN || bc == BidiClass::LRI ||
            bc == BidiClass::RLI || bc == BidiClass::FSI || bc == BidiClass::LRE ||
            bc == BidiClass::RLE || bc == BidiClass::LRO || bc == BidiClass::RLO ||
            bc == BidiClass::PDF || bc == BidiClass::PDI) {
            out_cls = bc;
            return cp;
        }
        i += step;
    }
    return 0U;
}

template <typename PlacedT>
void uax9_resolve_and_reorder_line(std::vector<PlacedT>& items, GravityCssDirection base_dir) {
    if (items.empty()) return;
    const uint8_t para_lvl = (base_dir == GRAVITY_DIRECTION_RTL) ? 1U : 0U;
    struct EmbedFrame { uint8_t lvl; uint8_t ov; bool is_isolate; };
    std::vector<EmbedFrame> stk;
    stk.push_back(EmbedFrame{para_lvl, 0U, false});

    std::vector<BidiClass> types(items.size(), BidiClass::ON);
    std::vector<uint8_t> levels(items.size(), para_lvl);

    /* UAX #9 X1-X8: Explicit Embeddings, Overrides, and Directional Isolates */
    for (size_t i = 0U; i < items.size(); ++i) {
        const auto& lp = items[i].p;
        BidiClass bc = BidiClass::ON;
        if (lp.is_space || lp.is_oof_marker) {
            bc = BidiClass::WS;
        } else {
            (void)first_strong_cp(lp.fragment, bc);
            if (lp.bidi_override) {
                bc = lp.is_rtl ? BidiClass::RLO : BidiClass::LRO;
            }
        }
        const auto top = stk.back();
        auto next_even = [](uint8_t l) -> uint8_t { return static_cast<uint8_t>((l + 2U) & ~1U); };
        auto next_odd = [](uint8_t l) -> uint8_t { return static_cast<uint8_t>((l + 1U) | 1U); };

        if (bc == BidiClass::LRE || bc == BidiClass::LRO || bc == BidiClass::LRI ||
            bc == BidiClass::RLE || bc == BidiClass::RLO || bc == BidiClass::RLI ||
            bc == BidiClass::FSI) {
            uint8_t nl = para_lvl;
            const bool rtl_ctl = (bc == BidiClass::RLE || bc == BidiClass::RLO || bc == BidiClass::RLI);
            if (bc == BidiClass::FSI) {
                nl = top.lvl;
            } else {
                nl = rtl_ctl ? next_odd(top.lvl) : next_even(top.lvl);
            }
            const bool is_iso = (bc == BidiClass::LRI || bc == BidiClass::RLI || bc == BidiClass::FSI);
            const uint8_t ov = (bc == BidiClass::LRO) ? 1U : ((bc == BidiClass::RLO) ? 2U : 0U);
            if (nl <= static_cast<uint8_t>(GRAVITY_BIDI_MAX_DEPTH)) {
                stk.push_back(EmbedFrame{nl, ov, is_iso});
            }
            levels[i] = is_iso ? top.lvl : nl;
            types[i] = is_iso ? BidiClass::ON : BidiClass::BN;
            continue;
        }
        if (bc == BidiClass::PDF && stk.size() > 1U && !top.is_isolate) {
            stk.pop_back();
            levels[i] = stk.back().lvl;
            types[i] = BidiClass::BN;
            continue;
        }
        if (bc == BidiClass::PDI) {
            while (stk.size() > 1U && !stk.back().is_isolate) stk.pop_back();
            if (stk.size() > 1U && stk.back().is_isolate) stk.pop_back();
            levels[i] = stk.back().lvl;
            types[i] = BidiClass::ON;
            continue;
        }
        uint8_t eff_lvl = top.lvl;
        if (top.ov == 1U) bc = BidiClass::L;
        else if (top.ov == 2U) bc = BidiClass::R;
        else if (lp.bidi_level > eff_lvl) {
            eff_lvl = lp.bidi_level;
        }
        levels[i] = eff_lvl;
        types[i] = bc;
    }

    /* UAX #9 W1-W7: Weak Types (AL->R, EN/AN resolution) */
    BidiClass last_strong = (para_lvl % 2U) != 0U ? BidiClass::R : BidiClass::L;
    for (size_t i = 0U; i < items.size(); ++i) {
        if (types[i] == BidiClass::AL) types[i] = BidiClass::R;
        if (types[i] == BidiClass::EN && last_strong == BidiClass::AL) types[i] = BidiClass::AN;
        if (types[i] == BidiClass::EN && last_strong == BidiClass::L) types[i] = BidiClass::L;
        if (types[i] == BidiClass::L || types[i] == BidiClass::R || types[i] == BidiClass::AL) {
            last_strong = types[i];
        }
    }

    /* UAX #9 N0: Paired Brackets ((), [], {}) */
    struct BracketEntry { size_t idx; char close_ch; };
    std::vector<BracketEntry> br_stk;
    for (size_t i = 0U; i < items.size(); ++i) {
        if (items[i].p.fragment.size() != 1U) continue;
        const char ch = items[i].p.fragment[0];
        if (ch == '(' || ch == '[' || ch == '{') {
            if (br_stk.size() < static_cast<size_t>(GRAVITY_BIDI_MAX_PAIR_STACK)) {
                br_stk.push_back(BracketEntry{i, ch == '(' ? ')' : (ch == '[' ? ']' : '}')});
            }
        } else if (ch == ')' || ch == ']' || ch == '}') {
            for (size_t j = br_stk.size(); j > 0U; --j) {
                if (br_stk[j - 1U].close_ch == ch) {
                    const size_t open_idx = br_stk[j - 1U].idx;
                    br_stk.resize(j - 1U);
                    const BidiClass emb = (levels[open_idx] % 2U) != 0U ? BidiClass::R : BidiClass::L;
                    BidiClass pair_cls = emb;
                    for (size_t k = open_idx + 1U; k < i; ++k) {
                        if (types[k] == BidiClass::L || types[k] == BidiClass::R) {
                            pair_cls = types[k];
                            if (types[k] == emb) break;
                        }
                    }
                    types[open_idx] = pair_cls;
                    types[i] = pair_cls;
                    break;
                }
            }
        }
    }

    /* UAX #9 N1-N2 + I1-I2: Resolve neutrals and assign final embedding levels */
    for (size_t i = 0U; i < items.size();) {
        if (types[i] == BidiClass::L || types[i] == BidiClass::R ||
            types[i] == BidiClass::EN || types[i] == BidiClass::AN) {
            ++i;
            continue;
        }
        size_t j = i + 1U;
        while (j < items.size() &&
               types[j] != BidiClass::L && types[j] != BidiClass::R &&
               types[j] != BidiClass::EN && types[j] != BidiClass::AN) {
            ++j;
        }
        const BidiClass prev_dir =
            (i > 0U) ? ((types[i - 1U] == BidiClass::L) ? BidiClass::L : BidiClass::R)
                     : (((para_lvl % 2U) != 0U) ? BidiClass::R : BidiClass::L);
        const BidiClass next_dir =
            (j < items.size()) ? ((types[j] == BidiClass::L) ? BidiClass::L : BidiClass::R)
                               : (((para_lvl % 2U) != 0U) ? BidiClass::R : BidiClass::L);
        const BidiClass resolved =
            (prev_dir == next_dir) ? prev_dir : (((para_lvl % 2U) != 0U) ? BidiClass::R : BidiClass::L);
        for (size_t k = i; k < j; ++k) types[k] = resolved;
        i = j;
    }

    uint8_t max_lvl = para_lvl;
    for (size_t i = 0U; i < items.size(); ++i) {
        uint8_t l = levels[i];
        if (!items[i].p.is_oof_marker) {
            if ((l % 2U) == 0U) {
                if (types[i] == BidiClass::R) l = static_cast<uint8_t>(l + 1U);
                else if (types[i] == BidiClass::AN || types[i] == BidiClass::EN) {
                    /* preserve I1 EN=L in LTR, AN=+2 */
                    if (types[i] == BidiClass::AN) l = static_cast<uint8_t>(l + 2U);
                }
            } else {
                if (types[i] == BidiClass::L || types[i] == BidiClass::EN || types[i] == BidiClass::AN) {
                    l = static_cast<uint8_t>(l + 1U);
                }
            }
        }
        if ((items[i].p.bidi_level % 2U) != (l % 2U) && !items[i].p.is_space && !items[i].p.is_oof_marker) {
            /* Respect piece's explicit stronger direction level when already computed */
            l = std::max(l, items[i].p.bidi_level);
        }
        items[i].p.bidi_level = l;
        if ((l % 2U) != 0U && items[i].p.fragment.size() == 1U) {
            items[i].p.fragment = mirror_rtl_brackets_utf8(items[i].p.fragment);
        }
        max_lvl = std::max(max_lvl, l);
    }

    /* UAX #9 L2: Reverse contiguous runs from max_lvl down to lowest odd level */
    const uint8_t lowest_odd = 1U;
    for (uint8_t lvl = max_lvl; lvl >= lowest_odd; --lvl) {
        size_t start = 0U;
        while (start < items.size()) {
            if (items[start].p.bidi_level < lvl) { ++start; continue; }
            size_t end = start + 1U;
            while (end < items.size() && items[end].p.bidi_level >= lvl) ++end;
            if (end - start > 1U) {
                std::reverse(items.begin() + static_cast<std::ptrdiff_t>(start),
                             items.begin() + static_cast<std::ptrdiff_t>(end));
            }
            start = end;
        }
        if (lvl == 1U) break;
    }
}

bool contains_rtl_utf8(std::string_view s) noexcept {
    size_t i = 0U;
    while (i < s.size()) {
        uint32_t cp = 0U;
        const size_t step = utf8_decode_one(s, i, cp);
        if (is_strong_rtl_cp(cp)) return true;
        i += step;
    }
    return false;
}

std::string reverse_utf8_codepoints(std::string_view s) {
    std::vector<std::string_view> cps;
    size_t i = 0U;
    while (i < s.size()) {
        uint32_t dummy = 0U;
        const size_t step = utf8_decode_one(s, i, dummy);
        cps.push_back(s.substr(i, step));
        i += step;
    }
    std::string out;
    out.reserve(s.size());
    for (auto it = cps.rbegin(); it != cps.rend(); ++it) {
        out.append(*it);
    }
    return out;
}

struct LinePiece {
    GravityBoxId box = GRAVITY_BOX_INVALID;
    std::string fragment;
    float width = 0.0F;
    float height = 0.0F;
    bool is_rtl = false;
    bool is_atomic = false;
    bool is_oof_marker = false;
    bool is_space = false;
    bool bidi_override = false;
    uint8_t bidi_level = 0U;
    float ascent = 0.0F;
    bool has_preceding_logical_in_flow = false;
    uint8_t vertical_align = 0U;
    bool is_ib_block = false;
    float inline_left_inset = 0.0F;
    float inline_right_inset = 0.0F;
    float vertical_align_px = 0.0F;
    bool is_tab = false;
    bool ends_soft_hyphen = false;
    float hyphen_w = 0.0F;
    bool allow_break_inside = false;
    bool break_spaces = false;
    bool is_other_space_sep = false;
    bool lb_anywhere = false;
    float letter_spacing = 0.0F;
    float word_spacing = 0.0F;
    uint32_t wrap_avoid_group = 0U;
    bool is_collapsible_ws = false;
    bool no_soft_wrap = false;
    bool break_before_ok = true;
    bool break_after_ok = true;
    bool text_transformed = false;
    bool forced_soft_wrap_before = false;
};

/* UAX #9 explicit bidi format control code points (zero-width, non-justifiable). */
bool is_bidi_format_control_cp(uint32_t cp) noexcept {
    static constexpr uint32_t kAlm = 0x061CU;
    static constexpr uint32_t kLrm = 0x200EU;
    static constexpr uint32_t kRlm = 0x200FU;
    static constexpr uint32_t kBidiEmbedStart = 0x202AU;
    static constexpr uint32_t kBidiEmbedEnd = 0x202EU;
    static constexpr uint32_t kBidiIsoStart = 0x2066U;
    static constexpr uint32_t kBidiIsoEnd = 0x2069U;
    return cp == kAlm || cp == kLrm || cp == kRlm ||
           (cp >= kBidiEmbedStart && cp <= kBidiEmbedEnd) ||
           (cp >= kBidiIsoStart && cp <= kBidiIsoEnd);
}

/* CSS Text 3 §4.1.2 / §8.2 & Unicode Cf/Cc: zero-width default-ignorable format controls and
 * non-whitespace control characters contribute 0 advance and 0 letter-spacing units. */
bool is_zero_width_format_flow_cp(uint32_t cp) noexcept {
    static constexpr uint32_t kAsciiSpace = 0x0020U;
    static constexpr uint32_t kAsciiDel = 0x007FU;
    static constexpr uint32_t kC1End = 0x009FU;
    static constexpr uint32_t kSoftHyphen = 0x00ADU;
    static constexpr uint32_t kZwspStart = 0x200BU;
    static constexpr uint32_t kZwspEnd = 0x200DU;
    static constexpr uint32_t kWordJoinerStart = 0x2060U;
    static constexpr uint32_t kWordJoinerEnd = 0x206FU;
    static constexpr uint32_t kBom = 0xFEFFU;
    static constexpr uint32_t kInterlinearStart = 0xFFF9U;
    static constexpr uint32_t kInterlinearEnd = 0xFFFBU;
    if (cp < kAsciiSpace) {
        return cp != static_cast<uint32_t>('\t') && cp != static_cast<uint32_t>('\n') &&
               cp != static_cast<uint32_t>('\f') && cp != static_cast<uint32_t>('\r');
    }
    if (cp >= kAsciiDel && cp <= kC1End) return true;
    if (is_bidi_format_control_cp(cp)) return true;
    return cp == kSoftHyphen ||
           (cp >= kZwspStart && cp <= kZwspEnd) ||
           (cp >= kWordJoinerStart && cp <= kWordJoinerEnd) ||
           cp == kBom ||
           (cp >= kInterlinearStart && cp <= kInterlinearEnd);
}

/* UAX #29 Grapheme_Cluster_Break=Extend + SpacingMark (GB9/GB9a combining/spacing marks). */
bool is_grapheme_extend_flow_cp(uint32_t cp) noexcept {
    static constexpr uint32_t kCombDiacStart = 0x0300U;
    static constexpr uint32_t kCombDiacEnd = 0x036FU;
    static constexpr uint32_t kCyrCombStart = 0x0483U;
    static constexpr uint32_t kCyrCombEnd = 0x0489U;
    static constexpr uint32_t kHebCombStart = 0x0591U;
    static constexpr uint32_t kHebCombEnd = 0x05BDU;
    static constexpr uint32_t kHebRafe = 0x05BFU;
    static constexpr uint32_t kHebShinDot = 0x05C1U;
    static constexpr uint32_t kHebSinDot = 0x05C2U;
    static constexpr uint32_t kHebUpperDot = 0x05C4U;
    static constexpr uint32_t kHebLowerDot = 0x05C5U;
    static constexpr uint32_t kHebQamats = 0x05C7U;
    static constexpr uint32_t kArSignStart = 0x0610U;
    static constexpr uint32_t kArSignEnd = 0x061AU;
    static constexpr uint32_t kArMarkStart = 0x064BU;
    static constexpr uint32_t kArMarkEnd = 0x065FU;
    static constexpr uint32_t kArSuperAlef = 0x0670U;
    static constexpr uint32_t kArExtStart = 0x06D6U;
    static constexpr uint32_t kArExtEnd = 0x06EDU;
    static constexpr uint32_t kDevaStart = 0x0900U;
    static constexpr uint32_t kDevaEnd = 0x0903U;
    static constexpr uint32_t kDevaSignStart = 0x093AU;
    static constexpr uint32_t kDevaSignEnd = 0x094FU;
    static constexpr uint32_t kDevaStressStart = 0x0951U;
    static constexpr uint32_t kDevaStressEnd = 0x0957U;
    static constexpr uint32_t kDevaVowelStart = 0x0962U;
    static constexpr uint32_t kDevaVowelEnd = 0x0963U;
    static constexpr uint32_t kBengSpacingStart = 0x09BEU;
    static constexpr uint32_t kBengSpacingEnd = 0x09CCU;
    static constexpr uint32_t kTamilSpacingStart = 0x0BBEU;
    static constexpr uint32_t kTamilSpacingEnd = 0x0BCCU;
    static constexpr uint32_t kThaiMaiHan = 0x0E31U;
    static constexpr uint32_t kThaiSaraAm = 0x0E33U;
    static constexpr uint32_t kThaiVowelStart = 0x0E34U;
    static constexpr uint32_t kThaiVowelEnd = 0x0E3AU;
    static constexpr uint32_t kThaiToneStart = 0x0E47U;
    static constexpr uint32_t kThaiToneEnd = 0x0E4EU;
    static constexpr uint32_t kLaoSaraAm = 0x0EB3U;
    static constexpr uint32_t kCombExtStart = 0x1AB0U;
    static constexpr uint32_t kCombExtEnd = 0x1AFFU;
    static constexpr uint32_t kCombSupStart = 0x1DC0U;
    static constexpr uint32_t kCombSupEnd = 0x1DFFU;
    static constexpr uint32_t kCombSymStart = 0x20D0U;
    static constexpr uint32_t kCombSymEnd = 0x20FFU;
    static constexpr uint32_t kCjkToneStart = 0x302AU;
    static constexpr uint32_t kCjkToneEnd = 0x302FU;
    static constexpr uint32_t kKanaVoiceStart = 0x3099U;
    static constexpr uint32_t kKanaVoiceEnd = 0x309AU;
    static constexpr uint32_t kVarSelStart = 0xFE00U;
    static constexpr uint32_t kVarSelEnd = 0xFE0FU;
    static constexpr uint32_t kCombHalfStart = 0xFE20U;
    static constexpr uint32_t kCombHalfEnd = 0xFE2FU;
    static constexpr uint32_t kSkinToneStart = 0x1F3FBU;
    static constexpr uint32_t kSkinToneEnd = 0x1F3FFU;
    static constexpr uint32_t kVarSelSupStart = 0xE0100U;
    static constexpr uint32_t kVarSelSupEnd = 0xE01EFU;
    return (cp >= kCombDiacStart && cp <= kCombDiacEnd) ||
           (cp >= kCyrCombStart && cp <= kCyrCombEnd) ||
           (cp >= kHebCombStart && cp <= kHebCombEnd) ||
           cp == kHebRafe || cp == kHebShinDot || cp == kHebSinDot ||
           cp == kHebUpperDot || cp == kHebLowerDot || cp == kHebQamats ||
           (cp >= kArSignStart && cp <= kArSignEnd) ||
           (cp >= kArMarkStart && cp <= kArMarkEnd) || cp == kArSuperAlef ||
           (cp >= kArExtStart && cp <= kArExtEnd) ||
           (cp >= kDevaStart && cp <= kDevaEnd) ||
           (cp >= kDevaSignStart && cp <= kDevaSignEnd) ||
           (cp >= kDevaStressStart && cp <= kDevaStressEnd) ||
           (cp >= kDevaVowelStart && cp <= kDevaVowelEnd) ||
           (cp >= kBengSpacingStart && cp <= kBengSpacingEnd) ||
           (cp >= kTamilSpacingStart && cp <= kTamilSpacingEnd) ||
           cp == kThaiMaiHan || cp == kThaiSaraAm ||
           (cp >= kThaiVowelStart && cp <= kThaiVowelEnd) ||
           (cp >= kThaiToneStart && cp <= kThaiToneEnd) ||
           cp == kLaoSaraAm ||
           (cp >= kCombExtStart && cp <= kCombExtEnd) ||
           (cp >= kCombSupStart && cp <= kCombSupEnd) ||
           (cp >= kCombSymStart && cp <= kCombSymEnd) ||
           (cp >= kCjkToneStart && cp <= kCjkToneEnd) ||
           (cp >= kKanaVoiceStart && cp <= kKanaVoiceEnd) ||
           (cp >= kVarSelStart && cp <= kVarSelEnd) ||
           (cp >= kCombHalfStart && cp <= kCombHalfEnd) ||
           (cp >= kSkinToneStart && cp <= kSkinToneEnd) ||
           (cp >= kVarSelSupStart && cp <= kVarSelSupEnd);
}

/* UAX #29 Extended Grapheme Cluster boundary advance for text-overflow and glyph splitting. */
size_t next_grapheme_cluster_end(std::string_view sv, size_t pos) noexcept {
    static constexpr uint32_t kZwnj = 0x200CU;
    static constexpr uint32_t kZwj = 0x200DU;
    static constexpr uint32_t kPictographMin = 0x2600U;
    static constexpr uint32_t kRiStart = 0x1F1E6U;
    static constexpr uint32_t kRiEnd = 0x1F1FFU;
    static constexpr uint32_t kHangulLStart = 0x1100U;
    static constexpr uint32_t kHangulLEnd = 0x115FU;
    static constexpr uint32_t kHangulVStart = 0x1160U;
    static constexpr uint32_t kHangulVEnd = 0x11A7U;
    static constexpr uint32_t kHangulTStart = 0x11A8U;
    static constexpr uint32_t kHangulTEnd = 0x11FFU;
    if (pos >= sv.size()) return sv.size();
    uint32_t cp = 0U;
    size_t cur = pos + utf8_decode_one(sv, pos, cp);
    const bool base_is_pictograph = (cp >= kPictographMin);
    if (cp == static_cast<uint32_t>('\r') && cur < sv.size() && sv[cur] == '\n') {
        return cur + 1U;
    }
    /* GB12/GB13: pair Regional Indicator symbols two-by-two. */
    if (cp >= kRiStart && cp <= kRiEnd && cur < sv.size()) {
        uint32_t ncp = 0U;
        const size_t nst = utf8_decode_one(sv, cur, ncp);
        if (ncp >= kRiStart && ncp <= kRiEnd) {
            cur += nst;
        }
    }
    /* GB6/GB7/GB8: keep Hangul Jamo L+V+T sequences as one cluster. */
    bool in_hangul_l = (cp >= kHangulLStart && cp <= kHangulLEnd);
    bool in_hangul_v = (cp >= kHangulVStart && cp <= kHangulVEnd);
    while (cur < sv.size()) {
        uint32_t ncp = 0U;
        const size_t nst = utf8_decode_one(sv, cur, ncp);
        if (in_hangul_l && ncp >= kHangulLStart && ncp <= kHangulLEnd) {
            cur += nst;
            continue;
        }
        if ((in_hangul_l || in_hangul_v) && ncp >= kHangulVStart && ncp <= kHangulVEnd) {
            in_hangul_l = false;
            in_hangul_v = true;
            cur += nst;
            continue;
        }
        if ((in_hangul_v || (cp >= kHangulTStart && cp <= kHangulTEnd)) &&
            ncp >= kHangulTStart && ncp <= kHangulTEnd) {
            in_hangul_l = false;
            in_hangul_v = false;
            cp = ncp;
            cur += nst;
            continue;
        }
        if (is_grapheme_extend_flow_cp(ncp)) {
            cur += nst;
            continue;
        }
        if (base_is_pictograph && (ncp == kZwj || ncp == kZwnj)) {
            cur += nst;
            /* GB11: ZWJ joins Extended_Pictographic emoji sequences only (not Latin text). */
            if (ncp == kZwj && cur < sv.size()) {
                uint32_t after_zwj = 0U;
                cur += utf8_decode_one(sv, cur, after_zwj);
            }
            continue;
        }
        break;
    }
    return cur;
}

bool text_has_visible_ls_flow_cp(std::string_view sv) noexcept {
    size_t i = 0U;
    while (i < sv.size()) {
        uint32_t cp = 0U;
        i += utf8_decode_one(sv, i, cp);
        if (!is_zero_width_format_flow_cp(cp) && !is_grapheme_extend_flow_cp(cp)) {
            return true;
        }
    }
    return false;
}

bool is_rtl_neutral_split_punct_cp(uint32_t cp) noexcept {
    switch (cp) {
        case '.': case ',': case '!': case '?': case ':': case ';':
        case '(': case ')': case '[': case ']': case '{': case '}':
        case '"': case '\'': case '/': case '\\': case '-': case '+':
        case '<': case '>':
            return true;
        default:
            return false;
    }
}

/* UAX #14 Glue (GL) code points prohibiting line breaks both before and after. */
bool is_uax14_glue_cp(uint32_t cp) noexcept {
    return cp == kUax14Nbsp || cp == kUax14NonBreakingHyphen || cp == kUax14NarrowNbsp ||
           cp == kUax14WordJoiner || cp == kUax14Zwnbsp;
}

/* CSS Text 4 §2.4: character classes for text-autospace (ideograph, letter, numeric). */
bool is_autospace_ideograph_cp(uint32_t cp) noexcept {
    static constexpr uint32_t kRadicalsStart = 0x2E80U;
    static constexpr uint32_t kRadicalsEnd = 0x2FDFU;
    static constexpr uint32_t kHiraStart = 0x3041U;
    static constexpr uint32_t kHiraEnd = 0x3096U;
    static constexpr uint32_t kHiraIterStart = 0x309DU;
    static constexpr uint32_t kHiraIterEnd = 0x309FU;
    static constexpr uint32_t kKataStart = 0x30A1U;
    static constexpr uint32_t kKataEnd = 0x30FAU;
    static constexpr uint32_t kKataIterStart = 0x30FCU;
    static constexpr uint32_t kKataIterEnd = 0x30FFU;
    static constexpr uint32_t kBopoStart = 0x3105U;
    static constexpr uint32_t kBopoEnd = 0x312FU;
    static constexpr uint32_t kKataExtStart = 0x31F0U;
    static constexpr uint32_t kKataExtEnd = 0x31FFU;
    static constexpr uint32_t kCjkExtAStart = 0x3400U;
    static constexpr uint32_t kCjkExtAEnd = 0x4DBFU;
    static constexpr uint32_t kCjkUnifiedStart = 0x4E00U;
    static constexpr uint32_t kCjkUnifiedEnd = 0x9FFFU;
    static constexpr uint32_t kCjkCompatStart = 0xF900U;
    static constexpr uint32_t kCjkCompatEnd = 0xFAFFU;
    static constexpr uint32_t kCjkExtBStart = 0x20000U;
    static constexpr uint32_t kCjkExtBEnd = 0x2FA1FU;
    return (cp >= kRadicalsStart && cp <= kRadicalsEnd) ||
           (cp >= kHiraStart && cp <= kHiraEnd) ||
           (cp >= kHiraIterStart && cp <= kHiraIterEnd) ||
           (cp >= kKataStart && cp <= kKataEnd) ||
           (cp >= kKataIterStart && cp <= kKataIterEnd) ||
           (cp >= kBopoStart && cp <= kBopoEnd) ||
           (cp >= kKataExtStart && cp <= kKataExtEnd) ||
           (cp >= kCjkExtAStart && cp <= kCjkExtAEnd) ||
           (cp >= kCjkUnifiedStart && cp <= kCjkUnifiedEnd) ||
           (cp >= kCjkCompatStart && cp <= kCjkCompatEnd) ||
           (cp >= kCjkExtBStart && cp <= kCjkExtBEnd);
}

bool is_autospace_alpha_cp(uint32_t cp) noexcept {
    static constexpr uint32_t kLatin1LetterStart = 0x00C0U;
    static constexpr uint32_t kLatin1Multiply = 0x00D7U;
    static constexpr uint32_t kLatin1Divide = 0x00F7U;
    static constexpr uint32_t kLatinExtEnd = 0x02AFU;
    static constexpr uint32_t kGreekCyrStart = 0x0370U;
    static constexpr uint32_t kGreekCyrEnd = 0x052FU;
    if ((cp >= static_cast<uint32_t>('A') && cp <= static_cast<uint32_t>('Z')) ||
        (cp >= static_cast<uint32_t>('a') && cp <= static_cast<uint32_t>('z'))) {
        return true;
    }
    if (cp >= kLatin1LetterStart && cp <= kLatinExtEnd && cp != kLatin1Multiply && cp != kLatin1Divide) {
        return true;
    }
    return cp >= kGreekCyrStart && cp <= kGreekCyrEnd;
}

bool is_autospace_numeric_cp(uint32_t cp) noexcept {
    return cp >= static_cast<uint32_t>('0') && cp <= static_cast<uint32_t>('9');
}

bool should_insert_autospace(uint32_t prev_cp, uint32_t next_cp, uint8_t mask) noexcept {
    if (mask == 0U || prev_cp == 0U || next_cp == 0U) return false;
    if ((mask & kTextAutospaceIdeographAlpha) != 0U) {
        if ((is_autospace_ideograph_cp(prev_cp) && is_autospace_alpha_cp(next_cp)) ||
            (is_autospace_alpha_cp(prev_cp) && is_autospace_ideograph_cp(next_cp))) {
            return true;
        }
    }
    if ((mask & kTextAutospaceIdeographNumeric) != 0U) {
        if ((is_autospace_ideograph_cp(prev_cp) && is_autospace_numeric_cp(next_cp)) ||
            (is_autospace_numeric_cp(prev_cp) && is_autospace_ideograph_cp(next_cp))) {
            return true;
        }
    }
    return false;
}

/* CSS Text 3 §3 / Unicode Zs (excluding U+0020 ASCII space & U+00A0 NBSP):
 * other space separators do not collapse and hang at line ends unless break-spaces. */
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

bool ws_preserves_spaces_flow(GravityCssWhiteSpace ws, GravityCssWhiteSpaceCollapse wsc) noexcept {
    if (wsc != GRAVITY_WS_COLLAPSE_INHERIT_SHORTHAND) {
        return wsc == GRAVITY_WS_COLLAPSE_PRESERVE ||
               wsc == GRAVITY_WS_COLLAPSE_PRESERVE_SPACES ||
               wsc == GRAVITY_WS_COLLAPSE_BREAK_SPACES;
    }
    return ws == GRAVITY_WHITE_SPACE_PRE || ws == GRAVITY_WHITE_SPACE_PRE_WRAP;
}

bool is_hanging_open_punct_cp(uint32_t cp) noexcept {
    /* CSS Text 3 §9.2: Ps / Pi opening punctuation eligible for hanging-punctuation: first. */
    static constexpr uint32_t kOpenPunctCps[] = {
        '"', '\'', '(', '[', '{',
        0x00ABU, 0x2018U, 0x201AU, 0x201CU, 0x201EU, 0x2039U,
        0x3008U, 0x300AU, 0x300CU, 0x300EU, 0x3010U,
        0x3014U, 0x3016U, 0x3018U, 0x301AU, 0x301DU,
        0xFF08U, 0xFF3BU, 0xFF5BU, 0xFF5FU, 0xFF62U,
    };
    for (const uint32_t p : kOpenPunctCps) {
        if (cp == p) return true;
    }
    return false;
}

bool is_hanging_close_punct_cp(uint32_t cp) noexcept {
    /* CSS Text 3 §9.2: Pe / Pf closing punctuation eligible for hanging-punctuation: last. */
    static constexpr uint32_t kClosePunctCps[] = {
        '"', '\'', ')', ']', '}',
        0x00BBU, 0x2019U, 0x201DU, 0x203AU,
        0x3009U, 0x300BU, 0x300DU, 0x300FU, 0x3011U,
        0x3015U, 0x3017U, 0x3019U, 0x301BU, 0x301EU, 0x301FU,
        0xFF09U, 0xFF3DU, 0xFF5DU, 0xFF60U, 0xFF63U,
    };
    for (const uint32_t p : kClosePunctCps) {
        if (cp == p) return true;
    }
    return false;
}

bool is_hanging_stop_or_comma_cp(uint32_t cp) noexcept {
    /* CSS Text 3 §9.2: stops and commas eligible for allow-end / force-end. */
    static constexpr uint32_t kStopCommaCps[] = {
        '.', ',', 0x3001U, 0x3002U, 0xFF0CU, 0xFF0EU, 0xFF61U, 0xFF64U,
    };
    for (const uint32_t p : kStopCommaCps) {
        if (cp == p) return true;
    }
    return false;
}

void append_utf8_cp(std::string& dst, uint32_t cp) {
    /* RFC 3629 UTF-8 encoding thresholds, tags, masks, and shift widths. */
    static constexpr uint32_t kUtf8Max1Byte = 0x80U;
    static constexpr uint32_t kUtf8Max2Byte = 0x800U;
    static constexpr uint32_t kUtf8Max3Byte = 0x10000U;
    static constexpr uint32_t kUtf8Tag2 = 0xC0U;
    static constexpr uint32_t kUtf8Tag3 = 0xE0U;
    static constexpr uint32_t kUtf8Tag4 = 0xF0U;
    static constexpr uint32_t kUtf8TagCont = 0x80U;
    static constexpr uint32_t kUtf8Mask2 = 0x1FU;
    static constexpr uint32_t kUtf8Mask3 = 0x0FU;
    static constexpr uint32_t kUtf8Mask4 = 0x07U;
    static constexpr uint32_t kUtf8MaskCont = 0x3FU;
    static constexpr uint32_t kUtf8Shift1 = 6U;
    static constexpr uint32_t kUtf8Shift2 = 12U;
    static constexpr uint32_t kUtf8Shift3 = 18U;
    if (cp < kUtf8Max1Byte) {
        dst.push_back(static_cast<char>(cp));
    } else if (cp < kUtf8Max2Byte) {
        dst.push_back(static_cast<char>(kUtf8Tag2 | ((cp >> kUtf8Shift1) & kUtf8Mask2)));
        dst.push_back(static_cast<char>(kUtf8TagCont | (cp & kUtf8MaskCont)));
    } else if (cp < kUtf8Max3Byte) {
        dst.push_back(static_cast<char>(kUtf8Tag3 | ((cp >> kUtf8Shift2) & kUtf8Mask3)));
        dst.push_back(static_cast<char>(kUtf8TagCont | ((cp >> kUtf8Shift1) & kUtf8MaskCont)));
        dst.push_back(static_cast<char>(kUtf8TagCont | (cp & kUtf8MaskCont)));
    } else {
        dst.push_back(static_cast<char>(kUtf8Tag4 | ((cp >> kUtf8Shift3) & kUtf8Mask4)));
        dst.push_back(static_cast<char>(kUtf8TagCont | ((cp >> kUtf8Shift2) & kUtf8MaskCont)));
        dst.push_back(static_cast<char>(kUtf8TagCont | ((cp >> kUtf8Shift1) & kUtf8MaskCont)));
        dst.push_back(static_cast<char>(kUtf8TagCont | (cp & kUtf8MaskCont)));
    }
}

float measure_box_text_fragment(const GravityLayoutTree* tree,
                                GravityBoxId box,
                                const GravityLayoutOptions& opts,
                                std::string_view frag) noexcept {
    const BoxRecord& b = tree->boxes[box];
    const GravityComputedStyleExt* ex = box_ext(tree, box);
    const float ls = ex != nullptr ? ex->letter_spacing_px : 0.0F;
    const float ws = ex != nullptr ? ex->word_spacing_px : 0.0F;
    const bool non_ahem = font_is_explicit_non_ahem(ex);
    const bool is_vert_text = (ex != nullptr && is_vertical_writing_mode(ex->writing_mode));
    const bool is_upright_text = is_vert_text && (ex->text_orientation == GRAVITY_TEXT_ORIENT_UPRIGHT);
    const float wf_ch = (ex != nullptr) ? ex->loaded_font_ch_ratio : 0.0F;
    if (is_vert_text && !frag.empty()) {
        float total_adv = 0.0F;
        size_t p = 0U;
        bool any_special = is_upright_text;
        if (!any_special) {
            while (p < frag.size()) {
                uint32_t cp = 0U;
                const size_t st = utf8_decode_one(frag, p, cp);
                if (cp >= kCjkBreakStart && cp <= kCjkBreakEnd) {
                    any_special = true;
                    break;
                }
                p += st;
            }
        }
        if (any_special) {
            p = 0U;
            while (p < frag.size()) {
                uint32_t cp = 0U;
                const size_t st = utf8_decode_one(frag, p, cp);
                if (!is_zero_width_format_flow_cp(cp)) {
                    const bool cp_upright = is_upright_text || (cp >= kCjkBreakStart && cp <= kCjkBreakEnd);
                    if (cp_upright) {
                        total_adv += b.style.font_size_px;
                    } else {
                        total_adv += measure_text(opts, frag.substr(p, st), b.style.font_size_px,
                                                  b.style.font_weight, 0.0F, ws, non_ahem, wf_ch, ex)
                                         .width_px;
                    }
                }
                p += st;
            }
            return total_adv;
        }
    }
    std::string stripped_frag;
    std::string_view shape_sv = frag;
    bool maybe_has_zw = false;
    for (const char ch : frag) {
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
        while (si < frag.size()) {
            uint32_t dcp = 0U;
            const size_t st = utf8_decode_one(frag, si, dcp);
            if (is_zero_width_format_flow_cp(dcp)) {
                if (!any_stripped) {
                    stripped_frag.reserve(frag.size());
                    stripped_frag.append(frag.data(), si);
                    any_stripped = true;
                }
            } else if (any_stripped) {
                stripped_frag.append(frag.data() + si, st);
            }
            si += st;
        }
        if (any_stripped) shape_sv = stripped_frag;
    }
    float w = 0.0F;
    const bool has_fam_shape = (opts.shaping_port.shape_run_family != nullptr);
    if (has_fam_shape && wf_ch < kAhemSquareChThreshold) {
        const bool rtl_frag = (b.style.direction == GRAVITY_DIRECTION_RTL) || contains_rtl_utf8(shape_sv);
        const char* fam = (ex != nullptr && ex->font_family[0] != '\0') ? ex->font_family : nullptr;
        const size_t fam_len = (fam != nullptr) ? std::strlen(fam) : 0U;
        const bool ital = (ex != nullptr && ex->font_italic);
        opts.shaping_port.shape_run_family(
            shape_sv.data(), shape_sv.size(), b.style.font_size_px, b.style.font_weight,
            rtl_frag ? GRAVITY_DIRECTION_RTL : b.style.direction, fam, fam_len, ital,
            &w, opts.shaping_port.user_ctx);
        if (ls != 0.0F && shape_sv.size() > 1U) {
            size_t cp_cnt = 0U;
            for (size_t idx = 0U; idx < shape_sv.size();) {
                uint32_t dcp = 0U;
                idx += utf8_decode_one(shape_sv, idx, dcp);
                if (!is_zero_width_format_flow_cp(dcp) && !is_grapheme_extend_flow_cp(dcp)) {
                    ++cp_cnt;
                }
            }
            if (cp_cnt > 1U) w += ls * static_cast<float>(cp_cnt - 1U);
        }
        if (ws != 0.0F) {
            for (char c : shape_sv) {
                if (c == ' ' || c == '\t') w += ws;
            }
        }
    } else if (!non_ahem && wf_ch <= 0.0F && opts.shaping_port.shape_run != nullptr) {
        const bool rtl_frag = (b.style.direction == GRAVITY_DIRECTION_RTL) || contains_rtl_utf8(shape_sv);
        opts.shaping_port.shape_run(
            shape_sv.data(), shape_sv.size(), b.style.font_size_px, b.style.font_weight,
            rtl_frag ? GRAVITY_DIRECTION_RTL : b.style.direction, &w,
            opts.shaping_port.user_ctx);
        if (ls != 0.0F && shape_sv.size() > 1U) {
            size_t cp_cnt = 0U;
            for (size_t idx = 0U; idx < shape_sv.size();) {
                uint32_t dcp = 0U;
                idx += utf8_decode_one(shape_sv, idx, dcp);
                if (!is_zero_width_format_flow_cp(dcp) && !is_grapheme_extend_flow_cp(dcp)) {
                    ++cp_cnt;
                }
            }
            if (cp_cnt > 1U) w += ls * static_cast<float>(cp_cnt - 1U);
        }
    } else {
        w = measure_text(opts, shape_sv, b.style.font_size_px, b.style.font_weight, ls, ws,
                         non_ahem, wf_ch, ex)
                .width_px;
    }
    return w;
}

constexpr uint8_t kVaBaseline = 0U;
constexpr uint8_t kVaTop = 1U;
constexpr uint8_t kVaMiddle = 2U;
constexpr uint8_t kVaBottom = 3U;
constexpr uint8_t kVaTextTop = 4U;
constexpr uint8_t kVaTextBottom = 5U;
constexpr uint8_t kVaLength = 6U;
constexpr uint8_t kVaSub = 7U;
constexpr uint8_t kVaSuper = 8U;

float compute_parent_x_height_px(const GravityLayoutTree* tree,
                                 GravityBoxId container_box,
                                 const GravityLayoutOptions& opts) noexcept {
    if (tree == nullptr || container_box == GRAVITY_BOX_INVALID || container_box >= tree->boxes.size()) {
        return 0.0F;
    }
    const BoxRecord& cbox = tree->boxes[container_box];
    if (cbox.style.font_size_px <= 0.0F) return 0.0F;
    const GravityComputedStyleExt* pex = box_ext(tree, container_box);
    const bool p_ahem = !font_is_explicit_non_ahem(pex);
    if (p_ahem) {
        return cbox.style.font_size_px *
               static_cast<float>(GRAVITY_AHEM_ASCENT_NUM) /
               static_cast<float>(GRAVITY_AHEM_ASCENT_DEN);
    }
    if (opts.text_port.ex_height_family != nullptr) {
        const char* fam = (pex != nullptr && pex->font_family[0] != '\0') ? pex->font_family : nullptr;
        const size_t flen = fam != nullptr ? std::strlen(fam) : 0U;
        const float real_ex = opts.text_port.ex_height_family(
            cbox.style.font_size_px, cbox.style.font_weight, fam, flen, false, opts.text_port.user_ctx);
        if (real_ex > 0.0F) return real_ex;
    }
    return cbox.style.font_size_px *
           static_cast<float>(GRAVITY_CSS_EX_HEIGHT_RATIO_NUM) /
           static_cast<float>(GRAVITY_CSS_EX_HEIGHT_RATIO_DEN);
}

float compute_valign_baseline_shift_px(const BoxRecord& item_box,
                                       const GravityComputedStyleExt* item_ex,
                                       uint8_t valign,
                                       float piece_va_px,
                                       float parent_font_size_px) noexcept {
    if (valign == kVaLength) {
        if (item_ex != nullptr && item_ex->vertical_align == kVaLength) {
            return resolve_length_px(item_ex->vertical_align_length, item_box.style.line_height_px, 0.0F);
        }
        return piece_va_px;
    }
    const float ref_fs = parent_font_size_px > 0.0F ? parent_font_size_px : item_box.style.font_size_px;
    if (valign == kVaSub) {
        return -(ref_fs * static_cast<float>(GRAVITY_CSS_VERTICAL_ALIGN_SUB_NUM) /
                 static_cast<float>(GRAVITY_CSS_VERTICAL_ALIGN_SUB_DEN));
    }
    if (valign == kVaSuper) {
        return ref_fs * static_cast<float>(GRAVITY_CSS_VERTICAL_ALIGN_SUPER_NUM) /
               static_cast<float>(GRAVITY_CSS_VERTICAL_ALIGN_SUPER_DEN);
    }
    return 0.0F;
}

float text_piece_ascent_from_fs(float fs, float piece_h) noexcept {
    const float half_lead = (piece_h - fs) * kHalf;
    const float raw_asc = fs * static_cast<float>(GRAVITY_LAYOUT_ASCENT_NUM) /
                          static_cast<float>(GRAVITY_LAYOUT_ASCENT_DEN);
    return half_lead + std::round(raw_asc);
}

float text_piece_ascent(const BoxRecord& b, float piece_h) noexcept {
    return text_piece_ascent_from_fs(b.style.font_size_px, piece_h);
}

bool relative_cb_has_definite_height(const GravityLayoutTree* tree,
                                     GravityBoxId box,
                                     float cb_content_h) noexcept {
    if (cb_content_h > 0.0F) return true;
    if (tree == nullptr || box == GRAVITY_BOX_INVALID || box >= tree->boxes.size()) return false;
    GravityBoxId anc = tree->boxes[box].parent;
    size_t guard = 0U;
    while (anc != GRAVITY_BOX_INVALID && anc < tree->boxes.size() &&
           tree->boxes[anc].kind == GRAVITY_BOX_ANONYMOUS_BLOCK &&
           guard < tree->boxes.size()) {
        anc = tree->boxes[anc].parent;
        ++guard;
    }
    if (anc == GRAVITY_BOX_INVALID || anc >= tree->boxes.size()) return false;
    const GravityCssLength h = tree->boxes[anc].style.height;
    return h.unit == GRAVITY_LEN_PX ||
           (h.unit == GRAVITY_LEN_CALC && std::fabs(h.percent) <= kFlowEps);
}

bool is_atomic_inline_box(const BoxRecord& b) noexcept {
    if (b.kind == GRAVITY_BOX_INLINE_BLOCK) return true;
    if ((b.kind == GRAVITY_BOX_FLEX || b.kind == GRAVITY_BOX_GRID || b.kind == GRAVITY_BOX_TABLE) &&
        is_inline_display(b.style.display)) {
        return true;
    }
    return false;
}

float compute_vert_box_over_offset(const GravityLayoutTree* tree,
                                   GravityBoxId box,
                                   bool use_last_line,
                                   bool over_is_left) noexcept {
    if (tree == nullptr || box == GRAVITY_BOX_INVALID || box >= tree->boxes.size()) return 0.0F;
    const BoxRecord& root = tree->boxes[box];
    const float tot_w = root.border_box.width + root.margin.left + root.margin.right;
    const GravityComputedStyleExt* rex = box_ext(tree, box);
    if (rex == nullptr || !is_vertical_writing_mode(rex->writing_mode)) {
        return tot_w;
    }
    const bool vert_central =
        !over_is_left &&
        rex->text_orientation != GRAVITY_TEXT_ORIENT_SIDEWAYS &&
        rex->writing_mode != GRAVITY_WM_SIDEWAYS_LR &&
        rex->writing_mode != GRAVITY_WM_SIDEWAYS_RL;
    auto box_clips_ov = [&](const BoxRecord& br, const GravityComputedStyleExt* bx) noexcept -> bool {
        return br.style.overflow_x != GRAVITY_OVERFLOW_VISIBLE ||
               br.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE ||
               (bx != nullptr && (bx->overflow_x != GRAVITY_OVERFLOW_VISIBLE ||
                                  bx->overflow_y != GRAVITY_OVERFLOW_VISIBLE));
    };
    if (root.kind == GRAVITY_BOX_INLINE_BLOCK && box_clips_ov(root, rex)) {
        return vert_central ? (tot_w * kHalf) : tot_w;
    }

    const float over_edge_x =
        over_is_left ? (root.border_box.x - root.margin.left)
                     : (root.border_box.x + root.border_box.width + root.margin.right);
    struct VertOverFrame {
        GravityBoxId id = GRAVITY_BOX_INVALID;
        bool is_fb = false;
    };
    std::vector<VertOverFrame> stack{VertOverFrame{box, false}};
    const size_t max_visits = tree->boxes.size() * 2U;
    size_t visits = 0U;
    while (!stack.empty() && visits < max_visits) {
        const VertOverFrame vf = stack.back();
        const GravityBoxId cur_id = vf.id;
        stack.pop_back();
        ++visits;
        const BoxRecord& b = tree->boxes[cur_id];
        if (vf.is_fb) {
            const float under_edge_x =
                over_is_left ? (b.border_box.x + b.border_box.width + b.margin.right)
                             : (b.border_box.x - b.margin.left);
            return over_is_left ? (under_edge_x - over_edge_x) : (over_edge_x - under_edge_x);
        }
        if (b.kind == GRAVITY_BOX_TEXT) {
            if (b.border_box.width > 0.0F && !b.text.empty()) {
                const GravityComputedStyleExt* bx = box_ext(tree, cur_id);
                const float line_w = std::min(b.border_box.width,
                                              std::max(b.style.font_size_px, b.style.line_height_px));
                const bool rl_blk = (bx != nullptr && is_vertical_rl_order(bx->writing_mode));
                const bool pick_right = (rl_blk != use_last_line);
                const float line_x = pick_right ? (b.border_box.x + b.border_box.width - line_w)
                                                : b.border_box.x;
                const bool use_alphabetic =
                    (bx != nullptr &&
                     (bx->text_orientation == GRAVITY_TEXT_ORIENT_SIDEWAYS ||
                      bx->writing_mode == GRAVITY_WM_SIDEWAYS_LR ||
                      bx->writing_mode == GRAVITY_WM_SIDEWAYS_RL));
                float base_x = line_x + line_w * kHalf;
                if (use_alphabetic) {
                    const float asc_in_run = text_piece_ascent(b, line_w);
                    const bool asc_left = (bx != nullptr && bx->writing_mode == GRAVITY_WM_SIDEWAYS_LR);
                    base_x = asc_left ? (line_x + asc_in_run)
                                      : (line_x + line_w - asc_in_run);
                }
                return over_is_left ? (base_x - over_edge_x) : (over_edge_x - base_x);
            }
            continue;
        }
        if (b.kind == GRAVITY_BOX_INLINE_BLOCK && cur_id != box) {
            const GravityComputedStyleExt* bx = box_ext(tree, cur_id);
            if (bx == nullptr || !is_vertical_writing_mode(bx->writing_mode) || box_clips_ov(b, bx)) {
                const float under_edge_x =
                    over_is_left ? (b.border_box.x + b.border_box.width + b.margin.right)
                                 : (b.border_box.x - b.margin.left);
                return over_is_left ? (under_edge_x - over_edge_x) : (over_edge_x - under_edge_x);
            }
        }
        std::vector<GravityBoxId> children;
        bool child_last = use_last_line;
        select_container_baseline_children(tree, b, true, use_last_line, children, child_last);
        if (children.empty()) continue;
        if (b.kind == GRAVITY_BOX_GRID || b.kind == GRAVITY_BOX_FLEX) {
            const GravityBoxId fb_item = child_last ? children.back() : children.front();
            stack.push_back(VertOverFrame{fb_item, true});
        }
        if (child_last) {
            for (GravityBoxId ch : children) stack.push_back(VertOverFrame{ch, false});
        } else {
            for (size_t i = children.size(); i > 0U; --i) stack.push_back(VertOverFrame{children[i - 1U], false});
        }
    }
    return vert_central ? (tot_w * kHalf) : tot_w;
}

void tokenize_inline_pieces(GravityLayoutTree* tree,
                            const GravityStyleTree* styles,
                            GravityBoxId box,
                            float avail_width,
                            const GravityLayoutOptions& opts,
                            size_t depth,
                            FloatTracker* inherited_floats,
                            std::vector<LinePiece>& out_pieces,
                            uint8_t inherited_valign = 0U,
                            float avail_height = 0.0F,
                            std::vector<GravityBoxId>* out_inline_floats = nullptr,
                            float inherited_valign_px = 0.0F,
                            uint32_t wrap_avoid_group = 0U,
                            uint32_t* next_wrap_group_id = nullptr,
                            bool* discard_next_ws = nullptr,
                            uint32_t* prev_autospace_cp = nullptr,
                            bool* pending_zwsp_break = nullptr) {
    constexpr size_t kMaxSafeLayoutRecursionDepth = 96U;
    const size_t safe_layout_depth = std::min(opts.max_layout_depth, kMaxSafeLayoutRecursionDepth);
    if (box == GRAVITY_BOX_INVALID || box >= tree->boxes.size() || depth > safe_layout_depth) {
        return;
    }
    const BoxRecord& b = tree->boxes[box];
    if (is_out_of_flow(b)) {
        if (!tree->boxes[box].oof_queued) {
            tree->boxes[box].oof_queued = true;
            tree->deferred_oof_boxes.push_back(box);
        }
        const bool parent_rtl =
            (b.parent != GRAVITY_BOX_INVALID && b.parent < tree->boxes.size() &&
             tree->boxes[b.parent].style.direction == GRAVITY_DIRECTION_RTL);
        const uint8_t marker_lvl =
            static_cast<uint8_t>(parent_rtl ? GRAVITY_BIDI_LEVEL_RTL : GRAVITY_BIDI_LEVEL_LTR);
        out_pieces.push_back(LinePiece{box, "", 0.0F, 0.0F, parent_rtl, false, true, false, false,
                                       marker_lvl});
        return;
    }
    /* CSS 2.2 §9.5: floated elements inside inline boxes are taken out of normal inline flow
       and placed against the enclosing BFC float context without adding line-box height. */
    if (b.style.float_mode != GRAVITY_FLOAT_NONE && out_inline_floats != nullptr) {
        out_inline_floats->push_back(box);
        return;
    }
    auto resolve_nearest_dom_element = [&](GravityBoxId start_b) noexcept -> GravityNodeId {
        if (tree->document == nullptr) return GRAVITY_NODE_INVALID;
        if (start_b != GRAVITY_BOX_INVALID && start_b < tree->boxes.size()) {
            GravityNodeId dn = tree->boxes[start_b].dom_node;
            while (dn != GRAVITY_NODE_INVALID) {
                if (gravity_dom_node_kind(tree->document, dn) == GRAVITY_NODE_ELEMENT) {
                    return dn;
                }
                dn = gravity_dom_node_parent(tree->document, dn);
            }
        }
        for (GravityBoxId cur_b = start_b; cur_b != GRAVITY_BOX_INVALID && cur_b < tree->boxes.size();
             cur_b = tree->boxes[cur_b].parent) {
            const GravityNodeId dn = tree->boxes[cur_b].dom_node;
            if (dn != GRAVITY_NODE_INVALID &&
                gravity_dom_node_kind(tree->document, dn) == GRAVITY_NODE_ELEMENT) {
                return dn;
            }
        }
        return GRAVITY_NODE_INVALID;
    };
    auto resolve_node_word_space_transform = [&](GravityBoxId start_b) noexcept -> uint8_t {
        if (styles == nullptr) return 0U;
        const GravityNodeId dn = resolve_nearest_dom_element(start_b);
        return (dn != GRAVITY_NODE_INVALID) ? gravity_css_word_space_transform_for_node(styles, dn) : 0U;
    };
    auto resolve_node_text_autospace_mask = [&](GravityBoxId start_b) noexcept -> uint8_t {
        if (styles == nullptr) return 0U;
        const GravityNodeId dn = resolve_nearest_dom_element(start_b);
        return (dn != GRAVITY_NODE_INVALID) ? gravity_css_text_autospace_mask_for_node(styles, dn) : 0U;
    };
    if (b.dom_node != GRAVITY_NODE_INVALID && tree->document != nullptr &&
        gravity_dom_node_local_name(tree->document, b.dom_node) == GRAVITY_ATOM_BR) {
        if (discard_next_ws != nullptr) *discard_next_ws = false;
        if (prev_autospace_cp != nullptr) *prev_autospace_cp = 0U;
        out_pieces.push_back(
            LinePiece{box, "\n", 0.0F, b.style.line_height_px, false, false, false, false, false, 0U});
        return;
    }
    if (b.dom_node != GRAVITY_NODE_INVALID && tree->document != nullptr &&
        gravity_dom_node_local_name(tree->document, b.dom_node) == GRAVITY_ATOM_WBR) {
        /* CSS Text 4 §4.3: word-space-transform expands <wbr> into a space or ideographic space. */
        if (prev_autospace_cp != nullptr) *prev_autospace_cp = 0U;
        const uint8_t wst_mode = resolve_node_word_space_transform(box);
        if (wst_mode == kWordSpaceTransformSpace || wst_mode == kWordSpaceTransformIdeographic) {
            std::string rep;
            if (wst_mode == kWordSpaceTransformIdeographic) {
                append_utf8_cp(rep, static_cast<uint32_t>(GRAVITY_UNICODE_IDEOGRAPHIC_SPACE));
            } else {
                rep.push_back(' ');
            }
            const GravityComputedStyle b_st = b.style;
            const GravityBoxId par_b = b.parent;
            const float b_asc = text_piece_ascent(b, b_st.line_height_px);
            const GravityComputedStyleExt* wex = box_ext(tree, box);
            const float w_ls = (wex != nullptr) ? wex->letter_spacing_px : 0.0F;
            const float w_ws = (wex != nullptr) ? wex->word_spacing_px : 0.0F;
            const bool w_non_ahem = font_is_explicit_non_ahem(wex);
            const float w_ch = (wex != nullptr) ? wex->loaded_font_ch_ratio : 0.0F;
            const float rw = measure_text(opts, rep, b_st.font_size_px, b_st.font_weight,
                                          w_ls, w_ws, w_non_ahem, w_ch, wex)
                                 .width_px;
            auto wex_copy = (wex != nullptr) ? std::make_unique<GravityComputedStyleExt>(*wex) : nullptr;
            const bool rtl_p = (b_st.direction == GRAVITY_DIRECTION_RTL);
            const GravityBoxId syn_tb = create_synthetic_box(tree, GRAVITY_BOX_TEXT, b_st);
            tree->boxes[syn_tb].pseudo_kind = kSyntheticWbrSpacePseudoKind;
            tree->boxes[syn_tb].text = rep;
            if (wex_copy != nullptr) tree->synthetic_exts[syn_tb] = *wex_copy;
            insert_box_before(tree, par_b, box, syn_tb);
            LinePiece wp{syn_tb, rep, rw, b_st.line_height_px, rtl_p, false, false, true, false,
                         static_cast<uint8_t>(rtl_p ? 1U : 0U),
                         b_asc, false, inherited_valign,
                         false, 0.0F, 0.0F, inherited_valign_px};
            wp.is_other_space_sep = (wst_mode == kWordSpaceTransformIdeographic);
            wp.is_collapsible_ws = (wst_mode == kWordSpaceTransformSpace);
            wp.wrap_avoid_group = wrap_avoid_group;
            wp.text_transformed = true;
            out_pieces.push_back(std::move(wp));
            if (discard_next_ws != nullptr) *discard_next_ws = false;
        } else {
            for (size_t pk = out_pieces.size(); pk > 0U; --pk) {
                if (!out_pieces[pk - 1U].is_oof_marker) {
                    out_pieces[pk - 1U].break_after_ok = true;
                    break;
                }
            }
        }
        return;
    }
    if (b.kind == GRAVITY_BOX_TEXT) {
        const GravityComputedStyleExt* ex = box_ext(tree, box);
        const float ls = ex != nullptr ? ex->letter_spacing_px : 0.0F;
        const float ws = ex != nullptr ? ex->word_spacing_px : 0.0F;
        const bool bidi_ov = ex != nullptr && ex->unicode_bidi_override;
        const bool non_ahem = font_is_explicit_non_ahem(ex);
        const std::string& txt = b.text;
        const bool is_vert_text = (ex != nullptr && is_vertical_writing_mode(ex->writing_mode));
        const bool vert_central_text =
            is_vert_text &&
            ex->text_orientation != GRAVITY_TEXT_ORIENT_SIDEWAYS &&
            ex->writing_mode != GRAVITY_WM_SIDEWAYS_LR &&
            ex->writing_mode != GRAVITY_WM_SIDEWAYS_RL;
        const float txt_asc = vert_central_text ? (b.style.line_height_px * kHalf)
                                                : text_piece_ascent(b, b.style.line_height_px);
        const bool is_upright_text =
            is_vert_text && (ex->text_orientation == GRAVITY_TEXT_ORIENT_UPRIGHT);
        auto measure_frag = [&](std::string_view frag) -> float {
            if (is_vert_text && !frag.empty()) {
                float total_adv = 0.0F;
                size_t p = 0U;
                bool any_special = is_upright_text;
                if (!any_special) {
                    while (p < frag.size()) {
                        uint32_t cp = 0U;
                        const size_t st = utf8_decode_one(frag, p, cp);
                        if (cp >= kCjkBreakStart && cp <= kCjkBreakEnd) {
                            any_special = true;
                            break;
                        }
                        p += st;
                    }
                }
                if (any_special) {
                    p = 0U;
                    while (p < frag.size()) {
                        uint32_t cp = 0U;
                        const size_t st = utf8_decode_one(frag, p, cp);
                        const bool cp_upright =
                            is_upright_text || (cp >= kCjkBreakStart && cp <= kCjkBreakEnd);
                        if (cp_upright) {
                            total_adv += b.style.font_size_px;
                        } else {
                            const float wf_ch = (ex != nullptr) ? ex->loaded_font_ch_ratio : 0.0F;
                            total_adv += measure_text(opts, frag.substr(p, st),
                                                      b.style.font_size_px, b.style.font_weight,
                                                      0.0F, ws, non_ahem, wf_ch, ex)
                                             .width_px;
                        }
                        p += st;
                    }
                    return total_adv;
                }
            }
            float w = 0.0F;
            const float wf_ch = (ex != nullptr) ? ex->loaded_font_ch_ratio : 0.0F;
            const bool has_fam_shape = (opts.shaping_port.shape_run_family != nullptr);
            if (has_fam_shape && wf_ch < kAhemSquareChThreshold) {
                const bool rtl_frag = (b.style.direction == GRAVITY_DIRECTION_RTL) ||
                                      contains_rtl_utf8(frag);
                const char* fam = (ex != nullptr && ex->font_family[0] != '\0') ? ex->font_family : nullptr;
                const size_t fam_len = (fam != nullptr) ? std::strlen(fam) : 0U;
                const bool ital = (ex != nullptr && ex->font_italic);
                opts.shaping_port.shape_run_family(
                    frag.data(), frag.size(), b.style.font_size_px, b.style.font_weight,
                    rtl_frag ? GRAVITY_DIRECTION_RTL : b.style.direction, fam, fam_len, ital,
                    &w, opts.shaping_port.user_ctx);
                if (ls != 0.0F) {
                    size_t cp_cnt = 0U;
                    size_t ci = 0U;
                    while (ci < frag.size()) {
                        uint32_t dcp = 0U;
                        ci += utf8_decode_one(frag, ci, dcp);
                        ++cp_cnt;
                    }
                    if (cp_cnt > 1U) {
                        w += ls * static_cast<float>(cp_cnt - 1U);
                    }
                }
                if (ws != 0.0F) {
                    for (char c : frag) {
                        if (c == ' ' || c == '\t') w += ws;
                    }
                }
            } else if (!non_ahem && wf_ch <= 0.0F && opts.shaping_port.shape_run != nullptr) {
                const bool rtl_frag = (b.style.direction == GRAVITY_DIRECTION_RTL) ||
                                      contains_rtl_utf8(frag);
                opts.shaping_port.shape_run(
                    frag.data(), frag.size(), b.style.font_size_px, b.style.font_weight,
                    rtl_frag ? GRAVITY_DIRECTION_RTL : b.style.direction, &w,
                    opts.shaping_port.user_ctx);
                if (ls != 0.0F) {
                    size_t cp_cnt = 0U;
                    size_t ci = 0U;
                    while (ci < frag.size()) {
                        uint32_t dcp = 0U;
                        ci += utf8_decode_one(frag, ci, dcp);
                        ++cp_cnt;
                    }
                    if (cp_cnt > 1U) {
                        w += ls * static_cast<float>(cp_cnt - 1U);
                    }
                }
                if (ws != 0.0F) {
                    for (char c : frag) {
                        if (c == ' ' || c == '\t') w += ws;
                    }
                }
            } else {
                w = measure_text(opts, frag, b.style.font_size_px, b.style.font_weight, ls, ws,
                                 non_ahem, wf_ch, ex)
                        .width_px;
            }
            return w;
        };

        const GravityCssWhiteSpaceCollapse wsc =
            (ex != nullptr) ? ex->white_space_collapse : GRAVITY_WS_COLLAPSE_INHERIT_SHORTHAND;
        const bool preserve_sp = ws_preserves_spaces_flow(b.style.white_space, wsc);
        const bool is_break_spaces = (wsc == GRAVITY_WS_COLLAPSE_BREAK_SPACES);
        const bool no_soft_wrap =
            (b.style.white_space == GRAVITY_WHITE_SPACE_NOWRAP ||
             b.style.white_space == GRAVITY_WHITE_SPACE_PRE ||
             (ex != nullptr && ex->text_wrap == GRAVITY_TEXT_WRAP_NOWRAP));
        const GravityCssWordBreak wb_mode = (ex != nullptr) ? ex->word_break : GRAVITY_WORD_BREAK_NORMAL;
        const bool break_all =
            (wb_mode == GRAVITY_WORD_BREAK_BREAK_ALL || (ex != nullptr && ex->word_break_break_all));
        const bool keep_all = (wb_mode == GRAVITY_WORD_BREAK_KEEP_ALL);
        const GravityCssOverflowWrap ow_mode =
            (ex != nullptr) ? ex->overflow_wrap : GRAVITY_OVERFLOW_WRAP_NORMAL;
        const GravityCssHyphens hy_mode = (ex != nullptr) ? ex->hyphens : GRAVITY_HYPHENS_MANUAL;

        if (b.style.white_space == GRAVITY_WHITE_SPACE_NOWRAP && !preserve_sp) {
            size_t i = 0U;
            while (i < txt.size()) {
                const size_t s = i;
                if (txt[i] == ' ' || txt[i] == '\t' || txt[i] == '\n') {
                    ++i;
                    if (prev_autospace_cp != nullptr) *prev_autospace_cp = 0U;
                    const bool rtl_p = (b.style.direction == GRAVITY_DIRECTION_RTL);
                    LinePiece nw_sp{box, " ", measure_frag(" "),
                                    b.style.line_height_px, rtl_p, false, false, true,
                                    bidi_ov, static_cast<uint8_t>(rtl_p ? 1U : 0U),
                                    txt_asc, false, inherited_valign, false, 0.0F, 0.0F,
                                    inherited_valign_px};
                    nw_sp.is_collapsible_ws = true;
                    nw_sp.no_soft_wrap = true;
                    out_pieces.push_back(std::move(nw_sp));
                    continue;
                }
                while (i < txt.size() && txt[i] != ' ' && txt[i] != '\t' && txt[i] != '\n') ++i;
                const std::string_view raw_frag(txt.data() + s, i - s);
                const bool rtl_piece =
                    (b.style.direction == GRAVITY_DIRECTION_RTL) || contains_rtl_utf8(raw_frag);
                std::string frag = (bidi_ov && b.style.direction == GRAVITY_DIRECTION_RTL)
                                       ? reverse_utf8_codepoints(raw_frag)
                                       : std::string(raw_frag);
                uint32_t first_cp = 0U;
                (void)utf8_decode_one(frag, 0U, first_cp);
                uint8_t lvl = 0U;
                if (b.style.direction == GRAVITY_DIRECTION_RTL) {
                    lvl = (!bidi_ov && !contains_rtl_utf8(frag) && is_strong_ltr_cp(first_cp)) ? 2U : 1U;
                } else if (contains_rtl_utf8(frag)) {
                    lvl = 1U;
                }
                LinePiece nw_wp{box, frag, measure_frag(frag), b.style.line_height_px,
                                rtl_piece, false, false, false, bidi_ov, lvl, txt_asc,
                                false, inherited_valign, false, 0.0F, 0.0F,
                                inherited_valign_px};
                nw_wp.no_soft_wrap = true;
                nw_wp.break_before_ok = (s > 0U);
                nw_wp.break_after_ok = (i < txt.size());
                out_pieces.push_back(std::move(nw_wp));
            }
            return;
        }

        uint8_t lb_mode = kLineBreakNormal;
        bool is_ja_or_zh = false;
        if (styles != nullptr) {
            const bool is_mk_box =
                (b.pseudo_kind == kSyntheticInsideMarkerPseudoKind ||
                 b.pseudo_kind == kSyntheticOutsideMarkerPseudoKind);
            GravityBoxId cur_lb = box;
            while (cur_lb != GRAVITY_BOX_INVALID && cur_lb < tree->boxes.size()) {
                const GravityNodeId dn = tree->boxes[cur_lb].dom_node;
                if (dn != GRAVITY_NODE_INVALID) {
                    if (gravity_dom_node_kind(tree->document, dn) == GRAVITY_NODE_ELEMENT) {
                        lb_mode = is_mk_box
                                      ? gravity_css_marker_line_break_mode_for_node(styles, dn)
                                      : gravity_css_line_break_mode_for_node(styles, dn);
                        is_ja_or_zh = is_lang_ja_or_zh(tree->document, dn);
                        break;
                    }
                }
                cur_lb = tree->boxes[cur_lb].parent;
            }
            if (is_mk_box && b.style.white_space == GRAVITY_WHITE_SPACE_NOWRAP) {
                /* Atomic default symbol markers never allow line-break: anywhere splitting. */
                lb_mode = kLineBreakNormal;
            }
        }
        const bool lb_anywhere = (lb_mode == kLineBreakAnywhere);
        const bool allow_emerg_break =
            !no_soft_wrap &&
            (ow_mode == GRAVITY_OVERFLOW_WRAP_BREAK_WORD ||
             ow_mode == GRAVITY_OVERFLOW_WRAP_ANYWHERE ||
             wb_mode == GRAVITY_WORD_BREAK_BREAK_WORD || lb_anywhere);
        const uint8_t wst_mode = resolve_node_word_space_transform(box);
        const uint8_t autospace_mask = resolve_node_text_autospace_mask(box);
        const float autospace_gap_px = kTextAutospaceAdvanceEm * b.style.font_size_px;
        const float cached_hyphen_w = (hy_mode != GRAVITY_HYPHENS_NONE) ? measure_frag("-") : 0.0F;
        bool box_stripped_zwsp = false;
        const size_t box_pieces_start = out_pieces.size();
        size_t i = 0U;
        while (i < txt.size()) {
            if (txt[i] == '\n') {
                if (discard_next_ws != nullptr) *discard_next_ws = false;
                if (prev_autospace_cp != nullptr) *prev_autospace_cp = 0U;
                out_pieces.push_back(
                    LinePiece{box, "\n", 0.0F, b.style.line_height_px, false, false, false, false, bidi_ov, 0U});
                ++i;
                continue;
            }
            const size_t s = i;
            if (txt[i] == ' ' || txt[i] == '\t') {
                const bool is_tab_ch = (txt[i] == '\t' && preserve_sp);
                ++i;
                if (prev_autospace_cp != nullptr) *prev_autospace_cp = 0U;
                if (!preserve_sp && discard_next_ws != nullptr && *discard_next_ws) {
                    continue;
                }
                const std::string_view frag(txt.data() + s, i - s);
                const bool rtl_p = (b.style.direction == GRAVITY_DIRECTION_RTL);
                LinePiece sp_p{box, is_tab_ch ? std::string("\t") : std::string(" "),
                               measure_frag(" "), b.style.line_height_px, rtl_p, false, false, true,
                               bidi_ov, static_cast<uint8_t>(rtl_p ? 1U : 0U),
                               txt_asc, false, inherited_valign, false, 0.0F, 0.0F,
                               inherited_valign_px};
                sp_p.is_tab = is_tab_ch;
                sp_p.break_spaces = is_break_spaces;
                sp_p.allow_break_inside = allow_emerg_break || break_all;
                sp_p.lb_anywhere = lb_anywhere;
                sp_p.letter_spacing = ls;
                sp_p.word_spacing = ws;
                sp_p.wrap_avoid_group = wrap_avoid_group;
                sp_p.is_collapsible_ws = !preserve_sp;
                sp_p.no_soft_wrap = no_soft_wrap;
                if (pending_zwsp_break != nullptr && *pending_zwsp_break) {
                    sp_p.forced_soft_wrap_before = true;
                    *pending_zwsp_break = false;
                }
                out_pieces.push_back(std::move(sp_p));
                continue;
            }
            {
                uint32_t peek_cp = 0U;
                const size_t peek_step = utf8_decode_one(txt, i, peek_cp);
                if (peek_cp == kZeroWidthSpace && wst_mode != 0U) {
                    /* CSS Text 4 §4.3: word-space-transform transforms U+200B into space/U+3000. */
                    i += peek_step;
                    if (prev_autospace_cp != nullptr) *prev_autospace_cp = 0U;
                    if (wst_mode == kWordSpaceTransformSpace && !preserve_sp &&
                        discard_next_ws != nullptr && *discard_next_ws) {
                        continue;
                    }
                    std::string rep;
                    if (wst_mode == kWordSpaceTransformIdeographic) {
                        append_utf8_cp(rep, static_cast<uint32_t>(GRAVITY_UNICODE_IDEOGRAPHIC_SPACE));
                    } else {
                        rep.push_back(' ');
                    }
                    const bool rtl_p = (b.style.direction == GRAVITY_DIRECTION_RTL);
                    LinePiece sp_p{box, rep, measure_frag(rep),
                                   b.style.line_height_px, rtl_p, false, false, true,
                                   bidi_ov, static_cast<uint8_t>(rtl_p ? 1U : 0U),
                                   txt_asc, false, inherited_valign, false, 0.0F, 0.0F,
                                   inherited_valign_px};
                    sp_p.break_spaces = is_break_spaces;
                    sp_p.is_other_space_sep = (wst_mode == kWordSpaceTransformIdeographic);
                    sp_p.is_collapsible_ws = (wst_mode == kWordSpaceTransformSpace && !preserve_sp);
                    sp_p.allow_break_inside = allow_emerg_break || break_all;
                    sp_p.lb_anywhere = lb_anywhere;
                    sp_p.letter_spacing = ls;
                    sp_p.word_spacing = ws;
                    sp_p.wrap_avoid_group = wrap_avoid_group;
                    sp_p.no_soft_wrap = no_soft_wrap;
                    sp_p.text_transformed = true;
                    out_pieces.push_back(std::move(sp_p));
                    if (discard_next_ws != nullptr && wst_mode == kWordSpaceTransformIdeographic) {
                        *discard_next_ws = false;
                    }
                    continue;
                }
                if (is_other_space_separator_cp(peek_cp)) {
                    if (discard_next_ws != nullptr) *discard_next_ws = false;
                    if (prev_autospace_cp != nullptr) *prev_autospace_cp = 0U;
                    const std::string_view frag(txt.data() + i, peek_step);
                    i += peek_step;
                    const bool rtl_p = (b.style.direction == GRAVITY_DIRECTION_RTL);
                    LinePiece sp_p{box, std::string(frag), measure_frag(frag),
                                   b.style.line_height_px, rtl_p, false, false, true,
                                   bidi_ov, static_cast<uint8_t>(rtl_p ? 1U : 0U),
                                   txt_asc, false, inherited_valign, false, 0.0F, 0.0F,
                                   inherited_valign_px};
                    sp_p.break_spaces = is_break_spaces;
                    sp_p.is_other_space_sep = true;
                    sp_p.allow_break_inside = allow_emerg_break || break_all;
                    sp_p.lb_anywhere = lb_anywhere;
                    sp_p.letter_spacing = ls;
                    sp_p.word_spacing = ws;
                    sp_p.wrap_avoid_group = wrap_avoid_group;
                    sp_p.no_soft_wrap = no_soft_wrap;
                    if (is_uax14_glue_cp(peek_cp)) {
                        sp_p.break_before_ok = false;
                        sp_p.break_after_ok = false;
                    }
                    if (pending_zwsp_break != nullptr && *pending_zwsp_break) {
                        sp_p.forced_soft_wrap_before = true;
                        *pending_zwsp_break = false;
                    }
                    out_pieces.push_back(std::move(sp_p));
                    continue;
                }
            }

            /* UAX #14 + CSS Text 3 §5.2-§5.4 + CSS Text 4 §2.4 break chunk */
            std::string clean_raw;
            bool ended_shy = false;
            bool ended_break_opp = false;
            bool started_break_opp = (s > 0U);
            uint32_t first_chunk_cp = 0U;
            uint32_t last_chunk_cp = 0U;
            while (i < txt.size() && txt[i] != ' ' && txt[i] != '\t' && txt[i] != '\n') {
                uint32_t cp = 0U;
                const size_t step = utf8_decode_one(txt, i, cp);
                if (is_other_space_separator_cp(cp)) {
                    ended_break_opp = !is_uax14_glue_cp(cp);
                    break;
                }
                if (cp == kZeroWidthSpace) {
                    if (i == s) {
                        i += step;
                        box_stripped_zwsp = true;
                        if (prev_autospace_cp != nullptr) *prev_autospace_cp = 0U;
                        if (pending_zwsp_break != nullptr) *pending_zwsp_break = true;
                        for (size_t pk = out_pieces.size(); pk > 0U; --pk) {
                            if (!out_pieces[pk - 1U].is_oof_marker) {
                                out_pieces[pk - 1U].break_after_ok = true;
                                break;
                            }
                        }
                    } else {
                        ended_break_opp = true;
                    }
                    break;
                }
                if (cp == static_cast<uint32_t>(GRAVITY_UNICODE_SOFT_HYPHEN)) {
                    i += step;
                    if (hy_mode != GRAVITY_HYPHENS_NONE) {
                        ended_shy = true;
                        ended_break_opp = true;
                        break;
                    }
                    continue;
                }
                if (autospace_mask != 0U && !clean_raw.empty() &&
                    should_insert_autospace(last_chunk_cp, cp, autospace_mask)) {
                    const bool cjk_edge =
                        !keep_all && !no_soft_wrap &&
                        ((last_chunk_cp >= kCjkBreakStart && last_chunk_cp <= kCjkBreakEnd) ||
                         (cp >= kCjkBreakStart && cp <= kCjkBreakEnd));
                    ended_break_opp = cjk_edge;
                    break;
                }
                if (lb_anywhere && !no_soft_wrap) {
                    if (!clean_raw.empty()) {
                        ended_break_opp = true;
                        break;
                    }
                    first_chunk_cp = cp;
                    last_chunk_cp = cp;
                    clean_raw.append(txt.data() + i, step);
                    i += step;
                    started_break_opp = true;
                    ended_break_opp = true;
                    break;
                }
                if (break_all && !no_soft_wrap) {
                    if (!clean_raw.empty()) {
                        if (is_uax14_glue_cp(cp) || is_uax14_glue_cp(last_chunk_cp) ||
                            is_break_before_forbidden(cp, lb_mode, is_ja_or_zh) ||
                            is_hanging_close_punct_cp(cp) || is_hanging_stop_or_comma_cp(cp)) {
                            clean_raw.append(txt.data() + i, step);
                            last_chunk_cp = cp;
                            i += step;
                            continue;
                        }
                        ended_break_opp = true;
                        break;
                    }
                    first_chunk_cp = cp;
                    last_chunk_cp = cp;
                    clean_raw.append(txt.data() + i, step);
                    i += step;
                    started_break_opp = !is_uax14_glue_cp(cp);
                    while (i < txt.size() && txt[i] != ' ' && txt[i] != '\t' && txt[i] != '\n') {
                        uint32_t ncp = 0U;
                        const size_t nstep = utf8_decode_one(txt, i, ncp);
                        const bool glued = is_uax14_glue_cp(last_chunk_cp) || is_uax14_glue_cp(ncp);
                        if (!glued && !is_break_before_forbidden(ncp, lb_mode, is_ja_or_zh) &&
                            !is_hanging_close_punct_cp(ncp) && !is_hanging_stop_or_comma_cp(ncp)) {
                            break;
                        }
                        clean_raw.append(txt.data() + i, nstep);
                        last_chunk_cp = ncp;
                        i += nstep;
                    }
                    ended_break_opp = !is_uax14_glue_cp(last_chunk_cp);
                    break;
                }
                const bool is_lb_cls = is_cjk_line_break_class_char(cp);
                const bool is_cjk = (cp >= kCjkBreakStart && cp <= kCjkBreakEnd) || is_lb_cls;
                if (is_cjk && !keep_all && !no_soft_wrap) {
                    if (!clean_raw.empty()) {
                        if (is_break_before_forbidden(cp, lb_mode, is_ja_or_zh)) {
                            clean_raw.append(txt.data() + i, step);
                            last_chunk_cp = cp;
                            i += step;
                            continue;
                        }
                        ended_break_opp = true;
                        break;
                    }
                    first_chunk_cp = cp;
                    last_chunk_cp = cp;
                    clean_raw.append(txt.data() + i, step);
                    i += step;
                    started_break_opp = !is_break_before_forbidden(cp, lb_mode, is_ja_or_zh);
                    while (i < txt.size() && txt[i] != ' ' && txt[i] != '\t' && txt[i] != '\n') {
                        uint32_t ncp = 0U;
                        const size_t nstep = utf8_decode_one(txt, i, ncp);
                        if (!is_break_before_forbidden(ncp, lb_mode, is_ja_or_zh)) break;
                        clean_raw.append(txt.data() + i, nstep);
                        last_chunk_cp = ncp;
                        i += nstep;
                    }
                    ended_break_opp = true;
                    break;
                }
                if (cp == '-' && !no_soft_wrap) {
                    if (clean_raw.empty()) first_chunk_cp = cp;
                    last_chunk_cp = cp;
                    clean_raw.append(txt.data() + i, step);
                    i += step;
                    ended_break_opp = true;
                    break;
                }
                if (clean_raw.empty()) first_chunk_cp = cp;
                last_chunk_cp = cp;
                clean_raw.append(txt.data() + i, step);
                i += step;
            }
            if (clean_raw.empty()) {
                if (ended_shy && !out_pieces.empty() && out_pieces.back().box == box &&
                    !out_pieces.back().is_space) {
                    out_pieces.back().ends_soft_hyphen = true;
                    out_pieces.back().hyphen_w = cached_hyphen_w;
                    out_pieces.back().break_after_ok = true;
                }
                continue;
            }
            if (i < txt.size() && (txt[i] == ' ' || txt[i] == '\t' || txt[i] == '\n')) {
                ended_break_opp = true;
            }
            const bool need_autospace_before =
                (autospace_mask != 0U && prev_autospace_cp != nullptr &&
                 should_insert_autospace(*prev_autospace_cp, first_chunk_cp, autospace_mask));
            if (prev_autospace_cp != nullptr) {
                *prev_autospace_cp = last_chunk_cp;
            }
            const std::string_view raw_frag(clean_raw);
            const bool rtl_piece =
                (b.style.direction == GRAVITY_DIRECTION_RTL) || contains_rtl_utf8(raw_frag);
            const bool zwsp_before_word = (pending_zwsp_break != nullptr && *pending_zwsp_break);
            if (pending_zwsp_break != nullptr) *pending_zwsp_break = false;
            auto emit_word_subpiece = [&](std::string_view sub_raw,
                                          bool sub_break_before,
                                          bool sub_break_after,
                                          bool sub_first_of_chunk,
                                          bool sub_last_of_chunk,
                                          uint32_t sub_avoid_grp) {
                const bool sub_rtl =
                    (b.style.direction == GRAVITY_DIRECTION_RTL) || contains_rtl_utf8(sub_raw);
                std::string frag = (bidi_ov && b.style.direction == GRAVITY_DIRECTION_RTL)
                                       ? reverse_utf8_codepoints(sub_raw)
                                       : std::string(sub_raw);
                uint8_t lvl = 0U;
                if (b.style.direction == GRAVITY_DIRECTION_RTL) {
                    uint32_t first_cp = 0U;
                    (void)utf8_decode_one(frag, 0U, first_cp);
                    lvl = (!bidi_ov && !contains_rtl_utf8(frag) && is_strong_ltr_cp(first_cp))
                              ? static_cast<uint8_t>(GRAVITY_BIDI_LEVEL_EMBED_LTR)
                              : static_cast<uint8_t>(GRAVITY_BIDI_LEVEL_RTL);
                } else if (contains_rtl_utf8(frag)) {
                    lvl = static_cast<uint8_t>(GRAVITY_BIDI_LEVEL_RTL);
                }
                const float piece_w = measure_frag(frag);
                LinePiece wp{box, frag, piece_w, b.style.line_height_px,
                             sub_rtl, false, false, false, bidi_ov, lvl, txt_asc,
                             false, inherited_valign, false, 0.0F, 0.0F,
                             inherited_valign_px};
                if (sub_first_of_chunk && need_autospace_before && !is_vert_text) {
                    wp.inline_left_inset += autospace_gap_px;
                    wp.width += autospace_gap_px;
                    wp.text_transformed = true;
                }
                wp.ends_soft_hyphen = sub_last_of_chunk && ended_shy;
                wp.hyphen_w = (sub_last_of_chunk && ended_shy) ? cached_hyphen_w : 0.0F;
                wp.allow_break_inside = allow_emerg_break;
                wp.lb_anywhere = lb_anywhere;
                wp.letter_spacing = ls;
                wp.word_spacing = ws;
                wp.wrap_avoid_group = sub_avoid_grp;
                wp.no_soft_wrap = no_soft_wrap;
                wp.break_before_ok = sub_break_before;
                wp.break_after_ok = sub_break_after;
                wp.forced_soft_wrap_before = sub_first_of_chunk && zwsp_before_word;
                out_pieces.push_back(std::move(wp));
            };
            /* UAX #9 N0/N1/N2: on RTL lines, split leading/trailing neutral punctuation from word
             * tokens into glued sub-pieces so bidi reordering resolves edge punctuation accurately
             * (e.g. "nine ten." -> ".nine ten" in dir=rtl) without permitting mid-word line breaks. */
            bool did_rtl_punct_split = false;
            if (!is_vert_text && !bidi_ov && rtl_piece && raw_frag.size() > 1U) {
                size_t lead_end = 0U;
                while (lead_end < raw_frag.size()) {
                    uint32_t pcp = 0U;
                    const size_t pst = utf8_decode_one(raw_frag, lead_end, pcp);
                    if (!is_rtl_neutral_split_punct_cp(pcp)) break;
                    lead_end += pst;
                }
                size_t trail_start = raw_frag.size();
                while (trail_start > lead_end) {
                    size_t prev_p = trail_start - 1U;
                    while (prev_p > lead_end && is_flow_utf8_cont(raw_frag[prev_p])) --prev_p;
                    uint32_t pcp = 0U;
                    (void)utf8_decode_one(raw_frag, prev_p, pcp);
                    if (!is_rtl_neutral_split_punct_cp(pcp)) break;
                    trail_start = prev_p;
                }
                if (trail_start > lead_end && (lead_end > 0U || trail_start < raw_frag.size())) {
                    const uint32_t glue_grp =
                        (wrap_avoid_group != 0U)
                            ? wrap_avoid_group
                            : ((next_wrap_group_id != nullptr) ? ++(*next_wrap_group_id) : 0U);
                    const bool has_lead = (lead_end > 0U);
                    const bool has_trail = (trail_start < raw_frag.size());
                    if (has_lead) {
                        emit_word_subpiece(raw_frag.substr(0U, lead_end), started_break_opp, false,
                                           true, false, glue_grp);
                    }
                    emit_word_subpiece(raw_frag.substr(lead_end, trail_start - lead_end),
                                       has_lead ? false : started_break_opp,
                                       has_trail ? false : ended_break_opp,
                                       !has_lead, !has_trail, glue_grp);
                    if (has_trail) {
                        emit_word_subpiece(raw_frag.substr(trail_start), false, ended_break_opp,
                                           false, true, glue_grp);
                    }
                    did_rtl_punct_split = true;
                }
            }
            if (!did_rtl_punct_split) {
                emit_word_subpiece(raw_frag, started_break_opp, ended_break_opp, true, true,
                                   wrap_avoid_group);
            }
            if (discard_next_ws != nullptr) *discard_next_ws = false;
        }
        if (box_stripped_zwsp) {
            for (size_t pi = box_pieces_start; pi < out_pieces.size(); ++pi) {
                if (out_pieces[pi].box == box) {
                    out_pieces[pi].text_transformed = true;
                }
            }
        }
        return;
    }

    if (is_atomic_inline_box(b)) {
        tree->boxes[box].content_box = GravityRect{0.0F, 0.0F, 0.0F, 0.0F};
        const bool has_explicit_w =
            (b.style.width.unit != GRAVITY_LEN_AUTO && b.style.width.unit != GRAVITY_LEN_NONE);
        layout_box_node(tree, styles, box, avail_width, avail_height,
                        has_explicit_w, opts, depth + 1U,
                        inherited_floats, 0.0F, nullptr);
        const BoxRecord& after = tree->boxes[box];
        const float tot_w = after.border_box.width + after.margin.left + after.margin.right;
        const float tot_h = after.border_box.height + after.margin.top + after.margin.bottom;
        const GravityComputedStyleExt* aex = box_ext(tree, box);
        const uint8_t valign = aex != nullptr ? aex->vertical_align : 0U;
        const GravityComputedStyleExt* pex =
            (after.parent != GRAVITY_BOX_INVALID) ? box_ext(tree, after.parent) : nullptr;
        const bool p_vert = (pex != nullptr && is_vertical_writing_mode(pex->writing_mode));
        float atomic_asc = 0.0F;
        if (valign == kVaBaseline || valign == kVaLength || valign == kVaSub || valign == kVaSuper) {
            const bool use_last = (after.kind == GRAVITY_BOX_INLINE_BLOCK);
            if (p_vert) {
                const bool over_is_left = (pex->writing_mode == GRAVITY_WM_SIDEWAYS_LR);
                atomic_asc = compute_vert_box_over_offset(tree, box, use_last, over_is_left);
            } else {
                atomic_asc =
                    after.margin.top + compute_box_baseline_offset(tree, box, use_last, nullptr);
            }
        }
        const float atomic_va_px =
            (valign == kVaLength && aex != nullptr)
                ? resolve_length_px(aex->vertical_align_length, after.style.line_height_px, 0.0F)
                : 0.0F;
        LinePiece at_p{box, "", tot_w, tot_h,
                       after.style.direction == GRAVITY_DIRECTION_RTL, true, false,
                       false, false,
                       static_cast<uint8_t>(after.style.direction == GRAVITY_DIRECTION_RTL
                                                ? GRAVITY_BIDI_LEVEL_RTL
                                                : GRAVITY_BIDI_LEVEL_LTR),
                       atomic_asc, false, valign, false, 0.0F, 0.0F, atomic_va_px};
        const bool at_parent_nowrap =
            (after.parent != GRAVITY_BOX_INVALID && after.parent < tree->boxes.size() &&
             (tree->boxes[after.parent].style.white_space == GRAVITY_WHITE_SPACE_NOWRAP ||
              tree->boxes[after.parent].style.white_space == GRAVITY_WHITE_SPACE_PRE ||
              (pex != nullptr && pex->text_wrap == GRAVITY_TEXT_WRAP_NOWRAP)));
        at_p.wrap_avoid_group = wrap_avoid_group;
        at_p.no_soft_wrap = at_parent_nowrap;
        if (prev_autospace_cp != nullptr) *prev_autospace_cp = 0U;
        const uint8_t at_trim =
            (styles != nullptr && after.dom_node != GRAVITY_NODE_INVALID)
                ? gravity_css_white_space_trim_mask_for_node(styles, after.dom_node)
                : 0U;
        if ((at_trim & kWsTrimDiscardBefore) != 0U) {
            while (!out_pieces.empty() && out_pieces.back().is_collapsible_ws) {
                out_pieces.pop_back();
            }
        }
        out_pieces.push_back(std::move(at_p));
        if (discard_next_ws != nullptr) {
            *discard_next_ws = ((at_trim & kWsTrimDiscardAfter) != 0U);
        }
        return;
    }

    const GravityComputedStyleExt* cur_ex = box_ext(tree, box);
    if (b.kind != GRAVITY_BOX_INLINE && b.kind != GRAVITY_BOX_ANONYMOUS_BLOCK &&
        !is_inline_display(b.style.display)) {
        /* CSS 2.2 §9.2.1.1: block-level child inside an inline container (IB split).
         * Snapshot scalar fields before layout_box_node() which may reallocate tree->boxes. */
        const GravityBoxId ib_parent = b.parent;
        const float ib_line_h = b.style.line_height_px;
        const GravityComputedStyleExt* pex =
            (ib_parent != GRAVITY_BOX_INVALID) ? box_ext(tree, ib_parent) : nullptr;
        const bool p_vert = (pex != nullptr && is_vertical_writing_mode(pex->writing_mode));
        bool need_leading_nl = false;
        for (size_t k = out_pieces.size(); k > 0U; --k) {
            const LinePiece& prev = out_pieces[k - 1U];
            if (prev.is_oof_marker || prev.is_space) continue;
            need_leading_nl = (prev.fragment != "\n");
            break;
        }
        if (need_leading_nl) {
            out_pieces.push_back(LinePiece{box, "\n", 0.0F, ib_line_h, false, false, false,
                                           false, false, 0U});
        }
        tree->boxes[box].content_box = GravityRect{0.0F, 0.0F, 0.0F, 0.0F};
        const float cw_arg = p_vert ? 0.0F : avail_width;
        const float ch_arg = p_vert ? avail_width : 0.0F;
        layout_box_node(tree, styles, box, cw_arg, ch_arg, !p_vert, opts, depth + 1U,
                        inherited_floats, 0.0F, nullptr);
        const BoxRecord& after = tree->boxes[box];
        const BoxRecord* pbox = (ib_parent != GRAVITY_BOX_INVALID && ib_parent < tree->boxes.size())
                                    ? &tree->boxes[ib_parent]
                                    : nullptr;
        const float tot_w = after.border_box.width + after.margin.left + after.margin.right;
        const float tot_h = after.border_box.height + after.margin.top + after.margin.bottom;
        const bool ib_rtl = (pbox != nullptr) ? (pbox->style.direction == GRAVITY_DIRECTION_RTL)
                                              : (after.style.direction == GRAVITY_DIRECTION_RTL);
        LinePiece ibp{box, "", tot_w, tot_h, ib_rtl, true, false, false, false,
                      static_cast<uint8_t>(ib_rtl ? GRAVITY_BIDI_LEVEL_RTL : GRAVITY_BIDI_LEVEL_LTR),
                      tot_h, false, 0U, true};
        out_pieces.push_back(std::move(ibp));
        out_pieces.push_back(LinePiece{box, "\n", 0.0F, ib_line_h, false, false, false,
                                       false, false, 0U});
        return;
    }
    const bool has_own_valign =
        (b.kind == GRAVITY_BOX_INLINE && cur_ex != nullptr && cur_ex->vertical_align != kVaBaseline);
    const uint8_t next_valign = has_own_valign ? cur_ex->vertical_align : inherited_valign;
    const float next_valign_px =
        has_own_valign
            ? ((cur_ex->vertical_align == kVaLength)
                   ? resolve_length_px(cur_ex->vertical_align_length, b.style.line_height_px, 0.0F)
                   : 0.0F)
            : inherited_valign_px;
    float edge_start = 0.0F;
    float edge_end = 0.0F;
    bool inl_vert = false;
    bool rtl_i = false;
    if (b.kind == GRAVITY_BOX_INLINE) {
        inl_vert = (cur_ex != nullptr && is_vertical_writing_mode(cur_ex->writing_mode));
        const GravityEdgeSizes ep = resolve_box_edges_px(tree, box, false, avail_width);
        const GravityEdgeSizes eb = resolve_edges_px(b.style.border_width, avail_width);
        const GravityEdgeSizes em = resolve_box_edges_px(tree, box, true, avail_width);
        tree->boxes[box].padding = ep;
        tree->boxes[box].border = eb;
        if (inl_vert) {
            edge_start = em.top + eb.top + ep.top;
            edge_end = ep.bottom + eb.bottom + em.bottom;
        } else {
            rtl_i = (b.style.direction == GRAVITY_DIRECTION_RTL);
            edge_start = rtl_i ? (em.right + eb.right + ep.right) : (em.left + eb.left + ep.left);
            edge_end = rtl_i ? (ep.left + eb.left + em.left) : (ep.right + eb.right + em.right);
        }
    }
    const uint8_t inl_ws_trim =
        (styles != nullptr && b.dom_node != GRAVITY_NODE_INVALID)
            ? gravity_css_white_space_trim_mask_for_node(styles, b.dom_node)
            : 0U;
    if ((inl_ws_trim & kWsTrimDiscardBefore) != 0U) {
        while (!out_pieces.empty() && out_pieces.back().is_collapsible_ws) {
            out_pieces.pop_back();
        }
    }
    const bool inl_wrap_avoid =
        (b.kind == GRAVITY_BOX_INLINE && styles != nullptr && b.dom_node != GRAVITY_NODE_INVALID &&
         gravity_css_wrap_inside_avoid_for_node(styles, b.dom_node));
    uint32_t child_wrap_group = wrap_avoid_group;
    if (inl_wrap_avoid && child_wrap_group == 0U && next_wrap_group_id != nullptr) {
        child_wrap_group = ++(*next_wrap_group_id);
    }
    const bool self_is_inline = (b.kind == GRAVITY_BOX_INLINE);
    const size_t start_idx = out_pieces.size();
    bool local_discard = ((inl_ws_trim & kWsTrimDiscardInner) != 0U) ||
                         (discard_next_ws != nullptr && *discard_next_ws);
    /* Re-index tree->boxes across recursion because child <wbr> or IB-split calls can reallocate
     * tree->boxes and invalidate reference `b`. */
    for (GravityBoxId ch = tree->boxes[box].first_child; ch != GRAVITY_BOX_INVALID;
         ch = tree->boxes[ch].next_sibling) {
        tokenize_inline_pieces(tree, styles, ch, avail_width, opts, depth + 1U, inherited_floats,
                               out_pieces, next_valign, avail_height, out_inline_floats, next_valign_px,
                               child_wrap_group, next_wrap_group_id, &local_discard, prev_autospace_cp,
                               pending_zwsp_break);
    }
    if ((inl_ws_trim & kWsTrimDiscardInner) != 0U) {
        while (out_pieces.size() > start_idx && out_pieces.back().is_collapsible_ws) {
            out_pieces.pop_back();
        }
    }
    if (discard_next_ws != nullptr) {
        *discard_next_ws = ((inl_ws_trim & kWsTrimDiscardAfter) != 0U) ? true : local_discard;
    }
    if (self_is_inline && (edge_start != 0.0F || edge_end != 0.0F)) {
        size_t first_in_flow = SIZE_MAX;
        size_t last_in_flow = SIZE_MAX;
        for (size_t pi = start_idx; pi < out_pieces.size(); ++pi) {
            if (out_pieces[pi].is_oof_marker || out_pieces[pi].fragment == "\n") continue;
            if (first_in_flow == SIZE_MAX) first_in_flow = pi;
            last_in_flow = pi;
        }
        if (first_in_flow != SIZE_MAX) {
            if (inl_vert) {
                const bool inl_sideways_lr =
                    (cur_ex != nullptr && cur_ex->writing_mode == GRAVITY_WM_SIDEWAYS_LR);
                const size_t top_idx = inl_sideways_lr ? last_in_flow : first_in_flow;
                const size_t bot_idx = inl_sideways_lr ? first_in_flow : last_in_flow;
                out_pieces[top_idx].width = std::max(0.0F, out_pieces[top_idx].width + edge_start);
                out_pieces[bot_idx].width = std::max(0.0F, out_pieces[bot_idx].width + edge_end);
                out_pieces[top_idx].inline_left_inset += edge_start;
                out_pieces[bot_idx].inline_right_inset += edge_end;
            } else {
                out_pieces[first_in_flow].width = std::max(0.0F, out_pieces[first_in_flow].width + edge_start);
                out_pieces[last_in_flow].width = std::max(0.0F, out_pieces[last_in_flow].width + edge_end);
                if (rtl_i) {
                    out_pieces[first_in_flow].inline_right_inset += edge_start;
                    out_pieces[last_in_flow].inline_left_inset += edge_end;
                } else {
                    out_pieces[first_in_flow].inline_left_inset += edge_start;
                    out_pieces[last_in_flow].inline_right_inset += edge_end;
                }
            }
        } else {
            /* CSS 2.2 §9.4.2: an empty inline element with non-zero margin/border/padding still
             * occupies its inline-axis edge width on the line box. */
            const BoxRecord& cur_ib = tree->boxes[box];
            const float tot_edge = std::max(0.0F, edge_start + edge_end);
            const float inl_lh = cur_ib.style.line_height_px;
            const float inl_asc = text_piece_ascent(cur_ib, inl_lh);
            const uint8_t inl_lvl = static_cast<uint8_t>(
                rtl_i ? GRAVITY_BIDI_LEVEL_RTL : GRAVITY_BIDI_LEVEL_LTR);
            LinePiece ep_piece{box, "", tot_edge, inl_lh, rtl_i, false, false, false, false,
                               inl_lvl, inl_asc, false, next_valign, false,
                               rtl_i ? edge_end : edge_start, rtl_i ? edge_start : edge_end,
                               next_valign_px};
            ep_piece.wrap_avoid_group = child_wrap_group;
            out_pieces.push_back(std::move(ep_piece));
        }
    }
}

void resolve_horizontal_block_constraints(GravityLayoutTree* tree,
                                          GravityBoxId box_id,
                                          float container_content_width,
                                          bool has_definite_width,
                                          float definite_content_height = -1.0F,
                                          float parent_content_height = -1.0F) noexcept {
    BoxRecord& b = tree->boxes[box_id];
    const GravityComputedStyleExt* pex =
        (b.parent != GRAVITY_BOX_INVALID && b.parent < tree->boxes.size())
            ? box_ext(tree, b.parent)
            : nullptr;
    const bool par_vert = (pex != nullptr && is_vertical_writing_mode(pex->writing_mode));
    const float par_vert_basis =
        (parent_content_height >= 0.0F)
            ? parent_content_height
            : (b.parent != GRAVITY_BOX_INVALID && b.parent < tree->boxes.size() &&
                       tree->boxes[b.parent].content_box.height > 0.0F
                   ? tree->boxes[b.parent].content_box.height
                   : container_content_width);
    const float pct_edge_basis = par_vert ? par_vert_basis : container_content_width;
    const GravityEdgeSizes eff_pad = b.oof_width_pre_resolved ? b.padding : resolve_box_edges_px(tree, box_id, false, pct_edge_basis);
    b.padding = eff_pad;
    if (b.kind == GRAVITY_BOX_TABLE && b.style.border_collapse == GRAVITY_BORDER_COLLAPSE_COLLAPSE) {
        b.padding = GravityEdgeSizes{};
    }
    b.border = b.oof_width_pre_resolved ? b.border : resolve_edges_px(b.style.border_width, pct_edge_basis);
    b.margin = resolve_box_edges_px(tree, box_id, true, pct_edge_basis);

    const GravityComputedStyleExt* ex = box_ext(tree, box_id);
    const GravityEdgeSizes intr_pad =
        (b.kind == GRAVITY_BOX_TABLE && b.style.border_collapse == GRAVITY_BORDER_COLLAPSE_COLLAPSE)
            ? GravityEdgeSizes{}
            : resolve_box_edges_px(tree, box_id, false, 0.0F);
    const float h_chrome = b.padding.left + b.padding.right + b.border.left + b.border.right;
    const float intr_h_chrome = intr_pad.left + intr_pad.right + b.border.left + b.border.right;
    const float v_chrome = b.padding.top + b.padding.bottom + b.border.top + b.border.bottom;
    const bool width_auto = (b.style.width.unit == GRAVITY_LEN_AUTO || b.style.width.unit == GRAVITY_LEN_NONE);
    const bool is_button_el =
        (tree->document != nullptr && b.dom_node != GRAVITY_NODE_INVALID &&
         gravity_dom_node_local_name(tree->document, b.dom_node) == GRAVITY_ATOM_BUTTON);
    const bool shrink_table =
        (width_auto && !b.is_stretched_grid_item &&
         (b.kind == GRAVITY_BOX_TABLE || is_button_el));
    const float intr_ratio =
        (ex != nullptr && ex->has_aspect_ratio && ex->aspect_ratio > 0.0F)
            ? ex->aspect_ratio
            : ((b.has_intrinsic_ratio && b.intrinsic_hint_w > 0.0F && b.intrinsic_hint_h > 0.0F)
                   ? (b.intrinsic_hint_w / b.intrinsic_hint_h)
                   : 0.0F);
    const bool use_ratio_for_width =
        width_auto && definite_content_height >= 0.0F && (!has_definite_width || b.has_intrinsic_hint) &&
        intr_ratio > 0.0F;
    const bool is_intr_kw =
        (b.style.width.unit == GRAVITY_LEN_MIN_CONTENT ||
         b.style.width.unit == GRAVITY_LEN_MAX_CONTENT ||
         b.style.width.unit == GRAVITY_LEN_FIT_CONTENT);
    const GravityComputedStyleExt* wex = box_ext(tree, box_id);
    const bool has_cs_width =
        (wex != nullptr &&
         (wex->calc_size_mask & static_cast<uint8_t>(1U << GRAVITY_CALCSIZE_SLOT_WIDTH)) != 0U &&
         tree->styles != nullptr && b.dom_node != GRAVITY_NODE_INVALID);
    const bool has_cs_minmax_w =
        (wex != nullptr &&
         (wex->calc_size_mask &
          static_cast<uint8_t>((1U << GRAVITY_CALCSIZE_SLOT_MIN_WIDTH) |
                               (1U << GRAVITY_CALCSIZE_SLOT_MAX_WIDTH))) != 0U);
    const IntrinsicSizes intr =
        (is_intr_kw || shrink_table || has_cs_width || has_cs_minmax_w ||
         (!has_definite_width && width_auto && !use_ratio_for_width && !b.has_intrinsic_hint) ||
         b.style.min_width.unit == GRAVITY_LEN_MIN_CONTENT ||
         b.style.min_width.unit == GRAVITY_LEN_MAX_CONTENT ||
         b.style.min_width.unit == GRAVITY_LEN_FIT_CONTENT ||
         b.style.min_width.unit == GRAVITY_LEN_STRETCH ||
         b.style.max_width.unit == GRAVITY_LEN_MIN_CONTENT ||
         b.style.max_width.unit == GRAVITY_LEN_MAX_CONTENT ||
         b.style.max_width.unit == GRAVITY_LEN_FIT_CONTENT ||
         b.style.max_width.unit == GRAVITY_LEN_STRETCH)
            ? compute_intrinsic_sizes(tree, box_id, tree->options, true, false)
            : IntrinsicSizes{};

    float content_w = 0.0F;
    if (b.style.width.unit == GRAVITY_LEN_MIN_CONTENT) {
        const float target_b = std::max(0.0F, intr.min_content_width - intr_h_chrome);
        content_w = clamp_dimension_box(tree, box_id, true, target_b, b.style.min_width, b.style.max_width,
                                        container_content_width, &intr);
    } else if (b.style.width.unit == GRAVITY_LEN_MAX_CONTENT) {
        const float target_b = std::max(0.0F, intr.max_content_width - intr_h_chrome);
        content_w = clamp_dimension_box(tree, box_id, true, target_b, b.style.min_width, b.style.max_width,
                                        container_content_width, &intr);
    } else if (b.style.width.unit == GRAVITY_LEN_FIT_CONTENT) {
        const float min_b = std::max(0.0F, intr.min_content_width - intr_h_chrome);
        const float max_b = std::max(min_b, intr.max_content_width - intr_h_chrome);
        const bool par_def_fit_w =
            (b.parent != GRAVITY_BOX_INVALID && b.parent < tree->boxes.size() &&
             ((tree->boxes[b.parent].style.width.unit != GRAVITY_LEN_AUTO &&
               tree->boxes[b.parent].style.width.unit != GRAVITY_LEN_NONE &&
               tree->boxes[b.parent].style.width.unit != GRAVITY_LEN_MAX_CONTENT) ||
              tree->boxes[b.parent].style.max_width.unit == GRAVITY_LEN_PX ||
              tree->boxes[b.parent].oof_width_pre_resolved));
        float avail_b =
            (has_definite_width && (container_content_width > 0.0F || par_def_fit_w))
                ? std::max(0.0F, container_content_width - h_chrome - b.margin.left - b.margin.right)
                : max_b;
        GravityCssLength fc_lim{};
        if (tree->styles != nullptr && b.dom_node != GRAVITY_NODE_INVALID &&
            gravity_css_fit_content_limit(tree->styles, b.dom_node,
                                          static_cast<uint8_t>(GRAVITY_CALCSIZE_SLOT_WIDTH), &fc_lim)) {
            float lim_px =
                resolve_box_prop_px(tree, box_id, "width", fc_lim, container_content_width, max_b);
            if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
                lim_px = std::max(0.0F, lim_px - h_chrome);
            }
            avail_b = std::max(0.0F, lim_px);
        }
        const float fit_b = std::max(min_b, std::min(max_b, avail_b));
        content_w = clamp_dimension_box(tree, box_id, true, fit_b, b.style.min_width, b.style.max_width,
                                        container_content_width, &intr);
    } else if (b.style.width.unit == GRAVITY_LEN_STRETCH) {
        float eff_ml = b.margin.left;
        float eff_mr = b.margin.right;
        compute_stretch_effective_margins(tree, box_id, true, eff_ml, eff_mr, eff_ml, eff_mr);
        const float stretch_avail =
            std::max(0.0F, container_content_width - h_chrome - eff_ml - eff_mr);
        content_w = clamp_dimension_box(tree, box_id, true, stretch_avail, b.style.min_width, b.style.max_width,
                                        container_content_width, &intr);
    } else if (!width_auto) {
        /* CSS Writing Modes 4 §7.3.1: percentage inline-size on an orthogonal horizontal-tb box
         * inside an indefinite-width vertical parent resolves against the fallback ICB width (or
         * nearest definite ancestor width), not the unconstrained max-content width. */
        float width_pct_basis = container_content_width;
        const bool self_is_horiz_w = (ex == nullptr || !is_vertical_writing_mode(ex->writing_mode));
        const bool par_is_grid_or_flex_item =
            (b.parent != GRAVITY_BOX_INVALID && b.parent < tree->boxes.size() &&
             (tree->boxes[b.parent].is_stretched_grid_item ||
              (tree->boxes[b.parent].parent != GRAVITY_BOX_INVALID &&
               tree->boxes[b.parent].parent < tree->boxes.size() &&
               (tree->boxes[tree->boxes[b.parent].parent].kind == GRAVITY_BOX_GRID ||
                tree->boxes[tree->boxes[b.parent].parent].kind == GRAVITY_BOX_FLEX))));
        if (par_vert && self_is_horiz_w && !par_is_grid_or_flex_item &&
            b.parent != GRAVITY_BOX_INVALID && b.parent < tree->boxes.size() &&
            (tree->boxes[b.parent].style.width.unit == GRAVITY_LEN_AUTO ||
             tree->boxes[b.parent].style.width.unit == GRAVITY_LEN_NONE) &&
            !tree->boxes[b.parent].oof_width_pre_resolved &&
            tree->options.viewport_width_px > 0.0F) {
            float icb_lim = tree->options.viewport_width_px;
            for (GravityBoxId anc = b.parent; anc != GRAVITY_BOX_INVALID && anc < tree->boxes.size();
                 anc = tree->boxes[anc].parent) {
                const BoxRecord& ab = tree->boxes[anc];
                if (ab.style.width.unit == GRAVITY_LEN_PX) {
                    const float ach = ab.padding.left + ab.padding.right + ab.border.left + ab.border.right;
                    icb_lim = (ab.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                  ? std::max(0.0F, ab.style.width.value - ach)
                                  : std::max(0.0F, ab.style.width.value);
                    break;
                }
            }
            width_pct_basis = icb_lim;
        }
        float specified = resolve_box_prop_px(tree, box_id, "width", b.style.width,
                                              width_pct_basis, width_pct_basis);
        if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
            specified = std::max(0.0F, specified - h_chrome);
        }
        content_w = clamp_dimension_box(tree, box_id, true, specified, b.style.min_width, b.style.max_width,
                                        width_pct_basis, &intr);
    } else if (use_ratio_for_width) {
        const float ref_h = (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                ? (definite_content_height + v_chrome)
                                : definite_content_height;
        float ratio_w = ref_h * intr_ratio;
        if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
            ratio_w = std::max(0.0F, ratio_w - h_chrome);
        }
        content_w = clamp_dimension_box(tree, box_id, true, ratio_w, b.style.min_width, b.style.max_width,
                                        container_content_width, &intr);
    } else if (b.has_intrinsic_hint) {
        float intr_def_w = std::max(0.0F, b.intrinsic_hint_w);
        if (b.has_intrinsic_ratio_only && !has_definite_width && container_content_width > 0.0F &&
            b.style.float_mode == GRAVITY_FLOAT_NONE && b.parent != GRAVITY_BOX_INVALID &&
            b.parent < tree->boxes.size() && tree->boxes[b.parent].kind != GRAVITY_BOX_FLEX &&
            tree->boxes[b.parent].kind != GRAVITY_BOX_GRID) {
            intr_def_w = std::max(0.0F, container_content_width - h_chrome - b.margin.left - b.margin.right);
        }
        content_w = clamp_dimension_box(tree, box_id, true, intr_def_w, b.style.min_width, b.style.max_width,
                                        container_content_width, &intr);
    } else if (!has_definite_width || shrink_table) {
        const float min_b = std::max(0.0F, intr.min_content_width - intr_h_chrome);
        const float max_b = std::max(min_b, intr.max_content_width - intr_h_chrome);
        const bool par_def_shrink_w =
            (b.parent != GRAVITY_BOX_INVALID && b.parent < tree->boxes.size() &&
             ((tree->boxes[b.parent].style.width.unit != GRAVITY_LEN_AUTO &&
               tree->boxes[b.parent].style.width.unit != GRAVITY_LEN_NONE &&
               tree->boxes[b.parent].style.width.unit != GRAVITY_LEN_MAX_CONTENT) ||
              tree->boxes[b.parent].style.max_width.unit == GRAVITY_LEN_PX ||
              tree->boxes[b.parent].oof_width_pre_resolved));
        const bool self_is_horiz = (ex == nullptr || !is_vertical_writing_mode(ex->writing_mode));
        const bool orth_htb_in_vert = (par_vert && self_is_horiz && b.kind != GRAVITY_BOX_TABLE);
        float avail_b = max_b;
        if (container_content_width > 0.0F || (container_content_width >= 0.0F && par_def_shrink_w)) {
            float eff_avail_w = container_content_width;
            if (orth_htb_in_vert && !par_def_shrink_w && tree->options.viewport_width_px > 0.0F) {
                eff_avail_w = std::min(eff_avail_w, tree->options.viewport_width_px);
            }
            avail_b = std::max(0.0F, eff_avail_w - h_chrome - b.margin.left - b.margin.right);
        } else if (orth_htb_in_vert && tree->options.viewport_width_px > 0.0F) {
            /* CSS Writing Modes 4 §7.3.1: orthogonal horizontal-tb auto inline-size inside an
             * indefinite-width vertical container is bounded by the ICB size (or definite ancestor). */
            float icb_lim = tree->options.viewport_width_px;
            for (GravityBoxId anc = b.parent; anc != GRAVITY_BOX_INVALID && anc < tree->boxes.size();
                 anc = tree->boxes[anc].parent) {
                const BoxRecord& ab = tree->boxes[anc];
                if (ab.style.width.unit == GRAVITY_LEN_PX) {
                    const float ach = ab.padding.left + ab.padding.right + ab.border.left + ab.border.right;
                    icb_lim = (ab.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                  ? std::max(0.0F, ab.style.width.value - ach)
                                  : std::max(0.0F, ab.style.width.value);
                    break;
                }
                if (ab.style.max_width.unit == GRAVITY_LEN_PX) {
                    const float ach = ab.padding.left + ab.padding.right + ab.border.left + ab.border.right;
                    const float mxw = (ab.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                          ? std::max(0.0F, ab.style.max_width.value - ach)
                                          : std::max(0.0F, ab.style.max_width.value);
                    icb_lim = std::min(icb_lim, mxw);
                }
            }
            avail_b = std::max(0.0F, icb_lim - h_chrome - b.margin.left - b.margin.right);
        }
        const float shrink_b = std::max(min_b, std::min(max_b, avail_b));
        content_w = clamp_dimension_box(tree, box_id, true, shrink_b, b.style.min_width, b.style.max_width,
                                        container_content_width, &intr);
        if (b.kind == GRAVITY_BOX_TABLE) {
            content_w = std::max(min_b, content_w);
        }
    } else {
        const float auto_avail =
            std::max(0.0F, container_content_width - h_chrome - b.margin.left - b.margin.right);
        content_w = clamp_dimension_box(tree, box_id, true, auto_avail, b.style.min_width, b.style.max_width,
                                        container_content_width, &intr);
    }

    if (has_cs_width && !b.oof_width_pre_resolved) {
        const bool is_bb_w = (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX);
        float cs_basis_w = is_bb_w ? (content_w + h_chrome) : content_w;
        GravityCssLength raw_cs_bw{};
        bool raw_cs_any_w = false;
        if (gravity_css_calc_size_basis(tree->styles, b.dom_node, GRAVITY_CALCSIZE_SLOT_WIDTH,
                                        &raw_cs_bw, &raw_cs_any_w) &&
            !raw_cs_any_w &&
            (raw_cs_bw.unit == GRAVITY_LEN_PX || raw_cs_bw.unit == GRAVITY_LEN_PERCENT ||
             raw_cs_bw.unit == GRAVITY_LEN_CALC)) {
            constexpr float kPctEps = 1e-4F;
            const bool pct_unresolvable =
                (!has_definite_width || container_content_width < 0.0F) &&
                (raw_cs_bw.unit == GRAVITY_LEN_PERCENT ||
                 (raw_cs_bw.unit == GRAVITY_LEN_CALC && std::fabs(raw_cs_bw.percent) > kPctEps));
            if (!pct_unresolvable) {
                cs_basis_w = resolve_box_prop_px(tree, box_id, "width", raw_cs_bw,
                                                 container_content_width, cs_basis_w);
            }
        }
        float cs_w = cs_basis_w;
        if (gravity_css_eval_calc_size_slot(tree->styles, b.dom_node, GRAVITY_CALCSIZE_SLOT_WIDTH,
                                            cs_basis_w, container_content_width, &cs_w)) {
            if (is_bb_w) {
                cs_w = std::max(0.0F, cs_w - h_chrome);
            }
            content_w = clamp_dimension_box(tree, box_id, true, cs_w, b.style.min_width,
                                            b.style.max_width, container_content_width, &intr);
        }
    }

    const bool ml_auto = (b.style.margin.left.unit == GRAVITY_LEN_AUTO);
    const bool mr_auto = (b.style.margin.right.unit == GRAVITY_LEN_AUTO);
    const GravityBoxId par = b.parent;
    const GravityComputedStyleExt* par_ex = (par != GRAVITY_BOX_INVALID) ? box_ext(tree, par) : nullptr;
    const bool par_horiz = (par_ex == nullptr || !is_vertical_writing_mode(par_ex->writing_mode));
    const bool par_rtl = (par != GRAVITY_BOX_INVALID && tree->boxes[par].style.direction == GRAVITY_DIRECTION_RTL);
    const bool has_explicit_max_w =
        (b.style.max_width.unit != GRAVITY_LEN_NONE && b.style.max_width.unit != GRAVITY_LEN_AUTO);
    const bool has_explicit_min_w =
        (b.style.min_width.unit != GRAVITY_LEN_AUTO &&
         !(b.style.min_width.unit == GRAVITY_LEN_PX && b.style.min_width.value == 0.0F));
    const bool auto_clamped_by_minmax =
        width_auto && has_definite_width && b.kind != GRAVITY_BOX_TABLE &&
        b.style.float_mode == GRAVITY_FLOAT_NONE && !is_out_of_flow(b) && (ml_auto || mr_auto) &&
        (has_explicit_max_w || has_explicit_min_w) &&
        (content_w + h_chrome + b.margin.left + b.margin.right < container_content_width - kFlowEps);
    /* CSS Box Model 3 / HTML §15.5.3: block-level shrink-wrapped <button> with margin: auto centers cleanly. */
    const bool shrink_button_auto_margin =
        is_button_el && shrink_table && has_definite_width &&
        b.style.float_mode == GRAVITY_FLOAT_NONE && !is_out_of_flow(b) && (ml_auto || mr_auto);
    if ((!width_auto || auto_clamped_by_minmax || shrink_button_auto_margin) &&
        b.kind != GRAVITY_BOX_INLINE_BLOCK) {
        const float free_space =
            container_content_width - (content_w + h_chrome + b.margin.left + b.margin.right);
        if (ml_auto && mr_auto) {
            const float half = std::max(0.0F, free_space * kHalf);
            b.margin.left = half;
            b.margin.right = half;
        } else if (ml_auto) {
            b.margin.left = std::max(0.0F, free_space);
        } else if (mr_auto) {
            b.margin.right = std::max(0.0F, free_space);
        } else if (par_horiz && par_rtl && b.style.float_mode == GRAVITY_FLOAT_NONE && !is_out_of_flow(b) &&
                   par != GRAVITY_BOX_INVALID && tree->boxes[par].kind == GRAVITY_BOX_BLOCK) {
            /* CSS 2.1 §10.3.3: in RTL blocks, over-constrained horizontal margins absorb into margin-left */
            b.margin.left += free_space;
        }
    }
    b.content_box.width = content_w;
}

float collapse_margin_pair(float m1, float m2) noexcept {
    const float pos = std::max({0.0F, m1, m2});
    const float neg = std::min({0.0F, m1, m2});
    return pos + neg;
}

float solve_oof_axis(const GravityLayoutTree* tree,
                     GravityBoxId box,
                     bool is_width,
                     const char* start_prop,
                     const char* end_prop,
                     const char* size_prop,
                     const char* ms_prop,
                     const char* me_prop,
                     float cb_origin,
                     float cb_span,
                     GravityCssLength start_l,
                     GravityCssLength end_l,
                     GravityCssLength size_l,
                     GravityCssLength min_l,
                     GravityCssLength max_l,
                     GravityCssLength margin_s_l,
                     GravityCssLength margin_e_l,
                     bool is_border_box,
                     float padding_sum,
                     float border_sum,
                     float intr_min,
                     float intr_max,
                     float static_pos,
                     const IntrinsicSizes* intr_opt,
                     float& out_margin_start,
                     float& out_margin_end,
                     float& out_content_span) noexcept {
    const bool has_start = (start_l.unit != GRAVITY_LEN_AUTO && start_l.unit != GRAVITY_LEN_NONE);
    const bool has_end = (end_l.unit != GRAVITY_LEN_AUTO && end_l.unit != GRAVITY_LEN_NONE);
    const bool size_auto = (size_l.unit == GRAVITY_LEN_AUTO || size_l.unit == GRAVITY_LEN_NONE);
    const bool ms_auto = (margin_s_l.unit == GRAVITY_LEN_AUTO);
    const bool me_auto = (margin_e_l.unit == GRAVITY_LEN_AUTO);

    out_margin_start = ms_auto ? 0.0F : resolve_box_prop_px(tree, box, ms_prop, margin_s_l, cb_span, 0.0F);
    out_margin_end = me_auto ? 0.0F : resolve_box_prop_px(tree, box, me_prop, margin_e_l, cb_span, 0.0F);
    const float chrome = padding_sum + border_sum;
    const float s_off = has_start ? resolve_box_prop_px(tree, box, start_prop, start_l, cb_span, 0.0F) : 0.0F;
    const float e_off = has_end ? resolve_box_prop_px(tree, box, end_prop, end_l, cb_span, 0.0F) : 0.0F;

    bool has_explicit_oof_align = false;
    GravityCssAlign oof_align = GRAVITY_ALIGN_STRETCH;
    uint8_t oof_align_flags = 0U;
    bool oof_axis_rev = false;
    bool cb_is_inline_axis = is_width;
    bool cb_axis_rev = false;
    if (has_start && has_end && tree != nullptr && box != GRAVITY_BOX_INVALID) {
        const BoxRecord& b = tree->boxes[box];
        const GravityComputedStyleExt* bex = box_ext(tree, box);
        GravityCssWritingMode cb_wm = GRAVITY_WM_HORIZONTAL_TB;
        GravityCssDirection cb_dir = GRAVITY_DIRECTION_LTR;
        for (GravityBoxId anc = b.parent; anc != GRAVITY_BOX_INVALID; anc = tree->boxes[anc].parent) {
            const BoxRecord& ab = tree->boxes[anc];
            const GravityComputedStyleExt* aex = box_ext(tree, anc);
            const bool is_cb_ext =
                (aex != nullptr &&
                 (aex->transform_3d.has_3d || aex->transform_3d.has_pct_translate ||
                  aex->has_scale || aex->has_rotate || aex->will_change_cb || aex->has_filter_effect ||
                  (aex->contain_flags & (GRAVITY_CONTAIN_LAYOUT | GRAVITY_CONTAIN_PAINT)) != 0U));
            if (ab.style.position == GRAVITY_POSITION_STATIC && !ab.style.transform.has_transform &&
                !is_cb_ext && anc != 0U && ab.parent != GRAVITY_BOX_INVALID) {
                continue;
            }
            cb_wm = (aex != nullptr) ? aex->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
            cb_dir = ab.style.direction;
            break;
        }
        const bool cb_vert = is_vertical_writing_mode(cb_wm);
        cb_is_inline_axis = cb_vert ? !is_width : is_width;
        if (is_width) {
            cb_axis_rev = cb_vert ? is_vertical_rl_order(cb_wm) : (cb_dir == GRAVITY_DIRECTION_RTL);
        } else if (cb_vert) {
            const bool rtl = (cb_dir == GRAVITY_DIRECTION_RTL);
            cb_axis_rev = (cb_wm == GRAVITY_WM_SIDEWAYS_LR) ? !rtl : rtl;
        }
        if (!tree->boxes[box].has_intrinsic_hint) {
            const bool use_align_self = is_width ? cb_vert : !cb_vert;
            if (use_align_self) {
                if (b.style.has_align_self) {
                    const uint8_t fl = (bex != nullptr) ? bex->align_self_flags : 0U;
                    if ((fl & GRAVITY_ALIGN_FLAG_NORMAL) == 0U &&
                        b.style.align_self != GRAVITY_ALIGN_STRETCH) {
                        has_explicit_oof_align = true;
                        oof_align = b.style.align_self;
                        oof_align_flags = fl;
                    }
                }
            } else if (bex != nullptr && bex->has_justify_self) {
                const uint8_t fl = bex->justify_self_flags;
                if ((fl & GRAVITY_ALIGN_FLAG_NORMAL) == 0U &&
                    bex->justify_self != GRAVITY_ALIGN_STRETCH &&
                    bex->justify_self != GRAVITY_ALIGN_BASELINE) {
                    has_explicit_oof_align = true;
                    oof_align = bex->justify_self;
                    oof_align_flags = fl;
                }
            }
            if (has_explicit_oof_align) {
                const GravityCssWritingMode use_wm =
                    ((oof_align_flags & GRAVITY_ALIGN_FLAG_SELF_DIR) != 0U && bex != nullptr) ? bex->writing_mode
                                                                                             : cb_wm;
                const GravityCssDirection use_dir =
                    ((oof_align_flags & GRAVITY_ALIGN_FLAG_SELF_DIR) != 0U) ? b.style.direction : cb_dir;
                if ((oof_align_flags & GRAVITY_ALIGN_FLAG_PHYSICAL_LR) == 0U) {
                    if (is_width) {
                        oof_axis_rev = is_vertical_writing_mode(use_wm) ? is_vertical_rl_order(use_wm)
                                                                       : (use_dir == GRAVITY_DIRECTION_RTL);
                    } else if (is_vertical_writing_mode(use_wm)) {
                        const bool rtl = (use_dir == GRAVITY_DIRECTION_RTL);
                        oof_axis_rev = (use_wm == GRAVITY_WM_SIDEWAYS_LR) ? !rtl : rtl;
                    }
                }
            }
        }
    }

    float imcb_origin = cb_origin + s_off;
    float imcb_span = std::max(0.0F, cb_span - s_off - e_off);
    if (has_start && has_end) {
        const float raw_imcb = cb_span - s_off - e_off;
        if (raw_imcb < 0.0F) {
            imcb_span = 0.0F;
            imcb_origin = cb_axis_rev ? (cb_origin + cb_span - e_off) : (cb_origin + s_off);
        }
    }

    const GravityComputedStyleExt* oof_ex =
        (tree != nullptr && box != GRAVITY_BOX_INVALID) ? box_ext(tree, box) : nullptr;
    const uint8_t axis_slot = is_width ? static_cast<uint8_t>(GRAVITY_CALCSIZE_SLOT_WIDTH)
                                       : static_cast<uint8_t>(GRAVITY_CALCSIZE_SLOT_HEIGHT);
    const bool has_cs_axis =
        (oof_ex != nullptr && tree->styles != nullptr && tree->boxes[box].dom_node != GRAVITY_NODE_INVALID &&
         (oof_ex->calc_size_mask & static_cast<uint8_t>(1U << axis_slot)) != 0U);
    if (has_cs_axis || !size_auto) {
        float content_span = 0.0F;
        if (size_l.unit == GRAVITY_LEN_MIN_CONTENT) {
            content_span = std::max(0.0F, intr_min - chrome);
        } else if (size_l.unit == GRAVITY_LEN_MAX_CONTENT) {
            content_span = std::max(0.0F, intr_max - chrome);
        } else if (size_l.unit == GRAVITY_LEN_FIT_CONTENT) {
            const float min_b = std::max(0.0F, intr_min - chrome);
            const float max_b = std::max(min_b, intr_max - chrome);
            float avail_b =
                std::max(0.0F, imcb_span - chrome - out_margin_start - out_margin_end);
            GravityCssLength fc_lim{};
            if (tree != nullptr && tree->styles != nullptr && tree->boxes[box].dom_node != GRAVITY_NODE_INVALID &&
                gravity_css_fit_content_limit(tree->styles, tree->boxes[box].dom_node, axis_slot, &fc_lim)) {
                float lim_px = resolve_box_prop_px(tree, box, size_prop, fc_lim, cb_span, max_b);
                if (is_border_box) lim_px = std::max(0.0F, lim_px - chrome);
                avail_b = std::max(0.0F, lim_px);
            }
            content_span = std::max(min_b, std::min(max_b, avail_b));
        } else if (size_l.unit == GRAVITY_LEN_STRETCH) {
            content_span =
                std::max(0.0F, imcb_span - chrome - out_margin_start - out_margin_end);
        } else if (has_cs_axis && size_auto) {
            if (has_start && has_end && !has_explicit_oof_align) {
                content_span = std::max(
                    0.0F, imcb_span - chrome - out_margin_start - out_margin_end);
            } else {
                const float avail_b =
                    has_explicit_oof_align
                        ? std::max(0.0F, imcb_span - out_margin_start - out_margin_end)
                        : cb_span;
                const float shrink = std::clamp(intr_max, intr_min, std::max(intr_min, avail_b));
                content_span = std::max(0.0F, shrink - chrome);
            }
        } else {
            float spec = resolve_box_prop_px(tree, box, size_prop, size_l, cb_span, 0.0F);
            if (is_border_box) spec = std::max(0.0F, spec - chrome);
            content_span = spec;
        }
        if (has_cs_axis) {
            const float basis_in = is_border_box ? (content_span + chrome) : content_span;
            float cs_out = basis_in;
            if (gravity_css_eval_calc_size_slot(tree->styles, tree->boxes[box].dom_node, axis_slot,
                                                basis_in, cb_span, &cs_out)) {
                content_span = is_border_box ? std::max(0.0F, cs_out - chrome) : cs_out;
            }
        }
        if (tree != nullptr && box != GRAVITY_BOX_INVALID &&
            tree->boxes[box].kind == GRAVITY_BOX_TABLE) {
            content_span = std::max(content_span, std::max(0.0F, intr_min - chrome));
        }
        out_content_span = content_span;
    } else if (has_start && has_end && !has_explicit_oof_align &&
               !(tree != nullptr && box != GRAVITY_BOX_INVALID &&
                 tree->boxes[box].kind == GRAVITY_BOX_TABLE)) {
        out_content_span = std::max(0.0F, imcb_span - chrome - out_margin_start - out_margin_end);
    } else {
        const bool oof_table_shrink =
            (tree != nullptr && box != GRAVITY_BOX_INVALID &&
             tree->boxes[box].kind == GRAVITY_BOX_TABLE);
        float avail_shrink = (has_explicit_oof_align || (oof_table_shrink && has_start && has_end))
                                 ? std::max(0.0F, imcb_span - out_margin_start - out_margin_end)
                                 : cb_span;
        if (!has_explicit_oof_align && !oof_table_shrink && tree != nullptr &&
            box != GRAVITY_BOX_INVALID &&
            tree->boxes[box].has_oof_cb_override) {
            const bool rtl_static = is_width ? tree->boxes[box].static_pos_from_right
                                             : tree->boxes[box].static_pos_from_bottom;
            const float dist_to_end =
                rtl_static ? (static_pos - cb_origin) : ((cb_origin + cb_span) - static_pos);
            if (dist_to_end > cb_span) avail_shrink = dist_to_end;
        }
        const float shrink = std::clamp(intr_max, intr_min, std::max(intr_min, avail_shrink));
        out_content_span = std::max(0.0F, shrink - chrome);
    }
    out_content_span = clamp_dimension_box(tree, box, is_width, out_content_span, min_l, max_l, cb_span, intr_opt);

    const float border_span = out_content_span + chrome;
    if (has_start && has_end && (!size_auto || ms_auto || me_auto || has_explicit_oof_align)) {
        const float free_m = imcb_span - border_span -
                             (ms_auto ? 0.0F : out_margin_start) -
                             (me_auto ? 0.0F : out_margin_end);
        if (ms_auto && me_auto) {
            if (!cb_is_inline_axis) {
                const float half = free_m * kHalf;
                out_margin_start = half;
                out_margin_end = half;
            } else if (free_m >= 0.0F) {
                const float half = free_m * kHalf;
                out_margin_start = half;
                out_margin_end = half;
            } else if (cb_axis_rev) {
                out_margin_start = free_m;
                out_margin_end = 0.0F;
                return imcb_origin + imcb_span - border_span;
            } else {
                out_margin_start = 0.0F;
                out_margin_end = free_m;
                return imcb_origin;
            }
        } else if (ms_auto) {
            out_margin_start = std::max(0.0F, free_m);
        } else if (me_auto) {
            out_margin_end = std::max(0.0F, free_m);
        } else if (has_explicit_oof_align) {
            GravityCssAlign eff = oof_align;
            if (eff == GRAVITY_ALIGN_SPACE_BETWEEN) eff = GRAVITY_ALIGN_FLEX_START;
            else if (eff == GRAVITY_ALIGN_SPACE_AROUND || eff == GRAVITY_ALIGN_SPACE_EVENLY) eff = GRAVITY_ALIGN_CENTER;
            else if (eff == GRAVITY_ALIGN_BASELINE) {
                eff = ((oof_align_flags & GRAVITY_ALIGN_FLAG_LAST_BASELINE) != 0U) ? GRAVITY_ALIGN_FLEX_END
                                                                                   : GRAVITY_ALIGN_FLEX_START;
            }
            if (oof_axis_rev) {
                if (eff == GRAVITY_ALIGN_FLEX_START) eff = GRAVITY_ALIGN_FLEX_END;
                else if (eff == GRAVITY_ALIGN_FLEX_END) eff = GRAVITY_ALIGN_FLEX_START;
            }
            float shift = 0.0F;
            if (eff == GRAVITY_ALIGN_CENTER) shift = free_m * kHalf;
            else if (eff == GRAVITY_ALIGN_FLEX_END) shift = free_m;
            if ((oof_align_flags & GRAVITY_ALIGN_FLAG_SAFE) != 0U && free_m < 0.0F) {
                shift = oof_axis_rev ? free_m : 0.0F;
            }
            return imcb_origin + out_margin_start + shift;
        } else if (cb_axis_rev) {
            return imcb_origin + imcb_span - border_span - out_margin_end;
        }
        return imcb_origin + out_margin_start;
    }
    if (has_start && has_end && cb_axis_rev) {
        return imcb_origin + imcb_span - border_span - out_margin_end;
    }
    if (has_start) {
        return cb_origin + s_off + out_margin_start;
    }
    if (has_end) {
        return cb_origin + cb_span - e_off - border_span - out_margin_end;
    }
    if (tree != nullptr && box != GRAVITY_BOX_INVALID &&
        (is_width ? tree->boxes[box].static_pos_from_right
                  : tree->boxes[box].static_pos_from_bottom)) {
        return static_pos - border_span - out_margin_end;
    }
    return static_pos + out_margin_start;
}

void find_containing_block(const GravityLayoutTree* tree,
                           GravityBoxId child,
                           const GravityLayoutOptions& opts,
                           GravityRect& out_cb,
                           GravityBoxId* out_cb_box = nullptr) noexcept {
    if (out_cb_box != nullptr) *out_cb_box = GRAVITY_BOX_INVALID;
    const BoxRecord& cb_child = tree->boxes[child];
    if (cb_child.has_oof_cb_override) {
        out_cb = cb_child.oof_cb_rect;
        if (out_cb_box != nullptr) *out_cb_box = cb_child.parent;
        return;
    }
    const bool is_fixed = (cb_child.style.position == GRAVITY_POSITION_FIXED);
    for (GravityBoxId p = cb_child.parent; p != GRAVITY_BOX_INVALID; p = tree->boxes[p].parent) {
        const BoxRecord& pb = tree->boxes[p];
        const GravityComputedStyleExt* pex = box_ext(tree, p);
        const bool is_transform_cb =
            pb.style.transform.has_transform ||
            (pex != nullptr &&
             (pex->transform_3d.has_3d || pex->transform_3d.has_pct_translate ||
              pex->has_scale || pex->has_rotate || pex->will_change_cb || pex->has_filter_effect ||
              (pex->contain_flags & (GRAVITY_CONTAIN_LAYOUT | GRAVITY_CONTAIN_PAINT)) != 0U));
        const bool is_pos_cb = !is_fixed && (pb.style.position != GRAVITY_POSITION_STATIC);
        if (is_transform_cb || is_pos_cb) {
            if (out_cb_box != nullptr) *out_cb_box = p;
            if (pb.kind == GRAVITY_BOX_INLINE && pb.has_inline_frags) {
                const GravityComputedStyleExt* pb_ex = box_ext(tree, p);
                const GravityCssWritingMode pb_wm =
                    (pb_ex != nullptr) ? pb_ex->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
                const bool pb_vert = is_vertical_writing_mode(pb_wm);
                const bool pb_vrl = is_vertical_rl_order(pb_wm);
                GravityCssDirection fc_dir = pb.style.direction;
                for (GravityBoxId fc = pb.parent; fc != GRAVITY_BOX_INVALID && fc < tree->boxes.size();
                     fc = tree->boxes[fc].parent) {
                    const BoxRecord& fb = tree->boxes[fc];
                    if (fb.kind != GRAVITY_BOX_INLINE && fb.kind != GRAVITY_BOX_ANONYMOUS_BLOCK) {
                        fc_dir = fb.style.direction;
                        break;
                    }
                }
                float cb_left = 0.0F;
                float cb_right = 0.0F;
                float cb_top = 0.0F;
                float cb_bottom = 0.0F;
                if (pb_vert) {
                    if (fc_dir == GRAVITY_DIRECTION_RTL) {
                        cb_bottom = pb.inline_first_frag.y + pb.inline_first_frag.height - pb.border.bottom;
                        const bool bidi_ltr_child = (cb_child.style.direction == GRAVITY_DIRECTION_LTR);
                        const float rtl_top = bidi_ltr_child
                                                  ? std::min(pb.inline_first_frag.y, pb.inline_last_frag.y)
                                                  : pb.inline_last_frag.y;
                        cb_top = rtl_top + pb.border.top;
                    } else {
                        cb_top = pb.inline_first_frag.y + pb.border.top;
                        cb_bottom = pb.inline_last_frag.y + pb.inline_last_frag.height - pb.border.bottom;
                    }
                    if (pb_vrl) {
                        cb_right = pb.inline_first_frag.x + pb.inline_first_frag.width - pb.border.right;
                        cb_left = pb.inline_last_frag.x + pb.border.left;
                    } else {
                        cb_left = pb.inline_first_frag.x + pb.border.left;
                        cb_right = pb.inline_last_frag.x + pb.inline_last_frag.width - pb.border.right;
                    }
                } else {
                    cb_top = pb.inline_first_frag.y + pb.border.top;
                    cb_bottom = pb.inline_last_frag.y + pb.inline_last_frag.height - pb.border.bottom;
                    if (fc_dir == GRAVITY_DIRECTION_RTL) {
                        cb_right = pb.inline_first_frag.x + pb.inline_first_frag.width - pb.border.right;
                        cb_left = pb.inline_last_frag.x + pb.border.left;
                    } else {
                        cb_left = pb.inline_first_frag.x + pb.border.left;
                        cb_right = pb.inline_last_frag.x + pb.inline_last_frag.width - pb.border.right;
                    }
                }
                out_cb = GravityRect{cb_left, cb_top, std::max(0.0F, cb_right - cb_left),
                                     std::max(0.0F, cb_bottom - cb_top)};
                return;
            }
            out_cb = GravityRect{
                pb.content_box.x - pb.padding.left,
                pb.content_box.y - pb.padding.top,
                pb.content_box.width + pb.padding.left + pb.padding.right,
                pb.content_box.height + pb.padding.top + pb.padding.bottom};
            return;
        }
    }
    out_cb = GravityRect{0.0F, 0.0F, opts.viewport_width_px, opts.viewport_height_px};
}

} /* namespace */

namespace {

void layout_inline_run_boxes_impl(GravityLayoutTree* tree,
                                  const GravityStyleTree* styles,
                                  const std::vector<GravityBoxId>& inline_boxes,
                                  FloatTracker& floats,
                                  float content_x,
                                  float& cur_y,
                                  float content_width,
                                  GravityCssTextAlign text_align,
                                  GravityCssDirection base_dir,
                                  const GravityLayoutOptions& opts,
                                  size_t depth,
                                  GravityBoxId container_box,
                                  float content_height,
                                  bool has_definite_height,
                                  float* out_block_used_w,
                                  bool vert_budget_is_shrink) {
    if (out_block_used_w != nullptr) *out_block_used_w = 0.0F;
    if (inline_boxes.empty()) return;

    const GravityComputedStyleExt* cont_ext =
        (container_box != GRAVITY_BOX_INVALID) ? box_ext(tree, container_box) : nullptr;
    const GravityCssWhiteSpace cont_ws =
        (container_box != GRAVITY_BOX_INVALID) ? tree->boxes[container_box].style.white_space
                                               : GRAVITY_WHITE_SPACE_NORMAL;
    const GravityCssWhiteSpaceCollapse cont_wsc =
        (cont_ext != nullptr) ? cont_ext->white_space_collapse : GRAVITY_WS_COLLAPSE_INHERIT_SHORTHAND;
    const bool cont_nowrap =
        (cont_ws == GRAVITY_WHITE_SPACE_NOWRAP || cont_ws == GRAVITY_WHITE_SPACE_PRE ||
         (cont_ext != nullptr && cont_ext->text_wrap == GRAVITY_TEXT_WRAP_NOWRAP));
    const GravityCssWritingMode cont_wm =
        (cont_ext != nullptr) ? cont_ext->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
    const bool is_vert_wm = is_vertical_writing_mode(cont_wm);
    const bool vert_rl = is_vertical_rl_order(cont_wm);
    const float vert_inline_budget =
        is_vert_wm
            ? (has_definite_height
                   ? std::max(0.0F, content_height)
                   : (opts.viewport_height_px > 0.0F
                          ? opts.viewport_height_px
                          : static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT)))
            : content_width;
    /* CSS Overflow 3 §5.1: text-overflow also applies to lines inside anonymous block boxes
     * of a block container with non-visible overflow and text-overflow != clip. */
    GravityBoxId ell_owner_box = container_box;
    if (container_box != GRAVITY_BOX_INVALID &&
        tree->boxes[container_box].kind == GRAVITY_BOX_ANONYMOUS_BLOCK &&
        tree->boxes[container_box].parent != GRAVITY_BOX_INVALID &&
        tree->boxes[container_box].parent < tree->boxes.size()) {
        const GravityBoxId par_id = tree->boxes[container_box].parent;
        const GravityComputedStyleExt* pex_to = box_ext(tree, par_id);
        if (pex_to != nullptr && pex_to->text_overflow == GRAVITY_TEXT_OVERFLOW_ELLIPSIS &&
            (pex_to->overflow_x != GRAVITY_OVERFLOW_VISIBLE ||
             tree->boxes[par_id].style.overflow_x != GRAVITY_OVERFLOW_VISIBLE)) {
            ell_owner_box = par_id;
        }
    }
    const GravityComputedStyleExt* ell_owner_ext =
        (ell_owner_box != GRAVITY_BOX_INVALID) ? box_ext(tree, ell_owner_box) : nullptr;
    const bool ellipsis_active =
        (ell_owner_box != GRAVITY_BOX_INVALID && ell_owner_ext != nullptr &&
         ell_owner_ext->text_overflow == GRAVITY_TEXT_OVERFLOW_ELLIPSIS &&
         (ell_owner_ext->overflow_x != GRAVITY_OVERFLOW_VISIBLE ||
          tree->boxes[ell_owner_box].style.overflow_x != GRAVITY_OVERFLOW_VISIBLE));
    const GravityNodeId bidi_owner_dom = [&]() noexcept -> GravityNodeId {
        if (container_box == GRAVITY_BOX_INVALID) return GRAVITY_NODE_INVALID;
        if (tree->boxes[container_box].dom_node != GRAVITY_NODE_INVALID) {
            return tree->boxes[container_box].dom_node;
        }
        const GravityBoxId par_id = tree->boxes[container_box].parent;
        if (tree->boxes[container_box].kind == GRAVITY_BOX_ANONYMOUS_BLOCK &&
            par_id != GRAVITY_BOX_INVALID && par_id < tree->boxes.size()) {
            return tree->boxes[par_id].dom_node;
        }
        return GRAVITY_NODE_INVALID;
    }();
    const bool cont_bidi_plaintext =
        (styles != nullptr && bidi_owner_dom != GRAVITY_NODE_INVALID &&
         gravity_css_unicode_bidi_is_plaintext(styles, bidi_owner_dom));

    /* Clean any synthetic ellipsis / <wbr> space boxes from an earlier layout pass iteratively
     * across both container_box and descendant inline boxes so multi-pass relayout is idempotent. */
    if (container_box != GRAVITY_BOX_INVALID) {
        std::vector<std::pair<GravityBoxId, GravityBoxId>> stale_syn;
        std::vector<GravityBoxId> clean_q{container_box};
        for (size_t qi = 0U; qi < clean_q.size(); ++qi) {
            const GravityBoxId par_c = clean_q[qi];
            for (GravityBoxId ch = tree->boxes[par_c].first_child; ch != GRAVITY_BOX_INVALID;
                 ch = tree->boxes[ch].next_sibling) {
                if (tree->boxes[ch].dom_node == GRAVITY_NODE_INVALID &&
                    (tree->boxes[ch].pseudo_kind == kSyntheticEllipsisPseudoKind ||
                     tree->boxes[ch].pseudo_kind == kSyntheticWbrSpacePseudoKind)) {
                    stale_syn.emplace_back(par_c, ch);
                } else if (tree->boxes[ch].kind == GRAVITY_BOX_INLINE &&
                           tree->boxes[ch].first_child != GRAVITY_BOX_INVALID) {
                    clean_q.push_back(ch);
                }
            }
        }
        for (const auto& [par_c, se] : stale_syn) {
            remove_box_from_parent(tree, par_c, se);
        }
    }

    std::vector<LinePiece> pieces;
    std::vector<GravityBoxId> inline_floats;
    const uint8_t cont_ws_trim =
        (styles != nullptr && container_box != GRAVITY_BOX_INVALID &&
         tree->boxes[container_box].dom_node != GRAVITY_NODE_INVALID)
            ? gravity_css_white_space_trim_mask_for_node(styles, tree->boxes[container_box].dom_node)
            : 0U;
    uint32_t next_wrap_group_id = 0U;
    bool run_discard_ws = ((cont_ws_trim & kWsTrimDiscardInner) != 0U);
    uint32_t run_prev_autospace_cp = 0U;
    bool run_pending_zwsp_break = false;
    for (const GravityBoxId b : inline_boxes) {
        if (tree->boxes[b].dom_node == GRAVITY_NODE_INVALID &&
            (tree->boxes[b].pseudo_kind == kSyntheticEllipsisPseudoKind ||
             tree->boxes[b].pseudo_kind == kSyntheticBlockEllipsisPseudoKind ||
             tree->boxes[b].pseudo_kind == kSyntheticWbrSpacePseudoKind)) {
            continue;
        }
        tokenize_inline_pieces(tree, styles, b, is_vert_wm ? vert_inline_budget : content_width,
                               opts, depth, nullptr, pieces, 0U,
                               has_definite_height ? std::max(0.0F, content_height) : 0.0F,
                               &inline_floats, 0.0F, 0U, &next_wrap_group_id, &run_discard_ws,
                               &run_prev_autospace_cp, &run_pending_zwsp_break);
    }
    if ((cont_ws_trim & kWsTrimDiscardInner) != 0U) {
        while (!pieces.empty() && pieces.back().is_collapsible_ws) {
            pieces.pop_back();
        }
    }
    /* Place floats encountered inside inline containers into the enclosing BFC float context. */
    for (const GravityBoxId fch : inline_floats) {
        const BoxRecord& fcb = tree->boxes[fch];
        FloatTracker float_inner;
        if (is_vert_wm) {
            const float vert_child_pct_h = has_definite_height ? content_height : -1.0F;
            layout_box_node(tree, styles, fch, content_width, vert_child_pct_h,
                            fcb.style.width.unit != GRAVITY_LEN_AUTO, opts, depth + 1U,
                            &float_inner, 0.0F, nullptr);
            BoxRecord& fb = tree->boxes[fch];
            const float fw = fb.border_box.width + fb.margin.left + fb.margin.right;
            const float fh = fb.border_box.height + fb.margin.top + fb.margin.bottom;
            const bool float_bottom =
                (cont_wm == GRAVITY_WM_SIDEWAYS_LR)
                    ? (fb.style.float_mode == GRAVITY_FLOAT_LEFT)
                    : (fb.style.float_mode == GRAVITY_FLOAT_RIGHT);
            float col_anchor = vert_rl ? (content_x + content_width) : content_x;
            const float fy = float_bottom ? (cur_y + vert_inline_budget - fh) : cur_y;
            const float fx = vert_rl ? (col_anchor - fw) : col_anchor;
            shift_box_subtree(tree, fch, (fx + fb.margin.left) - fb.border_box.x,
                              (fy + fb.margin.top) - fb.border_box.y);
            floats.floats.push_back(FloatRect{fx, fy, fw, fh, fb.style.float_mode, fch, col_anchor});
            continue;
        }
        layout_box_node(tree, styles, fch, content_width, content_height,
                        fcb.style.width.unit != GRAVITY_LEN_AUTO, opts, depth + 1U,
                        &float_inner, 0.0F, nullptr);
        BoxRecord& fb = tree->boxes[fch];
        const float fw = fb.border_box.width + fb.margin.left + fb.margin.right;
        const float fh = fb.border_box.height + fb.margin.top + fb.margin.bottom;
        const float pre_clear_fy = cur_y;
        float fy = std::max(
            pre_clear_fy,
            floats.lowest_y_for_clear(fb.style.clear_mode, pre_clear_fy));
        for (const FloatRect& af : floats.floats) {
            fy = std::max(fy, af.y);
        }
        const float float_probe_h = std::max(kMinFloatProbeHeightPx, fh);
        float avail_x = content_x;
        float avail_w = content_width;
        available_float_band_eps(floats, fy, float_probe_h, content_x, content_width, avail_x, avail_w);
        auto has_band_float = [&](float y_pos) noexcept -> bool {
            for (const FloatRect& af : floats.floats) {
                if (af.y < y_pos + float_probe_h - kFlowEps && (af.y + af.height) > y_pos + kFlowEps) {
                    return true;
                }
            }
            return false;
        };
        while (fw > avail_w + kFlowEps && (avail_w < content_width - kFlowEps || has_band_float(fy))) {
            float next_y = std::numeric_limits<float>::infinity();
            for (const FloatRect& af : floats.floats) {
                const float abot = af.y + af.height;
                if (abot > fy + kFlowEps && af.y < fy + float_probe_h - kFlowEps) {
                    next_y = std::min(next_y, abot);
                }
            }
            if (!std::isfinite(next_y) || next_y <= fy + kFlowEps) break;
            fy = next_y;
            available_float_band_eps(floats, fy, float_probe_h, content_x, content_width, avail_x, avail_w);
        }
        const float fx = (fb.style.float_mode == GRAVITY_FLOAT_LEFT)
                             ? avail_x
                             : (avail_x + avail_w - fw);
        shift_box_subtree(tree, fch, (fx + fb.margin.left) - fb.border_box.x,
                          (fy + fb.margin.top) - fb.border_box.y);
        floats.floats.push_back(
            FloatRect{fx, fy, fw, fh, fb.style.float_mode, fch, pre_clear_fy});
    }
    if (pieces.empty()) return;

    struct PlacedPiece {
        LinePiece p;
        float rel_x = 0.0F;
    };
    struct Line {
        float y = 0.0F;
        float x_start = 0.0F;
        float avail_w = 0.0F;
        float used_w = 0.0F;
        float height = 0.0F;
        float max_ascent = 0.0F;
        float max_descent = 0.0F;
        bool hard_break = false;
        bool has_tab = false;
        float hang_end_w = 0.0F;
        GravityCssDirection para_dir = GRAVITY_DIRECTION_LTR;
        std::vector<PlacedPiece> items;
    };

    const float first_line_indent_px =
        (cont_ext != nullptr && cont_ext->text_indent.unit != GRAVITY_LEN_NONE &&
         cont_ext->text_indent.unit != GRAVITY_LEN_AUTO)
            ? resolve_box_prop_px(tree, container_box, "text-indent", cont_ext->text_indent,
                                  is_vert_wm ? vert_inline_budget : content_width, 0.0F)
            : 0.0F;
    const bool indent_hanging = (cont_ext != nullptr && cont_ext->text_indent_hanging);
    const bool indent_each_line = (cont_ext != nullptr && cont_ext->text_indent_each_line);
    const uint8_t hang_punct_flags =
        (cont_ext != nullptr) ? cont_ext->hanging_punctuation_flags : GRAVITY_HANGING_PUNCT_NONE;
    const bool collapse_ws = !ws_preserves_spaces_flow(cont_ws, cont_wsc);
    const bool cont_break_spaces = (cont_wsc == GRAVITY_WS_COLLAPSE_BREAK_SPACES);
    auto has_in_flow_items = [](const std::vector<PlacedPiece>& items) noexcept -> bool {
        for (const PlacedPiece& it : items) {
            if (!it.p.is_oof_marker) return true;
        }
        return false;
    };
    auto last_in_flow_is_space = [](const std::vector<PlacedPiece>& items) noexcept -> bool {
        for (size_t i = items.size(); i > 0U; --i) {
            if (items[i - 1U].p.is_oof_marker) continue;
            return items[i - 1U].p.is_space;
        }
        return false;
    };
    /* CSS Text 3 §4.1.1 Phase I: only collapsible ASCII spaces collapse into an adjacent
     * collapsible space; Unicode Zs other-space-separators (U+3000, U+2000..U+200A, U+1680)
     * are non-collapsible and must NOT swallow a following ASCII space. */
    auto last_in_flow_is_collapsible_space = [](const std::vector<PlacedPiece>& items) noexcept -> bool {
        for (size_t i = items.size(); i > 0U; --i) {
            if (items[i - 1U].p.is_oof_marker) continue;
            return items[i - 1U].p.is_space && !items[i - 1U].p.is_other_space_sep;
        }
        return false;
    };
    auto pop_trailing_in_flow_space = [&](std::vector<PlacedPiece>& items, float& used_w) {
        if (!collapse_ws) return;
        for (size_t i = items.size(); i > 0U; --i) {
            if (items[i - 1U].p.is_oof_marker) continue;
            if (!items[i - 1U].p.is_space || items[i - 1U].p.is_other_space_sep) break;
            used_w = std::max(0.0F, used_w - items[i - 1U].p.width);
            items.erase(items.begin() + static_cast<std::ptrdiff_t>(i - 1U));
        }
    };
    auto compute_tab_advance = [&](const LinePiece& tp, float cur_x_in_line) noexcept -> float {
        const GravityComputedStyleExt* tex = box_ext(tree, tp.box);
        const GravityComputedStyleExt* tab_ex =
            (tex != nullptr && tex->has_tab_size) ? tex : cont_ext;
        const float sp_w = std::max(0.0F, tp.width);
        float stop_px = static_cast<float>(GRAVITY_CSS_TAB_SIZE_DEFAULT) * sp_w;
        if (tab_ex != nullptr && tab_ex->has_tab_size) {
            stop_px = tab_ex->tab_size_is_px ? tab_ex->tab_size_value
                                             : (tab_ex->tab_size_value * sp_w);
        }
        if (stop_px <= kFlowEps) return 0.0F;
        /* CSS Text 3 §4.1.3 Phase II: advance to the next tab stop; if the distance to that stop
         * is less than 0.5ch, advance to the subsequent tab stop. */
        const float next_stop =
            (std::floor((cur_x_in_line / stop_px) + kTabStopEps) + 1.0F) * stop_px;
        float adv = std::max(0.0F, next_stop - cur_x_in_line);
        const float ch_w = measure_box_text_fragment(tree, tp.box, opts, "0");
        const float min_tab_adv = kHalf * ((ch_w > kFlowEps) ? ch_w : sp_w);
        if (adv < min_tab_adv - kFlowEps) {
            adv += stop_px;
        }
        return adv;
    };

    /* CSS Pseudo-Elements 4 §2.1: resolve ::first-line from container_box and any enclosing
     * block-container ancestors for which this inline run formats their first formatted line
     * (skipping preceding OOFs, floats, outside markers, and collapsible whitespace; stopping
     * at BFC boundaries such as inline-block, table-cell, flex, grid, or float). */
    struct FirstLineLayer {
        const GravityComputedStyle* fl_style = nullptr;
        const GravityComputedStyleExt* fl_ext = nullptr;
        GravityComputedStyle base_style{};
        const GravityComputedStyleExt* base_ext = nullptr;
    };
    std::vector<FirstLineLayer> fl_layers;
    if (container_box != GRAVITY_BOX_INVALID && styles != nullptr && !is_vert_wm &&
        tree->boxes[container_box].pseudo_kind != kSyntheticOutsideMarkerPseudoKind) {
        auto is_first_in_flow_child = [&](GravityBoxId par_id, GravityBoxId target_ch) noexcept -> bool {
            for (GravityBoxId s = tree->boxes[par_id].first_child;
                 s != GRAVITY_BOX_INVALID && s != target_ch;
                 s = tree->boxes[s].next_sibling) {
                const BoxRecord& sb = tree->boxes[s];
                if (is_out_of_flow(sb) || sb.style.float_mode != GRAVITY_FLOAT_NONE ||
                    sb.pseudo_kind == kSyntheticOutsideMarkerPseudoKind) {
                    continue;
                }
                if (sb.kind == GRAVITY_BOX_TEXT) {
                    bool ws_only = (sb.style.white_space != GRAVITY_WHITE_SPACE_PRE &&
                                    sb.style.white_space != GRAVITY_WHITE_SPACE_PRE_WRAP);
                    if (ws_only) {
                        for (const char c : sb.text) {
                            if (c != ' ' && c != '\t' && c != '\n' && c != '\r' && c != '\f') {
                                ws_only = false;
                                break;
                            }
                        }
                    }
                    if (ws_only) continue;
                }
                return false;
            }
            return true;
        };
        GravityBoxId cur_fl = container_box;
        GravityBoxId prev_fl = GRAVITY_BOX_INVALID;
        while (cur_fl != GRAVITY_BOX_INVALID && cur_fl < tree->boxes.size()) {
            const BoxRecord& fb = tree->boxes[cur_fl];
            const bool can_have_fl =
                (fb.kind == GRAVITY_BOX_BLOCK || fb.kind == GRAVITY_BOX_ANONYMOUS_BLOCK ||
                 fb.kind == GRAVITY_BOX_INLINE_BLOCK || fb.kind == GRAVITY_BOX_TABLE_CELL);
            if (!can_have_fl) break;
            if (prev_fl != GRAVITY_BOX_INVALID && !is_first_in_flow_child(cur_fl, prev_fl)) break;
            if (fb.dom_node != GRAVITY_NODE_INVALID) {
                const GravityComputedStyle* fls =
                    gravity_css_first_line_style_for_node(styles, fb.dom_node);
                if (fls != nullptr) {
                    fl_layers.push_back(FirstLineLayer{
                        fls,
                        gravity_css_first_line_ext_for_node(styles, fb.dom_node),
                        fb.style,
                        box_ext(tree, cur_fl)});
                }
            }
            if (fb.kind == GRAVITY_BOX_INLINE_BLOCK || fb.kind == GRAVITY_BOX_TABLE_CELL ||
                is_out_of_flow(fb) || fb.style.float_mode != GRAVITY_FLOAT_NONE) {
                break;
            }
            prev_fl = cur_fl;
            cur_fl = fb.parent;
        }
        std::reverse(fl_layers.begin(), fl_layers.end());
    }
    const bool has_first_line = !fl_layers.empty();
    GravityComputedStyle merged_fl_style{};
    std::unique_ptr<GravityComputedStyleExt> merged_fl_ext;
    bool fl_sets_color = false;
    bool fl_sets_bg = false;
    bool fl_sets_weight = false;
    bool fl_sets_fs = false;
    bool fl_sets_lh = false;
    bool fl_sets_opacity = false;
    bool fl_sets_ls = false;
    bool fl_sets_ws = false;
    bool fl_sets_italic = false;
    bool fl_sets_family = false;
    bool fl_sets_decor = false;
    bool fl_sets_shadow = false;
    if (has_first_line) {
        auto color_eq_fl = [](GravityCssColor a, GravityCssColor b) noexcept {
            return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
        };
        merged_fl_style = tree->boxes[container_box].style;
        const GravityComputedStyleExt* base_cont_ex = box_ext(tree, container_box);
        merged_fl_ext = std::make_unique<GravityComputedStyleExt>();
        if (base_cont_ex != nullptr) {
            *merged_fl_ext = *base_cont_ex;
        } else if (const GravityComputedStyleExt* fb_ex = gravity_css_fallback_style_ext(styles);
                   fb_ex != nullptr) {
            *merged_fl_ext = *fb_ex;
        }
        static constexpr float kFlValEps = 1e-3F;
        for (const FirstLineLayer& lay : fl_layers) {
            if (!color_eq_fl(lay.fl_style->color, lay.base_style.color)) {
                merged_fl_style.color = lay.fl_style->color;
                fl_sets_color = true;
            }
            if (!color_eq_fl(lay.fl_style->background_color, lay.base_style.background_color)) {
                merged_fl_style.background_color = lay.fl_style->background_color;
                fl_sets_bg = true;
            }
            if (lay.fl_style->font_weight != lay.base_style.font_weight) {
                merged_fl_style.font_weight = lay.fl_style->font_weight;
                fl_sets_weight = true;
            }
            if (lay.fl_style->font_size_px > 0.0F &&
                std::fabs(lay.fl_style->font_size_px - lay.base_style.font_size_px) > kFlValEps) {
                merged_fl_style.font_size_px = lay.fl_style->font_size_px;
                fl_sets_fs = true;
            }
            if (lay.fl_style->line_height_px > 0.0F &&
                std::fabs(lay.fl_style->line_height_px - lay.base_style.line_height_px) > kFlValEps) {
                merged_fl_style.line_height_px = lay.fl_style->line_height_px;
                fl_sets_lh = true;
            }
            if (std::fabs(lay.fl_style->opacity - lay.base_style.opacity) > kFlValEps) {
                merged_fl_style.opacity = lay.fl_style->opacity;
                fl_sets_opacity = true;
            }
            if (lay.fl_ext != nullptr) {
                const float bls = (lay.base_ext != nullptr) ? lay.base_ext->letter_spacing_px : 0.0F;
                const float bws = (lay.base_ext != nullptr) ? lay.base_ext->word_spacing_px : 0.0F;
                const bool bital = (lay.base_ext != nullptr) && lay.base_ext->font_italic;
                if (std::fabs(lay.fl_ext->letter_spacing_px - bls) > kFlValEps) {
                    merged_fl_ext->letter_spacing_px = lay.fl_ext->letter_spacing_px;
                    fl_sets_ls = true;
                }
                if (std::fabs(lay.fl_ext->word_spacing_px - bws) > kFlValEps) {
                    merged_fl_ext->word_spacing_px = lay.fl_ext->word_spacing_px;
                    fl_sets_ws = true;
                }
                if (lay.fl_ext->font_italic != bital) {
                    merged_fl_ext->font_italic = lay.fl_ext->font_italic;
                    fl_sets_italic = true;
                }
                if (lay.fl_ext->font_family[0] != '\0' &&
                    (lay.base_ext == nullptr ||
                     std::strcmp(lay.fl_ext->font_family, lay.base_ext->font_family) != 0)) {
                    std::memcpy(merged_fl_ext->font_family, lay.fl_ext->font_family,
                                sizeof(merged_fl_ext->font_family));
                    merged_fl_ext->loaded_font_ch_ratio = lay.fl_ext->loaded_font_ch_ratio;
                    fl_sets_family = true;
                }
                if (lay.fl_ext->text_decoration_line != 0U) {
                    merged_fl_ext->text_decoration_line = lay.fl_ext->text_decoration_line;
                    merged_fl_ext->text_decoration_color = lay.fl_ext->text_decoration_color;
                    fl_sets_decor = true;
                }
                if (lay.fl_ext->text_shadow.has_shadow) {
                    merged_fl_ext->text_shadow = lay.fl_ext->text_shadow;
                    fl_sets_shadow = true;
                }
            }
        }
    }
    const bool fl_changes_metrics =
        has_first_line &&
        (fl_sets_fs || fl_sets_lh || fl_sets_weight || fl_sets_ls || fl_sets_ws || fl_sets_italic ||
         fl_sets_family);
    auto measure_fl_piece_width = [&](const LinePiece& lp) noexcept -> float {
        const BoxRecord& pb = tree->boxes[lp.box];
        const GravityComputedStyleExt* pex = box_ext(tree, lp.box);
        const float fs = fl_sets_fs ? merged_fl_style.font_size_px : pb.style.font_size_px;
        const uint16_t fw = fl_sets_weight ? merged_fl_style.font_weight : pb.style.font_weight;
        const float ls = fl_sets_ls ? merged_fl_ext->letter_spacing_px
                                    : (pex != nullptr ? pex->letter_spacing_px : 0.0F);
        const float ws = fl_sets_ws ? merged_fl_ext->word_spacing_px
                                    : (pex != nullptr ? pex->word_spacing_px : 0.0F);
        const GravityComputedStyleExt* eff_ex = fl_sets_family ? merged_fl_ext.get() : pex;
        const bool non_ahem = font_is_explicit_non_ahem(eff_ex);
        const float wf_ch = (eff_ex != nullptr) ? eff_ex->loaded_font_ch_ratio : 0.0F;
        if (opts.shaping_port.shape_run_family != nullptr && wf_ch < kAhemSquareChThreshold) {
            float w = 0.0F;
            const bool rtl_f = (pb.style.direction == GRAVITY_DIRECTION_RTL) ||
                               contains_rtl_utf8(lp.fragment);
            const char* fam = (eff_ex != nullptr && eff_ex->font_family[0] != '\0') ? eff_ex->font_family : nullptr;
            const size_t fam_len = (fam != nullptr) ? std::strlen(fam) : 0U;
            const bool ital = fl_sets_italic ? merged_fl_ext->font_italic
                                             : (eff_ex != nullptr && eff_ex->font_italic);
            opts.shaping_port.shape_run_family(
                lp.fragment.data(), lp.fragment.size(), fs, fw,
                rtl_f ? GRAVITY_DIRECTION_RTL : pb.style.direction, fam, fam_len, ital,
                &w, opts.shaping_port.user_ctx);
            if (ls != 0.0F) {
                size_t cps = 0U;
                size_t ci = 0U;
                while (ci < lp.fragment.size()) {
                    uint32_t dcp = 0U;
                    ci += utf8_decode_one(lp.fragment, ci, dcp);
                    if (!is_zero_width_format_flow_cp(dcp) && !is_grapheme_extend_flow_cp(dcp)) ++cps;
                }
                if (cps > 1U) w += ls * static_cast<float>(cps - 1U);
            }
            if (ws != 0.0F) {
                for (const char c : lp.fragment) {
                    if (c == ' ') w += ws;
                }
            }
            return std::max(0.0F, w);
        }
        return measure_text(opts, lp.fragment, fs, fw, ls, ws, non_ahem, wf_ch, eff_ex).width_px;
    };

    const float cont_line_probe_h =
        (container_box != GRAVITY_BOX_INVALID && container_box < tree->boxes.size() &&
         tree->boxes[container_box].style.line_height_px > kMinFloatProbeHeightPx)
            ? tree->boxes[container_box].style.line_height_px
            : kMinFloatProbeHeightPx;

    auto pack_lines_with_budget = [&](float budget_span, bool use_floats, float start_cross_y,
                                      std::vector<Line>& out_lines, float& out_end_cross_y) {
        out_lines.clear();
        float line_cross = start_cross_y;
        auto init_line = [&](Line& ln, bool after_hard_break) {
            ln = Line{};
            ln.y = line_cross;
            if (use_floats && !is_vert_wm) {
                available_float_band_eps(floats, ln.y, cont_line_probe_h, content_x, budget_span,
                                         ln.x_start, ln.avail_w);
            } else {
                ln.x_start = is_vert_wm ? cur_y : content_x;
                ln.avail_w = budget_span;
            }
            if (first_line_indent_px != 0.0F) {
                const bool is_first_or_each = out_lines.empty() || (indent_each_line && after_hard_break);
                const bool apply_indent = indent_hanging ? !is_first_or_each : is_first_or_each;
                if (apply_indent) {
                    if (base_dir != GRAVITY_DIRECTION_RTL) ln.x_start += first_line_indent_px;
                    ln.avail_w = std::max(0.0F, ln.avail_w - first_line_indent_px);
                }
            }
        };

        Line cur_line;
        GravityCssDirection cur_para_dir = base_dir;
        bool first_line_hung_start = false;
        auto compute_plaintext_para_dir = [&](size_t from_idx, size_t end_idx) noexcept -> GravityCssDirection {
            if (!cont_bidi_plaintext) return base_dir;
            for (size_t k = from_idx; k < end_idx; ++k) {
                const LinePiece& kp = pieces[k];
                if (kp.is_oof_marker || kp.is_atomic || kp.is_space) continue;
                if (kp.fragment == "\n") break;
                size_t ci = 0U;
                while (ci < kp.fragment.size()) {
                    uint32_t cp = 0U;
                    const size_t step = utf8_decode_one(kp.fragment, ci, cp);
                    ci += step;
                    if (is_strong_rtl_cp(cp)) return GRAVITY_DIRECTION_RTL;
                    if (is_strong_ltr_cp(cp)) return GRAVITY_DIRECTION_LTR;
                }
            }
            return GRAVITY_DIRECTION_LTR;
        };
        init_line(cur_line, false);

        auto commit_line = [&](bool hard_break) {
            pop_trailing_in_flow_space(cur_line.items, cur_line.used_w);
            if (cur_line.items.empty()) return;
            /* CSS Text 3 §5.4: soft hyphen U+00AD renders a visible hyphen at soft line breaks. */
            if (!hard_break) {
                for (size_t k = cur_line.items.size(); k > 0U; --k) {
                    PlacedPiece& tail = cur_line.items[k - 1U];
                    if (tail.p.is_oof_marker) continue;
                    if (tail.p.ends_soft_hyphen && !tail.p.is_atomic) {
                        tail.p.fragment.push_back('-');
                        tail.p.width += tail.p.hyphen_w;
                        cur_line.used_w += tail.p.hyphen_w;
                    }
                    break;
                }
            }
            /* CSS Text 3 §4.1.3 Phase II: trailing preserved ASCII spaces in pre-wrap hang
             * unconditionally before soft wraps and conditionally before forced breaks/end-of-block;
             * Unicode Zs other space separators hang unconditionally unless nowrap/break-spaces. */
            if (!cont_break_spaces) {
                float trail_ascii_hang = 0.0F;
                float trail_other_hang = 0.0F;
                bool seen_other_sep = false;
                for (size_t k = cur_line.items.size(); k > 0U; --k) {
                    const PlacedPiece& tail = cur_line.items[k - 1U];
                    if (tail.p.is_oof_marker) continue;
                    if (!tail.p.is_space || tail.p.break_spaces || tail.p.no_soft_wrap) break;
                    if (collapse_ws && !tail.p.is_other_space_sep && !seen_other_sep) break;
                    if (tail.p.is_other_space_sep) {
                        seen_other_sep = true;
                        trail_other_hang += tail.p.width;
                    } else if (collapse_ws) {
                        /* CSS Text 3 §4.1.2 Phase II: spaces interspersed within a trailing
                         * Zs other-space-separator run hang unconditionally with the run. */
                        trail_other_hang += tail.p.width;
                    } else {
                        trail_ascii_hang += tail.p.width;
                    }
                }
                if (trail_other_hang > 0.0F) {
                    cur_line.hang_end_w += trail_other_hang;
                }
                if (trail_ascii_hang > 0.0F) {
                    if (!hard_break) {
                        cur_line.hang_end_w += trail_ascii_hang;
                    } else {
                        const float overflow_amt = std::max(0.0F, (cur_line.used_w - trail_other_hang) - cur_line.avail_w);
                        cur_line.hang_end_w += std::min(trail_ascii_hang, overflow_amt);
                    }
                }
            }
            /* CSS Text 3 §9.2: hanging-punctuation first / force-end / allow-end / last. */
            if (hang_punct_flags != GRAVITY_HANGING_PUNCT_NONE && !cur_line.items.empty()) {
                if ((hang_punct_flags & GRAVITY_HANGING_PUNCT_FIRST) != 0U &&
                    out_lines.empty() && !first_line_hung_start) {
                    for (const PlacedPiece& first_p : cur_line.items) {
                        if (first_p.p.is_oof_marker || (first_p.p.is_space && !first_p.p.is_other_space_sep)) {
                            continue;
                        }
                        const float start_inset =
                            (base_dir == GRAVITY_DIRECTION_RTL) ? first_p.p.inline_right_inset
                                                                : first_p.p.inline_left_inset;
                        if (start_inset <= kFlowEps && !first_p.p.is_atomic && !first_p.p.fragment.empty()) {
                            uint32_t fcp = 0U;
                            const size_t fstep = utf8_decode_one(first_p.p.fragment, 0U, fcp);
                            const bool is_first_hang =
                                is_hanging_open_punct_cp(fcp) ||
                                fcp == static_cast<uint32_t>(GRAVITY_UNICODE_IDEOGRAPHIC_SPACE);
                            if (is_first_hang) {
                                const float pw = measure_box_text_fragment(
                                    tree, first_p.p.box, opts,
                                    std::string_view(first_p.p.fragment.data(), fstep));
                                if (base_dir != GRAVITY_DIRECTION_RTL) cur_line.x_start -= pw;
                                cur_line.avail_w += pw;
                                first_line_hung_start = true;
                            }
                        }
                        break;
                    }
                }
                if ((hang_punct_flags & (GRAVITY_HANGING_PUNCT_ALLOW_END |
                                         GRAVITY_HANGING_PUNCT_FORCE_END |
                                         GRAVITY_HANGING_PUNCT_LAST)) != 0U) {
                    for (size_t k = cur_line.items.size(); k > 0U; --k) {
                        const PlacedPiece& last_p = cur_line.items[k - 1U];
                        if (last_p.p.is_oof_marker || last_p.p.is_space) continue;
                        const float end_inset =
                            (base_dir == GRAVITY_DIRECTION_RTL) ? last_p.p.inline_left_inset
                                                                : last_p.p.inline_right_inset;
                        if (end_inset <= kFlowEps && !last_p.p.is_atomic && !last_p.p.fragment.empty()) {
                            size_t lp_start = last_p.p.fragment.size() - 1U;
                            while (lp_start > 0U && is_flow_utf8_cont(last_p.p.fragment[lp_start])) {
                                --lp_start;
                            }
                            uint32_t lcp = 0U;
                            const size_t lstep = utf8_decode_one(last_p.p.fragment, lp_start, lcp);
                            const bool is_stop = is_hanging_stop_or_comma_cp(lcp);
                            const bool is_close = is_hanging_close_punct_cp(lcp);
                            const bool force_hang =
                                (is_stop && (hang_punct_flags & GRAVITY_HANGING_PUNCT_FORCE_END) != 0U) ||
                                (is_close && hard_break && (hang_punct_flags & GRAVITY_HANGING_PUNCT_LAST) != 0U);
                            const bool allow_hang =
                                is_stop && (hang_punct_flags & GRAVITY_HANGING_PUNCT_ALLOW_END) != 0U &&
                                cur_line.used_w > cur_line.avail_w + kFlowEps;
                            if (force_hang || allow_hang) {
                                const float pw = measure_box_text_fragment(
                                    tree, last_p.p.box, opts,
                                    std::string_view(last_p.p.fragment.data() + lp_start, lstep));
                                cur_line.hang_end_w += pw;
                            }
                        }
                        break;
                    }
                }
            }
            cur_line.hard_break = hard_break;
            float strut_ascent = 0.0F;
            float strut_descent = 0.0F;
            bool has_baseline_bounds = false;
            if (has_in_flow_items(cur_line.items) && container_box != GRAVITY_BOX_INVALID) {
                const BoxRecord& cbox = tree->boxes[container_box];
                const bool use_fl_strut =
                    (out_lines.empty() && !is_vert_wm && has_first_line && (fl_sets_fs || fl_sets_lh));
                const float strut_fs = use_fl_strut ? merged_fl_style.font_size_px : cbox.style.font_size_px;
                const float strut_lh = use_fl_strut ? merged_fl_style.line_height_px : cbox.style.line_height_px;
                if (strut_fs > 0.0F && strut_lh > 0.0F) {
                    const GravityComputedStyleExt* cb_ex = box_ext(tree, container_box);
                    const bool vert_central =
                        is_vert_wm && cb_ex != nullptr &&
                        cb_ex->text_orientation != GRAVITY_TEXT_ORIENT_SIDEWAYS &&
                        cb_ex->writing_mode != GRAVITY_WM_SIDEWAYS_LR &&
                        cb_ex->writing_mode != GRAVITY_WM_SIDEWAYS_RL;
                    if (use_fl_strut) {
                        strut_ascent = text_piece_ascent_from_fs(strut_fs, strut_lh);
                    } else {
                        strut_ascent = vert_central ? (strut_lh * kHalf)
                                                    : text_piece_ascent(cbox, strut_lh);
                    }
                    strut_descent = strut_lh - strut_ascent;
                    has_baseline_bounds = true;
                }
            }
            cur_line.max_ascent = strut_ascent;
            cur_line.max_descent = strut_descent;
            float non_base_h = 0.0F;
            bool seen_logical_in_flow = false;
            bool has_only_ib_block = false;
            for (PlacedPiece& it : cur_line.items) {
                if (it.p.is_oof_marker) {
                    it.p.has_preceding_logical_in_flow = seen_logical_in_flow;
                    continue;
                }
                if (it.p.is_ib_block && !seen_logical_in_flow) {
                    has_only_ib_block = true;
                    non_base_h = std::max(non_base_h, it.p.height);
                    seen_logical_in_flow = true;
                    continue;
                }
                has_only_ib_block = false;
                seen_logical_in_flow = true;
                const GravityComputedStyleExt* aex = it.p.is_atomic ? box_ext(tree, it.p.box) : nullptr;
                const uint8_t valign =
                    it.p.is_atomic ? (aex != nullptr ? aex->vertical_align : kVaBaseline) : it.p.vertical_align;
                const float item_cross =
                    (is_vert_wm && it.p.is_atomic)
                        ? (tree->boxes[it.p.box].border_box.width +
                           tree->boxes[it.p.box].margin.left +
                           tree->boxes[it.p.box].margin.right)
                        : it.p.height;
                const float parent_fs =
                    (container_box != GRAVITY_BOX_INVALID && container_box < tree->boxes.size())
                        ? tree->boxes[container_box].style.font_size_px
                        : 0.0F;
                auto update_baseline_bounds = [&](float asc, float desc) noexcept {
                    if (!has_baseline_bounds) {
                        cur_line.max_ascent = asc;
                        cur_line.max_descent = desc;
                        has_baseline_bounds = true;
                    } else {
                        cur_line.max_ascent = std::max(cur_line.max_ascent, asc);
                        cur_line.max_descent = std::max(cur_line.max_descent, desc);
                    }
                };
                if (valign == kVaBaseline) {
                    update_baseline_bounds(it.p.ascent, item_cross - it.p.ascent);
                } else if (!is_vert_wm &&
                           (valign == kVaLength || valign == kVaSub || valign == kVaSuper)) {
                    /* CSS 2.1 §10.8.1: baseline-relative vertical-align shifts both ascent and descent. */
                    const float va_shift = compute_valign_baseline_shift_px(
                        tree->boxes[it.p.box], aex, valign, it.p.vertical_align_px, parent_fs);
                    update_baseline_bounds(it.p.ascent + va_shift, (item_cross - it.p.ascent) - va_shift);
                } else if (!is_vert_wm && valign == kVaMiddle && parent_fs > 0.0F) {
                    /* CSS 2.1 §10.8.1: vertical-align: middle centers box on baseline + x-height / 2. */
                    const float x_h = compute_parent_x_height_px(tree, container_box, opts);
                    const float half_x = x_h * kHalf;
                    const float half_h = item_cross * kHalf;
                    update_baseline_bounds(half_h + half_x, half_h - half_x);
                } else {
                    non_base_h = std::max(non_base_h, it.p.height);
                }
            }
            if (has_only_ib_block) {
                if (!is_vert_wm && use_floats && !floats.floats.empty()) {
                    for (PlacedPiece& it : cur_line.items) {
                        if (!it.p.is_ib_block) continue;
                        const GravityBoxId ib_bid = it.p.box;
                        const bool ib_bfc = establishes_bfc(tree, tree->boxes[ib_bid]);
                        if (!ib_bfc) {
                            cur_line.x_start = content_x;
                            cur_line.avail_w = budget_span;
                        } else {
                            float ib_ax = content_x;
                            float ib_aw = budget_span;
                            const float ib_probe_y = cur_line.y + tree->boxes[ib_bid].margin.top;
                            const float ib_probe_h =
                                std::max(kMinFloatProbeHeightPx, tree->boxes[ib_bid].border_box.height);
                            available_float_band_eps(floats, ib_probe_y, ib_probe_h, content_x,
                                                     budget_span, ib_ax, ib_aw);
                            cur_line.x_start = ib_ax;
                            cur_line.avail_w = ib_aw;
                            const GravityCssLengthUnit ib_wu = tree->boxes[ib_bid].style.width.unit;
                            if ((ib_wu == GRAVITY_LEN_AUTO || ib_wu == GRAVITY_LEN_NONE) &&
                                ib_aw < budget_span - kFlowEps) {
                                FloatTracker ib_floats;
                                tree->boxes[ib_bid].content_box = GravityRect{0.0F, 0.0F, 0.0F, 0.0F};
                                layout_box_node(tree, styles, ib_bid, ib_aw, 0.0F, true, opts, depth + 1U,
                                                &ib_floats, 0.0F, nullptr);
                                const BoxRecord& ib_after = tree->boxes[ib_bid];
                                it.p.width = ib_after.border_box.width + ib_after.margin.left + ib_after.margin.right;
                                it.p.height = ib_after.border_box.height + ib_after.margin.top + ib_after.margin.bottom;
                                it.p.ascent = it.p.height;
                                non_base_h = it.p.height;
                                cur_line.used_w = it.p.width;
                            }
                        }
                        break;
                    }
                }
                cur_line.max_ascent = non_base_h;
                cur_line.max_descent = 0.0F;
                cur_line.height = non_base_h;
            } else {
                const float base_h =
                    has_baseline_bounds ? std::max(0.0F, cur_line.max_ascent + cur_line.max_descent) : 0.0F;
                cur_line.height = std::max(non_base_h, base_h);
            }
            cur_line.para_dir = cur_para_dir;
            uax9_resolve_and_reorder_line(cur_line.items, cur_para_dir);
            out_lines.push_back(cur_line);
            line_cross = cur_line.y + cur_line.height;
            init_line(cur_line, hard_break);
        };

        auto push_piece_with_emergency_wrap = [&](LinePiece piece, float attached_trail_sp_w,
                                                  float min_clear_extra_w = 0.0F,
                                                  bool is_before_forced_end = false) {
            float adv = piece.is_tab
                            ? compute_tab_advance(piece, cur_line.used_w)
                            : ((is_vert_wm && piece.is_atomic)
                                   ? (tree->boxes[piece.box].border_box.height +
                                      tree->boxes[piece.box].margin.top +
                                      tree->boxes[piece.box].margin.bottom)
                                   : piece.width);
            float cross_th = (is_vert_wm && piece.is_atomic)
                                 ? (tree->boxes[piece.box].border_box.width +
                                    tree->boxes[piece.box].margin.left +
                                    tree->boxes[piece.box].margin.right)
                                 : piece.height;
            const float orig_adv = adv;
            const float orig_cross_th = cross_th;
            const float orig_ascent = piece.ascent;
            const float orig_ls = piece.letter_spacing;
            const float orig_left_inset = piece.inline_left_inset;
            GravityBoxId fl_mod_par_il = GRAVITY_BOX_INVALID;
            float orig_par_border_left = 0.0F;
            GravityCssLength orig_par_bw_left{};
            bool fl_remeasured = false;
            if (out_lines.empty() && fl_changes_metrics && !is_vert_wm && !piece.is_oof_marker &&
                !piece.is_atomic && !piece.is_tab && piece.fragment != "\n" &&
                piece.box != GRAVITY_BOX_INVALID && tree->boxes[piece.box].kind == GRAVITY_BOX_TEXT) {
                /* CSS Values 4 §6.1 / Pseudo-Elements 4 §2.1: re-resolve em border-left on
                 * inline children starting on ::first-line against ::first-line font-size. */
                if (fl_sets_fs && piece.inline_left_inset > 0.0F) {
                    const GravityBoxId par_il = tree->boxes[piece.box].parent;
                    if (par_il != GRAVITY_BOX_INVALID && tree->boxes[par_il].kind == GRAVITY_BOX_INLINE &&
                        tree->boxes[par_il].dom_node != GRAVITY_NODE_INVALID) {
                        float blw_em = 0.0F;
                        if (gravity_css_inline_border_left_em(styles, tree->boxes[par_il].dom_node,
                                                              &blw_em)) {
                            const float new_blw = blw_em * merged_fl_style.font_size_px;
                            const float old_blw = tree->boxes[par_il].border.left;
                            if (std::fabs(new_blw - old_blw) > kFlowEps) {
                                fl_mod_par_il = par_il;
                                orig_par_border_left = old_blw;
                                orig_par_bw_left = tree->boxes[par_il].style.border_width.left;
                                const float delta_b = new_blw - old_blw;
                                tree->boxes[par_il].border.left = new_blw;
                                tree->boxes[par_il].style.border_width.left =
                                    GravityCssLength{GRAVITY_LEN_PX, new_blw, 0.0F};
                                piece.inline_left_inset = std::max(0.0F, piece.inline_left_inset + delta_b);
                            }
                        }
                    }
                }
                const float fl_w = measure_fl_piece_width(piece);
                adv = fl_w + piece.inline_left_inset + piece.inline_right_inset;
                if (fl_sets_lh) {
                    cross_th = merged_fl_style.line_height_px;
                } else if (fl_sets_fs && tree->boxes[piece.box].style.font_size_px > 0.0F) {
                    const float ratio = merged_fl_style.font_size_px / tree->boxes[piece.box].style.font_size_px;
                    cross_th = piece.height * ratio;
                }
                const float fl_asc_fs =
                    fl_sets_fs ? merged_fl_style.font_size_px : tree->boxes[piece.box].style.font_size_px;
                piece.ascent = text_piece_ascent_from_fs(fl_asc_fs, cross_th);
                if (fl_sets_ls) piece.letter_spacing = merged_fl_ext->letter_spacing_px;
                fl_remeasured = true;
            }
            if (piece.is_oof_marker) {
                cur_line.items.push_back(PlacedPiece{std::move(piece), cur_line.used_w});
                return;
            }
            if (piece.fragment == "\n") {
                const GravityCssClear br_clr =
                    (piece.box != GRAVITY_BOX_INVALID && piece.box < tree->boxes.size())
                        ? tree->boxes[piece.box].style.clear_mode
                        : GRAVITY_CLEAR_NONE;
                if (cur_line.items.empty()) {
                    cur_line.height = std::max(cur_line.height, cross_th);
                    cur_line.hard_break = true;
                    out_lines.push_back(cur_line);
                    line_cross = cur_line.y + cur_line.height;
                    if (!is_vert_wm && use_floats && br_clr != GRAVITY_CLEAR_NONE) {
                        line_cross =
                            std::max(line_cross, floats.lowest_y_for_clear(br_clr, line_cross));
                    }
                    init_line(cur_line, true);
                } else {
                    cur_line.height = std::max(cur_line.height, cross_th);
                    commit_line(true);
                    if (!is_vert_wm && use_floats && br_clr != GRAVITY_CLEAR_NONE) {
                        line_cross =
                            std::max(line_cross, floats.lowest_y_for_clear(br_clr, line_cross));
                        init_line(cur_line, true);
                    }
                }
                return;
            }
            if (collapse_ws && piece.is_space && !piece.is_other_space_sep &&
                (!has_in_flow_items(cur_line.items) ||
                 last_in_flow_is_collapsible_space(cur_line.items))) {
                return;
            }
            /* CSS Text 3 §3 & §5.5 (white-space: break-spaces): wrap opportunities exist AFTER every
             * preserved space; never break before the first space following a non-space unless
             * emergency breaking (overflow-wrap/word-break) applies with no prior wrap opportunity. */
            const bool prev_is_space = last_in_flow_is_space(cur_line.items);
            const bool space_can_wrap =
                piece.is_space && piece.break_spaces &&
                (prev_is_space || piece.allow_break_inside);
            /* CSS Text 3 §8.2: inter-piece letter-spacing between two adjacent typographic units
             * uses the computed letter-spacing of their nearest common ancestor element, never at
             * line start/end and never around zero-width format controls. */
            float inter_ls = 0.0F;
            if (!is_vert_wm && !piece.is_atomic && !piece.is_tab && !piece.fragment.empty() &&
                piece.box != GRAVITY_BOX_INVALID && piece.box < tree->boxes.size() &&
                tree->boxes[piece.box].style.font_size_px > kFlowEps &&
                text_has_visible_ls_flow_cp(piece.fragment)) {
                auto compute_nca_ls = [&](GravityBoxId b1, GravityBoxId b2) noexcept -> float {
                    if (b1 == b2) {
                        const GravityComputedStyleExt* b1ex =
                            (b1 != GRAVITY_BOX_INVALID && b1 < tree->boxes.size()) ? box_ext(tree, b1) : nullptr;
                        return (b1ex != nullptr) ? b1ex->letter_spacing_px : 0.0F;
                    }
                    static constexpr size_t kMaxLsAncestorChain = 64U;
                    GravityBoxId chain[kMaxLsAncestorChain];
                    size_t chain_len = 0U;
                    for (GravityBoxId a = b1;
                         a != GRAVITY_BOX_INVALID && a < tree->boxes.size() &&
                         chain_len < kMaxLsAncestorChain;
                         a = tree->boxes[a].parent) {
                        chain[chain_len++] = a;
                        if (a == container_box) break;
                    }
                    GravityBoxId nca = container_box;
                    for (GravityBoxId a = b2;
                         a != GRAVITY_BOX_INVALID && a < tree->boxes.size();
                         a = tree->boxes[a].parent) {
                        bool found = false;
                        for (size_t ci = 0U; ci < chain_len; ++ci) {
                            if (chain[ci] == a) {
                                nca = a;
                                found = true;
                                break;
                            }
                        }
                        if (found || a == container_box) break;
                    }
                    const GravityComputedStyleExt* nex =
                        (nca != GRAVITY_BOX_INVALID && nca < tree->boxes.size()) ? box_ext(tree, nca) : nullptr;
                    return (nex != nullptr) ? nex->letter_spacing_px : 0.0F;
                };
                for (size_t pk = cur_line.items.size(); pk > 0U; --pk) {
                    const LinePiece& prev_p = cur_line.items[pk - 1U].p;
                    if (prev_p.is_oof_marker) continue;
                    if (!prev_p.is_atomic && !prev_p.is_tab && !text_has_visible_ls_flow_cp(prev_p.fragment)) {
                        continue;
                    }
                    const bool prev_is_mk =
                        (prev_p.box != GRAVITY_BOX_INVALID &&
                         tree->boxes[prev_p.box].pseudo_kind == kSyntheticInsideMarkerPseudoKind);
                    const bool cur_is_mk =
                        (piece.box != GRAVITY_BOX_INVALID &&
                         tree->boxes[piece.box].pseudo_kind == kSyntheticInsideMarkerPseudoKind);
                    if (!prev_p.is_atomic && !prev_p.is_tab && prev_is_mk == cur_is_mk &&
                        prev_p.box != GRAVITY_BOX_INVALID && prev_p.box < tree->boxes.size() &&
                        tree->boxes[prev_p.box].style.font_size_px > kFlowEps) {
                        const float nca_ls =
                            (prev_p.box == piece.box)
                                ? piece.letter_spacing
                                : compute_nca_ls(prev_p.box, piece.box);
                        if (std::fabs(nca_ls) > kFlowEps) {
                            inter_ls = nca_ls;
                        }
                    }
                    break;
                }
            }
            /* CSS Text 3 §9.2: hanging-punctuation: first expands line 0's available width before
             * packing so line breaks reflect the hung opening punctuation cleanly. */
            if (out_lines.empty() && !first_line_hung_start &&
                (hang_punct_flags & GRAVITY_HANGING_PUNCT_FIRST) != 0U &&
                !has_in_flow_items(cur_line.items) && !piece.is_oof_marker &&
                !(piece.is_space && !piece.is_other_space_sep)) {
                const float start_inset =
                    (base_dir == GRAVITY_DIRECTION_RTL) ? piece.inline_right_inset
                                                        : piece.inline_left_inset;
                if (start_inset <= kFlowEps && !piece.is_atomic && !piece.fragment.empty()) {
                    uint32_t fcp = 0U;
                    const size_t fstep = utf8_decode_one(piece.fragment, 0U, fcp);
                    if (is_hanging_open_punct_cp(fcp) ||
                        fcp == static_cast<uint32_t>(GRAVITY_UNICODE_IDEOGRAPHIC_SPACE)) {
                        const float pw = measure_box_text_fragment(
                            tree, piece.box, opts, std::string_view(piece.fragment.data(), fstep));
                        if (base_dir != GRAVITY_DIRECTION_RTL) cur_line.x_start -= pw;
                        cur_line.avail_w += pw;
                    }
                }
                first_line_hung_start = true;
            }
            const float check_adv =
                inter_ls + adv + attached_trail_sp_w + (piece.ends_soft_hyphen ? piece.hyphen_w : 0.0F);
            bool hang_end_allow = false;
            if (!piece.is_space && !piece.is_atomic && !piece.fragment.empty() &&
                (hang_punct_flags & (GRAVITY_HANGING_PUNCT_ALLOW_END |
                                     GRAVITY_HANGING_PUNCT_FORCE_END |
                                     GRAVITY_HANGING_PUNCT_LAST)) != 0U) {
                const float end_inset =
                    (base_dir == GRAVITY_DIRECTION_RTL) ? piece.inline_left_inset
                                                        : piece.inline_right_inset;
                if (end_inset <= kFlowEps) {
                    size_t lp_start = piece.fragment.size() - 1U;
                    while (lp_start > 0U && is_flow_utf8_cont(piece.fragment[lp_start])) {
                        --lp_start;
                    }
                    uint32_t cp_h = 0U;
                    const size_t st_h = utf8_decode_one(piece.fragment, lp_start, cp_h);
                    const bool is_stop_h = is_hanging_stop_or_comma_cp(cp_h);
                    const bool is_close_h = is_hanging_close_punct_cp(cp_h);
                    const bool elig_stop =
                        is_stop_h &&
                        (hang_punct_flags & (GRAVITY_HANGING_PUNCT_ALLOW_END |
                                             GRAVITY_HANGING_PUNCT_FORCE_END)) != 0U;
                    const bool elig_close =
                        is_close_h && is_before_forced_end &&
                        (hang_punct_flags & GRAVITY_HANGING_PUNCT_LAST) != 0U;
                    if (elig_stop || elig_close) {
                        const float last_ch_w = measure_box_text_fragment(
                            tree, piece.box, opts, std::string_view(piece.fragment.data() + lp_start, st_h));
                        if (cur_line.used_w + check_adv - last_ch_w <= cur_line.avail_w + kFlowEps) {
                            hang_end_allow = true;
                        }
                    }
                }
            }
            /* CSS Text 3 §5.1: soft-wrap opportunity at the boundary between two characters or
             * atomic inlines is governed by the white-space / text-wrap of their nearest common
             * ancestor box. */
            auto boundary_allows_wrap = [&](GravityBoxId b1, GravityBoxId b2,
                                            bool b1_nowrap, bool b2_nowrap) noexcept -> bool {
                if (b1 == b2) return !b2_nowrap;
                if (!b1_nowrap && !b2_nowrap) return true;
                static constexpr size_t kMaxInlineAncestorChain = 32U;
                GravityBoxId chain[kMaxInlineAncestorChain];
                size_t chain_len = 0U;
                for (GravityBoxId a = b1;
                     a != GRAVITY_BOX_INVALID && a < tree->boxes.size() &&
                     chain_len < kMaxInlineAncestorChain;
                     a = tree->boxes[a].parent) {
                    chain[chain_len++] = a;
                    if (a == container_box) break;
                }
                GravityBoxId nca = container_box;
                for (GravityBoxId a = b2;
                     a != GRAVITY_BOX_INVALID && a < tree->boxes.size();
                     a = tree->boxes[a].parent) {
                    bool found = false;
                    for (size_t ci = 0U; ci < chain_len; ++ci) {
                        if (chain[ci] == a) {
                            nca = a;
                            found = true;
                            break;
                        }
                    }
                    if (found || a == container_box) break;
                }
                if (nca == GRAVITY_BOX_INVALID || nca >= tree->boxes.size()) return !cont_nowrap;
                const BoxRecord& nb = tree->boxes[nca];
                const GravityComputedStyleExt* nex = box_ext(tree, nca);
                return nb.style.white_space != GRAVITY_WHITE_SPACE_NOWRAP &&
                       nb.style.white_space != GRAVITY_WHITE_SPACE_PRE &&
                       (nex == nullptr || nex->text_wrap != GRAVITY_TEXT_WRAP_NOWRAP);
            };
            const LinePiece* prev_in_flow = nullptr;
            for (size_t pk = cur_line.items.size(); pk > 0U; --pk) {
                if (!cur_line.items[pk - 1U].p.is_oof_marker) {
                    prev_in_flow = &cur_line.items[pk - 1U].p;
                    break;
                }
            }
            bool can_wrap_before = false;
            if (prev_in_flow != nullptr) {
                if (piece.is_space) {
                    can_wrap_before = (space_can_wrap || piece.forced_soft_wrap_before) &&
                                      piece.break_before_ok &&
                                      boundary_allows_wrap(prev_in_flow->box, piece.box,
                                                           prev_in_flow->no_soft_wrap, piece.no_soft_wrap);
                } else if (prev_in_flow->is_space) {
                    can_wrap_before = prev_in_flow->break_after_ok &&
                                      boundary_allows_wrap(prev_in_flow->box, piece.box,
                                                           prev_in_flow->no_soft_wrap, piece.no_soft_wrap);
                } else {
                    const bool has_break_opp =
                        prev_in_flow->is_atomic || piece.is_atomic ||
                        prev_in_flow->ends_soft_hyphen ||
                        prev_in_flow->break_after_ok || piece.break_before_ok;
                    can_wrap_before = has_break_opp &&
                                      boundary_allows_wrap(prev_in_flow->box, piece.box,
                                                           prev_in_flow->no_soft_wrap, piece.no_soft_wrap);
                }
            }
            /* CSS 2.2 §9.5: if an empty line is narrowed by overlapping floats so the first
               unbreakable in-flow item cannot fit (or avail_w collapsed to zero), advance the
               line below the nearest overlapping float. For soft-hyphenated pieces, account for
               the minimum rendered width (either breaking with hyphen or staying attached). */
            auto clear_floats_for_empty_line = [&]() noexcept {
                const float min_clear_w = adv + min_clear_extra_w;
                const float clear_probe_h = std::max(cont_line_probe_h, cross_th);
                if (!is_vert_wm && use_floats && !floats.floats.empty() &&
                    !has_in_flow_items(cur_line.items) && !piece.is_space && !piece.is_ib_block &&
                    !piece.no_soft_wrap &&
                    cur_line.avail_w < budget_span - kFlowEps &&
                    (cur_line.avail_w <= kFlowEps ||
                     (!piece.allow_break_inside && min_clear_w > cur_line.avail_w + kFlowEps))) {
                    float probe_y = cur_line.y;
                    while (cur_line.avail_w < budget_span - kFlowEps &&
                           (cur_line.avail_w <= kFlowEps ||
                            (!piece.allow_break_inside && min_clear_w > cur_line.avail_w + kFlowEps))) {
                        float next_y = std::numeric_limits<float>::infinity();
                        for (const FloatRect& af : floats.floats) {
                            const float abot = af.y + af.height;
                            if (af.y < probe_y + clear_probe_h - kFlowEps &&
                                abot > probe_y + kFlowEps) {
                                next_y = std::min(next_y, abot);
                            }
                        }
                        if (!std::isfinite(next_y) || next_y <= probe_y + kFlowEps) break;
                        probe_y = next_y;
                        cur_line.y = probe_y;
                        line_cross = probe_y;
                        available_float_band_eps(floats, cur_line.y, clear_probe_h, content_x, budget_span,
                                                 cur_line.x_start, cur_line.avail_w);
                        if (first_line_indent_px != 0.0F) {
                            const bool is_first_l = out_lines.empty();
                            const bool apply_ind = indent_hanging ? !is_first_l : is_first_l;
                            if (apply_ind) {
                                if (base_dir != GRAVITY_DIRECTION_RTL) cur_line.x_start += first_line_indent_px;
                                cur_line.avail_w = std::max(0.0F, cur_line.avail_w - first_line_indent_px);
                            }
                        }
                    }
                }
            };
            clear_floats_for_empty_line();
            if (can_wrap_before && !hang_end_allow &&
                cur_line.used_w + check_adv > cur_line.avail_w + kFlowEps) {
                pop_trailing_in_flow_space(cur_line.items, cur_line.used_w);
                commit_line(false);
                if (fl_remeasured && !out_lines.empty()) {
                    adv = orig_adv;
                    cross_th = orig_cross_th;
                    piece.ascent = orig_ascent;
                    piece.letter_spacing = orig_ls;
                    piece.inline_left_inset = orig_left_inset;
                    if (fl_mod_par_il != GRAVITY_BOX_INVALID && fl_mod_par_il < tree->boxes.size()) {
                        tree->boxes[fl_mod_par_il].border.left = orig_par_border_left;
                        tree->boxes[fl_mod_par_il].style.border_width.left = orig_par_bw_left;
                    }
                    fl_remeasured = false;
                }
                if (piece.is_space && !space_can_wrap &&
                    !(piece.forced_soft_wrap_before && !piece.is_collapsible_ws)) {
                    return;
                }
                inter_ls = 0.0F;
                if (piece.is_tab) adv = compute_tab_advance(piece, cur_line.used_w);
                clear_floats_for_empty_line();
            }
            /* CSS Text 3 §5.5: overflow-wrap: break-word | anywhere splits overflowing unbreakable
             * text pieces at character boundaries when they exceed the line's available space. */
            const bool explicit_zero_avail =
                (cur_line.avail_w <= kFlowEps && container_box != GRAVITY_BOX_INVALID &&
                 tree->boxes[container_box].style.width.unit == GRAVITY_LEN_PX &&
                 tree->boxes[container_box].style.width.value == 0.0F);
            if (!piece.no_soft_wrap && piece.allow_break_inside && !piece.is_atomic && !piece.is_space &&
                !piece.fragment.empty() && (cur_line.avail_w > kFlowEps || explicit_zero_avail) &&
                cur_line.used_w + inter_ls + adv > cur_line.avail_w + kFlowEps) {
                std::string rem = std::move(piece.fragment);
                const bool orig_shy = piece.ends_soft_hyphen;
                const float orig_hw = piece.hyphen_w;
                while (!rem.empty()) {
                    const float room = std::max(0.0F, cur_line.avail_w - cur_line.used_w);
                    size_t cut = 0U;
                    size_t pos = 0U;
                    float best_w = 0.0F;
                    const bool line_nonempty = has_in_flow_items(cur_line.items);
                    while (pos < rem.size()) {
                        uint32_t cp = 0U;
                        const size_t step = utf8_decode_one(rem, pos, cp);
                        const float pre_w = measure_box_text_fragment(
                            tree, piece.box, opts, std::string_view(rem.data(), pos + step));
                        if ((pos > 0U || line_nonempty) && pre_w > room + kFlowEps) break;
                        pos += step;
                        cut = pos;
                        best_w = pre_w;
                        if (pre_w > room + kFlowEps) break;
                    }
                    if (cut == 0U) {
                        if (line_nonempty) {
                            pop_trailing_in_flow_space(cur_line.items, cur_line.used_w);
                            commit_line(false);
                            continue;
                        }
                        break;
                    }
                    LinePiece sub = piece;
                    sub.fragment = rem.substr(0U, cut);
                    sub.width = best_w;
                    sub.height = cross_th;
                    const bool is_last_sub = (cut >= rem.size());
                    sub.ends_soft_hyphen = is_last_sub ? orig_shy : false;
                    sub.hyphen_w = is_last_sub ? orig_hw : 0.0F;
                    cur_line.items.push_back(PlacedPiece{std::move(sub), cur_line.used_w});
                    cur_line.used_w += best_w;
                    cur_line.height = std::max(cur_line.height, cross_th);
                    rem.erase(0U, cut);
                    if (!rem.empty()) {
                        commit_line(false);
                    }
                }
                return;
            }
            LinePiece copy_lp = std::move(piece);
            if (inter_ls != 0.0F) {
                copy_lp.inline_left_inset += inter_ls;
                adv += inter_ls;
            }
            copy_lp.width = adv;
            copy_lp.height = cross_th;
            if (copy_lp.is_tab) cur_line.has_tab = true;
            PlacedPiece pp{std::move(copy_lp), cur_line.used_w};
            cur_line.used_w += adv;
            cur_line.height = std::max(cur_line.height, cross_th);
            cur_line.items.push_back(std::move(pp));
        };

        auto pack_slice = [&](size_t p_begin, size_t p_end, bool emit_final_commit) {
            cur_para_dir = compute_plaintext_para_dir(p_begin, p_end);
            uint32_t active_avoid_grp = 0U;
            for (size_t pi = p_begin; pi < p_end; ++pi) {
                const LinePiece& lp = pieces[pi];
                /* CSS Text 4 §5.5 wrap-inside: avoid — when entering a new avoid group on a
                 * non-empty line, prefer wrapping before the group if the whole group overflows. */
                if (!lp.no_soft_wrap && lp.wrap_avoid_group != 0U && lp.wrap_avoid_group != active_avoid_grp &&
                    has_in_flow_items(cur_line.items)) {
                    float grp_w = 0.0F;
                    for (size_t gj = pi; gj < p_end && pieces[gj].wrap_avoid_group == lp.wrap_avoid_group;
                         ++gj) {
                        const LinePiece& gp = pieces[gj];
                        if (gp.is_oof_marker) continue;
                        if (gp.fragment == "\n") break;
                        grp_w += (is_vert_wm && gp.is_atomic)
                                     ? (tree->boxes[gp.box].border_box.height +
                                        tree->boxes[gp.box].margin.top +
                                        tree->boxes[gp.box].margin.bottom)
                                     : gp.width;
                    }
                    if (cur_line.used_w + grp_w > cur_line.avail_w + kFlowEps) {
                        pop_trailing_in_flow_space(cur_line.items, cur_line.used_w);
                        commit_line(false);
                    }
                }
                active_avoid_grp = lp.wrap_avoid_group;
                float attached_sp_w = 0.0F;
                if (!lp.is_space && !lp.is_oof_marker && lp.fragment != "\n") {
                    /* Look ahead over glued adjacent inline pieces lacking a soft-wrap opportunity
                     * (e.g. text split across <span> boundaries) plus any attached break-spaces tail. */
                    size_t tail_pi = pi;
                    if (!lp.is_atomic) {
                        size_t gj = pi + 1U;
                        while (gj < p_end) {
                            const LinePiece& gp = pieces[gj];
                            if (gp.is_oof_marker) { ++gj; continue; }
                            if (gp.is_space || gp.is_atomic || gp.fragment == "\n") break;
                            if (pieces[tail_pi].ends_soft_hyphen ||
                                pieces[tail_pi].break_after_ok || gp.break_before_ok) {
                                break;
                            }
                            attached_sp_w += gp.width;
                            tail_pi = gj;
                            ++gj;
                        }
                    }
                    if (tail_pi + 1U < p_end && pieces[tail_pi + 1U].is_space &&
                        pieces[tail_pi + 1U].break_spaces && !pieces[tail_pi + 1U].is_tab &&
                        !pieces[tail_pi + 1U].lb_anywhere) {
                        attached_sp_w += pieces[tail_pi + 1U].width;
                    }
                }
                float min_clear_extra_w = 0.0F;
                if (lp.ends_soft_hyphen && pi + 1U < p_end && !pieces[pi + 1U].is_space &&
                    pieces[pi + 1U].fragment != "\n" && !pieces[pi + 1U].is_oof_marker) {
                    min_clear_extra_w = std::min(lp.hyphen_w, pieces[pi + 1U].width);
                }
                bool is_before_forced_end = false;
                if ((hang_punct_flags & GRAVITY_HANGING_PUNCT_LAST) != 0U &&
                    !lp.is_space && !lp.is_atomic && !lp.is_oof_marker && lp.fragment != "\n") {
                    is_before_forced_end = true;
                    for (size_t nj = pi + 1U; nj < p_end; ++nj) {
                        const LinePiece& np = pieces[nj];
                        if (np.is_oof_marker || np.is_space) continue;
                        if (np.fragment == "\n") break;
                        is_before_forced_end = false;
                        break;
                    }
                }
                push_piece_with_emergency_wrap(lp, attached_sp_w, min_clear_extra_w,
                                               is_before_forced_end);
                if (lp.fragment == "\n") {
                    cur_para_dir = compute_plaintext_para_dir(pi + 1U, p_end);
                }
            }
            if (emit_final_commit) {
                commit_line(true);
            }
        };
        pack_slice(0U, pieces.size(), true);
        out_end_cross_y = line_cross;
    };

    const float inline_budget = is_vert_wm ? vert_inline_budget : content_width;
    std::vector<Line> lines;
    float packed_end_cross = is_vert_wm ? 0.0F : cur_y;
    pack_lines_with_budget(inline_budget, !is_vert_wm, is_vert_wm ? 0.0F : cur_y, lines,
                           packed_end_cross);

    /* CSS Text Level 4 §5.2 text-wrap: balance — process each forced-break segment independently
     * via binary search minimizing max line raggedness while preserving the segment's line count.
     * When line-clamp clamps fewer lines than the block produces, clamping precedes balancing. */
    const bool clamped_by_lc =
        (cont_ext != nullptr && cont_ext->line_clamp > 0U &&
         cont_ext->line_clamp != kLineClampAutoSentinel &&
         lines.size() > static_cast<size_t>(cont_ext->line_clamp));
    const bool can_balance =
        (cont_ext != nullptr && cont_ext->text_wrap == GRAVITY_TEXT_WRAP_BALANCE && !cont_nowrap &&
         !clamped_by_lc && (is_vert_wm || floats.floats.empty()) && lines.size() > 1U);
    if (can_balance) {
        constexpr size_t kBalanceSearchIters = 16U;
        struct PieceSeg {
            size_t begin = 0U;
            size_t end = 0U;
            bool ends_hard_break = false;
        };
        std::vector<PieceSeg> segs;
        size_t seg_s = 0U;
        for (size_t pi = 0U; pi < pieces.size(); ++pi) {
            if (pieces[pi].fragment == "\n") {
                segs.push_back(PieceSeg{seg_s, pi, true});
                seg_s = pi + 1U;
            }
        }
        if (seg_s < pieces.size() || segs.empty()) {
            segs.push_back(PieceSeg{seg_s, pieces.size(), false});
        }
        std::vector<Line> balanced_all;
        float bal_cross = is_vert_wm ? 0.0F : cur_y;
        bool any_seg_balanced = false;
        const std::vector<LinePiece> orig_pieces = pieces;
        for (const PieceSeg& seg : segs) {
            pieces.assign(orig_pieces.begin() + static_cast<std::ptrdiff_t>(seg.begin),
                          orig_pieces.begin() + static_cast<std::ptrdiff_t>(seg.end));
            if (seg.ends_hard_break) {
                pieces.push_back(orig_pieces[seg.end]);
            }
            std::vector<Line> seg_lines;
            float seg_end_cross = bal_cross;
            pack_lines_with_budget(inline_budget, false, bal_cross, seg_lines, seg_end_cross);
            const size_t target_lines = seg_lines.size();
            if (target_lines > 1U &&
                target_lines <= static_cast<size_t>(GRAVITY_CSS_TEXT_WRAP_BALANCE_MAX_LINES)) {
                float lo = 0.0F;
                for (const Line& ln : seg_lines) {
                    for (const PlacedPiece& pp : ln.items) {
                        if (!pp.p.is_oof_marker && !pp.p.is_space) lo = std::max(lo, pp.p.width);
                    }
                }
                float hi = inline_budget;
                if (lo > 0.0F && lo < hi) {
                    float best_w = hi;
                    std::vector<Line> probe_lines;
                    float dummy_cross = bal_cross;
                    for (size_t iter = 0U; iter < kBalanceSearchIters; ++iter) {
                        const float mid = lo + (hi - lo) * kHalf;
                        pack_lines_with_budget(mid, false, bal_cross, probe_lines, dummy_cross);
                        if (probe_lines.size() <= target_lines) {
                            best_w = mid;
                            hi = mid;
                        } else {
                            lo = mid;
                        }
                    }
                    if (best_w < inline_budget - kFlowEps) {
                        pack_lines_with_budget(best_w, false, bal_cross, seg_lines, seg_end_cross);
                        for (Line& ln : seg_lines) {
                            ln.avail_w = inline_budget - (ln.x_start - (is_vert_wm ? cur_y : content_x));
                        }
                        any_seg_balanced = true;
                    }
                }
            }
            for (Line& ln : seg_lines) balanced_all.push_back(std::move(ln));
            bal_cross = seg_end_cross;
        }
        pieces = orig_pieces;
        if (any_seg_balanced) {
            lines = std::move(balanced_all);
            packed_end_cross = bal_cross;
        }
    }

    if (is_vert_wm) {
        auto union_rect_v = [](const GravityRect& a, const GravityRect& b) noexcept -> GravityRect {
            const float x0 = std::min(a.x, b.x);
            const float y0 = std::min(a.y, b.y);
            const float x1 = std::max(a.x + a.width, b.x + b.width);
            const float y1 = std::max(a.y + a.height, b.y + b.height);
            return GravityRect{x0, y0, x1 - x0, y1 - y0};
        };
        struct VertLineTextFrag {
            GravityBoxId bid = GRAVITY_BOX_INVALID;
            size_t line_idx = 0U;
            GravityRect rect{};
            std::string text;
        };
        std::vector<VertLineTextFrag> v_frags;
        std::vector<size_t> v_anc_first_line(tree->boxes.size(), SIZE_MAX);
        std::vector<size_t> v_anc_last_line(tree->boxes.size(), 0U);
        std::vector<std::string> v_text_rebuilt(tree->boxes.size());
        std::vector<size_t> v_text_last_line(tree->boxes.size(), SIZE_MAX);
        std::vector<bool> v_text_has_kept(tree->boxes.size(), false);
        std::vector<bool> v_initialized(tree->boxes.size(), false);
        std::vector<GravityBoxId> v_touched_text;

        float total_cols_w = 0.0F;
        float actual_max_il = 0.0F;
        for (const Line& ln : lines) {
            total_cols_w += ln.height;
            actual_max_il = std::max(actual_max_il, (ln.x_start - cur_y) + ln.used_w);
        }
        bool any_vert_soft_wrap = false;
        if (has_definite_height && lines.size() > 1U && vert_inline_budget > kFlowEps) {
            for (size_t li = 0U; li + 1U < lines.size(); ++li) {
                if (!lines[li].hard_break) {
                    any_vert_soft_wrap = true;
                    break;
                }
            }
            if (any_vert_soft_wrap) {
                actual_max_il = std::max(actual_max_il, vert_inline_budget);
            }
        }
        if (out_block_used_w != nullptr) *out_block_used_w = total_cols_w;
        float max_inline_end = cur_y;
        float cur_col_right = content_x + content_width;
        float cur_col_left = content_x;
        const bool cont_shrink_il = (!has_definite_height || vert_budget_is_shrink);
        const bool v_sideways_lr = (cont_wm == GRAVITY_WM_SIDEWAYS_LR);
        const GravityCssTextAlignLast v_tal =
            (cont_ext != nullptr) ? cont_ext->text_align_last : GRAVITY_TEXT_ALIGN_LAST_AUTO;
        for (size_t li = 0U; li < lines.size(); ++li) {
            const Line& ln = lines[li];
            const float col_w = ln.height;
            const float col_x = vert_rl ? (cur_col_right - col_w) : cur_col_left;
            if (vert_rl) cur_col_right -= col_w;
            else cur_col_left += col_w;

            const float eff_line_avail =
                cont_shrink_il ? std::max(ln.used_w, actual_max_il - (ln.x_start - cur_y))
                               : ln.avail_w;
            const float free_il = eff_line_avail - ln.used_w + ln.hang_end_w;
            const bool is_last_v = ln.hard_break || (li + 1U == lines.size());
            GravityCssTextAlign v_align = text_align;
            if (is_last_v) {
                if (v_tal != GRAVITY_TEXT_ALIGN_LAST_AUTO) {
                    const bool v_rtl = (base_dir == GRAVITY_DIRECTION_RTL);
                    if (v_tal == GRAVITY_TEXT_ALIGN_LAST_START) v_align = v_rtl ? GRAVITY_TEXT_ALIGN_RIGHT : GRAVITY_TEXT_ALIGN_LEFT;
                    else if (v_tal == GRAVITY_TEXT_ALIGN_LAST_END) v_align = v_rtl ? GRAVITY_TEXT_ALIGN_LEFT : GRAVITY_TEXT_ALIGN_RIGHT;
                    else if (v_tal == GRAVITY_TEXT_ALIGN_LAST_LEFT) v_align = GRAVITY_TEXT_ALIGN_LEFT;
                    else if (v_tal == GRAVITY_TEXT_ALIGN_LAST_RIGHT) v_align = GRAVITY_TEXT_ALIGN_RIGHT;
                    else if (v_tal == GRAVITY_TEXT_ALIGN_LAST_CENTER) v_align = GRAVITY_TEXT_ALIGN_CENTER;
                    else if (v_tal == GRAVITY_TEXT_ALIGN_LAST_JUSTIFY) v_align = GRAVITY_TEXT_ALIGN_JUSTIFY;
                } else if (v_align == GRAVITY_TEXT_ALIGN_JUSTIFY) {
                    v_align = (base_dir == GRAVITY_DIRECTION_RTL) ? GRAVITY_TEXT_ALIGN_RIGHT : GRAVITY_TEXT_ALIGN_LEFT;
                }
            }
            float offset = 0.0F;
            if (v_align == GRAVITY_TEXT_ALIGN_CENTER) {
                offset = std::max(0.0F, free_il) * kHalf;
            } else if ((v_align == GRAVITY_TEXT_ALIGN_RIGHT && !v_sideways_lr) ||
                       (v_align == GRAVITY_TEXT_ALIGN_LEFT && v_sideways_lr)) {
                offset = free_il;
            }
            float y_cursor = ln.x_start + offset;
            const size_t item_n = ln.items.size();
            for (size_t ii = 0U; ii < item_n; ++ii) {
                /* CSS Writing Modes 4 §3.1: sideways-lr inline progression is bottom-to-top, so
                 * pieces lay out in reverse visual Y order and LTR runs advance bottom-to-top. */
                const PlacedPiece& pp = v_sideways_lr ? ln.items[item_n - 1U - ii] : ln.items[ii];
                if (pp.p.is_oof_marker) {
                    BoxRecord& ob = tree->boxes[pp.p.box];
                    const GravityComputedStyleExt* oex = box_ext(tree, pp.p.box);
                    const bool hyp_inline = (oex != nullptr && oex->was_inline_display);
                    if (hyp_inline) {
                        ob.static_pos_x = vert_rl ? (col_x + col_w) : col_x;
                        ob.static_pos_y = y_cursor;
                        ob.static_pos_from_right = vert_rl;
                        ob.static_pos_from_bottom =
                            (cont_wm == GRAVITY_WM_SIDEWAYS_LR) ? ((pp.p.bidi_level % 2U) == 0U)
                                                                : ((pp.p.bidi_level % 2U) != 0U);
                    } else {
                        const bool cont_rtl = (cont_wm == GRAVITY_WM_SIDEWAYS_LR)
                                                  ? (base_dir != GRAVITY_DIRECTION_RTL)
                                                  : (base_dir == GRAVITY_DIRECTION_RTL);
                        if (pp.p.has_preceding_logical_in_flow) {
                            ob.static_pos_x = vert_rl ? col_x : (col_x + col_w);
                        } else {
                            ob.static_pos_x = vert_rl ? (col_x + col_w) : col_x;
                        }
                        ob.static_pos_y =
                            cont_rtl ? (cur_y + vert_inline_budget) : cur_y;
                        ob.static_pos_from_right = vert_rl;
                        ob.static_pos_from_bottom = cont_rtl;
                    }
                    ob.has_static_pos = true;
                    if (ob.parent != GRAVITY_BOX_INVALID && ob.parent < tree->boxes.size() &&
                        tree->boxes[ob.parent].kind == GRAVITY_BOX_INLINE) {
                        const float line_b_span =
                            (!hyp_inline && pp.p.has_preceding_logical_in_flow &&
                             li + 1U < lines.size())
                                ? lines[li + 1U].height
                                : col_w;
                        ob.oof_align_rect = GravityRect{
                            vert_rl ? (ob.static_pos_x - line_b_span) : ob.static_pos_x,
                            ob.static_pos_y, line_b_span, 0.0F};
                        ob.has_oof_align_rect = true;
                    }
                    continue;
                }
                BoxRecord& b = tree->boxes[pp.p.box];
                GravityRect frag_r{};
                if (pp.p.is_atomic) {
                    const float tot_w = b.border_box.width + b.margin.left + b.margin.right;
                    const GravityComputedStyleExt* aex = box_ext(tree, pp.p.box);
                    const uint8_t valign = aex != nullptr ? aex->vertical_align : 0U;
                    const bool over_is_left = (cont_wm == GRAVITY_WM_SIDEWAYS_LR);
                    float tx_outer = col_x;
                    if (valign == 1U) {
                        tx_outer = over_is_left ? col_x : (col_x + (col_w - tot_w));
                    } else if (valign == 2U) {
                        tx_outer = col_x + (col_w - tot_w) * kHalf;
                    } else if (valign == 3U) {
                        tx_outer = over_is_left ? (col_x + (col_w - tot_w)) : col_x;
                    } else {
                        if (over_is_left) {
                            tx_outer = col_x + (ln.max_ascent - pp.p.ascent);
                        } else {
                            const float item_under = std::max(0.0F, tot_w - pp.p.ascent);
                            const float line_base_from_left =
                                std::max(ln.max_descent, col_w - ln.max_ascent);
                            tx_outer = col_x + (line_base_from_left - item_under);
                        }
                    }
                    const float tx = tx_outer + b.margin.left;
                    const float ty = y_cursor + b.margin.top;
                    shift_box_subtree(tree, pp.p.box, tx - b.border_box.x, ty - b.border_box.y);
                    frag_r = tree->boxes[pp.p.box].border_box;
                    /* CSS Positioned Layout 3 §3.2: re-apply relative offset after line placement. */
                    if (tree->boxes[pp.p.box].style.position == GRAVITY_POSITION_RELATIVE) {
                        float rdx = 0.0F;
                        float rdy = 0.0F;
                        compute_relative_inset_offset(
                            tree, pp.p.box, content_width, has_definite_height ? content_height : 0.0F,
                            base_dir == GRAVITY_DIRECTION_RTL, rdx, rdy);
                        shift_box_subtree(tree, pp.p.box, rdx, rdy);
                    }
                } else {
                    const bool over_is_left = (cont_wm == GRAVITY_WM_SIDEWAYS_LR);
                    const BoxRecord* cbox_v =
                        (container_box != GRAVITY_BOX_INVALID && container_box < tree->boxes.size())
                            ? &tree->boxes[container_box]
                            : nullptr;
                    const float parent_fs = (cbox_v != nullptr) ? cbox_v->style.font_size_px : 0.0F;
                    const GravityComputedStyleExt* cb_vex =
                        (cbox_v != nullptr) ? box_ext(tree, container_box) : nullptr;
                    const bool vert_central =
                        cb_vex != nullptr &&
                        cb_vex->text_orientation != GRAVITY_TEXT_ORIENT_SIDEWAYS &&
                        cb_vex->writing_mode != GRAVITY_WM_SIDEWAYS_LR &&
                        cb_vex->writing_mode != GRAVITY_WM_SIDEWAYS_RL;
                    const float p_content_left = col_x + (col_w - parent_fs) * kHalf;
                    const float p_content_right = p_content_left + parent_fs;
                    const float p_asc = std::round(
                        parent_fs * static_cast<float>(GRAVITY_LAYOUT_ASCENT_NUM) /
                        static_cast<float>(GRAVITY_LAYOUT_ASCENT_DEN));
                    const float p_base_x =
                        vert_central
                            ? (col_x + col_w * kHalf)
                            : (over_is_left ? (p_content_left + p_asc) : (p_content_right - p_asc));
                    float fx = col_x;
                    float fw = col_w;
                    const uint8_t p_va = pp.p.vertical_align;
                    if (p_va == kVaTop) {
                        if (pp.p.height < col_w - kFlowEps) {
                            fx = over_is_left ? col_x : (col_x + (col_w - pp.p.height));
                            fw = pp.p.height;
                        }
                    } else if (p_va == kVaBottom) {
                        if (pp.p.height < col_w - kFlowEps) {
                            fx = over_is_left ? (col_x + (col_w - pp.p.height)) : col_x;
                            fw = pp.p.height;
                        }
                    } else if (p_va == kVaTextTop) {
                        if (parent_fs > 0.0F) {
                            fx = over_is_left ? p_content_left : (p_content_right - pp.p.height);
                            fw = pp.p.height;
                        }
                    } else if (p_va == kVaTextBottom) {
                        if (parent_fs > 0.0F) {
                            fx = over_is_left ? (p_content_right - pp.p.height) : p_content_left;
                            fw = pp.p.height;
                        }
                    } else if (p_va == kVaMiddle) {
                        if (parent_fs > 0.0F) {
                            const float half_x = compute_parent_x_height_px(tree, container_box, opts) * kHalf;
                            const float mid_x = over_is_left ? (p_base_x - half_x) : (p_base_x + half_x);
                            fx = mid_x - pp.p.height * kHalf;
                            fw = pp.p.height;
                        } else if (pp.p.height < col_w - kFlowEps) {
                            fx = col_x + (col_w - pp.p.height) * kHalf;
                            fw = pp.p.height;
                        }
                    } else if (p_va == kVaLength || p_va == kVaSub || p_va == kVaSuper) {
                        const float va_shift = compute_valign_baseline_shift_px(
                            b, nullptr, p_va, pp.p.vertical_align_px, parent_fs);
                        if (std::fabs(va_shift) > kFlowEps) {
                            const float shift_x = over_is_left ? -va_shift : va_shift;
                            fx = col_x + shift_x;
                            fw = col_w;
                        }
                    } else if (p_va == kVaBaseline && pp.p.height < col_w - kFlowEps) {
                        /* CSS Writing Modes 3 §4.2: align vertical baseline-aligned text pieces
                         * to the line box baseline symmetrically with atomic inline-blocks. */
                        if (over_is_left) {
                            fx = col_x + (ln.max_ascent - pp.p.ascent);
                        } else {
                            const float item_under = std::max(0.0F, pp.p.height - pp.p.ascent);
                            const float line_base_from_left =
                                std::max(ln.max_descent, col_w - ln.max_ascent);
                            fx = col_x + (line_base_from_left - item_under);
                        }
                        fw = pp.p.height;
                    }
                    const float fy = y_cursor + pp.p.inline_left_inset;
                    const float fh = std::max(0.0F, pp.p.width - pp.p.inline_left_inset - pp.p.inline_right_inset);
                    frag_r = GravityRect{fx, fy, fw, fh};
                    if (b.kind == GRAVITY_BOX_TEXT) {
                        const std::string piece_txt =
                            (v_sideways_lr && !pp.p.is_rtl && !pp.p.is_tab)
                                ? reverse_utf8_codepoints(pp.p.fragment)
                                : pp.p.fragment;
                        if (lines.size() > 1U || ln.has_tab || v_sideways_lr) {
                            if (!pp.p.is_tab) {
                                if (!v_frags.empty() && v_frags.back().bid == pp.p.box &&
                                    v_frags.back().line_idx == li &&
                                    std::fabs((v_frags.back().rect.y + v_frags.back().rect.height) - frag_r.y) <= kFlowEps) {
                                    v_frags.back().rect = union_rect_v(v_frags.back().rect, frag_r);
                                    v_frags.back().text.append(piece_txt);
                                } else {
                                    v_frags.push_back(VertLineTextFrag{pp.p.box, li, frag_r, piece_txt});
                                }
                            }
                        }
                        if (!v_text_has_kept[pp.p.box]) {
                            v_text_has_kept[pp.p.box] = true;
                            v_touched_text.push_back(pp.p.box);
                        }
                        if (v_text_last_line[pp.p.box] != SIZE_MAX && v_text_last_line[pp.p.box] != li &&
                            !v_text_rebuilt[pp.p.box].empty() && v_text_rebuilt[pp.p.box].back() != ' ' &&
                            !pp.p.is_space) {
                            v_text_rebuilt[pp.p.box].push_back(' ');
                        }
                        v_text_rebuilt[pp.p.box].append(piece_txt);
                        v_text_last_line[pp.p.box] = li;
                    }
                    if (!v_initialized[pp.p.box]) {
                        b.content_box = frag_r;
                        v_initialized[pp.p.box] = true;
                    } else {
                        b.content_box = union_rect_v(b.content_box, frag_r);
                    }
                    update_border_box_from_content(b);
                }
                for (GravityBoxId anc = tree->boxes[pp.p.box].parent;
                     anc != GRAVITY_BOX_INVALID && tree->boxes[anc].kind == GRAVITY_BOX_INLINE;
                     anc = tree->boxes[anc].parent) {
                    BoxRecord& ab = tree->boxes[anc];
                    const GravityRect ab_frag{
                        frag_r.x - ab.padding.left - ab.border.left,
                        frag_r.y,
                        frag_r.width + ab.padding.left + ab.border.left + ab.padding.right +
                            ab.border.right,
                        frag_r.height};
                    if (v_anc_first_line[anc] == SIZE_MAX) {
                        v_anc_first_line[anc] = li;
                        v_anc_last_line[anc] = li;
                        ab.inline_first_frag = ab_frag;
                        ab.inline_last_frag = ab_frag;
                        ab.has_inline_frags = true;
                        ab.inline_line_frags.clear();
                        ab.inline_line_frags.push_back(ab_frag);
                    } else {
                        if (li == v_anc_first_line[anc]) {
                            ab.inline_first_frag = union_rect_v(ab.inline_first_frag, ab_frag);
                        }
                        if (li > v_anc_last_line[anc]) {
                            v_anc_last_line[anc] = li;
                            ab.inline_last_frag = ab_frag;
                            ab.inline_line_frags.push_back(ab_frag);
                        } else if (li == v_anc_last_line[anc]) {
                            ab.inline_last_frag = union_rect_v(ab.inline_last_frag, ab_frag);
                            if (!ab.inline_line_frags.empty()) {
                                ab.inline_line_frags.back() =
                                    union_rect_v(ab.inline_line_frags.back(), ab_frag);
                            }
                        }
                    }
                }
                y_cursor += pp.p.width;
            }
            max_inline_end = std::max(max_inline_end, y_cursor);
        }
        std::unordered_map<GravityBoxId, std::vector<VertLineTextFrag>> v_by_box;
        for (auto& vf : v_frags) {
            v_by_box[vf.bid].push_back(std::move(vf));
        }
        for (const GravityBoxId tbid : v_touched_text) {
            tree->boxes[tbid].text_line_frags.clear();
            auto vit = v_by_box.find(tbid);
            if (vit != v_by_box.end() && (vit->second.size() > 1U || (v_sideways_lr && !vit->second.empty()))) {
                auto& dst = tree->boxes[tbid].text_line_frags;
                dst.reserve(vit->second.size() + 1U);
                for (auto& vf : vit->second) {
                    dst.push_back(BoxRecord::TextLineFragment{vf.rect, std::move(vf.text)});
                }
                if (dst.size() == 1U) {
                    dst.push_back(BoxRecord::TextLineFragment{});
                }
            } else if (tree->boxes[tbid].text.find('\n') == std::string::npos) {
                tree->boxes[tbid].text = std::move(v_text_rebuilt[tbid]);
            }
        }
        std::vector<GravityBoxId> v_inline_nodes;
        for (const GravityBoxId ib : inline_boxes) {
            if (tree->boxes[ib].kind == GRAVITY_BOX_INLINE) {
                std::vector<GravityBoxId> sub{ib};
                for (size_t idx = 0U; idx < sub.size(); ++idx) {
                    for (GravityBoxId ch = tree->boxes[sub[idx]].first_child;
                         ch != GRAVITY_BOX_INVALID;
                         ch = tree->boxes[ch].next_sibling) {
                        if (tree->boxes[ch].kind == GRAVITY_BOX_INLINE &&
                            !is_out_of_flow(tree->boxes[ch])) {
                            sub.push_back(ch);
                        }
                    }
                }
                for (auto rit = sub.rbegin(); rit != sub.rend(); ++rit) v_inline_nodes.push_back(*rit);
            }
        }
        for (const GravityBoxId ib : v_inline_nodes) {
            BoxRecord& b = tree->boxes[ib];
            bool first = true;
            float fallback_x = vert_rl ? (content_x + content_width) : content_x;
            float fallback_y = cur_y;
            for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
                const BoxRecord& cb = tree->boxes[ch];
                if (is_out_of_flow(cb)) {
                    if (cb.has_static_pos) {
                        fallback_x = cb.static_pos_x;
                        fallback_y = cb.static_pos_y;
                    }
                    continue;
                }
                if (cb.kind == GRAVITY_BOX_TEXT && !v_initialized[ch]) continue;
                if (cb.kind == GRAVITY_BOX_INLINE && !v_initialized[ch]) continue;
                const GravityRect& r = cb.border_box;
                if (first) {
                    b.content_box = r;
                    first = false;
                } else {
                    b.content_box = union_rect_v(b.content_box, r);
                }
            }
            if (first) {
                if (ib >= v_initialized.size() || !v_initialized[ib]) {
                    b.content_box = GravityRect{fallback_x, fallback_y, 0.0F, 0.0F};
                }
            } else if (ib < v_initialized.size()) {
                v_initialized[ib] = true;
            }
            update_border_box_from_content(b);
            if (b.style.position == GRAVITY_POSITION_RELATIVE) {
                float rdx = 0.0F;
                float rdy = 0.0F;
                compute_relative_inset_offset(
                    tree, ib, content_width, has_definite_height ? content_height : 0.0F,
                    base_dir == GRAVITY_DIRECTION_RTL, rdx, rdy);
                shift_box_subtree(tree, ib, rdx, rdy);
            }
        }
        /* CSS Writing Modes 3 §7.3.1: when vertical inline content soft-wraps against a finite
         * inline budget, max-content > constraint so shrink-to-fit inline size is at least budget. */
        if (any_vert_soft_wrap) {
            max_inline_end = std::max(max_inline_end, cur_y + vert_inline_budget);
        }
        cur_y = max_inline_end;
        return;
    }

    cur_y = packed_end_cross;

    /* Horizontal placement with justify / text-align-last + CSS Overflow 3/4 text-overflow */
    if (ellipsis_active) {
        std::string ell_utf8;
        size_t custom_to_len = 0U;
        const GravityNodeId cont_dom = tree->boxes[ell_owner_box].dom_node;
        const char* custom_to_str =
            (styles != nullptr && cont_dom != GRAVITY_NODE_INVALID)
                ? gravity_css_text_overflow_string_for_node(styles, cont_dom, &custom_to_len)
                : nullptr;
        if (custom_to_str != nullptr) {
            /* CSS Overflow 4 §5.1 / CSS Text 3 §4.1: normalize U+2028/U+2029/segment breaks in
             * custom text-overflow strings using normal white-space segment break rules. */
            static constexpr uint32_t kUnicodeLineSep = 0x2028U;
            static constexpr uint32_t kUnicodeParaSep = 0x2029U;
            std::string norm_raw;
            norm_raw.reserve(custom_to_len);
            const std::string_view raw_sv(custom_to_str, custom_to_len);
            size_t ni = 0U;
            while (ni < raw_sv.size()) {
                uint32_t cp = 0U;
                const size_t step = utf8_decode_one(raw_sv, ni, cp);
                if (cp == kUnicodeLineSep || cp == kUnicodeParaSep) {
                    norm_raw.push_back('\n');
                } else {
                    norm_raw.append(raw_sv.data() + ni, step);
                }
                ni += step;
            }
            /* Collapse segment breaks (\n/\r) using CSS Text 3 §4.1.2 (CJK strip vs ASCII space). */
            auto is_cjk_seg_cp = [](uint32_t cp) noexcept -> bool {
                static constexpr uint32_t kCjkSymStart = 0x2E80U;
                static constexpr uint32_t kCjkMainEnd = 0x9FFFU;
                static constexpr uint32_t kCjkCompatStart = 0xF900U;
                static constexpr uint32_t kCjkCompatEnd = 0xFAFFU;
                static constexpr uint32_t kFullwidthStart = 0xFF00U;
                static constexpr uint32_t kFullwidthEnd = 0xFF60U;
                static constexpr uint32_t kHalfKataStart = 0xFF65U;
                static constexpr uint32_t kHalfKataEnd = 0xFF9FU;
                return (cp >= kCjkSymStart && cp <= kCjkMainEnd) ||
                       (cp >= kCjkCompatStart && cp <= kCjkCompatEnd) ||
                       (cp >= kFullwidthStart && cp <= kFullwidthEnd) ||
                       (cp >= kHalfKataStart && cp <= kHalfKataEnd);
            };
            ell_utf8.reserve(norm_raw.size());
            size_t ci = 0U;
            uint32_t prev_cp = 0U;
            while (ci < norm_raw.size()) {
                uint32_t cp = 0U;
                const size_t step = utf8_decode_one(norm_raw, ci, cp);
                static constexpr uint32_t kNextLineCp = 0x0085U;
                const bool is_seg_break =
                    (cp == '\r' || cp == '\n' || cp == '\f' || cp == '\v' || cp == kNextLineCp);
                if (is_seg_break) {
                    if (cp == '\r' && ci + step < norm_raw.size() && norm_raw[ci + step] == '\n') {
                        ci += step;
                    }
                    ci += step;
                    uint32_t next_cp = 0U;
                    if (ci < norm_raw.size()) (void)utf8_decode_one(norm_raw, ci, next_cp);
                    if (!(is_cjk_seg_cp(prev_cp) && is_cjk_seg_cp(next_cp))) {
                        if (ell_utf8.empty() || ell_utf8.back() != ' ') ell_utf8.push_back(' ');
                    }
                    continue;
                }
                ell_utf8.append(norm_raw.data() + ci, step);
                prev_cp = cp;
                ci += step;
            }
        } else {
            append_utf8_cp(ell_utf8, static_cast<uint32_t>(GRAVITY_LAYOUT_ELLIPSIS_CODEPOINT));
        }

        for (Line& ln : lines) {
            if (ln.used_w - ln.hang_end_w <= ln.avail_w + kFlowEps || ln.items.empty()) continue;
            const GravityComputedStyle cont_st = tree->boxes[ell_owner_box].style;
            auto cont_ex_copy = std::make_unique<GravityComputedStyleExt>(*ell_owner_ext);
            const bool cont_non_ahem = font_is_explicit_non_ahem(cont_ex_copy.get());
            const float ell_w =
                measure_text(opts, ell_utf8, cont_st.font_size_px, cont_st.font_weight,
                             cont_ex_copy->letter_spacing_px, cont_ex_copy->word_spacing_px,
                             cont_non_ahem, cont_ex_copy->loaded_font_ch_ratio, cont_ex_copy.get())
                    .width_px;
            const float budget = std::max(0.0F, ln.avail_w - ell_w);
            float acc_w = 0.0F;
            size_t cut_idx = ln.items.size();
            bool saw_first_content = false;
            for (size_t k = 0U; k < ln.items.size(); ++k) {
                PlacedPiece& it = ln.items[k];
                if (it.p.is_oof_marker) continue;
                if (acc_w + it.p.width <= budget + kFlowEps) {
                    acc_w += it.p.width;
                    if (it.p.is_atomic || (!it.p.fragment.empty() && !it.p.is_collapsible_ws)) {
                        saw_first_content = true;
                    }
                    continue;
                }
                if (!it.p.is_atomic && !it.p.fragment.empty()) {
                    size_t best_byte = 0U;
                    size_t pos = 0U;
                    float best_pre_w = 0.0F;
                    while (pos < it.p.fragment.size()) {
                        const size_t next_pos = next_grapheme_cluster_end(it.p.fragment, pos);
                        const float pre_w = measure_box_text_fragment(
                            tree, it.p.box, opts, std::string_view(it.p.fragment.data(), next_pos));
                        /* CSS Overflow 3 §5.1 / UAX #29: truncate on extended grapheme cluster
                         * boundaries; the first grapheme cluster on a line is clipped rather than
                         * replaced by the ellipsis. */
                        if (acc_w + pre_w > budget + kFlowEps && (saw_first_content || best_byte > 0U)) {
                            break;
                        }
                        pos = next_pos;
                        best_byte = pos;
                        best_pre_w = pre_w;
                        if (acc_w + pre_w > budget + kFlowEps) break;
                    }
                    it.p.fragment.resize(best_byte);
                    it.p.width = best_pre_w;
                    acc_w += best_pre_w;
                    cut_idx = k + 1U;
                } else if (!saw_first_content) {
                    /* First atomic inline on the line is clipped rather than ellipsed. */
                    acc_w += it.p.width;
                    cut_idx = k + 1U;
                } else {
                    cut_idx = k;
                }
                break;
            }
            if (cut_idx < ln.items.size()) {
                for (size_t ck = cut_idx; ck < ln.items.size(); ++ck) {
                    const GravityBoxId cbid = ln.items[ck].p.box;
                    if (!ln.items[ck].p.is_oof_marker && !ln.items[ck].p.is_atomic &&
                        cbid != GRAVITY_BOX_INVALID && cbid < tree->boxes.size() &&
                        tree->boxes[cbid].kind == GRAVITY_BOX_TEXT) {
                        tree->boxes[cbid].text.clear();
                        tree->boxes[cbid].text_line_frags.clear();
                        tree->boxes[cbid].content_box = GravityRect{};
                        tree->boxes[cbid].border_box = GravityRect{};
                    }
                }
                ln.items.resize(cut_idx);
            }
            /* CSS Overflow 3 §5.1: ellipsis is styled according to the block container's text style,
             * never inheriting container box decorations (background/border/shadow/padding/margin). */
            GravityComputedStyle ell_st = cont_st;
            ell_st.background_color = GravityCssColor{0U, 0U, 0U, 0U};
            ell_st.border_width = GravityCssEdges{};
            ell_st.box_shadow = GravityCssBoxShadow{};
            ell_st.padding = GravityCssEdges{};
            ell_st.margin = GravityCssEdges{};
            ell_st.overflow_x = GRAVITY_OVERFLOW_VISIBLE;
            ell_st.overflow_y = GRAVITY_OVERFLOW_VISIBLE;
            cont_ex_copy->overflow_x = GRAVITY_OVERFLOW_VISIBLE;
            cont_ex_copy->overflow_y = GRAVITY_OVERFLOW_VISIBLE;
            cont_ex_copy->extra_shadow_count = 0U;
            const GravityBoxId ell_box = create_synthetic_box(tree, GRAVITY_BOX_TEXT, ell_st);
            tree->boxes[ell_box].pseudo_kind = kSyntheticEllipsisPseudoKind;
            tree->boxes[ell_box].text = ell_utf8;
            tree->synthetic_exts[ell_box] = *cont_ex_copy;
            insert_box_before(tree, container_box, GRAVITY_BOX_INVALID, ell_box);
            const float ell_asc = text_piece_ascent(tree->boxes[ell_box], cont_st.line_height_px);
            ln.max_ascent = std::max(ln.max_ascent, ell_asc);
            ln.max_descent = std::max(ln.max_descent, std::max(0.0F, cont_st.line_height_px - ell_asc));
            LinePiece ell_p{ell_box, ell_utf8, ell_w, cont_st.line_height_px,
                            cont_st.direction == GRAVITY_DIRECTION_RTL, false, false, false, false,
                            static_cast<uint8_t>(cont_st.direction == GRAVITY_DIRECTION_RTL
                                                     ? GRAVITY_BIDI_LEVEL_RTL
                                                     : GRAVITY_BIDI_LEVEL_LTR),
                            ell_asc};
            ln.items.push_back(PlacedPiece{std::move(ell_p), acc_w});
            acc_w += ell_w;
            ln.used_w = acc_w;
        }
    }

    const GravityCssTextAlignLast tal_mode =
        (cont_ext != nullptr) ? cont_ext->text_align_last : GRAVITY_TEXT_ALIGN_LAST_AUTO;
    const uint8_t cont_text_justify =
        (styles != nullptr && bidi_owner_dom != GRAVITY_NODE_INVALID)
            ? gravity_css_text_justify_for_node(styles, bidi_owner_dom)
            : kTextJustifyAuto;
    bool any_justified_or_tab_line = false;
    std::vector<bool> line_splits_frags(lines.size(), false);
    std::vector<float> line_extra_per_cp(lines.size(), 0.0F);
    for (size_t li = 0U; li < lines.size(); ++li) {
        Line& ln = lines[li];
        const bool line_rtl =
            cont_bidi_plaintext ? (ln.para_dir == GRAVITY_DIRECTION_RTL)
                                : (base_dir == GRAVITY_DIRECTION_RTL);
        const bool is_last_line = ln.hard_break || (li + 1U == lines.size());
        GravityCssTextAlign line_align = text_align;
        if (cont_bidi_plaintext && ln.para_dir != base_dir) {
            if (line_align == GRAVITY_TEXT_ALIGN_LEFT) line_align = GRAVITY_TEXT_ALIGN_RIGHT;
            else if (line_align == GRAVITY_TEXT_ALIGN_RIGHT) line_align = GRAVITY_TEXT_ALIGN_LEFT;
        }
        if (is_last_line) {
            if (tal_mode != GRAVITY_TEXT_ALIGN_LAST_AUTO) {
                switch (tal_mode) {
                    case GRAVITY_TEXT_ALIGN_LAST_START:
                        line_align = line_rtl ? GRAVITY_TEXT_ALIGN_RIGHT : GRAVITY_TEXT_ALIGN_LEFT;
                        break;
                    case GRAVITY_TEXT_ALIGN_LAST_END:
                        line_align = line_rtl ? GRAVITY_TEXT_ALIGN_LEFT : GRAVITY_TEXT_ALIGN_RIGHT;
                        break;
                    case GRAVITY_TEXT_ALIGN_LAST_LEFT: line_align = GRAVITY_TEXT_ALIGN_LEFT; break;
                    case GRAVITY_TEXT_ALIGN_LAST_RIGHT: line_align = GRAVITY_TEXT_ALIGN_RIGHT; break;
                    case GRAVITY_TEXT_ALIGN_LAST_CENTER: line_align = GRAVITY_TEXT_ALIGN_CENTER; break;
                    case GRAVITY_TEXT_ALIGN_LAST_JUSTIFY: line_align = GRAVITY_TEXT_ALIGN_JUSTIFY; break;
                    default: break;
                }
            } else if (line_align == GRAVITY_TEXT_ALIGN_JUSTIFY) {
                /* CSS Text 3 §7.2: text-align-last: auto with text-align: justify aligns as start. */
                line_align = line_rtl ? GRAVITY_TEXT_ALIGN_RIGHT : GRAVITY_TEXT_ALIGN_LEFT;
            }
        }
        const float raw_free_w = ln.avail_w - ln.used_w + ln.hang_end_w;
        const float free_w = std::max(0.0F, raw_free_w);
        const bool do_justify =
            (line_align == GRAVITY_TEXT_ALIGN_JUSTIFY && cont_text_justify != kTextJustifyNone);
        float extra_per_space = 0.0F;
        float extra_per_cp = 0.0F;
        if (do_justify && free_w > kFlowEps) {
            size_t sp_cnt = 0U;
            size_t cp_cnt = 0U;
            bool has_cjk_cp = false;
            for (const PlacedPiece& pp : ln.items) {
                if (pp.p.is_oof_marker) continue;
                if (pp.p.is_space && !pp.p.is_tab) {
                    ++sp_cnt;
                    ++cp_cnt;
                } else if (pp.p.is_atomic) {
                    ++cp_cnt;
                } else if (!pp.p.is_tab) {
                    size_t ci = 0U;
                    while (ci < pp.p.fragment.size()) {
                        uint32_t dcp = 0U;
                        ci += utf8_decode_one(pp.p.fragment, ci, dcp);
                        if (is_zero_width_format_flow_cp(dcp) || is_grapheme_extend_flow_cp(dcp)) continue;
                        if (is_autospace_ideograph_cp(dcp)) has_cjk_cp = true;
                        ++cp_cnt;
                    }
                }
            }
            if (cont_text_justify == kTextJustifyInterChar && cp_cnt > 1U) {
                extra_per_cp = free_w / static_cast<float>(cp_cnt - 1U);
            } else if (sp_cnt > 0U) {
                extra_per_space = free_w / static_cast<float>(sp_cnt);
            } else if (cont_text_justify == kTextJustifyAuto && has_cjk_cp && cp_cnt > 1U) {
                extra_per_cp = free_w / static_cast<float>(cp_cnt - 1U);
            }
        }
        line_extra_per_cp[li] = extra_per_cp;
        bool has_spacing_split = false;
        for (const PlacedPiece& pp : ln.items) {
            if (!pp.p.is_oof_marker && !pp.p.is_atomic &&
                (pp.p.text_transformed ||
                 std::fabs(pp.p.word_spacing) > kFlowEps ||
                 std::fabs(pp.p.letter_spacing) > kFlowEps)) {
                has_spacing_split = true;
                break;
            }
        }
        if (extra_per_space > kFlowEps || extra_per_cp > kFlowEps || ln.has_tab || has_spacing_split) {
            line_splits_frags[li] = true;
            any_justified_or_tab_line = true;
        }

        float offset = 0.0F;
        if (!do_justify || (extra_per_space <= kFlowEps && extra_per_cp <= kFlowEps)) {
            if (line_align == GRAVITY_TEXT_ALIGN_CENTER) {
                offset = raw_free_w * kHalf;
            } else if (line_align == GRAVITY_TEXT_ALIGN_RIGHT) {
                offset = raw_free_w;
            } else if (line_align == GRAVITY_TEXT_ALIGN_JUSTIFY && line_rtl) {
                offset = raw_free_w;
            }
            /* CSS Text 3 §4.1.3: in RTL lines, trailing hanging spaces are visually at the left
             * edge of ln.items, so shift x_cursor left by hang_end_w to hang them past the edge. */
            if (line_rtl && ln.hang_end_w > 0.0F) {
                offset -= ln.hang_end_w;
            }
        }

        float x_cursor = ln.x_start + offset;
        for (size_t item_i = 0U; item_i < ln.items.size(); ++item_i) {
            PlacedPiece& it = ln.items[item_i];
            it.rel_x = x_cursor;
            if (it.p.is_oof_marker) {
                BoxRecord& ob = tree->boxes[it.p.box];
                const GravityComputedStyleExt* oex = box_ext(tree, it.p.box);
                const bool hyp_inline = (oex != nullptr && oex->was_inline_display);
                /* CSS 2.2 §10.6.4 / UAX #9: check whether any in-flow item visually precedes
                   the OOF marker along the line's paragraph direction. */
                bool has_prec_visual = false;
                if (line_rtl) {
                    for (size_t rk = item_i + 1U; rk < ln.items.size(); ++rk) {
                        if (!ln.items[rk].p.is_oof_marker) {
                            has_prec_visual = true;
                            break;
                        }
                    }
                } else {
                    for (size_t lk = 0U; lk < item_i; ++lk) {
                        if (!ln.items[lk].p.is_oof_marker) {
                            has_prec_visual = true;
                            break;
                        }
                    }
                }
                const bool push_next_line = it.p.has_preceding_logical_in_flow && has_prec_visual;
                if (hyp_inline) {
                    ob.static_pos_x = x_cursor;
                    ob.static_pos_y = ln.y;
                    ob.static_pos_from_right = ((it.p.bidi_level % 2U) != 0U);
                } else {
                    ob.static_pos_x = line_rtl ? (content_x + content_width) : content_x;
                    ob.static_pos_y = push_next_line ? (ln.y + ln.height) : ln.y;
                    ob.static_pos_from_right = line_rtl;
                }
                ob.has_static_pos = true;
                if (ob.parent != GRAVITY_BOX_INVALID && ob.parent < tree->boxes.size() &&
                    tree->boxes[ob.parent].kind == GRAVITY_BOX_INLINE) {
                    const float line_b_span =
                        (!hyp_inline && push_next_line && li + 1U < lines.size())
                            ? lines[li + 1U].height
                            : ln.height;
                    ob.oof_align_rect = GravityRect{ob.static_pos_x, ob.static_pos_y, 0.0F, line_b_span};
                    ob.has_oof_align_rect = true;
                }
                continue;
            }
            float piece_cp_extra = 0.0F;
            if (extra_per_cp > kFlowEps) {
                if (it.p.is_space || it.p.is_atomic) {
                    piece_cp_extra = extra_per_cp;
                } else if (!it.p.is_tab) {
                    size_t p_cps = 0U;
                    size_t ci = 0U;
                    while (ci < it.p.fragment.size()) {
                        uint32_t dcp = 0U;
                        ci += utf8_decode_one(it.p.fragment, ci, dcp);
                        if (is_zero_width_format_flow_cp(dcp) || is_grapheme_extend_flow_cp(dcp)) continue;
                        ++p_cps;
                    }
                    piece_cp_extra = static_cast<float>(p_cps) * extra_per_cp;
                }
            }
            x_cursor += it.p.width + ((it.p.is_space && !it.p.is_tab) ? extra_per_space : 0.0F) +
                        piece_cp_extra;
        }
    }

    const GravityComputedStyle* first_line_style = has_first_line ? &merged_fl_style : nullptr;
    const GravityCssColor container_base_color =
        (container_box != GRAVITY_BOX_INVALID) ? tree->boxes[container_box].style.color
                                               : GravityCssColor{0U, 0U, 0U, kOpaqueAlpha};

    const bool track_line_frags =
        (!is_vert_wm && (lines.size() > 1U || any_justified_or_tab_line));
    struct PerLineTextFrag {
        GravityBoxId bid = GRAVITY_BOX_INVALID;
        size_t line_idx = 0U;
        GravityRect rect{};
        std::string text;
    };
    std::vector<PerLineTextFrag> mc_frags;

    /* Commit bounding rects onto inline/text/atomic boxes and per-line inline fragment CBs */
    std::vector<bool> initialized(tree->boxes.size(), false);
    std::vector<std::string> text_rebuilt(tree->boxes.size());
    std::vector<size_t> text_last_line(tree->boxes.size(), SIZE_MAX);
    std::vector<bool> text_has_kept(tree->boxes.size(), false);
    std::vector<bool> text_has_transformed(tree->boxes.size(), false);
    std::vector<GravityBoxId> touched_text_boxes;
    std::vector<std::string> line0_text;
    std::vector<GravityRect> line0_rect;
    std::vector<bool> line0_seen;
    std::vector<bool> later_seen;
    std::vector<GravityBoxId> line0_boxes;
    if (first_line_style != nullptr) {
        const size_t nboxes = tree->boxes.size();
        line0_text.resize(nboxes);
        line0_rect.resize(nboxes);
        line0_seen.assign(nboxes, false);
        later_seen.assign(nboxes, false);
    }
    std::vector<size_t> anc_first_line(tree->boxes.size(), SIZE_MAX);
    std::vector<size_t> anc_last_line(tree->boxes.size(), 0U);
    auto union_rect = [](const GravityRect& a, const GravityRect& b) noexcept -> GravityRect {
        const float x0 = std::min(a.x, b.x);
        const float y0 = std::min(a.y, b.y);
        const float x1 = std::max(a.x + a.width, b.x + b.width);
        const float y1 = std::max(a.y + a.height, b.y + b.height);
        return GravityRect{x0, y0, x1 - x0, y1 - y0};
    };
    for (size_t li = 0U; li < lines.size(); ++li) {
        const Line& ln = lines[li];
        for (const PlacedPiece& pp : ln.items) {
            if (pp.p.is_oof_marker) continue;
            BoxRecord& b = tree->boxes[pp.p.box];
            GravityRect frag_r{};
            if (pp.p.is_atomic) {
                const float target_bx = pp.rel_x + b.margin.left;
                const GravityComputedStyleExt* aex = box_ext(tree, pp.p.box);
                const uint8_t valign = aex != nullptr ? aex->vertical_align : kVaBaseline;
                const float box_h = b.border_box.height + b.margin.top + b.margin.bottom;
                const float parent_fs =
                    (container_box != GRAVITY_BOX_INVALID && container_box < tree->boxes.size())
                        ? tree->boxes[container_box].style.font_size_px
                        : 0.0F;
                float target_by = ln.y + (ln.max_ascent - pp.p.ascent) + b.margin.top;
                if (valign == kVaTop || valign == kVaTextTop) {
                    target_by = ln.y + b.margin.top;
                } else if (valign == kVaMiddle) {
                    if (ln.max_ascent > 0.0F && parent_fs > 0.0F) {
                        const float x_h = compute_parent_x_height_px(tree, container_box, opts);
                        target_by = std::clamp(
                            ln.y + ln.max_ascent - (x_h * kHalf) - (box_h * kHalf) + b.margin.top,
                            ln.y + b.margin.top,
                            ln.y + std::max(0.0F, ln.height - box_h) + b.margin.top);
                    } else {
                        target_by = ln.y + std::max(0.0F, (ln.height - box_h) * kHalf) + b.margin.top;
                    }
                } else if (valign == kVaBottom || valign == kVaTextBottom) {
                    target_by = ln.y + (ln.height - box_h) + b.margin.top;
                } else if (valign == kVaLength || valign == kVaSub || valign == kVaSuper) {
                    const float va_shift = compute_valign_baseline_shift_px(
                        b, aex, valign, pp.p.vertical_align_px, parent_fs);
                    target_by = ln.y + (ln.max_ascent - pp.p.ascent - va_shift) + b.margin.top;
                }
                shift_box_subtree(tree, pp.p.box, target_bx - b.border_box.x, target_by - b.border_box.y);
                frag_r = tree->boxes[pp.p.box].border_box;
                /* CSS Positioned Layout 3 §3.2: re-apply relative inset offset after atomic inline placement. */
                if (tree->boxes[pp.p.box].style.position == GRAVITY_POSITION_RELATIVE) {
                    float rdx = 0.0F;
                    float rdy = 0.0F;
                    compute_relative_inset_offset(
                        tree, pp.p.box, content_width, has_definite_height ? content_height : 0.0F,
                        base_dir == GRAVITY_DIRECTION_RTL, rdx, rdy);
                    shift_box_subtree(tree, pp.p.box, rdx, rdy);
                }
            } else {
                const float px0 = pp.rel_x + pp.p.inline_left_inset;
                const float pw0 = std::max(0.0F, pp.p.width - pp.p.inline_left_inset - pp.p.inline_right_inset);
                const float parent_fs =
                    (container_box != GRAVITY_BOX_INVALID && container_box < tree->boxes.size())
                        ? tree->boxes[container_box].style.font_size_px
                        : 0.0F;
                float py0 = (ln.max_ascent > pp.p.ascent && pp.p.ascent > 0.0F)
                                ? (ln.y + (ln.max_ascent - pp.p.ascent))
                                : ln.y;
                if (pp.p.vertical_align == kVaTop || pp.p.vertical_align == kVaTextTop) {
                    py0 = ln.y;
                } else if (pp.p.vertical_align == kVaMiddle) {
                    if (ln.max_ascent > 0.0F && parent_fs > 0.0F) {
                        const float x_h = compute_parent_x_height_px(tree, container_box, opts);
                        py0 = std::clamp(
                            ln.y + ln.max_ascent - (x_h * kHalf) - (pp.p.height * kHalf),
                            ln.y, ln.y + std::max(0.0F, ln.height - pp.p.height));
                    } else {
                        py0 = ln.y + std::max(0.0F, (ln.height - pp.p.height) * kHalf);
                    }
                } else if (pp.p.vertical_align == kVaBottom || pp.p.vertical_align == kVaTextBottom) {
                    py0 = ln.y + std::max(0.0F, ln.height - pp.p.height);
                } else if (pp.p.vertical_align == kVaLength || pp.p.vertical_align == kVaSub ||
                           pp.p.vertical_align == kVaSuper) {
                    const float va_shift = compute_valign_baseline_shift_px(
                        b, nullptr, pp.p.vertical_align, pp.p.vertical_align_px, parent_fs);
                    py0 = ln.y + (ln.max_ascent - pp.p.ascent - va_shift);
                }
                frag_r = GravityRect{px0, py0, pw0, pp.p.height};
                if (first_line_style != nullptr && li == 0U && b.kind == GRAVITY_BOX_TEXT) {
                    if (!line0_seen[pp.p.box]) {
                        line0_seen[pp.p.box] = true;
                        line0_rect[pp.p.box] = frag_r;
                        line0_boxes.push_back(pp.p.box);
                    } else {
                        line0_rect[pp.p.box] = union_rect(line0_rect[pp.p.box], frag_r);
                    }
                    line0_text[pp.p.box].append(pp.p.fragment);
                } else {
                    if (b.kind == GRAVITY_BOX_TEXT) {
                        if (track_line_frags && !pp.p.is_tab) {
                            const bool split_this_line = line_splits_frags[li];
                            const bool skip_split_sp = split_this_line && pp.p.is_space;
                            if (!skip_split_sp) {
                                const float glyph_extra_adv = pp.p.letter_spacing + line_extra_per_cp[li];
                                if (split_this_line && std::fabs(glyph_extra_adv) > kFlowEps &&
                                    !pp.p.fragment.empty()) {
                                    /* Emit per-codepoint fragments so display_list positions each
                                     * glyph with exact letter-spacing / inter-character justification. */
                                    float gx = frag_r.x;
                                    size_t gi = 0U;
                                    while (gi < pp.p.fragment.size()) {
                                        uint32_t gcp = 0U;
                                        const size_t first_step = utf8_decode_one(pp.p.fragment, gi, gcp);
                                        if (is_zero_width_format_flow_cp(gcp)) {
                                            gi += first_step;
                                            continue;
                                        }
                                        const size_t gnext = next_grapheme_cluster_end(pp.p.fragment, gi);
                                        const std::string_view gsv(pp.p.fragment.data() + gi, gnext - gi);
                                        const float gw = measure_box_text_fragment(tree, pp.p.box, opts, gsv);
                                        const GravityRect gr{gx, frag_r.y, gw, frag_r.height};
                                        mc_frags.push_back(PerLineTextFrag{pp.p.box, li, gr, std::string(gsv)});
                                        gx += gw + glyph_extra_adv;
                                        gi = gnext;
                                    }
                                } else {
                                    const bool can_merge =
                                        !split_this_line && !mc_frags.empty() &&
                                        mc_frags.back().bid == pp.p.box &&
                                        mc_frags.back().line_idx == li;
                                    if (can_merge) {
                                        mc_frags.back().rect = union_rect(mc_frags.back().rect, frag_r);
                                        mc_frags.back().text.append(pp.p.fragment);
                                    } else {
                                        mc_frags.push_back(PerLineTextFrag{pp.p.box, li, frag_r, pp.p.fragment});
                                    }
                                }
                            }
                        }
                        if (first_line_style != nullptr) later_seen[pp.p.box] = true;
                        if (!text_has_kept[pp.p.box]) {
                            text_has_kept[pp.p.box] = true;
                            touched_text_boxes.push_back(pp.p.box);
                        }
                        if (pp.p.text_transformed) {
                            text_has_transformed[pp.p.box] = true;
                        }
                        if (text_last_line[pp.p.box] != SIZE_MAX && text_last_line[pp.p.box] != li &&
                            !text_rebuilt[pp.p.box].empty() && text_rebuilt[pp.p.box].back() != ' ' &&
                            !pp.p.is_space) {
                            text_rebuilt[pp.p.box].push_back(' ');
                        }
                        text_rebuilt[pp.p.box].append(pp.p.fragment);
                        text_last_line[pp.p.box] = li;
                    }
                    if (!initialized[pp.p.box]) {
                        b.content_box = frag_r;
                        initialized[pp.p.box] = true;
                    } else {
                        b.content_box = union_rect(b.content_box, frag_r);
                    }
                    update_border_box_from_content(b);
                }
            }
            for (GravityBoxId anc = tree->boxes[pp.p.box].parent;
                 anc != GRAVITY_BOX_INVALID && tree->boxes[anc].kind == GRAVITY_BOX_INLINE;
                 anc = tree->boxes[anc].parent) {
                BoxRecord& ab = tree->boxes[anc];
                const GravityRect ab_frag{
                    frag_r.x - ab.padding.left - ab.border.left,
                    frag_r.y - ab.padding.top - ab.border.top,
                    frag_r.width + ab.padding.left + ab.border.left + ab.padding.right + ab.border.right,
                    frag_r.height + ab.padding.top + ab.border.top + ab.padding.bottom +
                        ab.border.bottom};
                if (anc_first_line[anc] == SIZE_MAX) {
                    anc_first_line[anc] = li;
                    anc_last_line[anc] = li;
                    ab.inline_first_frag = ab_frag;
                    ab.inline_last_frag = ab_frag;
                    ab.has_inline_frags = true;
                    ab.inline_line_frags.clear();
                    ab.inline_line_frags.push_back(ab_frag);
                } else {
                    if (li == anc_first_line[anc]) {
                        ab.inline_first_frag = union_rect(ab.inline_first_frag, ab_frag);
                    }
                    if (li > anc_last_line[anc]) {
                        anc_last_line[anc] = li;
                        ab.inline_last_frag = ab_frag;
                        ab.inline_line_frags.push_back(ab_frag);
                    } else if (li == anc_last_line[anc]) {
                        ab.inline_last_frag = union_rect(ab.inline_last_frag, ab_frag);
                        if (!ab.inline_line_frags.empty()) {
                            ab.inline_line_frags.back() = union_rect(ab.inline_line_frags.back(), ab_frag);
                        }
                    }
                }
            }
        }
    }
    std::unordered_map<GravityBoxId, std::vector<PerLineTextFrag>> by_box;
    if (track_line_frags && !mc_frags.empty()) {
        for (auto& fr : mc_frags) {
            by_box[fr.bid].push_back(std::move(fr));
        }
    }
    constexpr size_t kSentinelFragReserve = 2U;
    for (const GravityBoxId tbid : touched_text_boxes) {
        tree->boxes[tbid].text_line_frags.clear();
        auto bit = by_box.find(tbid);
        const bool has_nl_in_raw = (tree->boxes[tbid].text.find('\n') != std::string::npos);
        const bool text_changed = (text_rebuilt[tbid] != tree->boxes[tbid].text);
        if (bit != by_box.end() &&
            (bit->second.size() > 1U ||
             (bit->second.size() == 1U &&
              (has_nl_in_raw || text_has_transformed[tbid] || text_changed)))) {
            /* Keep original b.text intact (preserving '\n' and collapsible whitespace across
             * multi-pass flex/grid relayout!) while display_list paints each per-line /
             * justified / tab-aligned / trimmed fragment. */
            auto& dst = tree->boxes[tbid].text_line_frags;
            dst.reserve(std::max<size_t>(kSentinelFragReserve, bit->second.size()));
            for (auto& fr : bit->second) {
                dst.push_back(BoxRecord::TextLineFragment{fr.rect, std::move(fr.text)});
            }
            if (dst.size() == 1U) {
                dst.push_back(BoxRecord::TextLineFragment{});
            }
        } else if (text_changed && !ellipsis_active) {
            /* Promote single-line trimmed/collapsed text into text_line_frags with empty
             * sentinel so b.text stays immutable across multi-pass flex/grid relayout. */
            auto& dst = tree->boxes[tbid].text_line_frags;
            dst.reserve(kSentinelFragReserve);
            dst.push_back(BoxRecord::TextLineFragment{
                tree->boxes[tbid].content_box, std::move(text_rebuilt[tbid])});
            dst.push_back(BoxRecord::TextLineFragment{});
        } else if (!has_nl_in_raw || ellipsis_active) {
            tree->boxes[tbid].text = std::move(text_rebuilt[tbid]);
        }
    }
    if (first_line_style != nullptr && !line0_boxes.empty()) {
        auto color_eq = [](GravityCssColor a, GravityCssColor b) noexcept {
            return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
        };
        auto apply_fl_style = [&](GravityBoxId dst_bid) {
            BoxRecord& dst = tree->boxes[dst_bid];
            if (fl_sets_color && color_eq(dst.style.color, container_base_color)) {
                dst.style.color = merged_fl_style.color;
            }
            if (fl_sets_weight) {
                dst.style.font_weight = merged_fl_style.font_weight;
            }
            if (fl_sets_bg) {
                dst.style.background_color = merged_fl_style.background_color;
            }
            if (fl_sets_fs) {
                dst.style.font_size_px = merged_fl_style.font_size_px;
            }
            if (fl_sets_lh) {
                dst.style.line_height_px = merged_fl_style.line_height_px;
            }
            if (fl_sets_opacity) {
                dst.style.opacity = merged_fl_style.opacity;
            }
            if (merged_fl_ext != nullptr &&
                (fl_sets_ls || fl_sets_ws || fl_sets_italic || fl_sets_family ||
                 fl_sets_decor || fl_sets_shadow)) {
                const GravityComputedStyleExt* cur_ex = box_ext(tree, dst_bid);
                auto dst_ex = std::make_unique<GravityComputedStyleExt>();
                if (cur_ex != nullptr) {
                    *dst_ex = *cur_ex;
                } else if (const GravityComputedStyleExt* fb_ex = gravity_css_fallback_style_ext(styles);
                           fb_ex != nullptr) {
                    *dst_ex = *fb_ex;
                }
                if (fl_sets_ls) dst_ex->letter_spacing_px = merged_fl_ext->letter_spacing_px;
                if (fl_sets_ws) dst_ex->word_spacing_px = merged_fl_ext->word_spacing_px;
                if (fl_sets_italic) dst_ex->font_italic = merged_fl_ext->font_italic;
                if (fl_sets_family) {
                    std::memcpy(dst_ex->font_family, merged_fl_ext->font_family,
                                sizeof(dst_ex->font_family));
                    dst_ex->loaded_font_ch_ratio = merged_fl_ext->loaded_font_ch_ratio;
                }
                if (fl_sets_decor) {
                    dst_ex->text_decoration_line = merged_fl_ext->text_decoration_line;
                    dst_ex->text_decoration_color = merged_fl_ext->text_decoration_color;
                }
                if (fl_sets_shadow) dst_ex->text_shadow = merged_fl_ext->text_shadow;
                tree->synthetic_exts[dst_bid] = *dst_ex;
            }
        };
        for (const GravityBoxId bid : line0_boxes) {
            if (!later_seen[bid]) {
                BoxRecord& tb = tree->boxes[bid];
                tb.text = std::move(line0_text[bid]);
                tb.content_box = line0_rect[bid];
                update_border_box_from_content(tb);
                apply_fl_style(bid);
                initialized[bid] = true;
            } else {
                const GravityComputedStyle orig_style = tree->boxes[bid].style;
                const GravityBoxId parent = tree->boxes[bid].parent;
                const GravityComputedStyleExt* orig_ex = box_ext(tree, bid);
                const GravityBoxId l0 = create_synthetic_box(tree, GRAVITY_BOX_TEXT, orig_style);
                if (orig_ex != nullptr) {
                    auto copy_ex = std::make_unique<GravityComputedStyleExt>(*orig_ex);
                    tree->synthetic_exts[l0] = *copy_ex;
                }
                BoxRecord& lb = tree->boxes[l0];
                lb.text = std::move(line0_text[bid]);
                lb.content_box = line0_rect[bid];
                update_border_box_from_content(lb);
                apply_fl_style(l0);
                insert_box_before(tree, parent, bid, l0);
            }
        }
    }

    /* Bounding boxes for inline elements (recursive post-order for nested spans!) */
    std::vector<GravityBoxId> inline_nodes;
    for (const GravityBoxId ib : inline_boxes) {
        if (tree->boxes[ib].kind == GRAVITY_BOX_INLINE) {
            std::vector<GravityBoxId> sub{ib};
            for (size_t idx = 0U; idx < sub.size(); ++idx) {
                for (GravityBoxId ch = tree->boxes[sub[idx]].first_child;
                     ch != GRAVITY_BOX_INVALID;
                     ch = tree->boxes[ch].next_sibling) {
                    if (tree->boxes[ch].kind == GRAVITY_BOX_INLINE && !is_out_of_flow(tree->boxes[ch])) {
                        sub.push_back(ch);
                    }
                }
            }
            for (auto rit = sub.rbegin(); rit != sub.rend(); ++rit) inline_nodes.push_back(*rit);
        }
    }
    for (const GravityBoxId ib : inline_nodes) {
        BoxRecord& b = tree->boxes[ib];
        bool first = true;
        float fallback_x = content_x;
        float fallback_y = lines.empty() ? cur_y : lines.front().y;
        for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
            const BoxRecord& cb = tree->boxes[ch];
            if (is_out_of_flow(cb)) {
                if (cb.has_static_pos) {
                    fallback_x = cb.static_pos_x;
                    fallback_y = cb.static_pos_y;
                }
                continue;
            }
            if ((cb.kind == GRAVITY_BOX_TEXT || cb.kind == GRAVITY_BOX_INLINE) &&
                ch < initialized.size() && !initialized[ch]) {
                continue;
            }
            const GravityRect& r = cb.border_box;
            if (first) {
                b.content_box = r;
                first = false;
            } else {
                const float x0 = std::min(b.content_box.x, r.x);
                const float y0 = std::min(b.content_box.y, r.y);
                const float x1 = std::max(b.content_box.x + b.content_box.width, r.x + r.width);
                const float y1 = std::max(b.content_box.y + b.content_box.height, r.y + r.height);
                b.content_box = GravityRect{x0, y0, x1 - x0, y1 - y0};
            }
        }
        if (first) {
            if (ib >= initialized.size() || !initialized[ib]) {
                b.content_box = GravityRect{fallback_x, fallback_y, 0.0F, 0.0F};
            }
        } else if (ib < initialized.size()) {
            initialized[ib] = true;
        }
        update_border_box_from_content(b);
        if (b.style.position == GRAVITY_POSITION_RELATIVE) {
            float rdx = 0.0F;
            float rdy = 0.0F;
            compute_relative_inset_offset(
                tree, ib, content_width, has_definite_height ? content_height : 0.0F,
                base_dir == GRAVITY_DIRECTION_RTL, rdx, rdy);
            shift_box_subtree(tree, ib, rdx, rdy);
        }
    }
}

} /* namespace */

void layout_inline_run_boxes(GravityLayoutTree* tree,
                             const GravityStyleTree* styles,
                             const std::vector<GravityBoxId>& inline_boxes,
                             FloatTracker& floats,
                             float content_x,
                             float& cur_y,
                             float content_width,
                             GravityCssTextAlign text_align,
                             GravityCssDirection base_dir,
                             const GravityLayoutOptions& opts,
                             size_t depth,
                             GravityBoxId container_box,
                             float content_height,
                             bool has_definite_height,
                             float* out_block_used_w) {
    layout_inline_run_boxes_impl(tree, styles, inline_boxes, floats, content_x, cur_y,
                                 content_width, text_align, base_dir, opts, depth, container_box,
                                 content_height, has_definite_height, out_block_used_w, false);
}

void position_all_out_of_flow(GravityLayoutTree* tree,
                              const GravityStyleTree* styles,
                              const GravityLayoutOptions& opts,
                              size_t depth) {
    /* CSS Anchor Positioning Level 1 §2.1-§2.2: build flat-tree order ranks, DOM-node box map,
       and acceptable-anchor registry supporting multiple names, anchor-scope, OOF ordering, and
       pseudo-element implicit anchors. */
    std::vector<uint32_t> box_tree_order(tree->boxes.size(), UINT32_MAX);
    std::unordered_map<GravityNodeId, GravityBoxId> dom_node_to_box;
    {
        uint32_t next_rank = 0U;
        if (tree->root_box != GRAVITY_BOX_INVALID && tree->root_box < tree->boxes.size()) {
            std::vector<GravityBoxId> dfs_stk{tree->root_box};
            while (!dfs_stk.empty()) {
                const GravityBoxId cur = dfs_stk.back();
                dfs_stk.pop_back();
                if (cur == GRAVITY_BOX_INVALID || cur >= tree->boxes.size()) continue;
                box_tree_order[cur] = next_rank++;
                const BoxRecord& cb_cur = tree->boxes[cur];
                if (cb_cur.dom_node != GRAVITY_NODE_INVALID &&
                    !dom_node_to_box.contains(cb_cur.dom_node)) {
                    dom_node_to_box[cb_cur.dom_node] = cur;
                }
                std::vector<GravityBoxId> rev_kids;
                for (GravityBoxId ch = cb_cur.first_child; ch != GRAVITY_BOX_INVALID;
                     ch = tree->boxes[ch].next_sibling) {
                    rev_kids.push_back(ch);
                }
                for (size_t rk = rev_kids.size(); rk > 0U; --rk) {
                    dfs_stk.push_back(rev_kids[rk - 1U]);
                }
            }
        }
        for (GravityBoxId bi = 1U; bi < tree->boxes.size(); ++bi) {
            if (box_tree_order[bi] == UINT32_MAX) box_tree_order[bi] = next_rank++;
            if (tree->boxes[bi].dom_node != GRAVITY_NODE_INVALID &&
                !dom_node_to_box.contains(tree->boxes[bi].dom_node)) {
                dom_node_to_box[tree->boxes[bi].dom_node] = bi;
            }
        }
    }

    auto find_cb_box_id = [&](GravityBoxId box_id) noexcept -> GravityBoxId {
        if (box_id == GRAVITY_BOX_INVALID || box_id >= tree->boxes.size()) return GRAVITY_BOX_INVALID;
        const BoxRecord& b = tree->boxes[box_id];
        if (b.has_oof_cb_override) return b.parent;
        const bool is_fixed = (b.style.position == GRAVITY_POSITION_FIXED);
        for (GravityBoxId p = b.parent; p != GRAVITY_BOX_INVALID; p = tree->boxes[p].parent) {
            const BoxRecord& pb = tree->boxes[p];
            const GravityComputedStyleExt* pex = box_ext(tree, p);
            const bool is_transform_cb =
                pb.style.transform.has_transform ||
                (pex != nullptr &&
                 (pex->transform_3d.has_3d || pex->transform_3d.has_pct_translate ||
                  pex->has_scale || pex->has_rotate || pex->will_change_cb || pex->has_filter_effect ||
                  (pex->contain_flags & (GRAVITY_CONTAIN_LAYOUT | GRAVITY_CONTAIN_PAINT)) != 0U));
            const bool is_pos_cb = !is_fixed && (pb.style.position != GRAVITY_POSITION_STATIC);
            if (is_transform_cb || is_pos_cb) return p;
        }
        return GRAVITY_BOX_INVALID;
    };

    auto is_descendant_of = [&](GravityBoxId box_id, GravityBoxId ancestor_id) noexcept -> bool {
        if (ancestor_id == GRAVITY_BOX_INVALID) return true; /* ICB contains every box */
        for (GravityBoxId p = tree->boxes[box_id].parent; p != GRAVITY_BOX_INVALID;
             p = tree->boxes[p].parent) {
            if (p == ancestor_id) return true;
        }
        return false;
    };

    auto has_oof_ancestor = [&](GravityBoxId box_id) noexcept -> bool {
        for (GravityBoxId p = tree->boxes[box_id].parent; p != GRAVITY_BOX_INVALID;
             p = tree->boxes[p].parent) {
            if (is_out_of_flow(tree->boxes[p])) return true;
        }
        return false;
    };

    struct AnchorBoxEntry {
        GravityBoxId box_id = GRAVITY_BOX_INVALID;
        GravityNodeId query_node = GRAVITY_NODE_INVALID;
        uint8_t pseudo_kind = 0U;
        uint32_t tree_rank = 0U;
        GravityRect border_box{};
        bool is_laid_out = false;
    };
    std::vector<AnchorBoxEntry> anchor_entries;
    std::unordered_map<GravityBoxId, size_t> box_to_anchor_idx;
    for (GravityBoxId ab_id = 1U; ab_id < tree->boxes.size(); ++ab_id) {
        const BoxRecord& ab = tree->boxes[ab_id];
        if (ab.style.display == GRAVITY_DISPLAY_NONE) continue;
        const GravityComputedStyleExt* aex = box_ext(tree, ab_id);
        if (aex == nullptr || aex->anchor_name[0] == '\0') continue;
        const GravityNodeId qnode =
            (ab.dom_node != GRAVITY_NODE_INVALID) ? ab.dom_node : ab.pseudo_host_node;
        const uint8_t pkind = (ab.dom_node != GRAVITY_NODE_INVALID) ? 0U : ab.pseudo_kind;
        if (qnode == GRAVITY_NODE_INVALID) continue;
        const bool oof = is_out_of_flow(ab);
        const bool laid_out = (!oof && !has_oof_ancestor(ab_id));
        anchor_entries.push_back(AnchorBoxEntry{
            ab_id, qnode, pkind, box_tree_order[ab_id], ab.border_box, laid_out});
    }
    std::sort(anchor_entries.begin(), anchor_entries.end(),
              [](const AnchorBoxEntry& a, const AnchorBoxEntry& b) noexcept {
                  return a.tree_rank < b.tree_rank;
              });
    for (size_t ai = 0U; ai < anchor_entries.size(); ++ai) {
        box_to_anchor_idx[anchor_entries[ai].box_id] = ai;
    }

    auto find_nearest_anchor_scope = [&](GravityBoxId box_id, const char* name) -> GravityBoxId {
        if (styles == nullptr || name == nullptr || name[0] == '\0') return GRAVITY_BOX_INVALID;
        for (GravityBoxId p = box_id; p != GRAVITY_BOX_INVALID; p = tree->boxes[p].parent) {
            const BoxRecord& pb = tree->boxes[p];
            const GravityNodeId qnode =
                (pb.dom_node != GRAVITY_NODE_INVALID) ? pb.dom_node : pb.pseudo_host_node;
            const uint8_t pkind = (pb.dom_node != GRAVITY_NODE_INVALID) ? 0U : pb.pseudo_kind;
            if (qnode == GRAVITY_NODE_INVALID) continue;
            bool scope_all = false;
            if (gravity_css_box_has_anchor_scope_name(styles, qnode, pkind, name, &scope_all)) {
                return p;
            }
        }
        return GRAVITY_BOX_INVALID;
    };

    auto is_acceptable_anchor = [&](GravityBoxId anc_box,
                                    GravityBoxId query_box,
                                    GravityBoxId query_cb) noexcept -> bool {
        if (anc_box == GRAVITY_BOX_INVALID || anc_box == query_box) return false;
        if (is_descendant_of(anc_box, query_box)) return false;
        if (!is_descendant_of(anc_box, query_cb)) return false;
        const uint32_t q_rank =
            (query_box < box_tree_order.size()) ? box_tree_order[query_box] : UINT32_MAX;
        /* CSS Anchor Positioning §2.1: if the anchor (or an OOF ancestor of it inside query_cb)
           shares query_cb as its containing block, it must precede query_box in tree order. */
        for (GravityBoxId cur = anc_box; cur != GRAVITY_BOX_INVALID && cur != query_cb;
             cur = tree->boxes[cur].parent) {
            if (is_out_of_flow(tree->boxes[cur]) && find_cb_box_id(cur) == query_cb) {
                const uint32_t c_rank =
                    (cur < box_tree_order.size()) ? box_tree_order[cur] : UINT32_MAX;
                if (c_rank >= q_rank) return false;
            }
        }
        return true;
    };

    auto resolve_anchor_by_name = [&](GravityBoxId query_box,
                                      GravityBoxId query_cb,
                                      const char* nm,
                                      bool allow_implicit_pseudo,
                                      GravityRect& out_r,
                                      GravityBoxId* out_anc_box = nullptr) -> bool {
        if (out_anc_box != nullptr) *out_anc_box = GRAVITY_BOX_INVALID;
        if (nm == nullptr || nm[0] == '\0') {
            if (!allow_implicit_pseudo) return false;
            const BoxRecord& qb = tree->boxes[query_box];
            if (qb.dom_node != GRAVITY_NODE_INVALID || qb.pseudo_host_node == GRAVITY_NODE_INVALID ||
                qb.pseudo_kind == 0U) {
                return false;
            }
            if (styles != nullptr &&
                !gravity_css_pseudo_has_implicit_anchor(styles, qb.pseudo_host_node, qb.pseudo_kind)) {
                return false;
            }
            const auto hit = dom_node_to_box.find(qb.pseudo_host_node);
            if (hit == dom_node_to_box.end()) return false;
            const GravityBoxId host_box = hit->second;
            if (!is_acceptable_anchor(host_box, query_box, query_cb)) return false;
            out_r = tree->boxes[host_box].border_box;
            if (out_anc_box != nullptr) *out_anc_box = host_box;
            return true;
        }
        const GravityBoxId q_scope = find_nearest_anchor_scope(query_box, nm);
        for (size_t rev = anchor_entries.size(); rev > 0U; --rev) {
            const AnchorBoxEntry& e = anchor_entries[rev - 1U];
            if (!e.is_laid_out) continue;
            if (styles != nullptr &&
                !gravity_css_box_has_anchor_name(styles, e.query_node, e.pseudo_kind, nm)) {
                continue;
            }
            if (!is_acceptable_anchor(e.box_id, query_box, query_cb)) continue;
            if (find_nearest_anchor_scope(e.box_id, nm) != q_scope) continue;
            out_r = e.border_box;
            if (out_anc_box != nullptr) *out_anc_box = e.box_id;
            return true;
        }
        return false;
    };

    auto resolve_anchor_target = [&](GravityBoxId query_box,
                                     GravityBoxId query_cb,
                                     const char* pos_anchor_name,
                                     const GravityCssAnchorSpec& spec,
                                     GravityRect& out_r) -> bool {
        const bool explicit_nm = (spec.target_name[0] != '\0');
        const char* nm = explicit_nm
                             ? spec.target_name
                             : (pos_anchor_name != nullptr ? pos_anchor_name : "");
        return resolve_anchor_by_name(query_box, query_cb, nm, !explicit_nm, out_r);
    };

    auto resolve_cb_writing_dir = [&](GravityBoxId child_id,
                                      GravityCssWritingMode& out_wm,
                                      GravityCssDirection& out_dir) noexcept {
        out_wm = GRAVITY_WM_HORIZONTAL_TB;
        out_dir = GRAVITY_DIRECTION_LTR;
        const BoxRecord& cb_child = tree->boxes[child_id];
        const bool is_fixed = (cb_child.style.position == GRAVITY_POSITION_FIXED);
        for (GravityBoxId p = cb_child.parent; p != GRAVITY_BOX_INVALID; p = tree->boxes[p].parent) {
            const BoxRecord& pb = tree->boxes[p];
            const GravityComputedStyleExt* pex = box_ext(tree, p);
            const bool is_transform_cb =
                pb.style.transform.has_transform ||
                (pex != nullptr &&
                 (pex->transform_3d.has_3d || pex->transform_3d.has_pct_translate ||
                  pex->has_scale || pex->has_rotate || pex->will_change_cb || pex->has_filter_effect ||
                  (pex->contain_flags & (GRAVITY_CONTAIN_LAYOUT | GRAVITY_CONTAIN_PAINT)) != 0U));
            const bool is_pos_cb = !is_fixed && (pb.style.position != GRAVITY_POSITION_STATIC);
            if (is_transform_cb || is_pos_cb) {
                out_wm = (pex != nullptr) ? pex->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
                out_dir = pb.style.direction;
                return;
            }
        }
        if (tree->root_box != GRAVITY_BOX_INVALID && tree->root_box < tree->boxes.size()) {
            const GravityComputedStyleExt* rex = box_ext(tree, tree->root_box);
            out_wm = (rex != nullptr) ? rex->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
            out_dir = tree->boxes[tree->root_box].style.direction;
        }
    };

    /* Compute root document overflow extent for CSS Align 3 §4.4 auto-safety on viewport CB. */
    float root_max_w = opts.viewport_width_px;
    float root_max_h = opts.viewport_height_px;
    if (tree->root_box != GRAVITY_BOX_INVALID && tree->root_box < tree->boxes.size()) {
        const BoxRecord& rb = tree->boxes[tree->root_box];
        root_max_w = std::max(root_max_w, rb.border_box.width);
        root_max_h = std::max(root_max_h, rb.border_box.height);
        for (GravityBoxId ch = rb.first_child; ch != GRAVITY_BOX_INVALID;
             ch = tree->boxes[ch].next_sibling) {
            const BoxRecord& cb_ch = tree->boxes[ch];
            if (!is_out_of_flow(cb_ch)) {
                root_max_w = std::max(root_max_w, cb_ch.border_box.width);
                root_max_h = std::max(root_max_h, cb_ch.border_box.height);
            }
        }
    }
    const bool root_overflows_x = (root_max_w > opts.viewport_width_px + kFlowEps);
    const bool root_overflows_y = (root_max_h > opts.viewport_height_px + kFlowEps);

    std::unordered_set<GravityBoxId> strongly_hidden_boxes;

    struct OofEvalResult {
        float nx = 0.0F;
        float ny = 0.0F;
        float cw = 0.0F;
        float ch = 0.0F;
        float ml = 0.0F;
        float mr = 0.0F;
        float mt = 0.0F;
        float mb = 0.0F;
        float imcb_w = 0.0F;
        float imcb_h = 0.0F;
        bool fits_cb = true;
        bool has_default_anchor = false;
        bool used_default_anchor = false;
        GravityBoxId default_anchor_box = GRAVITY_BOX_INVALID;
    };

    /* Index loop allows arbitrarily nested abspos children discovered during OOF layout! */
    for (size_t i = 0U; i < tree->deferred_oof_boxes.size(); ++i) {
        const GravityBoxId child = tree->deferred_oof_boxes[i];
        GravityRect cb{};
        GravityBoxId cb_box_id = GRAVITY_BOX_INVALID;
        find_containing_block(tree, child, opts, cb, &cb_box_id);
        GravityCssWritingMode oof_cb_wm = GRAVITY_WM_HORIZONTAL_TB;
        GravityCssDirection oof_cb_dir = GRAVITY_DIRECTION_LTR;
        resolve_cb_writing_dir(child, oof_cb_wm, oof_cb_dir);

        const GravityNodeId child_dom_node = tree->boxes[child].dom_node;
        const GravityNodeId child_pseudo_host = tree->boxes[child].pseudo_host_node;
        const uint8_t child_pseudo_kind =
            (child_dom_node != GRAVITY_NODE_INVALID) ? 0U : tree->boxes[child].pseudo_kind;
        const GravityNodeId child_query_node =
            (child_dom_node != GRAVITY_NODE_INVALID) ? child_dom_node : child_pseudo_host;
        const GravityComputedStyleExt* child_ext = box_ext(tree, child);
        const GravityCssEdges saved_inset = tree->boxes[child].style.inset;
        const GravityCssEdges saved_margin = tree->boxes[child].style.margin;
        const GravityCssLength saved_w = tree->boxes[child].style.width;
        const GravityCssLength saved_h = tree->boxes[child].style.height;
        const GravityCssLength saved_min_w = tree->boxes[child].style.min_width;
        const GravityCssLength saved_max_w = tree->boxes[child].style.max_width;
        const GravityCssLength saved_min_h = tree->boxes[child].style.min_height;
        const GravityCssLength saved_max_h = tree->boxes[child].style.max_height;
        const bool saved_has_align_self = tree->boxes[child].style.has_align_self;
        const GravityCssAlign saved_align_self = tree->boxes[child].style.align_self;

        auto make_base_candidate = [&]() -> GravityCssPositionTryCandidate {
            GravityCssPositionTryCandidate c{};
            c.inset = saved_inset;
            c.margin = saved_margin;
            c.width = saved_w;
            c.height = saved_h;
            c.min_width = saved_min_w;
            c.max_width = saved_max_w;
            c.min_height = saved_min_h;
            c.max_height = saved_max_h;
            c.has_align_self = saved_has_align_self;
            c.align_self = saved_align_self;
            c.align_self_flags = (child_ext != nullptr) ? child_ext->align_self_flags
                                                        : static_cast<uint8_t>(GRAVITY_ALIGN_FLAG_NORMAL);
            c.has_justify_self = (child_ext != nullptr) ? child_ext->has_justify_self : false;
            c.justify_self = (child_ext != nullptr) ? child_ext->justify_self : GRAVITY_ALIGN_STRETCH;
            c.justify_self_flags = (child_ext != nullptr) ? child_ext->justify_self_flags
                                                          : static_cast<uint8_t>(GRAVITY_ALIGN_FLAG_NORMAL);
            if (child_ext != nullptr) {
                std::memcpy(c.position_anchor, child_ext->position_anchor, sizeof(c.position_anchor));
                for (size_t k = 0U; k < 4U; ++k) c.anchor_insets[k] = child_ext->anchor_insets[k];
                for (size_t k = 0U; k < 2U; ++k) c.anchor_sizes[k] = child_ext->anchor_sizes[k];
            }
            if (styles != nullptr) {
                if (child_dom_node != GRAVITY_NODE_INVALID) {
                    (void)gravity_css_resolve_position_area(styles, child_dom_node, oof_cb_wm, oof_cb_dir, &c.area);
                } else if (child_pseudo_host != GRAVITY_NODE_INVALID && child_pseudo_kind != 0U) {
                    (void)gravity_css_resolve_pseudo_position_area(styles, child_pseudo_host,
                                                                   child_pseudo_kind, oof_cb_wm,
                                                                   oof_cb_dir, &c.area);
                }
            }
            return c;
        };

        auto evaluate_candidate = [&](const GravityCssPositionTryCandidate& cand,
                                      bool commit_layout,
                                      bool is_base_candidate) -> OofEvalResult {
            OofEvalResult res{};
            BoxRecord& b = tree->boxes[child];
            b.style.inset = cand.inset;
            b.style.margin = cand.margin;
            b.style.width = cand.width;
            b.style.height = cand.height;
            b.style.min_width = cand.min_width;
            b.style.max_width = cand.max_width;
            b.style.min_height = cand.min_height;
            b.style.max_height = cand.max_height;
            b.style.has_align_self = cand.has_align_self;
            b.style.align_self = cand.align_self;

            GravityRect eff_cb = cb;
            GravityRect default_anchor{};
            GravityBoxId default_anchor_box = GRAVITY_BOX_INVALID;
            const bool has_default_anchor = resolve_anchor_by_name(
                child, cb_box_id, cand.position_anchor, true, default_anchor, &default_anchor_box);
            res.has_default_anchor = has_default_anchor;
            res.default_anchor_box = default_anchor_box;

            const bool cb_vert_loc = is_vertical_writing_mode(oof_cb_wm);
            const bool hx_has = cb_vert_loc ? cand.has_align_self : cand.has_justify_self;
            const GravityCssAlign hx_al = cb_vert_loc ? cand.align_self : cand.justify_self;
            const uint8_t hx_fl = cb_vert_loc ? cand.align_self_flags : cand.justify_self_flags;
            const bool vy_has = cb_vert_loc ? cand.has_justify_self : cand.has_align_self;
            const GravityCssAlign vy_al = cb_vert_loc ? cand.justify_self : cand.align_self;
            const uint8_t vy_fl = cb_vert_loc ? cand.justify_self_flags : cand.align_self_flags;
            const bool h_is_anc_center = ((hx_fl & GRAVITY_ALIGN_FLAG_ANCHOR_CENTER) != 0U);
            const bool v_is_anc_center = ((vy_fl & GRAVITY_ALIGN_FLAG_ANCHOR_CENTER) != 0U);

            static constexpr size_t kAnchorInsetSideCount = 4U;
            bool used_default_anchor = (cand.area.active || h_is_anc_center || v_is_anc_center);
            for (size_t k = 0U; k < kAnchorInsetSideCount; ++k) {
                if (cand.anchor_insets[k].has_anchor && cand.anchor_insets[k].target_name[0] == '\0') {
                    used_default_anchor = true;
                }
            }
            for (size_t k = 0U; k < kAnchorSizeAxisCount; ++k) {
                if (cand.anchor_sizes[k].has_anchor && cand.anchor_sizes[k].target_name[0] == '\0') {
                    used_default_anchor = true;
                }
            }

            const bool use_pos_area = (cand.area.active && has_default_anchor);
            if (use_pos_area) {
                /* CSS Anchor Positioning §3.1: 3x3 grid lines extend past CB when anchor is outside CB. */
                const float xs[kPosAreaGridLineCount] = {
                    std::min(cb.x, default_anchor.x),
                    default_anchor.x,
                    default_anchor.x + default_anchor.width,
                    std::max(cb.x + cb.width, default_anchor.x + default_anchor.width)
                };
                const float ys[kPosAreaGridLineCount] = {
                    std::min(cb.y, default_anchor.y),
                    default_anchor.y,
                    default_anchor.y + default_anchor.height,
                    std::max(cb.y + cb.height, default_anchor.y + default_anchor.height)
                };
                const uint8_t x0 = std::min<uint8_t>(cand.area.x0, kPosAreaEndTrack);
                const uint8_t x1 = std::clamp<uint8_t>(cand.area.x1, x0, kPosAreaEndTrack);
                const uint8_t y0 = std::min<uint8_t>(cand.area.y0, kPosAreaEndTrack);
                const uint8_t y1 = std::clamp<uint8_t>(cand.area.y1, y0, kPosAreaEndTrack);
                eff_cb = GravityRect{xs[x0], ys[y0], std::max(0.0F, xs[x1] - xs[x0]),
                                     std::max(0.0F, ys[y1] - ys[y0])};
            }

            auto compute_anchor_inset_px = [&](const GravityCssAnchorSpec& sp, bool is_vert,
                                               bool is_end, float& out_inset_px) -> bool {
                /* CSS Anchor Positioning §2.3: physical anchor-side must match the inset axis. */
                if (is_vert &&
                    (sp.edge == GRAVITY_ANCHOR_LEFT || sp.edge == GRAVITY_ANCHOR_RIGHT)) {
                    return false;
                }
                if (!is_vert &&
                    (sp.edge == GRAVITY_ANCHOR_TOP || sp.edge == GRAVITY_ANCHOR_BOTTOM)) {
                    return false;
                }
                GravityRect ar{};
                if (!resolve_anchor_target(child, cb_box_id, cand.position_anchor, sp, ar)) return false;
                float coord = 0.0F;
                switch (sp.edge) {
                    case GRAVITY_ANCHOR_TOP: coord = ar.y; break;
                    case GRAVITY_ANCHOR_BOTTOM: coord = ar.y + ar.height; break;
                    case GRAVITY_ANCHOR_LEFT: coord = ar.x; break;
                    case GRAVITY_ANCHOR_RIGHT: coord = ar.x + ar.width; break;
                    case GRAVITY_ANCHOR_CENTER:
                        coord = is_vert ? (ar.y + ar.height * kHalf) : (ar.x + ar.width * kHalf);
                        break;
                    case GRAVITY_ANCHOR_START:
                        coord = (is_vert ? ar.y : ar.x) + (is_vert ? ar.height : ar.width) * sp.ratio;
                        break;
                    case GRAVITY_ANCHOR_END:
                        coord = (sp.ratio > 0.0F)
                                    ? ((is_vert ? ar.y : ar.x) + (is_vert ? ar.height : ar.width) * sp.ratio)
                                    : (is_vert ? (ar.y + ar.height) : (ar.x + ar.width));
                        break;
                    case GRAVITY_ANCHOR_INSIDE:
                        coord = is_vert ? (is_end ? (ar.y + ar.height) : ar.y)
                                        : (is_end ? (ar.x + ar.width) : ar.x);
                        break;
                    case GRAVITY_ANCHOR_OUTSIDE:
                        coord = is_vert ? (is_end ? ar.y : (ar.y + ar.height))
                                        : (is_end ? ar.x : (ar.x + ar.width));
                        break;
                    default:
                        return false;
                }
                out_inset_px =
                    is_vert ? (is_end ? ((eff_cb.y + eff_cb.height) - coord) : (coord - eff_cb.y))
                            : (is_end ? ((eff_cb.x + eff_cb.width) - coord) : (coord - eff_cb.x));
                return true;
            };

            auto compute_anchor_size_px = [&](const GravityCssAnchorSpec& sp, bool is_width_dim,
                                              float& out_sz_px) -> bool {
                GravityRect ar{};
                if (!resolve_anchor_target(child, cb_box_id, cand.position_anchor, sp, ar)) return false;
                if (sp.edge == GRAVITY_ANCHOR_SIZE_WIDTH || sp.edge == GRAVITY_ANCHOR_SIZE_INLINE) {
                    out_sz_px = (sp.edge == GRAVITY_ANCHOR_SIZE_INLINE && child_ext != nullptr &&
                                 is_vertical_writing_mode(child_ext->writing_mode))
                                    ? ar.height
                                    : ar.width;
                } else if (sp.edge == GRAVITY_ANCHOR_SIZE_HEIGHT ||
                           sp.edge == GRAVITY_ANCHOR_SIZE_BLOCK) {
                    out_sz_px = (sp.edge == GRAVITY_ANCHOR_SIZE_BLOCK && child_ext != nullptr &&
                                 is_vertical_writing_mode(child_ext->writing_mode))
                                    ? ar.width
                                    : ar.height;
                } else {
                    out_sz_px = is_width_dim ? ar.width : ar.height;
                }
                return true;
            };

            auto apply_anchor_inset = [&](size_t edge_idx, GravityCssLength& dst_len, bool is_vert,
                                          bool is_end) {
                const GravityCssAnchorSpec& sp = cand.anchor_insets[edge_idx];
                if (!sp.has_anchor) return;
                float inset_px = 0.0F;
                if (compute_anchor_inset_px(sp, is_vert, is_end, inset_px)) {
                    dst_len = GravityCssLength{GRAVITY_LEN_PX, inset_px, 0.0F};
                }
            };
            apply_anchor_inset(0U, b.style.inset.top, true, false);
            apply_anchor_inset(1U, b.style.inset.right, false, true);
            apply_anchor_inset(2U, b.style.inset.bottom, true, true);
            apply_anchor_inset(3U, b.style.inset.left, false, false);

            auto apply_anchor_size = [&](size_t dim_idx, GravityCssLength& dst_len, bool is_width_dim) {
                const GravityCssAnchorSpec& sp = cand.anchor_sizes[dim_idx];
                if (!sp.has_anchor) return;
                float val_px = 0.0F;
                if (compute_anchor_size_px(sp, is_width_dim, val_px)) {
                    dst_len = GravityCssLength{GRAVITY_LEN_PX, val_px, 0.0F};
                }
            };
            apply_anchor_size(0U, b.style.width, true);
            apply_anchor_size(1U, b.style.height, false);

            /* Evaluate calc()/min()/max()/clamp() expressions containing anchor() / anchor-size(). */
            if (is_base_candidate && styles != nullptr && child_query_node != GRAVITY_NODE_INVALID) {
                struct AnchorMathCbCtx {
                    decltype(compute_anchor_inset_px)* inset_fn;
                    decltype(compute_anchor_size_px)* size_fn;
                    bool is_vert;
                    bool is_end;
                    bool is_width_dim;
                };
                auto anchor_math_cb = [](void* raw_ctx, bool is_size_fn,
                                         const GravityCssAnchorSpec* sp, float* out_v) -> bool {
                    const auto* mc = static_cast<const AnchorMathCbCtx*>(raw_ctx);
                    if (is_size_fn) return (*mc->size_fn)(*sp, mc->is_width_dim, *out_v);
                    return (*mc->inset_fn)(*sp, mc->is_vert, mc->is_end, *out_v);
                };
                auto eval_math_inset = [&](const char* pname, GravityCssLength& dst, bool is_vert,
                                           bool is_end, float basis) {
                    AnchorMathCbCtx mc{&compute_anchor_inset_px, &compute_anchor_size_px,
                                       is_vert, is_end, !is_vert};
                    float px = 0.0F;
                    bool has_expr = false;
                    bool used_def = false;
                    const bool ok = gravity_css_eval_anchor_math_prop(
                        styles, child_query_node, child_pseudo_kind, pname, basis,
                        b.style.font_size_px, anchor_math_cb, &mc, &px, &has_expr, &used_def);
                    if (used_def) used_default_anchor = true;
                    if (has_expr && ok) {
                        dst = GravityCssLength{GRAVITY_LEN_PX, px, 0.0F};
                    }
                };
                auto eval_math_size = [&](const char* pname, GravityCssLength& dst, bool is_w,
                                          float basis) {
                    AnchorMathCbCtx mc{&compute_anchor_inset_px, &compute_anchor_size_px,
                                       !is_w, false, is_w};
                    float px = 0.0F;
                    bool has_expr = false;
                    bool used_def = false;
                    const bool ok = gravity_css_eval_anchor_math_prop(
                        styles, child_query_node, child_pseudo_kind, pname, basis,
                        b.style.font_size_px, anchor_math_cb, &mc, &px, &has_expr, &used_def);
                    if (used_def) used_default_anchor = true;
                    if (has_expr && ok) {
                        dst = GravityCssLength{GRAVITY_LEN_PX, px, 0.0F};
                    }
                };
                eval_math_inset("top", b.style.inset.top, true, false, eff_cb.height);
                eval_math_inset("right", b.style.inset.right, false, true, eff_cb.width);
                eval_math_inset("bottom", b.style.inset.bottom, true, true, eff_cb.height);
                eval_math_inset("left", b.style.inset.left, false, false, eff_cb.width);
                eval_math_size("width", b.style.width, true, eff_cb.width);
                eval_math_size("height", b.style.height, false, eff_cb.height);
                eval_math_size("min-width", b.style.min_width, true, eff_cb.width);
                eval_math_size("max-width", b.style.max_width, true, eff_cb.width);
                eval_math_size("min-height", b.style.min_height, false, eff_cb.height);
                eval_math_size("max-height", b.style.max_height, false, eff_cb.height);
            }
            res.used_default_anchor = used_default_anchor;

            /* Record which insets were originally auto BEFORE position-area / anchor-center zeroing
               (CSS Anchor Positioning §3.2.1 normal alignment toward single non-auto inset). */
            auto is_auto_len = [](const GravityCssLength& l) noexcept -> bool {
                return l.unit == GRAVITY_LEN_AUTO || l.unit == GRAVITY_LEN_NONE;
            };
            const bool orig_top_auto = is_auto_len(b.style.inset.top);
            const bool orig_right_auto = is_auto_len(b.style.inset.right);
            const bool orig_bottom_auto = is_auto_len(b.style.inset.bottom);
            const bool orig_left_auto = is_auto_len(b.style.inset.left);

            const bool h_has_explicit_self =
                hx_has && ((hx_fl & GRAVITY_ALIGN_FLAG_NORMAL) == 0U);
            const bool v_has_explicit_self =
                vy_has && ((vy_fl & GRAVITY_ALIGN_FLAG_NORMAL) == 0U);
            const bool h_use_anc_center = h_is_anc_center && has_default_anchor;
            const bool v_use_anc_center = v_is_anc_center && has_default_anchor;

            auto zero_if_auto = [](GravityCssLength& l) noexcept {
                if (l.unit == GRAVITY_LEN_AUTO || l.unit == GRAVITY_LEN_NONE) {
                    l = GravityCssLength{GRAVITY_LEN_PX, 0.0F, 0.0F};
                }
            };
            if (use_pos_area) {
                /* CSS Anchor Positioning §3.2: auto insets and auto margins resolve to 0px. */
                zero_if_auto(b.style.inset.top);
                zero_if_auto(b.style.inset.right);
                zero_if_auto(b.style.inset.bottom);
                zero_if_auto(b.style.inset.left);
                zero_if_auto(b.style.margin.top);
                zero_if_auto(b.style.margin.right);
                zero_if_auto(b.style.margin.bottom);
                zero_if_auto(b.style.margin.left);
            } else {
                /* CSS Anchor Positioning §5.1: anchor-center with a valid default anchor resolves
                   auto insets & auto margins on its axis to 0px. */
                if (h_use_anc_center) {
                    zero_if_auto(b.style.inset.left);
                    zero_if_auto(b.style.inset.right);
                    zero_if_auto(b.style.margin.left);
                    zero_if_auto(b.style.margin.right);
                }
                if (v_use_anc_center) {
                    zero_if_auto(b.style.inset.top);
                    zero_if_auto(b.style.inset.bottom);
                    zero_if_auto(b.style.margin.top);
                    zero_if_auto(b.style.margin.bottom);
                }
            }

            /* CSS Positioned Layout 3 §3.3 / CSS Align 3 §6.4: resolve static-position IMCB
               and self-alignment for abspos boxes inside block parents. */
            auto ax_rev_oof = [](GravityCssWritingMode wm, GravityCssDirection dir,
                                 bool horiz) noexcept -> bool {
                const bool vert = is_vertical_writing_mode(wm);
                const bool rtl = (dir == GRAVITY_DIRECTION_RTL);
                if (horiz) return vert ? is_vertical_rl_order(wm) : rtl;
                return vert ? ((wm == GRAVITY_WM_SIDEWAYS_LR) ? !rtl : rtl) : false;
            };
            auto resolve_phys_align = [&](GravityCssAlign al, uint8_t fl, bool ax_rev,
                                          bool self_rev) noexcept -> GravityCssAlign {
                if ((fl & GRAVITY_ALIGN_FLAG_ANCHOR_CENTER) != 0U) return GRAVITY_ALIGN_CENTER;
                if (al == GRAVITY_ALIGN_CENTER || al == GRAVITY_ALIGN_SPACE_AROUND ||
                    al == GRAVITY_ALIGN_SPACE_EVENLY) {
                    return GRAVITY_ALIGN_CENTER;
                }
                GravityCssAlign eff = al;
                if (eff == GRAVITY_ALIGN_SPACE_BETWEEN || eff == GRAVITY_ALIGN_STRETCH) {
                    eff = GRAVITY_ALIGN_FLEX_START;
                } else if (eff == GRAVITY_ALIGN_BASELINE) {
                    eff = ((fl & GRAVITY_ALIGN_FLAG_LAST_BASELINE) != 0U) ? GRAVITY_ALIGN_FLEX_END
                                                                          : GRAVITY_ALIGN_FLEX_START;
                }
                const bool rev = ((fl & GRAVITY_ALIGN_FLAG_PHYSICAL_LR) != 0U)
                                     ? false
                                     : (((fl & GRAVITY_ALIGN_FLAG_SELF_DIR) != 0U) ? self_rev : ax_rev);
                if (rev) {
                    if (eff == GRAVITY_ALIGN_FLEX_START) eff = GRAVITY_ALIGN_FLEX_END;
                    else if (eff == GRAVITY_ALIGN_FLEX_END) eff = GRAVITY_ALIGN_FLEX_START;
                }
                return eff;
            };

            GravityBoxId static_par_box = b.parent;
            while (static_par_box != GRAVITY_BOX_INVALID &&
                   tree->boxes[static_par_box].dom_node == GRAVITY_NODE_INVALID &&
                   tree->boxes[static_par_box].kind == GRAVITY_BOX_ANONYMOUS_BLOCK &&
                   tree->boxes[static_par_box].parent != GRAVITY_BOX_INVALID) {
                static_par_box = tree->boxes[static_par_box].parent;
            }
            const bool is_inline_static_par =
                !use_pos_area && b.style.position == GRAVITY_POSITION_ABSOLUTE &&
                static_par_box != GRAVITY_BOX_INVALID &&
                tree->boxes[static_par_box].kind == GRAVITY_BOX_INLINE;
            const bool is_block_static_par =
                !use_pos_area && !b.has_oof_align_rect &&
                b.style.position == GRAVITY_POSITION_ABSOLUTE &&
                static_par_box != GRAVITY_BOX_INVALID &&
                tree->boxes[static_par_box].kind != GRAVITY_BOX_FLEX &&
                tree->boxes[static_par_box].kind != GRAVITY_BOX_GRID &&
                tree->boxes[static_par_box].kind != GRAVITY_BOX_INLINE;
            const bool is_flow_static_par = is_block_static_par || is_inline_static_par;
            const GravityComputedStyleExt* sp_ext =
                is_flow_static_par ? box_ext(tree, static_par_box) : nullptr;
            const GravityCssWritingMode sp_wm =
                (sp_ext != nullptr) ? sp_ext->writing_mode : oof_cb_wm;
            const GravityCssDirection sp_dir =
                is_flow_static_par ? tree->boxes[static_par_box].style.direction : oof_cb_dir;
            const bool sp_vert = is_vertical_writing_mode(sp_wm);
            const GravityCssWritingMode child_wm_loc =
                (child_ext != nullptr) ? child_ext->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
            const GravityCssDirection child_dir_loc = b.style.direction;

            /* CSS Box Alignment 3 §6.1 / CSS Position 3 §3.3: for block-parent static OOF,
               justify-self: auto inherits the static parent's justify-items (inline axis only;
               align-items does not apply to block children). */
            GravityCssAlign eff_hx_al = hx_al;
            uint8_t eff_hx_fl = hx_fl;
            bool eff_h_has_self = h_has_explicit_self;
            GravityCssAlign eff_vy_al = vy_al;
            uint8_t eff_vy_fl = vy_fl;
            bool eff_v_has_self = v_has_explicit_self;
            if (is_block_static_par && sp_ext != nullptr &&
                (sp_ext->justify_items_flags & GRAVITY_ALIGN_FLAG_NORMAL) == 0U) {
                if (!sp_vert && !cand.has_justify_self) {
                    eff_hx_al = sp_ext->justify_items;
                    eff_hx_fl = sp_ext->justify_items_flags;
                    eff_h_has_self = true;
                } else if (sp_vert && !cand.has_justify_self) {
                    eff_vy_al = sp_ext->justify_items;
                    eff_vy_fl = sp_ext->justify_items_flags;
                    eff_v_has_self = true;
                }
            }

            const bool h_block_static_align =
                is_flow_static_par && !h_use_anc_center && orig_left_auto && orig_right_auto &&
                eff_h_has_self;
            const bool v_block_static_align =
                is_flow_static_par && !v_use_anc_center && orig_top_auto && orig_bottom_auto &&
                eff_v_has_self;

            float sr_x0 = b.has_static_pos ? b.static_pos_x : eff_cb.x;
            float sr_x1 = sr_x0;
            float sr_y0 = b.has_static_pos ? b.static_pos_y : eff_cb.y;
            float sr_y1 = sr_y0;
            if (is_inline_static_par && b.has_oof_align_rect) {
                sr_x0 = b.oof_align_rect.x;
                sr_x1 = b.oof_align_rect.x + b.oof_align_rect.width;
                sr_y0 = b.oof_align_rect.y;
                sr_y1 = b.oof_align_rect.y + b.oof_align_rect.height;
            } else if (is_block_static_par) {
                const GravityRect& pcb = tree->boxes[static_par_box].content_box;
                if (!sp_vert) {
                    sr_x0 = pcb.x;
                    sr_x1 = pcb.x + pcb.width;
                } else {
                    sr_y0 = pcb.y;
                    sr_y1 = pcb.y + pcb.height;
                }
            }

            float solve_cb_x = eff_cb.x;
            float solve_cb_w = eff_cb.width;
            GravityCssAlign h_static_phys = GRAVITY_ALIGN_FLEX_START;
            if (h_block_static_align) {
                h_static_phys = resolve_phys_align(
                    eff_hx_al, eff_hx_fl, ax_rev_oof(sp_wm, sp_dir, true),
                    ax_rev_oof(child_wm_loc, child_dir_loc, true));
                if (h_static_phys == GRAVITY_ALIGN_FLEX_START) {
                    solve_cb_x = sr_x0;
                    solve_cb_w = std::max(0.0F, (eff_cb.x + eff_cb.width) - sr_x0);
                } else if (h_static_phys == GRAVITY_ALIGN_FLEX_END) {
                    solve_cb_x = std::min(eff_cb.x, sr_x1);
                    solve_cb_w = std::max(0.0F, sr_x1 - solve_cb_x);
                } else {
                    const float mid = (sr_x0 + sr_x1) * kHalf;
                    const float half = std::min(std::max(0.0F, mid - eff_cb.x),
                                                std::max(0.0F, (eff_cb.x + eff_cb.width) - mid));
                    solve_cb_x = mid - half;
                    solve_cb_w = half + half;
                }
            }

            float solve_cb_y = eff_cb.y;
            float solve_cb_h = eff_cb.height;
            GravityCssAlign v_static_phys = GRAVITY_ALIGN_FLEX_START;
            if (v_block_static_align) {
                v_static_phys = resolve_phys_align(
                    eff_vy_al, eff_vy_fl, ax_rev_oof(sp_wm, sp_dir, false),
                    ax_rev_oof(child_wm_loc, child_dir_loc, false));
                if (v_static_phys == GRAVITY_ALIGN_FLEX_START) {
                    solve_cb_y = sr_y0;
                    solve_cb_h = std::max(0.0F, (eff_cb.y + eff_cb.height) - sr_y0);
                } else if (v_static_phys == GRAVITY_ALIGN_FLEX_END) {
                    solve_cb_y = std::min(eff_cb.y, sr_y1);
                    solve_cb_h = std::max(0.0F, sr_y1 - solve_cb_y);
                } else {
                    const float mid = (sr_y0 + sr_y1) * kHalf;
                    const float half = std::min(std::max(0.0F, mid - eff_cb.y),
                                                std::max(0.0F, (eff_cb.y + eff_cb.height) - mid));
                    solve_cb_y = mid - half;
                    solve_cb_h = half + half;
                }
            }

            /* Compute IMCB dimensions AFTER resolving all insets (CSS Anchor Positioning §6.2). */
            {
                const float pre_ins_l = resolve_length_px(b.style.inset.left, eff_cb.width, 0.0F);
                const float pre_ins_r = resolve_length_px(b.style.inset.right, eff_cb.width, 0.0F);
                const float pre_ins_t = resolve_length_px(b.style.inset.top, eff_cb.height, 0.0F);
                const float pre_ins_b = resolve_length_px(b.style.inset.bottom, eff_cb.height, 0.0F);
                res.imcb_w = std::max(0.0F, eff_cb.width - pre_ins_l - pre_ins_r);
                res.imcb_h = std::max(0.0F, eff_cb.height - pre_ins_t - pre_ins_b);
            }

            /* CSS Box Model §5.3 / CSS Anchor Pos §3.2: percentage padding & margins resolve
               against the containing block's inline size (height in vertical CB, width in horiz CB). */
            const float cb_inline_basis = use_pos_area ? (cb_vert_loc ? eff_cb.height : eff_cb.width)
                                                       : eff_cb.width;
            b.padding = resolve_edges_px(b.style.padding, cb_inline_basis);
            b.border = resolve_edges_px(b.style.border_width, cb_inline_basis);
            if (use_pos_area) {
                auto resolve_pct_margin = [&](GravityCssLength& ml_len) noexcept {
                    if (ml_len.unit == GRAVITY_LEN_PERCENT) {
                        ml_len = GravityCssLength{
                            GRAVITY_LEN_PX,
                            cb_inline_basis * (ml_len.value / kPosAreaPercentDenom), 0.0F};
                    }
                };
                resolve_pct_margin(b.style.margin.top);
                resolve_pct_margin(b.style.margin.right);
                resolve_pct_margin(b.style.margin.bottom);
                resolve_pct_margin(b.style.margin.left);
            }

            const float h_chrome = b.padding.left + b.padding.right + b.border.left + b.border.right;
            const float v_chrome = b.padding.top + b.padding.bottom + b.border.top + b.border.bottom;
            const bool is_bb = (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX);
            const GravityCssLength saved_w_oof = b.style.width;
            const GravityCssLength saved_h_oof = b.style.height;
            const bool h_shrink_oof =
                (b.style.width.unit == GRAVITY_LEN_AUTO || b.style.width.unit == GRAVITY_LEN_NONE) &&
                (b.style.inset.left.unit == GRAVITY_LEN_AUTO || b.style.inset.left.unit == GRAVITY_LEN_NONE) &&
                (b.style.inset.right.unit == GRAVITY_LEN_AUTO || b.style.inset.right.unit == GRAVITY_LEN_NONE);
            const bool v_def_oof =
                ((b.style.height.unit != GRAVITY_LEN_AUTO && b.style.height.unit != GRAVITY_LEN_NONE) ||
                 ((b.style.inset.top.unit != GRAVITY_LEN_AUTO && b.style.inset.top.unit != GRAVITY_LEN_NONE) &&
                  (b.style.inset.bottom.unit != GRAVITY_LEN_AUTO &&
                   b.style.inset.bottom.unit != GRAVITY_LEN_NONE)));
            const bool saved_oof_pre_h = b.oof_height_pre_resolved;
            if (h_shrink_oof && v_def_oof) {
                float p_mt = 0.0F, p_mb = 0.0F, p_ch = 0.0F;
                (void)solve_oof_axis(
                    tree, child, false, "top", "bottom", "height", "margin-top", "margin-bottom",
                    eff_cb.y, eff_cb.height, b.style.inset.top, b.style.inset.bottom,
                    b.style.height, b.style.min_height, b.style.max_height,
                    b.style.margin.top, b.style.margin.bottom, is_bb,
                    b.padding.top + b.padding.bottom, b.border.top + b.border.bottom,
                    0.0F, 0.0F, b.has_static_pos ? b.static_pos_y : eff_cb.y, nullptr, p_mt, p_mb, p_ch);
                b.style.height = GravityCssLength{GRAVITY_LEN_PX, is_bb ? (p_ch + v_chrome) : p_ch, 0.0F};
                b.oof_height_pre_resolved = true;
            }
            const IntrinsicSizes intr = compute_intrinsic_sizes(tree, child, opts, true, false);
            if (h_shrink_oof && v_def_oof) {
                b.style.height = saved_h_oof;
                b.oof_height_pre_resolved = saved_oof_pre_h;
            }

            /* For position-area / anchor-center with non-stretch alignment and auto size, size fits
               content rather than stretching to fill IMCB (CSS Anchor Positioning §3.2 / §5.1). */
            const bool h_explicit_stretch =
                cb_vert_loc ? (cand.has_align_self && cand.align_self == GRAVITY_ALIGN_STRETCH &&
                               (cand.align_self_flags & GRAVITY_ALIGN_FLAG_NORMAL) == 0U)
                            : (cand.has_justify_self && cand.justify_self == GRAVITY_ALIGN_STRETCH &&
                               (cand.justify_self_flags & GRAVITY_ALIGN_FLAG_NORMAL) == 0U);
            const bool v_explicit_stretch =
                cb_vert_loc ? (cand.has_justify_self && cand.justify_self == GRAVITY_ALIGN_STRETCH &&
                               (cand.justify_self_flags & GRAVITY_ALIGN_FLAG_NORMAL) == 0U)
                            : (cand.has_align_self && cand.align_self == GRAVITY_ALIGN_STRETCH &&
                               (cand.align_self_flags & GRAVITY_ALIGN_FLAG_NORMAL) == 0U);
            GravityCssLength solve_w_len = saved_w_oof;
            if ((use_pos_area || h_use_anc_center) && !h_explicit_stretch &&
                (solve_w_len.unit == GRAVITY_LEN_AUTO || solve_w_len.unit == GRAVITY_LEN_NONE)) {
                solve_w_len = GravityCssLength{GRAVITY_LEN_FIT_CONTENT, 0.0F, 0.0F};
            }

            float ml = 0.0F, mr = 0.0F, cw = 0.0F;
            float nx = solve_oof_axis(
                tree, child, true, "left", "right", "width", "margin-left", "margin-right",
                solve_cb_x, solve_cb_w, b.style.inset.left, b.style.inset.right, solve_w_len,
                b.style.min_width, b.style.max_width, b.style.margin.left, b.style.margin.right, is_bb,
                b.padding.left + b.padding.right, b.border.left + b.border.right,
                intr.min_content_width, intr.max_content_width, b.has_static_pos ? b.static_pos_x : solve_cb_x,
                &intr, ml, mr, cw);
            b.margin.left = ml;
            b.margin.right = mr;

            b.style.width = GravityCssLength{GRAVITY_LEN_PX, is_bb ? (cw + h_chrome) : cw, 0.0F};
            b.oof_width_pre_resolved = true;
            b.content_box = GravityRect{nx + b.padding.left + b.border.left, eff_cb.y, cw, 0.0F};

            FloatTracker oof_floats;
            const GravityCssLength oof_saved_h = tree->boxes[child].style.height;
            const bool oof_has_cs_h =
                (child_ext != nullptr &&
                 (child_ext->calc_size_mask & static_cast<uint8_t>(1U << GRAVITY_CALCSIZE_SLOT_HEIGHT)) != 0U);
            const bool oof_intr_h =
                (oof_saved_h.unit == GRAVITY_LEN_MIN_CONTENT ||
                 oof_saved_h.unit == GRAVITY_LEN_MAX_CONTENT ||
                 oof_saved_h.unit == GRAVITY_LEN_FIT_CONTENT ||
                 oof_saved_h.unit == GRAVITY_LEN_STRETCH || oof_has_cs_h);
            if (oof_intr_h) tree->boxes[child].style.height = GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F};
            layout_box_node(tree, styles, child, cw, eff_cb.height, true, opts, depth + 1U, &oof_floats, 0.0F, nullptr);
            if (oof_intr_h) tree->boxes[child].style.height = oof_saved_h;
            BoxRecord& after_measure = tree->boxes[child];
            const float intr_h = after_measure.content_box.height + v_chrome;
            const IntrinsicSizes oof_intr_h_sz{intr_h, intr_h};

            const bool oof_h_auto = (after_measure.style.height.unit == GRAVITY_LEN_AUTO ||
                                     after_measure.style.height.unit == GRAVITY_LEN_NONE);
            GravityCssLength oof_eff_h =
                (after_measure.has_intrinsic_ratio_only && oof_h_auto && cw > 0.0F &&
                 after_measure.intrinsic_hint_w > 0.0F && after_measure.intrinsic_hint_h > 0.0F)
                    ? GravityCssLength{GRAVITY_LEN_PX,
                                       is_bb ? ((cw * (after_measure.intrinsic_hint_h / after_measure.intrinsic_hint_w)) + v_chrome)
                                             : (cw * (after_measure.intrinsic_hint_h / after_measure.intrinsic_hint_w)),
                                       0.0F}
                    : after_measure.style.height;
            if ((use_pos_area || v_use_anc_center) && !v_explicit_stretch &&
                (oof_eff_h.unit == GRAVITY_LEN_AUTO || oof_eff_h.unit == GRAVITY_LEN_NONE)) {
                oof_eff_h = GravityCssLength{GRAVITY_LEN_FIT_CONTENT, 0.0F, 0.0F};
            }
            float mt = 0.0F, mb = 0.0F, ch = 0.0F;
            float ny = solve_oof_axis(
                tree, child, false, "top", "bottom", "height", "margin-top", "margin-bottom",
                solve_cb_y, solve_cb_h, after_measure.style.inset.top, after_measure.style.inset.bottom,
                oof_eff_h, after_measure.style.min_height, after_measure.style.max_height,
                after_measure.style.margin.top, after_measure.style.margin.bottom, is_bb,
                after_measure.padding.top + after_measure.padding.bottom,
                after_measure.border.top + after_measure.border.bottom, intr_h, intr_h,
                after_measure.has_static_pos ? after_measure.static_pos_y : solve_cb_y, &oof_intr_h_sz, mt, mb, ch);
            after_measure.margin.top = mt;
            after_measure.margin.bottom = mb;

            /* CSS Anchor Positioning §3.2 & §5.1 + CSS Align 3 §4.4 / §6.4: alignment inside
               position-area IMCB, standalone anchor-center, static-position block rect, and
               non-auto inset IMCB. */
            const bool h_imcb_self_align =
                !use_pos_area && !h_use_anc_center && !orig_left_auto && !orig_right_auto &&
                h_has_explicit_self &&
                cand.margin.left.unit != GRAVITY_LEN_AUTO && cand.margin.right.unit != GRAVITY_LEN_AUTO;
            const bool v_imcb_self_align =
                !use_pos_area && !v_use_anc_center && !orig_top_auto && !orig_bottom_auto &&
                v_has_explicit_self &&
                cand.margin.top.unit != GRAVITY_LEN_AUTO && cand.margin.bottom.unit != GRAVITY_LEN_AUTO;
            if (use_pos_area || h_use_anc_center || v_use_anc_center ||
                h_block_static_align || v_block_static_align ||
                h_imcb_self_align || v_imcb_self_align) {
                const float ins_l = resolve_length_px(after_measure.style.inset.left, eff_cb.width, 0.0F);
                const float ins_r = resolve_length_px(after_measure.style.inset.right, eff_cb.width, 0.0F);
                const float ins_t = resolve_length_px(after_measure.style.inset.top, eff_cb.height, 0.0F);
                const float ins_b = resolve_length_px(after_measure.style.inset.bottom, eff_cb.height, 0.0F);
                const float imx0 = eff_cb.x + ins_l;
                const float imx1 = eff_cb.x + eff_cb.width - ins_r;
                const float imy0 = eff_cb.y + ins_t;
                const float imy1 = eff_cb.y + eff_cb.height - ins_b;
                const float box_w_margin = cw + h_chrome + ml + mr;
                const float box_h_margin = ch + v_chrome + mt + mb;
                const bool is_fixed_pos = (after_measure.style.position == GRAVITY_POSITION_FIXED);

                auto align_in_imcb = [&](float s0, float s1, float cb0, float cb1,
                                         float span, float m_start, float anc_mid,
                                         uint8_t t0, uint8_t t1,
                                         bool orig_start_auto, bool orig_end_auto,
                                         bool has_explicit_align, GravityCssAlign al, uint8_t fl,
                                         bool ax_rev, bool self_rev, bool axis_root_ovf) noexcept -> float {
                    const bool is_anc_c = ((fl & GRAVITY_ALIGN_FLAG_ANCHOR_CENTER) != 0U);
                    const bool is_norm = (!has_explicit_align || (fl & GRAVITY_ALIGN_FLAG_NORMAL) != 0U);
                    const bool explicit_safe = ((fl & GRAVITY_ALIGN_FLAG_SAFE) != 0U);
                    const bool explicit_unsafe = ((fl & GRAVITY_ALIGN_FLAG_UNSAFE) != 0U);
                    const bool track_uses_anc_center =
                        (use_pos_area && is_norm && (orig_start_auto == orig_end_auto) &&
                         t0 == 0U && t1 == kPosAreaEndTrack);

                    float pos = s0;
                    if (is_anc_c) {
                        pos = has_default_anchor ? (anc_mid - span * kHalf)
                                                 : (s0 + ((s1 - s0) - span) * kHalf);
                    } else if (is_norm) {
                        if (orig_start_auto != orig_end_auto) {
                            pos = !orig_start_auto ? s0 : (s1 - span);
                        } else if (t0 == 0U && t1 == kPosAreaEndTrack) {
                            pos = anc_mid - span * kHalf;
                        } else if (t0 == 0U && t1 < kPosAreaEndTrack) {
                            pos = s1 - span;
                        } else if (t0 > 0U && t1 == kPosAreaEndTrack) {
                            pos = s0;
                        } else {
                            pos = s0 + ((s1 - s0) - span) * kHalf;
                        }
                    } else {
                        const GravityCssAlign phys = resolve_phys_align(al, fl, ax_rev, self_rev);
                        if (phys == GRAVITY_ALIGN_CENTER) {
                            pos = s0 + ((s1 - s0) - span) * kHalf;
                        } else if (phys == GRAVITY_ALIGN_FLEX_END) {
                            pos = s1 - span;
                        } else {
                            pos = s0;
                        }
                    }

                    /* CSS Align 3 §4.4 / CSS Anchor Pos §5.1: overflow alignment ('safe',
                       auto-safety for anchor-center / span-all anchor-center and position-area
                       inside scrollable/ICB containing blocks, 'unsafe'). */
                    if (!explicit_unsafe) {
                        const bool cb_is_scrollable_for_auto_safe =
                            (cb_box_id == GRAVITY_BOX_INVALID) ||
                            (cb_box_id < tree->boxes.size() &&
                             ((tree->boxes[cb_box_id].style.overflow_x != GRAVITY_OVERFLOW_VISIBLE &&
                               tree->boxes[cb_box_id].style.overflow_x != GRAVITY_OVERFLOW_CLIP) ||
                              (tree->boxes[cb_box_id].style.overflow_y != GRAVITY_OVERFLOW_VISIBLE &&
                               tree->boxes[cb_box_id].style.overflow_y != GRAVITY_OVERFLOW_CLIP)));
                        const bool is_auto_safe =
                            !explicit_safe &&
                            ((is_anc_c && has_default_anchor) ||
                             (use_pos_area && is_norm &&
                              (track_uses_anc_center || cb_is_scrollable_for_auto_safe)));
                        if (explicit_safe) {
                            if ((is_anc_c || track_uses_anc_center) && span <= (s1 - s0) + kFlowEps) {
                                pos = std::clamp(pos, s0, std::max(s0, s1 - span));
                            } else if (span <= (cb1 - cb0) + kFlowEps) {
                                pos = std::clamp(pos, cb0, std::max(cb0, cb1 - span));
                            } else {
                                pos = ax_rev ? (cb1 - span) : cb0;
                            }
                        } else if (is_auto_safe) {
                            const bool end_scrollable =
                                (cb_box_id == GRAVITY_BOX_INVALID) &&
                                (!is_fixed_pos || axis_root_ovf);
                            const float sc0 = (end_scrollable && ax_rev)
                                                  ? -std::numeric_limits<float>::infinity()
                                                  : cb0;
                            const float sc1 = (end_scrollable && !ax_rev)
                                                  ? std::numeric_limits<float>::infinity()
                                                  : cb1;
                            if ((is_anc_c || track_uses_anc_center) && span <= (s1 - s0) + kFlowEps) {
                                pos = std::clamp(pos, s0, std::max(s0, s1 - span));
                            } else if (span <= (sc1 - sc0) + kFlowEps) {
                                if (pos < sc0) pos = sc0;
                                if (pos + span > sc1) pos = sc1 - span;
                            } else {
                                pos = ax_rev ? (cb1 - span) : cb0;
                            }
                        }
                    }
                    return pos + m_start;
                };

                if (use_pos_area || h_use_anc_center || h_imcb_self_align) {
                    nx = align_in_imcb(imx0, imx1, cb.x, cb.x + cb.width, box_w_margin, ml,
                                       default_anchor.x + default_anchor.width * kHalf,
                                       cand.area.x0, cand.area.x1, orig_left_auto, orig_right_auto,
                                       hx_has, hx_al, hx_fl,
                                       ax_rev_oof(oof_cb_wm, oof_cb_dir, true),
                                       ax_rev_oof(child_wm_loc, child_dir_loc, true), root_overflows_x);
                } else if (h_block_static_align) {
                    float pos = sr_x0;
                    if (h_static_phys == GRAVITY_ALIGN_CENTER) {
                        pos = (sr_x0 + sr_x1) * kHalf - box_w_margin * kHalf;
                    } else if (h_static_phys == GRAVITY_ALIGN_FLEX_END) {
                        pos = sr_x1 - box_w_margin;
                    }
                    if ((eff_hx_fl & GRAVITY_ALIGN_FLAG_SAFE) != 0U) {
                        const bool rev_cb = ax_rev_oof(oof_cb_wm, oof_cb_dir, true);
                        if (rev_cb) pos = std::min(pos, cb.x + cb.width - box_w_margin);
                        else pos = std::max(pos, cb.x);
                    }
                    nx = pos + ml;
                }
                if (use_pos_area || v_use_anc_center || v_imcb_self_align) {
                    ny = align_in_imcb(imy0, imy1, cb.y, cb.y + cb.height, box_h_margin, mt,
                                       default_anchor.y + default_anchor.height * kHalf,
                                       cand.area.y0, cand.area.y1, orig_top_auto, orig_bottom_auto,
                                       vy_has, vy_al, vy_fl,
                                       ax_rev_oof(oof_cb_wm, oof_cb_dir, false),
                                       ax_rev_oof(child_wm_loc, child_dir_loc, false), root_overflows_y);
                } else if (v_block_static_align) {
                    float pos = sr_y0;
                    if (v_static_phys == GRAVITY_ALIGN_CENTER) {
                        pos = (sr_y0 + sr_y1) * kHalf - box_h_margin * kHalf;
                    } else if (v_static_phys == GRAVITY_ALIGN_FLEX_END) {
                        pos = sr_y1 - box_h_margin;
                    }
                    if ((eff_vy_fl & GRAVITY_ALIGN_FLAG_SAFE) != 0U) {
                        const bool rev_cb = ax_rev_oof(oof_cb_wm, oof_cb_dir, false);
                        if (rev_cb) pos = std::min(pos, cb.y + cb.height - box_h_margin);
                        else pos = std::max(pos, cb.y);
                    }
                    ny = pos + mt;
                }
            }

            /* CSS Grid §10.1 / CSS Flexbox §4.1: static-pos box alignment when both axis insets are auto */
            if (!use_pos_area && !h_use_anc_center && !v_use_anc_center &&
                after_measure.has_oof_align_rect &&
                after_measure.style.position == GRAVITY_POSITION_ABSOLUTE &&
                after_measure.parent != GRAVITY_BOX_INVALID) {
            const BoxRecord& pbox = tree->boxes[after_measure.parent];
            const GravityComputedStyleExt* pex = box_ext(tree, after_measure.parent);
            const GravityComputedStyleExt* bex = box_ext(tree, child);
            GravityCssWritingMode cb_wm = GRAVITY_WM_HORIZONTAL_TB;
            GravityCssDirection cb_dir = GRAVITY_DIRECTION_LTR;
            GravityRect safe_cb = cb;
            for (GravityBoxId anc = after_measure.parent; anc != GRAVITY_BOX_INVALID;
                 anc = tree->boxes[anc].parent) {
                const BoxRecord& ab = tree->boxes[anc];
                if (ab.style.position == GRAVITY_POSITION_STATIC &&
                    anc != 0U && tree->boxes[anc].parent != GRAVITY_BOX_INVALID) {
                    continue;
                }
                const float apx = ab.content_box.x - ab.padding.left;
                const float apy = ab.content_box.y - ab.padding.top;
                const float apw = ab.content_box.width + ab.padding.left + ab.padding.right;
                const float aph = ab.content_box.height + ab.padding.top + ab.padding.bottom;
                const GravityComputedStyleExt* aex = box_ext(tree, anc);
                cb_wm = (aex != nullptr) ? aex->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
                cb_dir = ab.style.direction;
                if (ab.style.position != GRAVITY_POSITION_STATIC) {
                    safe_cb = GravityRect{apx, apy, apw, aph};
                }
                break;
            }
            auto axis_rev = [](GravityCssWritingMode wm, GravityCssDirection dir,
                               bool horiz_axis) noexcept -> bool {
                const bool rtl = (dir == GRAVITY_DIRECTION_RTL);
                const bool vert = is_vertical_writing_mode(wm);
                if (horiz_axis) return vert ? is_vertical_rl_order(wm) : rtl;
                return vert ? ((wm == GRAVITY_WM_SIDEWAYS_LR) ? !rtl : rtl) : false;
            };
            const GravityRect& ar = after_measure.oof_align_rect;
            const bool h_auto_insets =
                (after_measure.style.inset.left.unit == GRAVITY_LEN_AUTO ||
                 after_measure.style.inset.left.unit == GRAVITY_LEN_NONE) &&
                (after_measure.style.inset.right.unit == GRAVITY_LEN_AUTO ||
                 after_measure.style.inset.right.unit == GRAVITY_LEN_NONE);
            const bool v_auto_insets =
                (after_measure.style.inset.top.unit == GRAVITY_LEN_AUTO ||
                 after_measure.style.inset.top.unit == GRAVITY_LEN_NONE) &&
                (after_measure.style.inset.bottom.unit == GRAVITY_LEN_AUTO ||
                 after_measure.style.inset.bottom.unit == GRAVITY_LEN_NONE);
            const float box_tot_w =
                cw + after_measure.padding.left + after_measure.padding.right +
                after_measure.border.left + after_measure.border.right + ml + mr;
            const float box_tot_h =
                ch + after_measure.padding.top + after_measure.padding.bottom +
                after_measure.border.top + after_measure.border.bottom + mt + mb;
            auto align_axis = [](float ar_start, float ar_span, float item_span, float start_m,
                                 float cb_min, float cb_max, bool cb_axis_rev, bool align_axis_rev,
                                 GravityCssAlign align, uint8_t flags,
                                 bool lr_axis_supported) noexcept -> float {
                GravityCssAlign eff = align;
                if ((flags & GRAVITY_ALIGN_FLAG_PHYSICAL_LR) != 0U && !lr_axis_supported) {
                    /* CSS Box Alignment: left/right fall back to start when unsupported on axis */
                    eff = GRAVITY_ALIGN_FLEX_START;
                }
                if (eff == GRAVITY_ALIGN_SPACE_BETWEEN) eff = GRAVITY_ALIGN_FLEX_START;
                else if (eff == GRAVITY_ALIGN_SPACE_AROUND || eff == GRAVITY_ALIGN_SPACE_EVENLY) {
                    eff = GRAVITY_ALIGN_CENTER;
                } else if (eff == GRAVITY_ALIGN_BASELINE) {
                    eff = (flags & GRAVITY_ALIGN_FLAG_LAST_BASELINE) ? GRAVITY_ALIGN_FLEX_END
                                                                     : GRAVITY_ALIGN_FLEX_START;
                } else if (eff == GRAVITY_ALIGN_STRETCH) {
                    eff = GRAVITY_ALIGN_FLEX_START;
                }
                const bool use_rev = ((flags & GRAVITY_ALIGN_FLAG_PHYSICAL_LR) != 0U)
                                         ? (lr_axis_supported ? false : cb_axis_rev)
                                         : align_axis_rev;
                const bool is_safe = ((flags & GRAVITY_ALIGN_FLAG_SAFE) != 0U);
                if (is_safe && eff == GRAVITY_ALIGN_CENTER) {
                    const float ar_mid = ar_start + ar_span * kHalf;
                    const float room = std::min(std::max(0.0F, ar_mid - cb_min),
                                                std::max(0.0F, cb_max - ar_mid));
                    const float h = std::min(item_span * kHalf, room);
                    const float w0 = ar_mid - h;
                    const float w1 = ar_mid + h;
                    float pos = w0;
                    if (item_span > (w1 - w0) + kFlowEps) {
                        pos = use_rev ? (w1 - item_span) : w0;
                        if (cb_axis_rev) pos = std::min(pos, cb_max - item_span);
                        else pos = std::max(pos, cb_min);
                    }
                    return pos + start_m;
                }
                float free_sp = ar_span - item_span;
                GravityCssAlign phys_eff = eff;
                if (use_rev) {
                    if (phys_eff == GRAVITY_ALIGN_FLEX_START) phys_eff = GRAVITY_ALIGN_FLEX_END;
                    else if (phys_eff == GRAVITY_ALIGN_FLEX_END) phys_eff = GRAVITY_ALIGN_FLEX_START;
                }
                float pos = ar_start;
                if (phys_eff == GRAVITY_ALIGN_CENTER) pos = ar_start + free_sp * kHalf;
                else if (phys_eff == GRAVITY_ALIGN_FLEX_END) pos = ar_start + free_sp;
                if (is_safe) {
                    if (use_rev) {
                        if (pos + item_span > cb_max) pos = cb_max - item_span;
                    } else {
                        if (pos < cb_min) pos = cb_min;
                    }
                }
                return pos + start_m;
            };
            const GravityCssWritingMode p_wm = (pex != nullptr) ? pex->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
            const GravityCssWritingMode c_wm = (bex != nullptr) ? bex->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
            const bool p_vert = is_vertical_writing_mode(p_wm);
            const GravityCssDirection p_dir = pbox.style.direction;
            const GravityCssDirection c_dir = after_measure.style.direction;
            const bool cb_h_rev = axis_rev(cb_wm, cb_dir, true);
            const bool cb_v_rev = axis_rev(cb_wm, cb_dir, false);
            if (pbox.kind == GRAVITY_BOX_GRID) {
                const GravityCssAlign j_a =
                    (bex != nullptr && bex->has_justify_self)
                        ? bex->justify_self
                        : (pex != nullptr ? pex->justify_items : GRAVITY_ALIGN_STRETCH);
                const uint8_t j_f =
                    (bex != nullptr && bex->has_justify_self)
                        ? bex->justify_self_flags
                        : (pex != nullptr ? pex->justify_items_flags
                                          : static_cast<uint8_t>(GRAVITY_ALIGN_FLAG_NORMAL));
                const GravityCssAlign a_a =
                    after_measure.style.has_align_self ? after_measure.style.align_self
                                                       : pbox.style.align_items;
                const uint8_t a_f =
                    after_measure.style.has_align_self
                        ? (bex != nullptr ? bex->align_self_flags : 0U)
                        : (pex != nullptr ? pex->align_items_flags
                                          : static_cast<uint8_t>(GRAVITY_ALIGN_FLAG_NORMAL));
                const GravityCssAlign hx_a = p_vert ? a_a : j_a;
                const uint8_t hx_f = p_vert ? a_f : j_f;
                const GravityCssAlign vy_a = p_vert ? j_a : a_a;
                const uint8_t vy_f = p_vert ? j_f : a_f;
                if (h_auto_insets) {
                    const bool ax_rev =
                        (hx_f & GRAVITY_ALIGN_FLAG_SELF_DIR) ? axis_rev(c_wm, c_dir, true)
                                                             : axis_rev(p_wm, p_dir, true);
                    nx = align_axis(ar.x, ar.width, box_tot_w, ml, safe_cb.x,
                                    safe_cb.x + safe_cb.width, cb_h_rev, ax_rev, hx_a, hx_f, true);
                }
                if (v_auto_insets) {
                    const bool ax_rev =
                        (vy_f & GRAVITY_ALIGN_FLAG_SELF_DIR) ? axis_rev(c_wm, c_dir, false)
                                                             : axis_rev(p_wm, p_dir, false);
                    ny = align_axis(ar.y, ar.height, box_tot_h, mt, safe_cb.y,
                                    safe_cb.y + safe_cb.height, cb_v_rev, ax_rev, vy_a, vy_f, p_vert);
                }
            } else if (pbox.kind == GRAVITY_BOX_FLEX) {
                const bool raw_is_row = (pbox.style.flex_direction == GRAVITY_FLEX_ROW ||
                                         pbox.style.flex_direction == GRAVITY_FLEX_ROW_REVERSE);
                const bool raw_is_rev = (pbox.style.flex_direction == GRAVITY_FLEX_ROW_REVERSE ||
                                         pbox.style.flex_direction == GRAVITY_FLEX_COLUMN_REVERSE);
                const bool is_row_flex = (p_vert != raw_is_row);
                const bool base_main_rev = axis_rev(p_wm, p_dir, is_row_flex);
                const bool base_cross_rev = axis_rev(p_wm, p_dir, !is_row_flex);
                const bool phys_main_rev = (base_main_rev != raw_is_rev);
                const bool phys_cross_rev = (base_cross_rev != is_flex_wrap_reverse(pbox.style.flex_wrap));
                const uint8_t j_f = (pex != nullptr) ? pex->justify_content_flags : 0U;
                const GravityCssAlign cross_a =
                    after_measure.style.has_align_self ? after_measure.style.align_self
                                                       : pbox.style.align_items;
                const uint8_t a_f =
                    after_measure.style.has_align_self
                        ? (bex != nullptr ? bex->align_self_flags : 0U)
                        : (pex != nullptr ? pex->align_items_flags : 0U);
                const bool cb_vert_flex = is_vertical_writing_mode(cb_wm);
                const bool p_vert_flex = is_vertical_writing_mode(p_wm);
                const bool ortho_outer_cb = (cb_vert_flex != p_vert_flex) &&
                                            (std::fabs(ar.x - cb.x) > kFlowEps ||
                                             std::fabs(ar.width - cb.width) > kFlowEps);
                if (h_auto_insets) {
                    const bool h_is_main = is_row_flex;
                    const GravityCssAlign ha = h_is_main ? pbox.style.justify_content : cross_a;
                    uint8_t hf = h_is_main ? j_f : a_f;
                    if (ortho_outer_cb && !h_is_main) {
                        hf = static_cast<uint8_t>(hf & ~GRAVITY_ALIGN_FLAG_SAFE);
                    }
                    const bool ax_rev =
                        (hf & GRAVITY_ALIGN_FLAG_SELF_DIR)
                            ? axis_rev(c_wm, c_dir, true)
                            : (((hf & GRAVITY_ALIGN_FLAG_LOGICAL_START_END) != 0U ||
                                ha == GRAVITY_ALIGN_BASELINE)
                                   ? (h_is_main ? base_main_rev : base_cross_rev)
                                   : (h_is_main ? phys_main_rev : phys_cross_rev));
                    nx = align_axis(ar.x, ar.width, box_tot_w, ml, cb.x, cb.x + cb.width, cb_h_rev, ax_rev,
                                    ha, hf, true);
                    if (ortho_outer_cb && h_is_main && ax_rev != cb_h_rev && !cb_h_rev &&
                        nx < cb.x + ml) {
                        nx = cb.x + ml;
                    }
                }
                if (v_auto_insets) {
                    const bool v_is_main = !is_row_flex;
                    const GravityCssAlign va = v_is_main ? pbox.style.justify_content : cross_a;
                    uint8_t vf = v_is_main ? j_f : a_f;
                    if (ortho_outer_cb && !v_is_main) {
                        vf = static_cast<uint8_t>(vf & ~GRAVITY_ALIGN_FLAG_SAFE);
                    }
                    const bool ax_rev =
                        (vf & GRAVITY_ALIGN_FLAG_SELF_DIR)
                            ? axis_rev(c_wm, c_dir, false)
                            : (((vf & GRAVITY_ALIGN_FLAG_LOGICAL_START_END) != 0U ||
                                va == GRAVITY_ALIGN_BASELINE)
                                   ? (v_is_main ? base_main_rev : base_cross_rev)
                                   : (v_is_main ? phys_main_rev : phys_cross_rev));
                    const bool v_lr_sup = (p_vert && (v_is_main == raw_is_row));
                    ny = align_axis(ar.y, ar.height, box_tot_h, mt, cb.y, cb.y + cb.height, cb_v_rev, ax_rev,
                                    va, vf, v_lr_sup);
                }
            }
        }

            if (commit_layout && std::fabs(ch - after_measure.content_box.height) > 0.1F) {
                after_measure.style.height = GravityCssLength{GRAVITY_LEN_PX, is_bb ? (ch + v_chrome) : ch, 0.0F};
                after_measure.content_box.x = nx + after_measure.padding.left + after_measure.border.left;
                after_measure.content_box.y = ny + after_measure.padding.top + after_measure.border.top;
                FloatTracker oof_floats_relayout;
                layout_box_node(tree, styles, child, cw, ch, true, opts, depth + 1U, &oof_floats_relayout, 0.0F, nullptr);
                tree->boxes[child].content_box.height = ch;
                update_border_box_from_content(tree->boxes[child]);
            }
            const float border_w = cw + h_chrome;
            const float border_h = ch + v_chrome;
            const float m_left = nx - ml;
            const float m_right = nx + border_w + mr;
            const float m_top = ny - mt;
            const float m_bottom = ny + border_h + mb;
            constexpr float kFitEps = 0.05F;
            res.nx = nx;
            res.ny = ny;
            res.cw = cw;
            res.ch = ch;
            res.ml = ml;
            res.mr = mr;
            res.mt = mt;
            res.mb = mb;
            res.fits_cb = (m_left >= cb.x - kFitEps) &&
                          (m_right <= cb.x + cb.width + kFitEps) &&
                          (m_top >= cb.y - kFitEps) &&
                          (m_bottom <= cb.y + cb.height + kFitEps);
            if (commit_layout) {
                BoxRecord& final_b = tree->boxes[child];
                final_b.style.inset = saved_inset;
                final_b.style.margin = saved_margin;
                final_b.style.width = saved_w;
                final_b.style.height = saved_h;
                final_b.style.min_width = saved_min_w;
                final_b.style.max_width = saved_max_w;
                final_b.style.min_height = saved_min_h;
                final_b.style.max_height = saved_max_h;
                final_b.style.has_align_self = saved_has_align_self;
                final_b.style.align_self = saved_align_self;
                shift_box_subtree(tree, child, nx - final_b.border_box.x, ny - final_b.border_box.y);
            }
            return res;
        };

        const GravityCssPositionTryCandidate base_cand = make_base_candidate();
        constexpr size_t kMaxPosTryCandidates = 32U;
        GravityCssPositionTryCandidate fallbacks[kMaxPosTryCandidates]{};
        GravityCssPositionTryOrder try_order = GRAVITY_POS_TRY_ORDER_NORMAL;
        const size_t fb_count =
            (styles != nullptr && child_dom_node != GRAVITY_NODE_INVALID)
                ? gravity_css_build_position_try_candidates(styles, child_dom_node, oof_cb_wm, oof_cb_dir,
                                                            fallbacks, kMaxPosTryCandidates, &try_order)
                : 0U;

        OofEvalResult final_res = evaluate_candidate(base_cand, fb_count == 0U, true);
        if (fb_count > 0U) {
            if (try_order == GRAVITY_POS_TRY_ORDER_NORMAL) {
                size_t chosen_idx = fb_count; /* fb_count => base */
                if (!final_res.fits_cb) {
                    for (size_t fi = 0U; fi < fb_count; ++fi) {
                        const OofEvalResult r = evaluate_candidate(fallbacks[fi], false, false);
                        if (r.fits_cb) {
                            chosen_idx = fi;
                            break;
                        }
                    }
                }
                if (chosen_idx < fb_count) {
                    final_res = evaluate_candidate(fallbacks[chosen_idx], true, false);
                } else {
                    final_res = evaluate_candidate(base_cand, true, true);
                }
            } else {
                const bool cb_vert_ord = is_vertical_writing_mode(oof_cb_wm);
                auto order_metric = [&](const OofEvalResult& r) noexcept -> float {
                    if (try_order == GRAVITY_POS_TRY_ORDER_MOST_WIDTH) return r.imcb_w;
                    if (try_order == GRAVITY_POS_TRY_ORDER_MOST_HEIGHT) return r.imcb_h;
                    if (try_order == GRAVITY_POS_TRY_ORDER_MOST_BLOCK_SIZE) {
                        return cb_vert_ord ? r.imcb_w : r.imcb_h;
                    }
                    return cb_vert_ord ? r.imcb_h : r.imcb_w;
                };
                size_t best_idx = fb_count;
                float best_metric = final_res.fits_cb ? order_metric(final_res) : kUnsetSizeSentinelPx;
                bool any_fit = final_res.fits_cb;
                for (size_t fi = 0U; fi < fb_count; ++fi) {
                    const OofEvalResult r = evaluate_candidate(fallbacks[fi], false, false);
                    if (r.fits_cb) {
                        const float m = order_metric(r);
                        if (!any_fit || m > best_metric) {
                            any_fit = true;
                            best_metric = m;
                            best_idx = fi;
                        }
                    }
                }
                if (best_idx < fb_count) {
                    final_res = evaluate_candidate(fallbacks[best_idx], true, false);
                } else {
                    final_res = evaluate_candidate(base_cand, true, true);
                }
            }
        }

        /* CSS Anchor Positioning §4: position-visibility strong hiding (and nested propagation). */
        bool ancestor_strongly_hidden = false;
        for (GravityBoxId anc = tree->boxes[child].parent; anc != GRAVITY_BOX_INVALID;
             anc = tree->boxes[anc].parent) {
            if (strongly_hidden_boxes.contains(anc)) {
                ancestor_strongly_hidden = true;
                break;
            }
        }
        const uint8_t vis_flags =
            (styles != nullptr && child_query_node != GRAVITY_NODE_INVALID)
                ? gravity_css_position_visibility_flags(styles, child_query_node, child_pseudo_kind)
                : 0U;
        const bool hide_no_overflow =
            ((vis_flags & kPosVisNoOverflow) != 0U) && !final_res.fits_cb;
        const bool hide_anchor_valid =
            ((vis_flags & kPosVisAnchorsValid) != 0U) &&
            final_res.used_default_anchor && !final_res.has_default_anchor;
        const bool hide_anchor_visible =
            ((vis_flags & kPosVisAnchorsVisible) != 0U) &&
            final_res.has_default_anchor &&
            final_res.default_anchor_box != GRAVITY_BOX_INVALID &&
            final_res.default_anchor_box < tree->boxes.size() &&
            tree->boxes[final_res.default_anchor_box].style.visibility != GRAVITY_VISIBILITY_VISIBLE;
        if (ancestor_strongly_hidden || hide_no_overflow || hide_anchor_valid || hide_anchor_visible) {
            strongly_hidden_boxes.insert(child);
            std::vector<GravityBoxId> hide_stk{child};
            while (!hide_stk.empty()) {
                const GravityBoxId hid = hide_stk.back();
                hide_stk.pop_back();
                if (hid == GRAVITY_BOX_INVALID || hid >= tree->boxes.size()) continue;
                tree->boxes[hid].style.visibility = GRAVITY_VISIBILITY_HIDDEN;
                for (GravityBoxId hch = tree->boxes[hid].first_child; hch != GRAVITY_BOX_INVALID;
                     hch = tree->boxes[hch].next_sibling) {
                    hide_stk.push_back(hch);
                }
            }
        }

        if (const auto ait = box_to_anchor_idx.find(child); ait != box_to_anchor_idx.end()) {
            anchor_entries[ait->second].border_box = tree->boxes[child].border_box;
            anchor_entries[ait->second].is_laid_out = true;
        }
        /* Refresh in-flow anchors inside this newly positioned OOF container so subsequent
           OOF descendants see their real final border_box rather than pre-layout zeroes. */
        std::vector<GravityBoxId> anc_stk;
        for (GravityBoxId ch = tree->boxes[child].first_child; ch != GRAVITY_BOX_INVALID;
             ch = tree->boxes[ch].next_sibling) {
            anc_stk.push_back(ch);
        }
        while (!anc_stk.empty()) {
            const GravityBoxId cur_id = anc_stk.back();
            anc_stk.pop_back();
            const BoxRecord& cur_b = tree->boxes[cur_id];
            if (is_out_of_flow(cur_b) || cur_b.style.display == GRAVITY_DISPLAY_NONE) continue;
            if (const auto cit = box_to_anchor_idx.find(cur_id); cit != box_to_anchor_idx.end()) {
                anchor_entries[cit->second].border_box = cur_b.border_box;
                anchor_entries[cit->second].is_laid_out = true;
            }
            for (GravityBoxId gch = cur_b.first_child; gch != GRAVITY_BOX_INVALID;
                 gch = tree->boxes[gch].next_sibling) {
                anc_stk.push_back(gch);
            }
        }
    }
}

void apply_sticky_offsets(GravityLayoutTree* tree,
                          GravityBoxId container,
                          float content_x,
                          float content_y,
                          float content_width,
                          float content_height,
                          float out_used_height,
                          const GravityLayoutOptions& opts) noexcept;

namespace {

void layout_block_children_impl(GravityLayoutTree* tree,
                                const GravityStyleTree* styles,
                                GravityBoxId container,
                                float content_x,
                                float content_y,
                                float content_width,
                                float content_height,
                                bool has_definite_height,
                                const GravityLayoutOptions& opts,
                                size_t depth,
                                FloatTracker* bfc_floats,
                                float& out_used_height,
                                CollapsedBlockOutcome* out_outcome,
                                float* out_used_width,
                                bool vert_budget_is_shrink) {
    FloatTracker local_floats;
    FloatTracker* active_floats = bfc_floats != nullptr ? bfc_floats : &local_floats;
    const GravityCssDirection cont_dir = tree->boxes[container].style.direction;
    const GravityNodeId cont_dom_node = tree->boxes[container].dom_node;
    const bool cont_bfc = establishes_bfc(tree, tree->boxes[container]);
    const float cont_pad_top = tree->boxes[container].padding.top;
    const float cont_brd_top = tree->boxes[container].border.top;
    const float cont_pad_bottom = tree->boxes[container].padding.bottom;
    const float cont_brd_bottom = tree->boxes[container].border.bottom;
    const GravityComputedStyleExt* cont_ext = box_ext(tree, container);
    const GravityCssWritingMode cont_wm =
        (cont_ext != nullptr) ? cont_ext->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
    const uint8_t cont_mt_mask =
        (styles != nullptr && cont_dom_node != GRAVITY_NODE_INVALID)
            ? gravity_css_margin_trim_mask_for_node(styles, cont_dom_node)
            : 0U;
    const bool trim_block_start = (cont_mt_mask & kMarginTrimBlockStart) != 0U;
    const bool trim_block_end = (cont_mt_mask & kMarginTrimBlockEnd) != 0U;
    if (is_vertical_writing_mode(cont_wm)) {
        const bool vert_rl = is_vertical_rl_order(cont_wm);
        const float eff_il_h = (has_definite_height && content_height >= 0.0F)
                                   ? content_height
                                   : (opts.viewport_height_px > 0.0F
                                          ? opts.viewport_height_px
                                          : static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT));
        const float cont_pad_bs = vert_rl ? tree->boxes[container].padding.right : tree->boxes[container].padding.left;
        const float cont_brd_bs = vert_rl ? tree->boxes[container].border.right : tree->boxes[container].border.left;
        const float cont_pad_be = vert_rl ? tree->boxes[container].padding.left : tree->boxes[container].padding.right;
        const float cont_brd_be = vert_rl ? tree->boxes[container].border.left : tree->boxes[container].border.right;
        const bool cont_has_def_bw =
            (tree->boxes[container].style.width.unit != GRAVITY_LEN_AUTO &&
             tree->boxes[container].style.width.unit != GRAVITY_LEN_NONE);
        const bool allow_start_parent_collapse =
            !cont_bfc && cont_pad_bs == 0.0F && cont_brd_bs == 0.0F && !trim_block_start;
        const bool allow_end_parent_collapse =
            !cont_bfc && cont_pad_be == 0.0F && cont_brd_be == 0.0F && !cont_has_def_bw && !trim_block_end;
        float cur_bx = vert_rl ? (content_x + content_width) : content_x;
        float used_block_w = 0.0F;
        float max_il_h = 0.0F;
        float pending_mb = 0.0F;
        bool has_prev = false;
        bool vert_saw_inline = false;
        bool vert_has_non_self_child = false;
        bool vert_at_block_start = true;
        float first_child_start_margin = 0.0F;
        bool vert_collapsed_with_first = false;
        std::vector<GravityBoxId> pending_il;
        auto clear_vert_floats_x = [&](GravityCssClear clr, float base_x) noexcept -> float {
            if (clr == GRAVITY_CLEAR_NONE || active_floats == nullptr) return base_x;
            float x = base_x;
            for (const FloatRect& af : active_floats->floats) {
                if (af.box_id == GRAVITY_BOX_INVALID ||
                    tree->boxes[af.box_id].parent != container) {
                    continue;
                }
                const bool match = (clr == GRAVITY_CLEAR_BOTH) ||
                                   (clr == GRAVITY_CLEAR_LEFT && af.side == GRAVITY_FLOAT_LEFT) ||
                                   (clr == GRAVITY_CLEAR_RIGHT && af.side == GRAVITY_FLOAT_RIGHT);
                if (!match) continue;
                if (vert_rl) x = std::min(x, af.x);
                else x = std::max(x, af.x + af.width);
            }
            return x;
        };
        auto flush_vert_inline = [&]() {
            if (pending_il.empty()) return;
            const float step = pending_mb;
            pending_mb = 0.0F;
            has_prev = false;
            vert_saw_inline = true;
            vert_has_non_self_child = true;
            vert_at_block_start = false;
            cur_bx += vert_rl ? -step : step;
            used_block_w += step;
            float run_y = content_y;
            float run_w = 0.0F;
            const float run_avail_w =
                vert_rl ? std::max(0.0F, cur_bx - content_x)
                        : std::max(0.0F, (content_x + content_width) - cur_bx);
            const float run_x = vert_rl ? (cur_bx - run_avail_w) : cur_bx;
            layout_inline_run_boxes_impl(tree, styles, pending_il, *active_floats, run_x, run_y,
                                         run_avail_w, tree->boxes[container].style.text_align,
                                         tree->boxes[container].style.direction, opts, depth, container,
                                         eff_il_h, has_definite_height, &run_w, vert_budget_is_shrink);
            cur_bx += vert_rl ? -run_w : run_w;
            used_block_w += run_w;
            max_il_h = std::max(max_il_h, std::max(0.0F, run_y - content_y));
            pending_il.clear();
        };
        for (GravityBoxId ch = tree->boxes[container].first_child;
             ch != GRAVITY_BOX_INVALID;
             ch = tree->boxes[ch].next_sibling) {
            const BoxRecord& cb = tree->boxes[ch];
            if (cb.pseudo_kind == kSyntheticOutsideMarkerPseudoKind) continue;
            if (is_out_of_flow(cb)) {
                const GravityComputedStyleExt* oex = box_ext(tree, ch);
                const bool hyp_inline = (oex != nullptr && oex->was_inline_display);
                if (!pending_il.empty() || hyp_inline) {
                    pending_il.push_back(ch);
                    if (!tree->boxes[ch].oof_queued) {
                        tree->boxes[ch].oof_queued = true;
                        tree->deferred_oof_boxes.push_back(ch);
                    }
                    continue;
                }
                flush_vert_inline();
                const bool cont_rtl = (cont_dir == GRAVITY_DIRECTION_RTL);
                const float oof_bx = has_prev ? (vert_rl ? (cur_bx - pending_mb) : (cur_bx + pending_mb)) : cur_bx;
                tree->boxes[ch].static_pos_x = oof_bx;
                tree->boxes[ch].static_pos_y = cont_rtl ? (content_y + eff_il_h) : content_y;
                tree->boxes[ch].static_pos_from_right = vert_rl;
                tree->boxes[ch].static_pos_from_bottom = cont_rtl;
                tree->boxes[ch].has_static_pos = true;
                if (!tree->boxes[ch].oof_queued) {
                    tree->boxes[ch].oof_queued = true;
                    tree->deferred_oof_boxes.push_back(ch);
                }
                continue;
            }
            const bool is_blk = !is_inline_display(cb.style.display) && cb.kind != GRAVITY_BOX_TEXT;
            if (!is_blk && cb.style.float_mode == GRAVITY_FLOAT_NONE) {
                pending_il.push_back(ch);
                continue;
            }
            flush_vert_inline();
            const BoxRecord& cb_post = tree->boxes[ch];
            const bool is_first_vflow = !has_prev && !vert_saw_inline;
            const bool child_def_w =
                (cb_post.style.width.unit != GRAVITY_LEN_AUTO && cb_post.style.width.unit != GRAVITY_LEN_NONE);
            const float vert_child_pct_h = has_definite_height ? content_height : -1.0F;
            CollapsedBlockOutcome vchild_out{};
            layout_box_node(tree, styles, ch, content_width, vert_child_pct_h, child_def_w, opts,
                            depth + 1U, active_floats, 0.0F, &vchild_out);
            const BoxRecord& updated = tree->boxes[ch];
            if (updated.style.float_mode != GRAVITY_FLOAT_NONE) {
                const float fw = updated.border_box.width + updated.margin.left + updated.margin.right;
                const float fh = updated.border_box.height + updated.margin.top + updated.margin.bottom;
                const bool float_bottom =
                    (cont_wm == GRAVITY_WM_SIDEWAYS_LR)
                        ? (updated.style.float_mode == GRAVITY_FLOAT_LEFT)
                        : (updated.style.float_mode == GRAVITY_FLOAT_RIGHT);
                float col_anchor = has_prev ? (vert_rl ? (cur_bx - pending_mb) : (cur_bx + pending_mb)) : cur_bx;
                col_anchor = clear_vert_floats_x(updated.style.clear_mode, col_anchor);
                auto find_vband = [&](float cx_anchor, float& out_lo, float& out_hi) {
                    out_lo = content_y;
                    out_hi = content_y + eff_il_h;
                    if (active_floats == nullptr) return;
                    const float x0 = vert_rl ? (cx_anchor - fw) : cx_anchor;
                    const float x1 = x0 + fw;
                    for (const FloatRect& af : active_floats->floats) {
                        if (af.box_id == GRAVITY_BOX_INVALID ||
                            tree->boxes[af.box_id].parent != container) {
                            continue;
                        }
                        if (af.x + af.width <= x0 + kFlowEps || af.x >= x1 - kFlowEps) continue;
                        const bool af_bot =
                            (cont_wm == GRAVITY_WM_SIDEWAYS_LR)
                                ? (af.side == GRAVITY_FLOAT_LEFT)
                                : (af.side == GRAVITY_FLOAT_RIGHT);
                        if (af_bot) out_hi = std::min(out_hi, af.y);
                        else out_lo = std::max(out_lo, af.y + af.height);
                    }
                };
                float lo_y = content_y;
                float hi_y = content_y + eff_il_h;
                find_vband(col_anchor, lo_y, hi_y);
                while (active_floats != nullptr && fh > (hi_y - lo_y) + kFlowEps &&
                       (hi_y - lo_y) < eff_il_h - kFlowEps) {
                    float next_x = vert_rl ? -std::numeric_limits<float>::infinity()
                                           : std::numeric_limits<float>::infinity();
                    const float x0 = vert_rl ? (col_anchor - fw) : col_anchor;
                    const float x1 = x0 + fw;
                    for (const FloatRect& af : active_floats->floats) {
                        if (af.box_id == GRAVITY_BOX_INVALID ||
                            tree->boxes[af.box_id].parent != container) {
                            continue;
                        }
                        if (af.x + af.width <= x0 + kFlowEps || af.x >= x1 - kFlowEps) continue;
                        if (vert_rl) next_x = std::max(next_x, af.x);
                        else next_x = std::min(next_x, af.x + af.width);
                    }
                    if (!std::isfinite(next_x) ||
                        (vert_rl ? (next_x >= col_anchor - kFlowEps) : (next_x <= col_anchor + kFlowEps))) {
                        break;
                    }
                    col_anchor = next_x;
                    find_vband(col_anchor, lo_y, hi_y);
                }
                const float fy = float_bottom ? (hi_y - fh) : lo_y;
                const float fx = vert_rl ? (col_anchor - fw) : col_anchor;
                shift_box_subtree(tree, ch, (fx + updated.margin.left) - updated.border_box.x,
                                  (fy + updated.margin.top) - updated.border_box.y);
                if (active_floats != nullptr) {
                    active_floats->floats.push_back(
                        FloatRect{fx, fy, fw, fh, updated.style.float_mode, ch, cur_bx});
                }
                if (cont_bfc) {
                    const float float_il_h =
                        float_bottom ? fh : std::max(0.0F, (fy + fh) - content_y);
                    max_il_h = std::max(max_il_h, float_il_h);
                }
                const float float_blk_w = vert_rl ? ((content_x + content_width) - fx) : ((fx + fw) - content_x);
                used_block_w = std::max(used_block_w, float_blk_w);
                continue;
            }
            if (updated.style.clear_mode != GRAVITY_CLEAR_NONE) {
                const float clr_x = clear_vert_floats_x(updated.style.clear_mode, cur_bx);
                if (vert_rl ? (clr_x < cur_bx - kFlowEps) : (clr_x > cur_bx + kFlowEps)) {
                    const float cleared_delta = std::fabs(clr_x - cur_bx);
                    cur_bx = clr_x;
                    used_block_w += cleared_delta;
                    pending_mb = 0.0F;
                    has_prev = false;
                }
            }
            const GravityComputedStyleExt* ch_vex = box_ext(tree, ch);
            const bool same_vflow =
                (ch_vex != nullptr && is_vertical_writing_mode(ch_vex->writing_mode) &&
                 is_vertical_rl_order(ch_vex->writing_mode) == vert_rl);
            float m_start = vert_rl ? updated.margin.right : updated.margin.left;
            float m_end = vert_rl ? updated.margin.left : updated.margin.right;
            if (same_vflow && vchild_out.collapsed_top_with_first_child) {
                m_start = collapse_margin_pair(m_start, vchild_out.top_collapsed_margin);
            }
            if (same_vflow && vchild_out.collapsed_bottom_with_last_child) {
                m_end = collapse_margin_pair(m_end, vchild_out.bottom_collapsed_margin);
            }
            const float bw = updated.border_box.width;
            const bool vert_self_collapsing =
                (same_vflow && vchild_out.is_self_collapsing) ||
                (bw <= kFlowEps && !establishes_bfc(tree, updated) &&
                 updated.padding.left == 0.0F && updated.padding.right == 0.0F &&
                 updated.border.left == 0.0F && updated.border.right == 0.0F &&
                 updated.first_child == GRAVITY_BOX_INVALID);
            if (vert_self_collapsing) {
                const float m_self = (trim_block_start && vert_at_block_start)
                                         ? 0.0F
                                         : collapse_margin_pair(m_start, m_end);
                const float step_self = has_prev ? collapse_margin_pair(pending_mb, m_self) : m_self;
                const float hyp_bx = vert_rl ? (cur_bx - step_self) : (cur_bx + step_self);
                float vsc_rel_dx = 0.0F;
                float vsc_rel_dy = 0.0F;
                if (updated.style.position == GRAVITY_POSITION_RELATIVE) {
                    compute_relative_inset_offset(
                        tree, ch, content_width, has_definite_height ? content_height : eff_il_h,
                        cont_dir == GRAVITY_DIRECTION_RTL, vsc_rel_dx, vsc_rel_dy);
                }
                shift_box_subtree(tree, ch, (hyp_bx + vsc_rel_dx) - updated.border_box.x,
                                  (content_y + updated.margin.top + vsc_rel_dy) - updated.border_box.y);
                if (trim_block_start && vert_at_block_start) {
                    pending_mb = 0.0F;
                } else if (is_first_vflow && allow_start_parent_collapse) {
                    first_child_start_margin =
                        vert_collapsed_with_first ? collapse_margin_pair(first_child_start_margin, m_self)
                                                  : m_self;
                    vert_collapsed_with_first = true;
                } else {
                    pending_mb = has_prev ? collapse_margin_pair(pending_mb, m_self) : m_self;
                    has_prev = true;
                }
                continue;
            }
            float step_x = m_start;
            if (trim_block_start && vert_at_block_start) {
                step_x = 0.0F;
            } else if (is_first_vflow && allow_start_parent_collapse) {
                first_child_start_margin =
                    vert_collapsed_with_first ? collapse_margin_pair(first_child_start_margin, m_start)
                                              : m_start;
                vert_collapsed_with_first = true;
                step_x = 0.0F;
            } else if (has_prev) {
                step_x = collapse_margin_pair(pending_mb, m_start);
            }
            const float target_bx = vert_rl ? (cur_bx - step_x - bw) : (cur_bx + step_x);
            const bool cont_rtl_blk = (cont_dir == GRAVITY_DIRECTION_RTL);
            const bool inline_rev = (cont_wm == GRAVITY_WM_SIDEWAYS_LR) ? !cont_rtl_blk : cont_rtl_blk;
            float target_by = content_y + updated.margin.top;
            const bool mt_auto = (updated.style.margin.top.unit == GRAVITY_LEN_AUTO);
            const bool mb_auto = (updated.style.margin.bottom.unit == GRAVITY_LEN_AUTO);
            const bool has_true_def_h = (has_definite_height && !vert_budget_is_shrink);
            if (!vert_budget_is_shrink && mt_auto && mb_auto) {
                target_by = content_y + std::max(0.0F, eff_il_h - updated.border_box.height) * kHalf;
            } else if (!vert_budget_is_shrink && mt_auto) {
                target_by = content_y + eff_il_h - updated.border_box.height - updated.margin.bottom;
            } else if ((has_true_def_h ||
                        ((container == tree->root_box ||
                          tree->boxes[container].parent == tree->root_box) &&
                         !vert_budget_is_shrink && eff_il_h > kFlowEps)) &&
                       !mb_auto && inline_rev &&
                       updated.style.height.unit != GRAVITY_LEN_AUTO &&
                       updated.style.height.unit != GRAVITY_LEN_NONE) {
                target_by = content_y + eff_il_h - updated.border_box.height - updated.margin.bottom;
            }
            float v_rel_dx = 0.0F;
            float v_rel_dy = 0.0F;
            if (updated.style.position == GRAVITY_POSITION_RELATIVE) {
                compute_relative_inset_offset(
                    tree, ch, content_width, has_definite_height ? content_height : eff_il_h,
                    cont_dir == GRAVITY_DIRECTION_RTL, v_rel_dx, v_rel_dy);
            }
            shift_box_subtree(tree, ch, (target_bx + v_rel_dx) - updated.border_box.x,
                              (target_by + v_rel_dy) - updated.border_box.y);
            cur_bx = vert_rl ? target_bx : (target_bx + bw);
            used_block_w += step_x + bw;
            vert_at_block_start = false;
            vert_has_non_self_child = true;
            pending_mb = m_end;
            has_prev = true;
            max_il_h = std::max(max_il_h, updated.border_box.height + updated.margin.top +
                                              updated.margin.bottom);
        }
        flush_vert_inline();
        float vert_end_margin_absorbed = 0.0F;
        if (trim_block_end) {
            pending_mb = 0.0F;
        } else if (allow_end_parent_collapse && has_prev) {
            vert_end_margin_absorbed = pending_mb;
        } else {
            used_block_w += pending_mb;
        }
        out_used_height = max_il_h;
        if (out_used_width != nullptr) *out_used_width = used_block_w;
        tree->boxes[container].scroll_width = std::max(content_width, used_block_w);
        tree->boxes[container].scroll_height = max_il_h;
        apply_transformed_scrollable_overflow(tree, container, content_width,
                                              has_definite_height ? content_height : max_il_h, false);
        if (out_outcome != nullptr) {
            const bool zero_min_bw =
                (tree->boxes[container].style.min_width.unit == GRAVITY_LEN_AUTO ||
                 tree->boxes[container].style.min_width.unit == GRAVITY_LEN_NONE ||
                 (tree->boxes[container].style.min_width.unit == GRAVITY_LEN_PX &&
                  tree->boxes[container].style.min_width.value <= 0.0F));
            out_outcome->used_height = used_block_w;
            out_outcome->collapsed_top_with_first_child = vert_collapsed_with_first;
            out_outcome->top_collapsed_margin = first_child_start_margin;
            out_outcome->collapsed_bottom_with_last_child = allow_end_parent_collapse && has_prev;
            out_outcome->bottom_collapsed_margin = vert_end_margin_absorbed;
            out_outcome->is_self_collapsing =
                !cont_bfc && cont_pad_bs == 0.0F && cont_brd_bs == 0.0F &&
                cont_pad_be == 0.0F && cont_brd_be == 0.0F && zero_min_bw &&
                (!cont_has_def_bw || content_width <= 0.0F) && !vert_saw_inline &&
                !vert_has_non_self_child && used_block_w <= 0.0F &&
                !trim_block_start && !trim_block_end;
        }
        return;
    }

    const bool allow_top_parent_collapse =
        !cont_bfc && cont_pad_top == 0.0F && cont_brd_top == 0.0F && !trim_block_start;
    const bool allow_bottom_parent_collapse =
        !cont_bfc && cont_pad_bottom == 0.0F && cont_brd_bottom == 0.0F &&
        !has_definite_height && !trim_block_end;

    float cur_y = content_y;
    float pending_margin_bottom = 0.0F;
    bool has_previous_block = false;
    bool has_non_self_collapsing_child = false;
    bool at_block_start = true;
    bool saw_inline = false;
    float first_child_top_margin = 0.0F;
    bool collapsed_with_first = false;
    float max_child_right = content_x + content_width;

    std::vector<GravityBoxId> pending_inline;

    auto inline_run_is_empty_phantom = [&](const std::vector<GravityBoxId>& run_ids) noexcept -> bool {
        /* CSS 2.2 §9.4.2 / §8.3.1: an inline run containing only collapsible whitespace and
         * empty inline elements with zero margins/padding/borders generates no line box and
         * must not prevent vertical margin collapsing. */
        std::vector<GravityBoxId> stk;
        for (const GravityBoxId id : run_ids) stk.push_back(id);
        while (!stk.empty()) {
            const GravityBoxId cur = stk.back();
            stk.pop_back();
            const BoxRecord& r = tree->boxes[cur];
            if (is_out_of_flow(r) || r.style.float_mode != GRAVITY_FLOAT_NONE) return false;
            if (r.kind == GRAVITY_BOX_TEXT) {
                const GravityComputedStyleExt* rex = box_ext(tree, cur);
                const GravityCssWhiteSpaceCollapse wsc =
                    (rex != nullptr) ? rex->white_space_collapse : GRAVITY_WS_COLLAPSE_INHERIT_SHORTHAND;
                if (ws_preserves_spaces_flow(r.style.white_space, wsc)) return false;
                for (const char c : r.text) {
                    if (c != ' ' && c != '\t' && c != '\n' && c != '\r' && c != '\f') return false;
                }
                continue;
            }
            if (r.kind == GRAVITY_BOX_INLINE) {
                if (r.dom_node != GRAVITY_NODE_INVALID && tree->document != nullptr &&
                    gravity_dom_node_local_name(tree->document, r.dom_node) == GRAVITY_ATOM_BR) {
                    return false;
                }
                const GravityEdgeSizes rm = resolve_box_edges_px(tree, cur, true, content_width);
                const GravityEdgeSizes rp = resolve_box_edges_px(tree, cur, false, content_width);
                const GravityEdgeSizes rb = resolve_edges_px(r.style.border_width, content_width);
                if (std::fabs(rm.left) > kFlowEps || std::fabs(rm.right) > kFlowEps ||
                    rp.left > kFlowEps || rp.right > kFlowEps ||
                    rb.left > kFlowEps || rb.right > kFlowEps) {
                    return false;
                }
                for (GravityBoxId ch = r.first_child; ch != GRAVITY_BOX_INVALID;
                     ch = tree->boxes[ch].next_sibling) {
                    stk.push_back(ch);
                }
                continue;
            }
            return false;
        }
        return true;
    };

    auto flush_inline = [&]() {
        if (pending_inline.empty()) return;
        if (inline_run_is_empty_phantom(pending_inline)) {
            pending_inline.clear();
            return;
        }
        saw_inline = true;
        at_block_start = false;
        has_non_self_collapsing_child = true;
        cur_y += pending_margin_bottom;
        pending_margin_bottom = 0.0F;
        has_previous_block = false;
        layout_inline_run_boxes(tree, styles, pending_inline, *active_floats, content_x, cur_y,
                                content_width, tree->boxes[container].style.text_align,
                                tree->boxes[container].style.direction, opts, depth, container,
                                content_height, has_definite_height, nullptr);
        for (const GravityBoxId ib : pending_inline) {
            const BoxRecord& r = tree->boxes[ib];
            max_child_right = std::max(max_child_right, r.border_box.x + r.border_box.width);
        }
        pending_inline.clear();
    };

    for (GravityBoxId ch = tree->boxes[container].first_child;
         ch != GRAVITY_BOX_INVALID;
         ch = tree->boxes[ch].next_sibling) {
        const BoxRecord& cb = tree->boxes[ch];
        if (cb.pseudo_kind == kSyntheticOutsideMarkerPseudoKind) continue;
        if (is_out_of_flow(cb)) {
            const GravityComputedStyleExt* oex = box_ext(tree, ch);
            const bool hyp_inline = (oex != nullptr && oex->was_inline_display);
            if (!pending_inline.empty() || hyp_inline) {
                pending_inline.push_back(ch);
                if (!tree->boxes[ch].oof_queued) {
                    tree->boxes[ch].oof_queued = true;
                    tree->deferred_oof_boxes.push_back(ch);
                }
                continue;
            }
            flush_inline();
            const bool cont_rtl = (cont_dir == GRAVITY_DIRECTION_RTL);
            tree->boxes[ch].static_pos_x = cont_rtl ? (content_x + content_width) : content_x;
            tree->boxes[ch].static_pos_y = cur_y + pending_margin_bottom;
            tree->boxes[ch].static_pos_from_right = cont_rtl;
            tree->boxes[ch].has_static_pos = true;
            if (!tree->boxes[ch].oof_queued) {
                tree->boxes[ch].oof_queued = true;
                tree->deferred_oof_boxes.push_back(ch);
            }
            continue;
        }
        if (cb.style.float_mode != GRAVITY_FLOAT_NONE) {
            /* CSS 2.1 §9.5.1: if an inline run precedes a non-cleared float and both fit on the same line,
               place the float first at cur_y so the inline line shortens around the float instead of overlapping. */
            bool defer_inline_flush = false;
            if (!pending_inline.empty() && cb.style.clear_mode == GRAVITY_CLEAR_NONE) {
                auto is_collapsible_ws_box = [&](GravityBoxId bid) noexcept -> bool {
                    const BoxRecord& br = tree->boxes[bid];
                    if (br.kind != GRAVITY_BOX_TEXT) return false;
                    if (br.style.white_space == GRAVITY_WHITE_SPACE_PRE ||
                        br.style.white_space == GRAVITY_WHITE_SPACE_PRE_WRAP) {
                        return false;
                    }
                    for (const char c : br.text) {
                        if (c != ' ' && c != '\t' && c != '\n' && c != '\r' && c != '\f') return false;
                    }
                    return true;
                };
                size_t ib_lo = 0U;
                size_t ib_hi = pending_inline.size();
                while (ib_lo < ib_hi && is_collapsible_ws_box(pending_inline[ib_lo])) ++ib_lo;
                while (ib_hi > ib_lo && is_collapsible_ws_box(pending_inline[ib_hi - 1U])) --ib_hi;
                float inline_max_w = 0.0F;
                bool has_br = false;
                for (size_t idx = ib_lo; idx < ib_hi; ++idx) {
                    const GravityBoxId ib = pending_inline[idx];
                    const BoxRecord& ibr = tree->boxes[ib];
                    if (ibr.dom_node != GRAVITY_NODE_INVALID &&
                        gravity_dom_node_local_name(tree->document, ibr.dom_node) == GRAVITY_ATOM_BR) {
                        has_br = true;
                        break;
                    }
                    if (!is_out_of_flow(ibr)) {
                        const IntrinsicSizes isz = compute_intrinsic_sizes(tree, ib, opts);
                        const GravityEdgeSizes im = resolve_box_edges_px(tree, ib, true, content_width);
                        inline_max_w += isz.max_content_width + im.left + im.right;
                    }
                }
                const IntrinsicSizes fsz = compute_intrinsic_sizes(tree, ch, opts);
                const GravityEdgeSizes fm = resolve_box_edges_px(tree, ch, true, content_width);
                const float est_fw = fsz.max_content_width + fm.left + fm.right;
                float band_x = content_x;
                float band_w = content_width;
                const float probe_h = std::max(kFlowEps, cb.style.font_size_px);
                active_floats->available_band(cur_y + pending_margin_bottom, probe_h,
                                              content_x, content_width, band_x, band_w);
                if (!has_br && inline_max_w + est_fw <= band_w + kFlowEps) {
                    defer_inline_flush = true;
                }
            }
            if (!defer_inline_flush) {
                flush_inline();
            }
            FloatTracker float_inner;
            const bool float_def_w = (tree->boxes[ch].style.width.unit != GRAVITY_LEN_AUTO);
            layout_box_node(tree, styles, ch, content_width, content_height,
                            float_def_w, opts, depth + 1U,
                            &float_inner, 0.0F, nullptr);
            BoxRecord& fb = tree->boxes[ch];
            const float fw = fb.border_box.width + fb.margin.left + fb.margin.right;
            const float fh = fb.border_box.height + fb.margin.top + fb.margin.bottom;
            const float pre_clear_fy = cur_y + pending_margin_bottom;
            float fy = std::max(
                pre_clear_fy,
                active_floats->lowest_y_for_clear(fb.style.clear_mode, pre_clear_fy));
            for (const FloatRect& af : active_floats->floats) {
                fy = std::max(fy, af.y);
            }
            const float float_probe_h = std::max(kMinFloatProbeHeightPx, fh);
            float avail_x = content_x;
            float avail_w = content_width;
            available_float_band_eps(*active_floats, fy, float_probe_h, content_x, content_width,
                                     avail_x, avail_w);
            /* CSS 2.2 §9.5.1 Rule 7: push below overlapping floats whenever the float cannot fit,
             * including when content_width == 0 (where avail_w == content_width == 0). */
            auto has_band_float = [&](float y_pos) noexcept -> bool {
                for (const FloatRect& af : active_floats->floats) {
                    if (af.y < y_pos + float_probe_h - kFlowEps &&
                        (af.y + af.height) > y_pos + kFlowEps) {
                        return true;
                    }
                }
                return false;
            };
            while (fw > avail_w + kFlowEps &&
                   (avail_w < content_width - kFlowEps || has_band_float(fy))) {
                float next_y = std::numeric_limits<float>::infinity();
                for (const FloatRect& af : active_floats->floats) {
                    const float abot = af.y + af.height;
                    if (abot > fy + kFlowEps && af.y < fy + float_probe_h - kFlowEps) {
                        next_y = std::min(next_y, abot);
                    }
                }
                if (!std::isfinite(next_y) || next_y <= fy + kFlowEps) break;
                fy = next_y;
                available_float_band_eps(*active_floats, fy, float_probe_h, content_x, content_width,
                                         avail_x, avail_w);
            }
            const float fx = (fb.style.float_mode == GRAVITY_FLOAT_LEFT)
                                 ? avail_x
                                 : (avail_x + avail_w - fw);
            shift_box_subtree(tree, ch, (fx + fb.margin.left) - fb.border_box.x,
                              (fy + fb.margin.top) - fb.border_box.y);
            active_floats->floats.push_back(
                FloatRect{fx, fy, fw, fh, fb.style.float_mode, ch, pre_clear_fy});
            continue;
        }

        const bool is_block =
            !is_inline_display(cb.style.display) && cb.kind != GRAVITY_BOX_TEXT;
        if (!is_block) {
            pending_inline.push_back(ch);
            continue;
        }

        flush_inline();

        const GravityCssClear ch_clear_mode = tree->boxes[ch].style.clear_mode;
        const size_t float_start = active_floats->floats.size();
        const bool is_first_flow = !has_previous_block && !saw_inline;
        const bool ch_establishes_bfc = establishes_bfc(tree, tree->boxes[ch]);
        const bool ch_auto_w =
            (tree->boxes[ch].style.width.unit == GRAVITY_LEN_AUTO ||
             tree->boxes[ch].style.width.unit == GRAVITY_LEN_NONE);
        float child_layout_w = content_width;
        float pre_x = content_x;
        float pre_y = cur_y;
        if (active_floats != nullptr && !active_floats->floats.empty()) {
            const GravityEdgeSizes pre_m = resolve_box_edges_px(tree, ch, true, content_width);
            float pre_step_y = pre_m.top;
            if (trim_block_start && at_block_start) {
                pre_step_y = 0.0F;
            } else if (is_first_flow && allow_top_parent_collapse) {
                pre_step_y = 0.0F;
            } else if (has_previous_block) {
                pre_step_y = collapse_margin_pair(pending_margin_bottom, pre_m.top);
            }
            float pre_eff_y = cur_y + pre_step_y;
            if (ch_clear_mode != GRAVITY_CLEAR_NONE) {
                const float pre_clr_y =
                    active_floats->lowest_y_for_clear_range(0U, float_start, ch_clear_mode, cur_y);
                if (pre_clr_y > pre_eff_y + kFlowEps) {
                    pre_eff_y = pre_clr_y;
                }
            }
            if (ch_establishes_bfc) {
                float bfc_ax = content_x;
                float bfc_aw = content_width;
                available_float_band_eps(*active_floats, pre_eff_y, kMinFloatProbeHeightPx,
                                         content_x, content_width, bfc_ax, bfc_aw);
                if (ch_auto_w && bfc_aw < content_width - kFlowEps) {
                    const IntrinsicSizes bfc_intr = compute_intrinsic_sizes(tree, ch, opts);
                    const float min_outer_w = bfc_intr.min_content_width + pre_m.left + pre_m.right;
                    if (min_outer_w <= bfc_aw + kFlowEps) {
                        child_layout_w = bfc_aw;
                    }
                }
                pre_y = pre_eff_y;
            } else {
                const bool ml_auto = (tree->boxes[ch].style.margin.left.unit == GRAVITY_LEN_AUTO);
                if (!ml_auto) {
                    pre_x = content_x + pre_m.left;
                }
                pre_y = pre_eff_y;
            }
        }
        tree->boxes[ch].content_box.x = pre_x;
        tree->boxes[ch].content_box.y = pre_y;
        CollapsedBlockOutcome child_out{};
        layout_box_node(tree, styles, ch, child_layout_w, content_height, true, opts, depth + 1U,
                        active_floats, 0.0F, &child_out);

        auto reconcile_child_floats = [&](float shift_dx, float shift_dy) noexcept {
            for (size_t fi = float_start; fi < active_floats->floats.size(); ++fi) {
                FloatRect& fr = active_floats->floats[fi];
                const GravityCssClear clr =
                    (fr.box_id != GRAVITY_BOX_INVALID && fr.box_id < tree->boxes.size())
                        ? tree->boxes[fr.box_id].style.clear_mode
                        : GRAVITY_CLEAR_NONE;
                float target_fy = fr.y + shift_dy;
                if (clr != GRAVITY_CLEAR_NONE) {
                    const float ext_clear =
                        active_floats->lowest_y_for_clear_range(0U, float_start, clr, 0.0F);
                    const float prev_int =
                        active_floats->lowest_y_for_clear_range(float_start, fi, clr, 0.0F);
                    target_fy = std::max({ext_clear, prev_int, fr.pre_clear_y + shift_dy});
                }
                const float corr_dy = (target_fy - fr.y) - shift_dy;
                if (fr.box_id != GRAVITY_BOX_INVALID && std::fabs(corr_dy) > kFlowEps) {
                    shift_box_subtree(tree, fr.box_id, 0.0F, corr_dy);
                }
                fr.x += shift_dx;
                fr.y = target_fy;
                fr.pre_clear_y += shift_dy;
            }
        };

        BoxRecord& updated = tree->boxes[ch];
        const float mt = child_out.collapsed_top_with_first_child
                             ? collapse_margin_pair(updated.margin.top, child_out.top_collapsed_margin)
                             : updated.margin.top;
        const float mb = child_out.collapsed_bottom_with_last_child
                             ? collapse_margin_pair(updated.margin.bottom, child_out.bottom_collapsed_margin)
                             : updated.margin.bottom;
        const float clr_y =
            (ch_clear_mode != GRAVITY_CLEAR_NONE && active_floats != nullptr)
                ? active_floats->lowest_y_for_clear_range(0U, float_start, ch_clear_mode, cur_y)
                : cur_y;

        if (child_out.is_self_collapsing) {
            const float m_self = (trim_block_start && at_block_start)
                                     ? 0.0F
                                     : collapse_margin_pair(mt, mb);
            const float sc_step_y =
                (trim_block_start && at_block_start)
                    ? 0.0F
                    : ((is_first_flow && allow_top_parent_collapse)
                           ? 0.0F
                           : (has_previous_block ? collapse_margin_pair(pending_margin_bottom, m_self)
                                                 : m_self));
            const float hyp_y = cur_y + sc_step_y;
            /* CSS 2.2 §9.5.2: introduce clearance on self-collapsing block only when its
             * hypothetical top border edge is above the lowest relevant float's margin-box bottom. */
            const bool sc_cleared = (ch_clear_mode != GRAVITY_CLEAR_NONE && clr_y > hyp_y + kFlowEps);
            const float sc_border_y = sc_cleared ? clr_y : hyp_y;
            const float final_border_x = content_x + updated.margin.left;
            float rel_dx = 0.0F;
            float rel_dy = 0.0F;
            if (updated.style.position == GRAVITY_POSITION_RELATIVE) {
                compute_relative_inset_offset(
                    tree, ch, content_width, has_definite_height ? content_height : 0.0F,
                    cont_dir == GRAVITY_DIRECTION_RTL, rel_dx, rel_dy);
            }
            const float s_dx = (final_border_x + rel_dx) - updated.border_box.x;
            const float s_dy = (sc_border_y + rel_dy) - updated.border_box.y;
            shift_box_subtree(tree, ch, s_dx, s_dy);
            reconcile_child_floats(s_dx, s_dy);
            if (sc_cleared) {
                cur_y = clr_y;
                pending_margin_bottom = mb;
                has_previous_block = true;
                at_block_start = false;
                has_non_self_collapsing_child = true;
            } else if (trim_block_start && at_block_start) {
                /* CSS Box Model 4 §3.2: self-collapsing children at block-start have margins trimmed. */
            } else if (is_first_flow && allow_top_parent_collapse) {
                first_child_top_margin =
                    collapsed_with_first ? collapse_margin_pair(first_child_top_margin, m_self) : m_self;
                collapsed_with_first = true;
            } else if (has_previous_block) {
                pending_margin_bottom = collapse_margin_pair(pending_margin_bottom, m_self);
            } else {
                pending_margin_bottom = m_self;
                has_previous_block = true;
            }
            continue;
        }

        /* CSS 2.2 §9.5.2: compute hypothetical top border edge first assuming clear: none;
         * introduce clearance only when clr_y exceeds hyp_border_y, placing the block's top
         * border edge flush with clr_y (without re-adding margin-top) and inhibiting margin
         * collapse with preceding sibling or parent margins. */
        float step_y = mt;
        if (trim_block_start && at_block_start) {
            /* CSS Box Model 4 §3.2: block-start margin of first non-self-collapsing child is trimmed. */
            step_y = 0.0F;
        } else if (is_first_flow && allow_top_parent_collapse) {
            step_y = 0.0F; /* Parent absorbs combined margin unless clearance intervenes. */
        } else if (has_previous_block) {
            step_y = collapse_margin_pair(pending_margin_bottom, mt);
        }
        const float hyp_border_y = cur_y + step_y;
        const bool introduced_clearance =
            (ch_clear_mode != GRAVITY_CLEAR_NONE && clr_y > hyp_border_y + kFlowEps);
        if (!introduced_clearance && !(trim_block_start && at_block_start) &&
            is_first_flow && allow_top_parent_collapse) {
            first_child_top_margin =
                collapsed_with_first ? collapse_margin_pair(first_child_top_margin, mt) : mt;
            collapsed_with_first = true;
        }
        at_block_start = false;
        has_non_self_collapsing_child = true;

        float final_border_y = introduced_clearance ? clr_y : hyp_border_y;
        float block_avail_x = content_x;
        float block_avail_w = content_width;
        bool bfc_avoided_floats = false;
        if (establishes_bfc(tree, updated) && active_floats != nullptr &&
            !active_floats->floats.empty()) {
            bfc_avoided_floats = true;
            const float box_h = std::max(1.0F, updated.border_box.height);
            const float box_bw = updated.border_box.width;
            const float ml_px = updated.margin.left;
            const float mr_px = updated.margin.right;
            const bool is_auto_w_bfc =
                (updated.style.width.unit == GRAVITY_LEN_AUTO ||
                 updated.style.width.unit == GRAVITY_LEN_NONE);
            float fit_min_bw = box_bw;
            if (is_auto_w_bfc) {
                const IntrinsicSizes bfc_intr = compute_intrinsic_sizes(tree, ch, opts);
                fit_min_bw = bfc_intr.min_content_width;
            }
            /* CSS 2.2 §9.5: a BFC's border box must not overlap any float's margin box;
             * when left and right floats in [y, y + box_h] overlap horizontally (band_left > band_right),
             * even a zero-width BFC must be pushed below the highest conflicting float. */
            auto compute_bfc_band = [&](float y_top, float& out_left, float& out_right,
                                        bool& out_has_overlap) noexcept {
                out_left = content_x;
                out_right = content_x + content_width;
                out_has_overlap = false;
                for (const FloatRect& f : active_floats->floats) {
                    if (f.y < y_top + box_h - kFlowEps && (f.y + f.height) > y_top + kFlowEps) {
                        out_has_overlap = true;
                        if (f.side == GRAVITY_FLOAT_LEFT) {
                            out_left = std::max(out_left, f.x + f.width);
                        } else {
                            out_right = std::min(out_right, f.x);
                        }
                    }
                }
            };
            float band_left = content_x;
            float band_right = content_x + content_width;
            bool has_band_overlap = false;
            compute_bfc_band(final_border_y, band_left, band_right, has_band_overlap);
            auto bfc_fits_band = [&](float bl, float br) noexcept -> bool {
                if (bl > br + kFlowEps) return false;
                const float req_bw = is_auto_w_bfc ? fit_min_bw : box_bw;
                const float bx_start = std::max(content_x + ml_px, bl);
                const float bx_end_lim = std::min(content_x + content_width - mr_px, br);
                if (is_auto_w_bfc) {
                    return bx_start + req_bw <= bx_end_lim + kFlowEps;
                }
                return bx_start + req_bw <= br + kFlowEps;
            };
            while (has_band_overlap && !bfc_fits_band(band_left, band_right)) {
                float next_y = std::numeric_limits<float>::infinity();
                for (const FloatRect& f : active_floats->floats) {
                    const float fb = f.y + f.height;
                    if (f.y < final_border_y + box_h - kFlowEps && fb > final_border_y + kFlowEps) {
                        next_y = std::min(next_y, fb);
                    }
                }
                if (!std::isfinite(next_y) || next_y <= final_border_y + kFlowEps) break;
                final_border_y = next_y;
                compute_bfc_band(final_border_y, band_left, band_right, has_band_overlap);
            }
            block_avail_x = band_left;
            block_avail_w = std::max(0.0F, band_right - band_left);
            if (is_auto_w_bfc && std::fabs(block_avail_w - child_layout_w) > kFlowEps) {
                tree->boxes[ch].content_box.x = block_avail_x;
                tree->boxes[ch].content_box.y = final_border_y;
                CollapsedBlockOutcome relayout_out{};
                layout_box_node(tree, styles, ch, block_avail_w, content_height, true, opts, depth + 1U,
                                active_floats, 0.0F, &relayout_out);
            }
        }
        BoxRecord& updated_post = tree->boxes[ch];
        float final_border_x = bfc_avoided_floats
                                   ? std::max(content_x + updated_post.margin.left, block_avail_x)
                                   : (block_avail_x + updated_post.margin.left);
        /* CSS Box Alignment 3 §6.1: block-level justify-self (inheriting parent's justify-items
           when auto) when inline margins are not auto. */
        const GravityComputedStyleExt* ch_jex = box_ext(tree, ch);
        const bool ch_ml_auto = (updated_post.style.margin.left.unit == GRAVITY_LEN_AUTO);
        const bool ch_mr_auto = (updated_post.style.margin.right.unit == GRAVITY_LEN_AUTO);
        const bool has_explicit_js =
            (ch_jex != nullptr && ch_jex->has_justify_self &&
             (ch_jex->justify_self_flags & GRAVITY_ALIGN_FLAG_NORMAL) == 0U);
        const bool has_inherited_ji =
            (!has_explicit_js && (ch_jex == nullptr || !ch_jex->has_justify_self) &&
             cont_ext != nullptr &&
             (cont_ext->justify_items_flags & GRAVITY_ALIGN_FLAG_NORMAL) == 0U);
        if ((has_explicit_js || has_inherited_ji) && !ch_ml_auto && !ch_mr_auto) {
            const uint8_t jf = has_explicit_js ? ch_jex->justify_self_flags : cont_ext->justify_items_flags;
            GravityCssAlign ja = has_explicit_js ? ch_jex->justify_self : cont_ext->justify_items;
            if (ja == GRAVITY_ALIGN_STRETCH || ja == GRAVITY_ALIGN_SPACE_BETWEEN) {
                ja = GRAVITY_ALIGN_FLEX_START;
            } else if (ja == GRAVITY_ALIGN_SPACE_AROUND || ja == GRAVITY_ALIGN_SPACE_EVENLY ||
                       (jf & GRAVITY_ALIGN_FLAG_ANCHOR_CENTER) != 0U) {
                ja = GRAVITY_ALIGN_CENTER;
            } else if (ja == GRAVITY_ALIGN_BASELINE) {
                ja = ((jf & GRAVITY_ALIGN_FLAG_LAST_BASELINE) != 0U) ? GRAVITY_ALIGN_FLEX_END
                                                                     : GRAVITY_ALIGN_FLEX_START;
            }
            const bool j_rev = ((jf & GRAVITY_ALIGN_FLAG_PHYSICAL_LR) != 0U)
                                   ? false
                                   : (((jf & GRAVITY_ALIGN_FLAG_SELF_DIR) != 0U)
                                          ? (updated_post.style.direction == GRAVITY_DIRECTION_RTL)
                                          : (cont_dir == GRAVITY_DIRECTION_RTL));
            if (j_rev) {
                if (ja == GRAVITY_ALIGN_FLEX_START) ja = GRAVITY_ALIGN_FLEX_END;
                else if (ja == GRAVITY_ALIGN_FLEX_END) ja = GRAVITY_ALIGN_FLEX_START;
            }
            const GravityEdgeSizes spec_jm = resolve_box_edges_px(tree, ch, true, block_avail_w);
            const float free_j = block_avail_w -
                                 (updated_post.border_box.width + spec_jm.left + spec_jm.right);
            float j_off = 0.0F;
            if (ja == GRAVITY_ALIGN_CENTER) j_off = free_j * kHalf;
            else if (ja == GRAVITY_ALIGN_FLEX_END) j_off = free_j;
            if ((jf & GRAVITY_ALIGN_FLAG_SAFE) != 0U) {
                if (cont_dir == GRAVITY_DIRECTION_RTL) j_off = std::min(free_j, j_off);
                else j_off = std::max(0.0F, j_off);
            }
            final_border_x = block_avail_x + spec_jm.left + j_off;
        } else if (cont_dom_node != GRAVITY_NODE_INVALID && tree->document != nullptr &&
            gravity_dom_node_local_name(tree->document, cont_dom_node) == GRAVITY_ATOM_CENTER &&
            !ch_ml_auto && !ch_mr_auto &&
            updated_post.style.margin.left.value == 0.0F && updated_post.style.margin.right.value == 0.0F) {
            const float free_center = block_avail_w - updated_post.border_box.width;
            if (free_center > kFlowEps) {
                final_border_x = block_avail_x + free_center * kHalf;
            }
        }
        float rel_dx = 0.0F;
        float rel_dy = 0.0F;
        if (updated_post.style.position == GRAVITY_POSITION_RELATIVE) {
            compute_relative_inset_offset(
                tree, ch, content_width, has_definite_height ? content_height : 0.0F,
                cont_dir == GRAVITY_DIRECTION_RTL, rel_dx, rel_dy);
        }
        const float s_dx = (final_border_x + rel_dx) - updated_post.border_box.x;
        const float s_dy = (final_border_y + rel_dy) - updated_post.border_box.y;
        shift_box_subtree(tree, ch, s_dx, s_dy);
        reconcile_child_floats(s_dx, s_dy);

        max_child_right = std::max(max_child_right, tree->boxes[ch].border_box.x + tree->boxes[ch].border_box.width);
        cur_y = final_border_y + tree->boxes[ch].border_box.height;
        pending_margin_bottom = mb;
        has_previous_block = true;
    }

    flush_inline();
    float bottom_margin_absorbed = 0.0F;
    if (trim_block_end) {
        /* CSS Box Model 4 §3.2: trim trailing block-end margins (including self-collapsing tails). */
        pending_margin_bottom = 0.0F;
        bottom_margin_absorbed = 0.0F;
    } else if (allow_bottom_parent_collapse && has_previous_block) {
        bottom_margin_absorbed = pending_margin_bottom;
    } else {
        cur_y += pending_margin_bottom;
    }

    float raw_used = std::max(0.0F, cur_y - content_y);
    if (cont_bfc && active_floats != nullptr && !active_floats->floats.empty()) {
        raw_used = std::max(raw_used, active_floats->max_bottom() - content_y);
    }
    out_used_height = raw_used;
    tree->boxes[container].scroll_width = std::max(content_width, max_child_right - content_x);
    tree->boxes[container].scroll_height = raw_used;
    apply_transformed_scrollable_overflow(tree, container, content_width,
                                          has_definite_height ? content_height : raw_used, false);

    if (out_outcome != nullptr) {
        const bool zero_min_h =
            (tree->boxes[container].style.min_height.unit == GRAVITY_LEN_AUTO ||
             tree->boxes[container].style.min_height.unit == GRAVITY_LEN_NONE ||
             (tree->boxes[container].style.min_height.unit == GRAVITY_LEN_PX &&
              tree->boxes[container].style.min_height.value <= 0.0F));
        const bool self_collapse_height_ok = !has_definite_height || content_height <= 0.0F;
        out_outcome->used_height = raw_used;
        out_outcome->collapsed_top_with_first_child = collapsed_with_first;
        out_outcome->top_collapsed_margin = first_child_top_margin;
        out_outcome->collapsed_bottom_with_last_child = allow_bottom_parent_collapse && has_previous_block;
        out_outcome->bottom_collapsed_margin = bottom_margin_absorbed;
        out_outcome->is_self_collapsing =
            !cont_bfc && cont_pad_top == 0.0F && cont_brd_top == 0.0F &&
            cont_pad_bottom == 0.0F && cont_brd_bottom == 0.0F &&
            zero_min_h && self_collapse_height_ok && !saw_inline &&
            !has_non_self_collapsing_child && raw_used <= 0.0F &&
            !trim_block_start && !trim_block_end;
    }
}

} /* namespace */

void layout_block_children(GravityLayoutTree* tree,
                           const GravityStyleTree* styles,
                           GravityBoxId container,
                           float content_x,
                           float content_y,
                           float content_width,
                           float content_height,
                           bool has_definite_height,
                           const GravityLayoutOptions& opts,
                           size_t depth,
                           FloatTracker* bfc_floats,
                           float& out_used_height,
                           CollapsedBlockOutcome* out_outcome,
                           float* out_used_width) {
    layout_block_children_impl(tree, styles, container, content_x, content_y, content_width,
                               content_height, has_definite_height, opts, depth, bfc_floats,
                               out_used_height, out_outcome, out_used_width, false);
}

void apply_sticky_offsets(GravityLayoutTree* tree,
                          GravityBoxId container,
                          float content_x,
                          float content_y,
                          float content_width,
                          float content_height,
                          float out_used_height,
                          const GravityLayoutOptions& opts) noexcept {
    /* CSS Positioned Layout Level 3: position: sticky clamping against scrollport & container */
        auto find_sticky_scrollport = [&](GravityBoxId start_anc,
                                          bool is_vert,
                                          float& out_sp_x,
                                          float& out_sp_y,
                                          float& out_sp_w,
                                          float& out_sp_h) noexcept {
            out_sp_x = opts.scroll_x_px;
            out_sp_y = opts.scroll_y_px;
            out_sp_w = opts.viewport_width_px;
            out_sp_h = opts.viewport_height_px;
            for (GravityBoxId anc = start_anc; anc != GRAVITY_BOX_INVALID; anc = tree->boxes[anc].parent) {
                const BoxRecord& ab = tree->boxes[anc];
                if (anc == tree->root_box || ab.parent == GRAVITY_BOX_INVALID) break;
                const GravityComputedStyleExt* aex = box_ext(tree, anc);
                const bool axis_scrolls =
                    is_vert
                        ? ((ab.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE &&
                            ab.style.overflow_y != GRAVITY_OVERFLOW_CLIP) ||
                           (aex != nullptr &&
                            aex->overflow_y != GRAVITY_OVERFLOW_VISIBLE &&
                            aex->overflow_y != GRAVITY_OVERFLOW_CLIP))
                        : ((ab.style.overflow_x != GRAVITY_OVERFLOW_VISIBLE &&
                            ab.style.overflow_x != GRAVITY_OVERFLOW_CLIP) ||
                           (aex != nullptr &&
                            aex->overflow_x != GRAVITY_OVERFLOW_VISIBLE &&
                            aex->overflow_x != GRAVITY_OVERFLOW_CLIP));
                if (!axis_scrolls) continue;
                float sx = 0.0F;
                float sy = 0.0F;
                if (opts.scroll_offsets != nullptr && opts.scroll_offset_count > 0U &&
                    ab.dom_node != GRAVITY_NODE_INVALID) {
                    for (size_t si = 0U; si < opts.scroll_offset_count; ++si) {
                        if (opts.scroll_offsets[si].scroll_container == ab.dom_node) {
                            sx = opts.scroll_offsets[si].scroll_x_px;
                            sy = opts.scroll_offsets[si].scroll_y_px;
                            break;
                        }
                    }
                }
                float cw_use = ab.content_box.width;
                cw_use = clamp_dimension_box(tree, anc, true, cw_use, ab.style.min_width,
                                             ab.style.max_width, 0.0F, nullptr);
                float ch_use = ab.content_box.height;
                if (ab.style.height.unit == GRAVITY_LEN_AUTO || ch_use <= 0.0F) {
                    const float raw_est =
                        (anc == container) ? std::max(out_used_height, content_height) : ch_use;
                    ch_use = clamp_dimension_box(tree, anc, false, raw_est, ab.style.min_height,
                                                 ab.style.max_height, 0.0F, nullptr);
                }
                out_sp_x = ab.content_box.x + sx;
                out_sp_y = ab.content_box.y + sy;
                out_sp_w = cw_use;
                out_sp_h = ch_use;
                break;
            }
        };
        /* CSS Position 3 §3.5 / CSS Tables 3: non-atomic inline boxes and internal table rows/groups
           defer to the nearest block/table box as the sticky containing block. */
        GravityBoxId eff_cb = container;
        float eff_cx = content_x;
        float eff_cy = content_y;
        float eff_cw = content_width;
        float eff_span_h = std::max(out_used_height, content_height);
        const auto is_table_part_cb = [](const BoxRecord& r) noexcept {
            return r.kind == GRAVITY_BOX_TABLE_ROW ||
                   r.style.display == GRAVITY_DISPLAY_TABLE_ROW ||
                   r.style.display == GRAVITY_DISPLAY_TABLE_ROW_GROUP ||
                   r.style.display == GRAVITY_DISPLAY_TABLE_HEADER_GROUP ||
                   r.style.display == GRAVITY_DISPLAY_TABLE_FOOTER_GROUP;
        };
        if (tree->boxes[container].kind == GRAVITY_BOX_INLINE ||
            is_table_part_cb(tree->boxes[container])) {
            const bool want_table = (tree->boxes[container].kind != GRAVITY_BOX_INLINE);
            for (GravityBoxId anc = tree->boxes[container].parent;
                 anc != GRAVITY_BOX_INVALID && anc < tree->boxes.size();
                 anc = tree->boxes[anc].parent) {
                const bool match = want_table ? (tree->boxes[anc].kind == GRAVITY_BOX_TABLE)
                                              : (tree->boxes[anc].kind != GRAVITY_BOX_INLINE);
                if (match) {
                    eff_cb = anc;
                    const BoxRecord& cbb = tree->boxes[eff_cb];
                    const bool is_sc =
                        (cbb.style.overflow_x != GRAVITY_OVERFLOW_VISIBLE ||
                         cbb.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE);
                    eff_cx = cbb.content_box.x;
                    eff_cy = cbb.content_box.y;
                    eff_cw = is_sc ? std::max(cbb.content_box.width, cbb.scroll_width)
                                   : cbb.content_box.width;
                    eff_span_h = is_sc ? std::max(cbb.content_box.height, cbb.scroll_height)
                                       : cbb.content_box.height;
                    break;
                }
            }
        }
        float v_sp_x = 0.0F, v_sp_y = 0.0F, v_sp_w = 0.0F, v_sp_h = 0.0F;
        float h_sp_x = 0.0F, h_sp_y = 0.0F, h_sp_w = 0.0F, h_sp_h = 0.0F;
        find_sticky_scrollport(eff_cb, true, v_sp_x, v_sp_y, v_sp_w, v_sp_h);
        find_sticky_scrollport(eff_cb, false, h_sp_x, h_sp_y, h_sp_w, h_sp_h);
        const float container_span_h = eff_span_h;
        for (GravityBoxId ch = tree->boxes[container].first_child;
             ch != GRAVITY_BOX_INVALID;
             ch = tree->boxes[ch].next_sibling) {
            const BoxRecord& sb = tree->boxes[ch];
            if (sb.style.position != GRAVITY_POSITION_STICKY) continue;
            tree->boxes[ch].sticky_sp_w = h_sp_w;
            tree->boxes[ch].sticky_sp_h = v_sp_h;
            tree->boxes[ch].has_sticky_sp = true;
            float dx = 0.0F;
            float dy = 0.0F;
            const bool has_top = (sb.style.inset.top.unit != GRAVITY_LEN_AUTO);
            const bool has_bot = (sb.style.inset.bottom.unit != GRAVITY_LEN_AUTO);
            if (has_top || has_bot) {
                const float static_y = sb.border_box.y;
                const float min_y = std::min(static_y, eff_cy + sb.margin.top);
                const float max_y = std::max(
                    static_y, eff_cy + container_span_h - sb.border_box.height - sb.margin.bottom);
                const float top_off =
                    has_top ? resolve_box_prop_px(tree, ch, "top", sb.style.inset.top, v_sp_h, 0.0F)
                            : 0.0F;
                const float bot_off =
                    has_bot ? resolve_box_prop_px(tree, ch, "bottom", sb.style.inset.bottom, v_sp_h, 0.0F)
                            : 0.0F;
                const float sticky_min_y = v_sp_y + top_off;
                const float sticky_max_y =
                    (v_sp_y + v_sp_h) - bot_off - sb.border_box.height - sb.margin.bottom;
                float target_y = static_y;
                if (has_top && has_bot) {
                    target_y = (sticky_min_y <= sticky_max_y)
                                   ? std::clamp(static_y, sticky_min_y, sticky_max_y)
                                   : sticky_min_y;
                    target_y = std::clamp(target_y, min_y, max_y);
                } else if (has_top) {
                    target_y = std::clamp(std::max(static_y, sticky_min_y), static_y, max_y);
                } else {
                    target_y = std::clamp(std::min(static_y, sticky_max_y), min_y, static_y);
                }
                dy = target_y - static_y;
            }
            const bool has_left = (sb.style.inset.left.unit != GRAVITY_LEN_AUTO);
            const bool has_right = (sb.style.inset.right.unit != GRAVITY_LEN_AUTO);
            if (has_left || has_right) {
                const float static_x = sb.border_box.x;
                const float min_x = std::min(static_x, eff_cx + sb.margin.left);
                const float max_x = std::max(
                    static_x, eff_cx + eff_cw - sb.border_box.width - sb.margin.right);
                const float left_off =
                    has_left ? resolve_box_prop_px(tree, ch, "left", sb.style.inset.left, h_sp_w, 0.0F)
                             : 0.0F;
                const float right_off =
                    has_right ? resolve_box_prop_px(tree, ch, "right", sb.style.inset.right, h_sp_w, 0.0F)
                              : 0.0F;
                const float sticky_min_x = h_sp_x + left_off;
                const float sticky_max_x =
                    (h_sp_x + h_sp_w) - right_off - sb.border_box.width - sb.margin.right;
                float target_x = static_x;
                if (has_left && has_right) {
                    if (sticky_min_x <= sticky_max_x) {
                        target_x = std::clamp(static_x, sticky_min_x, sticky_max_x);
                    } else {
                        const bool rtl = (tree->boxes[eff_cb].style.direction == GRAVITY_DIRECTION_RTL);
                        target_x = rtl ? sticky_max_x : sticky_min_x;
                    }
                    target_x = std::clamp(target_x, min_x, max_x);
                } else if (has_left) {
                    target_x = std::clamp(std::max(static_x, sticky_min_x), static_x, max_x);
                } else {
                    target_x = std::clamp(std::min(static_x, sticky_max_x), min_x, static_x);
                }
                dx = target_x - static_x;
            }
            tree->boxes[ch].sticky_shift_x += dx;
            tree->boxes[ch].sticky_shift_y += dy;
            shift_box_subtree(tree, ch, dx, dy);
        }
}

void apply_sticky_offsets_pass(GravityLayoutTree* tree,
                               const GravityLayoutOptions& opts) noexcept {
    if (tree == nullptr || tree->root_box == GRAVITY_BOX_INVALID) return;
    std::vector<GravityBoxId> stack{tree->root_box};
    while (!stack.empty()) {
        const GravityBoxId bid = stack.back();
        stack.pop_back();
        if (bid == GRAVITY_BOX_INVALID || bid >= tree->boxes.size()) continue;
        const BoxRecord& b = tree->boxes[bid];
        bool has_sticky_child = false;
        std::vector<GravityBoxId> children;
        for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
            if (tree->boxes[ch].style.position == GRAVITY_POSITION_STICKY) has_sticky_child = true;
            children.push_back(ch);
        }
        if (has_sticky_child) {
            const bool is_scroller =
                (b.style.overflow_x != GRAVITY_OVERFLOW_VISIBLE ||
                 b.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE);
            const float span_w = is_scroller ? std::max(b.content_box.width, b.scroll_width)
                                             : b.content_box.width;
            const float span_h = is_scroller ? std::max(b.content_box.height, b.scroll_height)
                                             : b.content_box.height;
            apply_sticky_offsets(tree, bid, b.content_box.x, b.content_box.y, span_w,
                                 b.content_box.height, span_h, opts);
        }
        for (size_t i = children.size(); i-- > 0U;) {
            stack.push_back(children[i]);
        }
    }
}

void layout_box_node(GravityLayoutTree* tree,
                     const GravityStyleTree* styles,
                     GravityBoxId box,
                     float container_content_width,
                     float container_content_height,
                     bool has_definite_width,
                     const GravityLayoutOptions& opts,
                     size_t depth,
                     FloatTracker* inherited_bfc_floats,
                     float parent_collapsed_top_margin,
                     CollapsedBlockOutcome* out_outcome) {
    (void)parent_collapsed_top_margin;
    constexpr size_t kMaxSafeLayoutRecursionDepth = 96U;
    const size_t safe_layout_depth = std::min(opts.max_layout_depth, kMaxSafeLayoutRecursionDepth);
    if (box == GRAVITY_BOX_INVALID || depth > safe_layout_depth) return;
    BoxRecord& b = tree->boxes[box];

    if (b.kind == GRAVITY_BOX_TEXT) {
        const GravityComputedStyleExt* ex = box_ext(tree, box);
        const float ls = ex != nullptr ? ex->letter_spacing_px : 0.0F;
        const float ws = ex != nullptr ? ex->word_spacing_px : 0.0F;
        const bool non_ahem = font_is_explicit_non_ahem(ex);
        const float wf_ch = (ex != nullptr) ? ex->loaded_font_ch_ratio : 0.0F;
        const GravityTextMetrics tm =
            measure_text(opts, b.text, b.style.font_size_px, b.style.font_weight, ls, ws, non_ahem, wf_ch, ex);
        b.content_box.width = tm.width_px;
        b.content_box.height = b.style.line_height_px;
        update_border_box_from_content(b);
        return;
    }

    const GravityComputedStyleExt* ex = box_ext(tree, box);
    const GravityComputedStyleExt* pex_v =
        (b.parent != GRAVITY_BOX_INVALID && b.parent < tree->boxes.size())
            ? box_ext(tree, b.parent)
            : nullptr;
    const bool par_vert_v = (pex_v != nullptr && is_vertical_writing_mode(pex_v->writing_mode));
    const float pct_edge_basis_v =
        (par_vert_v && container_content_height >= 0.0F)
            ? container_content_height
            : container_content_width;
    const GravityEdgeSizes v_pad =
        (b.kind == GRAVITY_BOX_TABLE && b.style.border_collapse == GRAVITY_BORDER_COLLAPSE_COLLAPSE)
            ? GravityEdgeSizes{}
            : (b.oof_width_pre_resolved ? b.padding
                                        : resolve_box_edges_px(tree, box, false, pct_edge_basis_v));
    const GravityEdgeSizes v_brd =
        b.oof_width_pre_resolved ? b.border : resolve_edges_px(b.style.border_width, pct_edge_basis_v);
    const float v_chrome = v_pad.top + v_pad.bottom + v_brd.top + v_brd.bottom;
    /* Populate padding/border before clamp_dimension_box runs for border-box height/min/max-height. */
    if (!b.oof_width_pre_resolved) {
        b.padding = v_pad;
        b.border = v_brd;
    }
    const GravityCssLength eff_min_h =
        (b.kind == GRAVITY_BOX_TABLE_CELL)
            ? GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F}
            : b.style.min_height;
    const GravityCssLength eff_max_h =
        (b.kind == GRAVITY_BOX_TABLE_CELL)
            ? GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F}
            : b.style.max_height;
    float eff_pct_h_basis = container_content_height;
    if (eff_pct_h_basis <= 0.0F && tree->document != nullptr &&
        !is_out_of_flow(b) &&
        gravity_document_quirks_mode(tree->document) == GRAVITY_QUIRKS_YES &&
        (b.style.height.unit == GRAVITY_LEN_PERCENT || b.style.height.unit == GRAVITY_LEN_CALC)) {
        bool all_auto_anc = true;
        float quirks_h = opts.viewport_height_px;
        float child_v_trim = 0.0F;
        for (GravityBoxId anc = b.parent; anc != GRAVITY_BOX_INVALID && anc < tree->boxes.size();
             anc = tree->boxes[anc].parent) {
            const BoxRecord& ab = tree->boxes[anc];
            if (ab.style.height.unit == GRAVITY_LEN_PX) {
                const GravityEdgeSizes ap = resolve_edges_px(ab.style.padding, container_content_width);
                const GravityEdgeSizes abr = resolve_edges_px(ab.style.border_width, container_content_width);
                const float ab_ch =
                    (ab.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                        ? std::max(0.0F, ab.style.height.value - ap.top - ap.bottom - abr.top - abr.bottom)
                        : std::max(0.0F, ab.style.height.value);
                quirks_h = std::max(0.0F, ab_ch - child_v_trim);
                break;
            }
            if (ab.style.height.unit != GRAVITY_LEN_AUTO && ab.style.height.unit != GRAVITY_LEN_NONE) {
                all_auto_anc = false;
                break;
            }
            if (ab.kind == GRAVITY_BOX_FLEX || ab.kind == GRAVITY_BOX_GRID) {
                all_auto_anc = false;
                break;
            }
            const GravityEdgeSizes ap = resolve_edges_px(ab.style.padding, container_content_width);
            const GravityEdgeSizes abr = resolve_edges_px(ab.style.border_width, container_content_width);
            const GravityEdgeSizes am = resolve_edges_px(ab.style.margin, container_content_width);
            const float trim_e = ap.top + ap.bottom + abr.top + abr.bottom + am.top + am.bottom;
            child_v_trim += trim_e;
            quirks_h = std::max(0.0F, quirks_h - trim_e);
        }
        if (all_auto_anc && quirks_h > 0.0F) {
            eff_pct_h_basis = quirks_h;
        }
    }
    /* CSS Writing Modes 3 §7.3.1: available inline size for vertical-in-horizontal orthogonal flow. */
    const bool orth_vert_in_htb =
        (ex != nullptr && is_vertical_writing_mode(ex->writing_mode) && !par_vert_v &&
         !is_out_of_flow(b) &&
         (b.kind == GRAVITY_BOX_BLOCK || b.kind == GRAVITY_BOX_INLINE_BLOCK ||
          b.kind == GRAVITY_BOX_ANONYMOUS_BLOCK) &&
         b.parent != GRAVITY_BOX_INVALID && b.parent < tree->boxes.size() &&
         tree->boxes[b.parent].kind != GRAVITY_BOX_FLEX &&
         tree->boxes[b.parent].kind != GRAVITY_BOX_GRID);
    auto compute_orthogonal_vert_avail_height = [&]() -> float {
        auto resolve_anc_box_height_bounds = [&](GravityBoxId aid,
                                                 bool& out_has_def, float& out_def,
                                                 bool& out_has_max, float& out_max) {
            out_has_def = false;
            out_def = 0.0F;
            out_has_max = false;
            out_max = 0.0F;
            const BoxRecord& ab = tree->boxes[aid];
            const GravityEdgeSizes ap = resolve_edges_px(ab.style.padding, container_content_width);
            const GravityEdgeSizes abr = resolve_edges_px(ab.style.border_width, container_content_width);
            const float av_chr = ap.top + ap.bottom + abr.top + abr.bottom;
            const bool ab_bb = (ab.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX);
            auto resolve_pct_basis = [&](GravityBoxId start_a) noexcept -> float {
                float mult = 1.0F;
                for (GravityBoxId p = tree->boxes[start_a].parent;
                     p != GRAVITY_BOX_INVALID && p < tree->boxes.size();
                     p = tree->boxes[p].parent) {
                    const BoxRecord& pb = tree->boxes[p];
                    if (pb.style.height.unit == GRAVITY_LEN_PX) {
                        const GravityEdgeSizes pp = resolve_edges_px(pb.style.padding, 0.0F);
                        const GravityEdgeSizes pbr = resolve_edges_px(pb.style.border_width, 0.0F);
                        float ph = pb.style.height.value;
                        if (pb.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
                            ph = std::max(0.0F, ph - (pp.top + pp.bottom + pbr.top + pbr.bottom));
                        }
                        return std::max(0.0F, ph * mult);
                    }
                    if (pb.style.height.unit == GRAVITY_LEN_PERCENT) {
                        static constexpr float kPercentDivisor = 100.0F;
                        mult *= (pb.style.height.value / kPercentDivisor);
                        continue;
                    }
                    return -1.0F;
                }
                return std::max(0.0F, opts.viewport_height_px * mult);
            };
            const float anc_pct = resolve_pct_basis(aid);
            float min_h = 0.0F;
            if (ab.style.min_height.unit == GRAVITY_LEN_PX ||
                ((ab.style.min_height.unit == GRAVITY_LEN_PERCENT ||
                  ab.style.min_height.unit == GRAVITY_LEN_CALC) &&
                 anc_pct >= 0.0F)) {
                min_h = resolve_box_prop_px(tree, aid, "min-height", ab.style.min_height,
                                            std::max(0.0F, anc_pct), 0.0F);
                if (ab_bb) min_h = std::max(0.0F, min_h - av_chr);
                min_h = std::max(0.0F, min_h);
            }
            if (ab.style.max_height.unit == GRAVITY_LEN_PX ||
                ((ab.style.max_height.unit == GRAVITY_LEN_PERCENT ||
                  ab.style.max_height.unit == GRAVITY_LEN_CALC) &&
                 anc_pct >= 0.0F)) {
                float mx = resolve_box_prop_px(tree, aid, "max-height", ab.style.max_height,
                                               std::max(0.0F, anc_pct), 0.0F);
                if (ab_bb) mx = std::max(0.0F, mx - av_chr);
                out_has_max = true;
                out_max = std::max(min_h, std::max(0.0F, mx));
            }
            if (ab.style.height.unit == GRAVITY_LEN_PX ||
                ((ab.style.height.unit == GRAVITY_LEN_PERCENT ||
                  ab.style.height.unit == GRAVITY_LEN_CALC) &&
                 anc_pct >= 0.0F)) {
                float dh = resolve_box_prop_px(tree, aid, "height", ab.style.height,
                                               std::max(0.0F, anc_pct), 0.0F);
                if (ab_bb) dh = std::max(0.0F, dh - av_chr);
                dh = std::max(0.0F, dh);
                if (out_has_max) dh = std::min(dh, out_max);
                dh = std::max(dh, min_h);
                out_has_def = true;
                out_def = dh;
            }
        };
        const GravityBoxId par_id = b.parent;
        const BoxRecord& par_b = tree->boxes[par_id];
        const bool par_def_passed =
            (container_content_height > 0.0F &&
             (par_b.style.height.unit == GRAVITY_LEN_PX ||
              par_b.style.height.unit == GRAVITY_LEN_PERCENT ||
              par_b.style.height.unit == GRAVITY_LEN_CALC ||
              par_b.oof_height_pre_resolved)) ||
            (container_content_height == 0.0F && par_b.style.height.unit == GRAVITY_LEN_PX);
        if (par_def_passed) {
            return container_content_height;
        }
        bool p_def = false;
        float p_def_v = 0.0F;
        bool p_max = false;
        float p_max_v = 0.0F;
        resolve_anc_box_height_bounds(par_id, p_def, p_def_v, p_max, p_max_v);
        if (p_def) return p_def_v;
        if (p_max) return p_max_v;
        for (GravityBoxId anc = par_b.parent;
             anc != GRAVITY_BOX_INVALID && anc < tree->boxes.size();
             anc = tree->boxes[anc].parent) {
            const BoxRecord& ab = tree->boxes[anc];
            const GravityComputedStyleExt* aex = box_ext(tree, anc);
            const GravityCssOverflow ov_y =
                (aex != nullptr && aex->overflow_y != GRAVITY_OVERFLOW_VISIBLE)
                    ? aex->overflow_y
                    : ab.style.overflow_y;
            const bool is_scroll_cont =
                (ov_y == GRAVITY_OVERFLOW_HIDDEN || ov_y == GRAVITY_OVERFLOW_SCROLL ||
                 ov_y == GRAVITY_OVERFLOW_AUTO);
            if (!is_scroll_cont) continue;
            bool a_def = false;
            float a_def_v = 0.0F;
            bool a_max = false;
            float a_max_v = 0.0F;
            resolve_anc_box_height_bounds(anc, a_def, a_def_v, a_max, a_max_v);
            if (a_def) return a_def_v;
            if (a_max) return a_max_v;
            /* CSS Writing Modes 3 §7.3.1: stop at the nearest scroll container ancestor; if it has
             * neither definite height nor max-height, fall back to the Initial Containing Block. */
            return opts.viewport_height_px;
        }
        return opts.viewport_height_px;
    };
    const float orth_avail_h = orth_vert_in_htb ? compute_orthogonal_vert_avail_height() : 0.0F;
    if (orth_vert_in_htb && eff_pct_h_basis <= 0.0F && orth_avail_h > 0.0F) {
        eff_pct_h_basis = orth_avail_h;
    }
    bool stretch_explicit_h = false;
    bool has_def_h =
        (b.style.height.unit == GRAVITY_LEN_PX ||
         (b.style.height.unit == GRAVITY_LEN_PERCENT && eff_pct_h_basis > 0.0F) ||
         (b.style.height.unit == GRAVITY_LEN_CALC && eff_pct_h_basis > 0.0F));
    const bool vert_intr_h =
        (!has_def_h && b.kind != GRAVITY_BOX_GRID && ex != nullptr &&
         is_vertical_writing_mode(ex->writing_mode) &&
         (b.style.height.unit == GRAVITY_LEN_MIN_CONTENT ||
          b.style.height.unit == GRAVITY_LEN_MAX_CONTENT));
    if (vert_intr_h) {
        has_def_h = true;
    } else if (!has_def_h && b.style.height.unit == GRAVITY_LEN_STRETCH &&
               relative_cb_has_definite_height(tree, box, eff_pct_h_basis)) {
        has_def_h = true;
        stretch_explicit_h = true;
    }
    bool stretch_vert_auto_h = false;
    if (!has_def_h && ex != nullptr && is_vertical_writing_mode(ex->writing_mode) &&
        b.kind == GRAVITY_BOX_BLOCK && b.style.float_mode == GRAVITY_FLOAT_NONE &&
        !is_inline_display(b.style.display) && !is_out_of_flow(b) &&
        container_content_height > 0.0F) {
        if (b.parent == GRAVITY_BOX_INVALID) {
            /* CSS Writing Modes 4 §7.2: root <html> in a vertical writing mode fills the
             * Initial Containing Block inline-size (viewport height). */
            stretch_vert_auto_h = true;
        } else if (b.parent < tree->boxes.size()) {
            const auto is_vert_blk_cont = [](GravityBoxKind k) noexcept -> bool {
                return k == GRAVITY_BOX_BLOCK || k == GRAVITY_BOX_ANONYMOUS_BLOCK ||
                       k == GRAVITY_BOX_INLINE_BLOCK || k == GRAVITY_BOX_TABLE_CELL;
            };
            if (is_vert_blk_cont(tree->boxes[b.parent].kind)) {
                for (GravityBoxId anc = b.parent; anc != GRAVITY_BOX_INVALID && anc < tree->boxes.size();
                     anc = tree->boxes[anc].parent) {
                    const BoxRecord& ab = tree->boxes[anc];
                    const GravityComputedStyleExt* aex = box_ext(tree, anc);
                    if (aex == nullptr || !is_vertical_writing_mode(aex->writing_mode)) break;
                    if (ab.parent == GRAVITY_BOX_INVALID ||
                        ab.style.height.unit == GRAVITY_LEN_PX ||
                        ab.style.height.unit == GRAVITY_LEN_PERCENT ||
                        ab.style.height.unit == GRAVITY_LEN_CALC) {
                        stretch_vert_auto_h = true;
                        break;
                    }
                    if (ab.kind != GRAVITY_BOX_BLOCK && ab.kind != GRAVITY_BOX_ANONYMOUS_BLOCK) break;
                    if (ab.style.float_mode != GRAVITY_FLOAT_NONE) break;
                }
            }
        }
    }
    float spec_ch = 0.0F;
    if (vert_intr_h) {
        const bool want_min_v = (b.style.height.unit == GRAVITY_LEN_MIN_CONTENT);
        float max_v = 0.0F;
        float sum_v = 0.0F;
        auto is_sp = [](char ch) noexcept -> bool {
            return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f';
        };
        for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
            const BoxRecord& cb = tree->boxes[ch];
            if (is_out_of_flow(cb)) continue;
            if (cb.kind == GRAVITY_BOX_TEXT) {
                const GravityComputedStyleExt* tex = box_ext(tree, ch);
                const float tls = tex != nullptr ? tex->letter_spacing_px : 0.0F;
                const float tws = tex != nullptr ? tex->word_spacing_px : 0.0F;
                const bool tna = font_is_explicit_non_ahem(tex);
                const float twf_ch = (tex != nullptr) ? tex->loaded_font_ch_ratio : 0.0F;
                const float full_v =
                    measure_text(opts, cb.text, cb.style.font_size_px, cb.style.font_weight, tls, tws, tna, twf_ch, tex).width_px;
                sum_v += full_v;
                size_t wi = 0U;
                while (wi < cb.text.size()) {
                    while (wi < cb.text.size() && is_sp(cb.text[wi])) ++wi;
                    const size_t ws = wi;
                    while (wi < cb.text.size() && !is_sp(cb.text[wi])) ++wi;
                    if (wi > ws) {
                        const float ww = measure_text(opts, std::string_view(cb.text.data() + ws, wi - ws),
                                                      cb.style.font_size_px, cb.style.font_weight, tls, tws, tna, twf_ch, tex)
                                             .width_px;
                        max_v = std::max(max_v, ww);
                    }
                }
            } else {
                const float ch_h = resolve_box_prop_px(tree, ch, "height", cb.style.height, 0.0F, 0.0F);
                max_v = std::max(max_v, ch_h);
                sum_v += ch_h;
            }
        }
        const float target_vh = want_min_v ? max_v : sum_v;
        spec_ch = clamp_dimension_box(tree, box, false, target_vh, eff_min_h, eff_max_h, eff_pct_h_basis,
                                      nullptr);
    } else if (stretch_vert_auto_h || stretch_explicit_h) {
        const GravityEdgeSizes v_mar = resolve_box_edges_px(tree, box, true, pct_edge_basis_v);
        float eff_mt = v_mar.top;
        float eff_mb = v_mar.bottom;
        if (stretch_explicit_h) {
            compute_stretch_effective_margins(tree, box, false, eff_mt, eff_mb, eff_mt, eff_mb);
        }
        const float raw_stretch =
            std::max(0.0F, eff_pct_h_basis - v_chrome - eff_mt - eff_mb);
        spec_ch = clamp_dimension_box(tree, box, false, raw_stretch, eff_min_h,
                                      eff_max_h, eff_pct_h_basis, nullptr);
        has_def_h = true;
    } else if (has_def_h) {
        spec_ch = resolve_box_prop_px(tree, box, "height", b.style.height, eff_pct_h_basis, 0.0F);
        if (b.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
            spec_ch = std::max(0.0F, spec_ch - v_chrome);
        }
        spec_ch = clamp_dimension_box(tree, box, false, spec_ch, eff_min_h,
                                      eff_max_h, eff_pct_h_basis, nullptr);
    }

    resolve_horizontal_block_constraints(tree, box, container_content_width, has_definite_width,
                                         has_def_h ? spec_ch : -1.0F, eff_pct_h_basis);
    const float cw = b.content_box.width;

    const float eff_ratio =
        (ex != nullptr && ex->has_aspect_ratio && ex->aspect_ratio > 0.0F)
            ? ex->aspect_ratio
            : ((b.has_intrinsic_ratio && b.intrinsic_hint_w > 0.0F && b.intrinsic_hint_h > 0.0F)
                   ? (b.intrinsic_hint_w / b.intrinsic_hint_h)
                   : 0.0F);
    bool eff_def_h = has_def_h;
    if (!has_def_h && eff_ratio > 0.0F) {
        const float raw_ar_h = cw / eff_ratio;
        spec_ch = clamp_dimension_box(tree, box, false, raw_ar_h, eff_min_h,
                                      eff_max_h, container_content_height, nullptr);
        /* CSS 2.2 §10.4 / CSS Sizing L3 §5: when an auto-sized replaced element's
         * derived height is clamped by min-height/max-height, transfer the clamp back
         * onto auto width through the intrinsic aspect ratio. */
        const bool w_auto =
            (b.style.width.unit == GRAVITY_LEN_AUTO || b.style.width.unit == GRAVITY_LEN_NONE);
        if (b.has_intrinsic_hint && w_auto && std::fabs(spec_ch - raw_ar_h) > 1e-3F) {
            b.content_box.width = clamp_dimension_box(
                tree, box, true, spec_ch * eff_ratio, b.style.min_width, b.style.max_width,
                container_content_width, nullptr);
            update_border_box_from_content(b);
        }
        eff_def_h = true;
    } else if (!has_def_h && b.has_intrinsic_hint && b.intrinsic_hint_h > 0.0F) {
        spec_ch = b.intrinsic_hint_h;
    }

    b.content_box.x += b.padding.left + b.border.left;
    b.content_box.y += b.padding.top + b.border.top;
    float cx = b.content_box.x;
    float cy = b.content_box.y;

    GravityBoxId fs_legend_box = find_fieldset_rendered_legend(tree, box);
    GravityBoxId fs_legend_prev = GRAVITY_BOX_INVALID;
    GravityBoxId fs_legend_next = GRAVITY_BOX_INVALID;
    float fs_legend_extra_blk = 0.0F;
    bool fs_legend_vert = false;
    bool fs_legend_vert_rl = false;
    if (fs_legend_box != GRAVITY_BOX_INVALID) {
        fs_legend_next = tree->boxes[fs_legend_box].next_sibling;
        if (tree->boxes[box].first_child == fs_legend_box) {
            tree->boxes[box].first_child = fs_legend_next;
        } else {
            for (GravityBoxId p = tree->boxes[box].first_child; p != GRAVITY_BOX_INVALID;
                 p = tree->boxes[p].next_sibling) {
                if (tree->boxes[p].next_sibling == fs_legend_box) {
                    fs_legend_prev = p;
                    tree->boxes[p].next_sibling = fs_legend_next;
                    break;
                }
            }
        }
        if (tree->boxes[box].last_child == fs_legend_box) {
            tree->boxes[box].last_child = fs_legend_prev;
        }
        tree->boxes[fs_legend_box].next_sibling = GRAVITY_BOX_INVALID;

        const IntrinsicSizes leg_intr = compute_intrinsic_sizes(tree, fs_legend_box, opts);
        const GravityEdgeSizes leg_m = resolve_box_edges_px(tree, fs_legend_box, true, cw);
        const bool leg_auto_w = (tree->boxes[fs_legend_box].style.width.unit == GRAVITY_LEN_AUTO ||
                                 tree->boxes[fs_legend_box].style.width.unit == GRAVITY_LEN_NONE);
        const float leg_w = leg_auto_w ? std::min(cw, leg_intr.max_content_width) : cw;
        FloatTracker leg_fl;
        layout_box_node(tree, styles, fs_legend_box, leg_w, spec_ch, false, opts, depth + 1U,
                        &leg_fl, 0.0F, nullptr);
        const BoxRecord& leg_b = tree->boxes[fs_legend_box];
        const GravityEdgeSizes clean_fs_pad = resolve_box_edges_px(tree, box, false, pct_edge_basis_v);
        const GravityEdgeSizes clean_fs_brd = resolve_edges_px(tree->boxes[box].style.border_width, pct_edge_basis_v);
        fs_legend_vert = (ex != nullptr && is_vertical_writing_mode(ex->writing_mode));
        fs_legend_vert_rl = (ex != nullptr && is_vertical_rl_order(ex->writing_mode));
        /* CSS Contain 2 §3.1: size-contained <fieldset> without contain-intrinsic-height
         * is sized as if it had no legend/contents. */
        const bool fs_size_contained =
            (ex != nullptr && (ex->contain_flags & GRAVITY_CONTAIN_SIZE) != 0U &&
             ex->contain_intrinsic_height.unit != GRAVITY_LEN_PX);
        if (!fs_size_contained) {
            if (!fs_legend_vert) {
                const float leg_outer_h = leg_b.border_box.height + leg_b.margin.top + leg_b.margin.bottom;
                fs_legend_extra_blk = std::max(0.0F, leg_outer_h - clean_fs_brd.top);
                const float old_pt = tree->boxes[box].padding.top;
                const float new_pt = clean_fs_pad.top + fs_legend_extra_blk;
                tree->boxes[box].padding.top = new_pt;
                cy += (new_pt - old_pt);
                tree->boxes[box].content_box.y = cy;
            } else if (fs_legend_vert_rl) {
                const float leg_outer_w = leg_b.border_box.width + leg_b.margin.left + leg_b.margin.right;
                fs_legend_extra_blk = std::max(0.0F, leg_outer_w - clean_fs_brd.right);
                tree->boxes[box].padding.right = clean_fs_pad.right + fs_legend_extra_blk;
            } else {
                const float leg_outer_w = leg_b.border_box.width + leg_b.margin.left + leg_b.margin.right;
                fs_legend_extra_blk = std::max(0.0F, leg_outer_w - clean_fs_brd.left);
                const float old_pl = tree->boxes[box].padding.left;
                const float new_pl = clean_fs_pad.left + fs_legend_extra_blk;
                tree->boxes[box].padding.left = new_pl;
                cx += (new_pl - old_pl);
                tree->boxes[box].content_box.x = cx;
            }
        }
        (void)leg_m;
    }

    FloatTracker own_bfc_floats;
    /* Re-index tree->boxes[box] because legend layout or descendant inline splits may reallocate tree->boxes. */
    FloatTracker* float_ctx =
        establishes_bfc(tree, tree->boxes[box])
            ? &own_bfc_floats
            : (inherited_bfc_floats != nullptr ? inherited_bfc_floats : &own_bfc_floats);

    float used_h = 0.0F;
    float used_vert_w = 0.0F;
    const GravityBoxKind self_kind = tree->boxes[box].kind;
    if (self_kind == GRAVITY_BOX_FLEX) {
        const BoxRecord& bf = tree->boxes[box];
        const bool is_col_wrap =
            ((bf.style.flex_direction == GRAVITY_FLEX_COLUMN ||
              bf.style.flex_direction == GRAVITY_FLEX_COLUMN_REVERSE) &&
             bf.style.flex_wrap != GRAVITY_FLEX_NOWRAP);
        const bool flex_intr_h_bound =
            bf.style.height.unit == GRAVITY_LEN_PX && !bf.oof_height_pre_resolved &&
            !stretch_vert_auto_h && !stretch_explicit_h && !is_col_wrap &&
            (eff_min_h.unit == GRAVITY_LEN_MIN_CONTENT || eff_min_h.unit == GRAVITY_LEN_MAX_CONTENT ||
             eff_min_h.unit == GRAVITY_LEN_FIT_CONTENT ||
             eff_max_h.unit == GRAVITY_LEN_MIN_CONTENT || eff_max_h.unit == GRAVITY_LEN_MAX_CONTENT ||
             eff_max_h.unit == GRAVITY_LEN_FIT_CONTENT);
        layout_flex_container(tree, styles, box, cw, spec_ch, eff_def_h && !flex_intr_h_bound,
                              opts, depth, used_h, eff_pct_h_basis);
    } else if (self_kind == GRAVITY_BOX_GRID) {
        const BoxRecord& bg = tree->boxes[box];
        float grid_min_h = 0.0F;
        if (!eff_def_h && bg.style.min_height.unit != GRAVITY_LEN_NONE &&
            bg.style.min_height.unit != GRAVITY_LEN_AUTO) {
            constexpr float kPctEps = 1e-4F;
            const bool pct_ok = (container_content_height >= 0.0F) ||
                                (bg.style.min_height.unit != GRAVITY_LEN_PERCENT &&
                                 !(bg.style.min_height.unit == GRAVITY_LEN_CALC &&
                                   std::fabs(bg.style.min_height.percent) > kPctEps));
            if (pct_ok) {
                grid_min_h = clamp_dimension_box(tree, box, false, 0.0F, bg.style.min_height,
                                                 eff_max_h, std::max(0.0F, container_content_height),
                                                 nullptr);
            }
        }
        layout_grid_container(tree, styles, box, cw, spec_ch, eff_def_h, opts, depth, used_h,
                              grid_min_h);
    } else if (self_kind == GRAVITY_BOX_TABLE) {
        const BoxRecord& bt = tree->boxes[box];
        const bool tbl_has_cs_w =
            (ex != nullptr &&
             (ex->calc_size_mask & static_cast<uint8_t>(1U << GRAVITY_CALCSIZE_SLOT_WIDTH)) != 0U);
        const bool table_def_w =
            (bt.style.width.unit != GRAVITY_LEN_AUTO && bt.style.width.unit != GRAVITY_LEN_NONE) ||
            bt.is_stretched_grid_item || tbl_has_cs_w || (eff_ratio > 0.0F && has_def_h);
        const float max_tbl_outer_w =
            (has_definite_width || container_content_width > 0.0F)
                ? clamp_dimension_box(
                      tree, box, true,
                      std::max(0.0F, container_content_width - bt.margin.left - bt.margin.right),
                      bt.style.min_width, bt.style.max_width, container_content_width, nullptr)
                : -1.0F;
        layout_table_container(tree, styles, box, cw, spec_ch, container_content_height,
                               table_def_w, has_def_h, opts, depth, used_h, max_tbl_outer_w);
        BoxRecord& tb = tree->boxes[box];
        const bool ml_a = (tb.style.margin.left.unit == GRAVITY_LEN_AUTO);
        const bool mr_a = (tb.style.margin.right.unit == GRAVITY_LEN_AUTO);
        if (has_definite_width && (ml_a || mr_a)) {
            const float old_ml = tb.margin.left;
            const float tbl_chrome = tb.padding.left + tb.padding.right + tb.border.left + tb.border.right;
            const float fixed_ml = ml_a ? 0.0F : tb.margin.left;
            const float fixed_mr = mr_a ? 0.0F : tb.margin.right;
            const float free_s = container_content_width -
                                 (tb.content_box.width + tbl_chrome + fixed_ml + fixed_mr);
            if (ml_a && mr_a) {
                const float h_m = std::max(0.0F, free_s * kHalf);
                tb.margin.left = h_m;
                tb.margin.right = h_m;
            } else if (ml_a) {
                tb.margin.left = std::max(0.0F, free_s);
            } else {
                tb.margin.right = std::max(0.0F, free_s);
            }
            const float ml_shift = tb.margin.left - old_ml;
            if (std::fabs(ml_shift) > kFlowEps) {
                shift_box_subtree(tree, box, ml_shift, 0.0F);
            }
        }
    } else {
        const bool is_vert_mc = (ex != nullptr && is_vertical_writing_mode(ex->writing_mode));
        const bool vert_rl_mc = (ex != nullptr && is_vertical_rl_order(ex->writing_mode));
        const float mc_avail_il =
            is_vert_mc ? (has_def_h ? spec_ch : 0.0F) : cw;
        uint32_t mc_n = 1U;
        float mc_col_il = mc_avail_il;
        float mc_gap = 0.0F;
        const bool mc_count_only =
            (ex != nullptr && ex->column_count > 1U &&
             (ex->column_width.unit != GRAVITY_LEN_PX || ex->column_width.value <= 0.0F));
        const bool is_mc_container =
            (ex != nullptr &&
             self_kind != GRAVITY_BOX_GRID && self_kind != GRAVITY_BOX_FLEX &&
             (ex->column_count > 0U ||
              (ex->column_width.unit == GRAVITY_LEN_PX && ex->column_width.value > 0.0F)) &&
             (mc_avail_il > 0.0F || (is_vert_mc && mc_count_only)));
        if (is_mc_container) {
            const GravityCssLength eff_cgap = tree->boxes[box].style.column_gap;
            const float mc_font_px = tree->boxes[box].style.font_size_px;
            mc_gap = (eff_cgap.unit == GRAVITY_LEN_AUTO || eff_cgap.unit == GRAVITY_LEN_NONE)
                         ? (mc_font_px * static_cast<float>(GRAVITY_CSS_MULTICOL_GAP_DEFAULT_EM))
                         : resolve_box_prop_px(tree, box, "column-gap", eff_cgap, mc_avail_il, 0.0F);
            mc_gap = std::max(0.0F, mc_gap);
            const float req_cw =
                (ex->column_width.unit == GRAVITY_LEN_PX && ex->column_width.value > 0.0F)
                    ? ex->column_width.value
                    : 0.0F;
            if (req_cw <= 0.0F) {
                mc_n = std::clamp(ex->column_count, 1U,
                                  static_cast<uint32_t>(GRAVITY_LAYOUT_MAX_COLUMNS));
            } else if (ex->column_count == 0U) {
                mc_n = static_cast<uint32_t>(
                    std::max(1.0F, std::floor((mc_avail_il + mc_gap) / (req_cw + mc_gap))));
                mc_n = std::min(mc_n, static_cast<uint32_t>(GRAVITY_LAYOUT_MAX_COLUMNS));
            } else {
                const uint32_t fit_n = static_cast<uint32_t>(
                    std::max(1.0F, std::floor((mc_avail_il + mc_gap) / (req_cw + mc_gap))));
                mc_n = std::max(1U, std::min({ex->column_count, fit_n,
                                              static_cast<uint32_t>(GRAVITY_LAYOUT_MAX_COLUMNS)}));
            }
            mc_col_il = std::max(
                0.0F, (mc_avail_il - static_cast<float>(mc_n - 1U) * mc_gap) / static_cast<float>(mc_n));
        }

        bool mc_single_col_has_spanner = false;
        if (is_mc_container && mc_n == 1U) {
            constexpr size_t kSingleColScanCap = 128U;
            std::vector<GravityBoxId> sc_q;
            for (GravityBoxId ch = tree->boxes[box].first_child; ch != GRAVITY_BOX_INVALID;
                 ch = tree->boxes[ch].next_sibling) {
                sc_q.push_back(ch);
            }
            for (size_t qi = 0U; qi < sc_q.size() && qi < kSingleColScanCap; ++qi) {
                const BoxRecord& cr = tree->boxes[sc_q[qi]];
                if (is_out_of_flow(cr) || cr.style.float_mode != GRAVITY_FLOAT_NONE ||
                    cr.pseudo_kind == kSyntheticOutsideMarkerPseudoKind) {
                    continue;
                }
                const GravityComputedStyleExt* crex = box_ext(tree, sc_q[qi]);
                if (crex != nullptr && crex->column_span_all) {
                    mc_single_col_has_spanner = true;
                    break;
                }
                if ((cr.kind == GRAVITY_BOX_BLOCK || cr.kind == GRAVITY_BOX_ANONYMOUS_BLOCK) &&
                    !establishes_bfc(tree, cr)) {
                    for (GravityBoxId gch = cr.first_child; gch != GRAVITY_BOX_INVALID;
                         gch = tree->boxes[gch].next_sibling) {
                        sc_q.push_back(gch);
                    }
                }
            }
        }

        if (mc_n > 1U || mc_single_col_has_spanner) {
            /* Unwrap any synthetic column-group boxes from an earlier layout pass for idempotency. */
            tree->multicol_projections.erase(box);
            std::vector<GravityBoxId> mc_orig_order;
            for (GravityBoxId ch = tree->boxes[box].first_child; ch != GRAVITY_BOX_INVALID;
                 ch = tree->boxes[ch].next_sibling) {
                if (tree->boxes[ch].dom_node == GRAVITY_NODE_INVALID &&
                    tree->multicol_projections.contains(ch)) {
                    for (GravityBoxId gch = tree->boxes[ch].first_child; gch != GRAVITY_BOX_INVALID;
                         gch = tree->boxes[gch].next_sibling) {
                        tree->boxes[gch].parent = box;
                        mc_orig_order.push_back(gch);
                    }
                    tree->boxes[ch].first_child = GRAVITY_BOX_INVALID;
                    tree->boxes[ch].last_child = GRAVITY_BOX_INVALID;
                    tree->multicol_projections.erase(ch);
                } else {
                    mc_orig_order.push_back(ch);
                }
            }
            auto set_children_of = [&](GravityBoxId parent_id, const std::vector<GravityBoxId>& seq) {
                tree->boxes[parent_id].first_child = seq.empty() ? GRAVITY_BOX_INVALID : seq.front();
                tree->boxes[parent_id].last_child = seq.empty() ? GRAVITY_BOX_INVALID : seq.back();
                for (size_t si = 0U; si < seq.size(); ++si) {
                    tree->boxes[seq[si]].parent = parent_id;
                    tree->boxes[seq[si]].next_sibling =
                        (si + 1U < seq.size()) ? seq[si + 1U] : GRAVITY_BOX_INVALID;
                }
            };
            auto is_spanner_child = [&](GravityBoxId cid) noexcept -> bool {
                const BoxRecord& r = tree->boxes[cid];
                if (is_out_of_flow(r) || r.style.float_mode != GRAVITY_FLOAT_NONE ||
                    r.pseudo_kind == kSyntheticOutsideMarkerPseudoKind) {
                    return false;
                }
                if (r.kind != GRAVITY_BOX_BLOCK && r.kind != GRAVITY_BOX_FLEX &&
                    r.kind != GRAVITY_BOX_GRID && r.kind != GRAVITY_BOX_TABLE) {
                    return false;
                }
                const GravityComputedStyleExt* rex_mc = box_ext(tree, cid);
                return rex_mc != nullptr && rex_mc->column_span_all;
            };
            /* CSS Multicol 1 §6.1: column-span: all applies to in-flow block descendants within
             * the same BFC as the multicol container, splitting enclosing non-BFC wrapper blocks. */
            auto can_propagate_spanner_through = [&](GravityBoxId cid) noexcept -> bool {
                const BoxRecord& r = tree->boxes[cid];
                if (is_out_of_flow(r) || r.style.float_mode != GRAVITY_FLOAT_NONE ||
                    r.pseudo_kind == kSyntheticOutsideMarkerPseudoKind) {
                    return false;
                }
                if (r.kind != GRAVITY_BOX_BLOCK && r.kind != GRAVITY_BOX_ANONYMOUS_BLOCK) return false;
                if (establishes_bfc(tree, r)) return false;
                if (r.style.overflow_x != GRAVITY_OVERFLOW_VISIBLE ||
                    r.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE) {
                    return false;
                }
                const GravityComputedStyleExt* rex_mc = box_ext(tree, cid);
                if (r.style.transform.has_transform) return false;
                if (rex_mc != nullptr &&
                    (rex_mc->overflow_x != GRAVITY_OVERFLOW_VISIBLE ||
                     rex_mc->overflow_y != GRAVITY_OVERFLOW_VISIBLE ||
                     rex_mc->transform_3d.has_3d || rex_mc->transform_3d.has_pct_translate ||
                     rex_mc->has_scale || rex_mc->has_rotate || rex_mc->will_change_cb ||
                     rex_mc->has_filter_effect)) {
                    return false;
                }
                return true;
            };
            constexpr size_t kMaxSpannerNestDepth = 32U;
            auto subtree_has_spanner = [&](auto& self_fn, GravityBoxId cid, size_t nest_d) noexcept -> bool {
                if (is_spanner_child(cid)) return true;
                if (nest_d >= kMaxSpannerNestDepth || !can_propagate_spanner_through(cid)) return false;
                for (GravityBoxId ch = tree->boxes[cid].first_child; ch != GRAVITY_BOX_INVALID;
                     ch = tree->boxes[ch].next_sibling) {
                    if (self_fn(self_fn, ch, nest_d + 1U)) return true;
                }
                return false;
            };
            bool has_any_spanner = false;
            bool has_nested_spanner = false;
            for (const GravityBoxId cid : mc_orig_order) {
                if (is_spanner_child(cid)) {
                    has_any_spanner = true;
                } else if (subtree_has_spanner(subtree_has_spanner, cid, 0U)) {
                    has_any_spanner = true;
                    has_nested_spanner = true;
                }
            }
            struct SplitWrapperTrack {
                std::vector<GravityBoxId> frags;
                float remaining_b = 0.0F;
                bool active = false;
            };
            std::vector<SplitWrapperTrack> split_wrapper_tracks;
            if (has_nested_spanner) {
                auto flatten_wrapper = [&](auto& self_flat, GravityBoxId wid, size_t nest_d,
                                           std::vector<GravityBoxId>& out_seq) -> void {
                    std::vector<GravityBoxId> w_children;
                    for (GravityBoxId ch = tree->boxes[wid].first_child; ch != GRAVITY_BOX_INVALID;
                         ch = tree->boxes[ch].next_sibling) {
                        w_children.push_back(ch);
                    }
                    tree->boxes[wid].first_child = GRAVITY_BOX_INVALID;
                    tree->boxes[wid].last_child = GRAVITY_BOX_INVALID;
                    std::vector<GravityBoxId> flat_ch;
                    for (const GravityBoxId ch : w_children) {
                        if (!is_spanner_child(ch) && nest_d < kMaxSpannerNestDepth &&
                            subtree_has_spanner(subtree_has_spanner, ch, nest_d + 1U)) {
                            self_flat(self_flat, ch, nest_d + 1U, flat_ch);
                        } else {
                            flat_ch.push_back(ch);
                        }
                    }
                    std::vector<std::vector<GravityBoxId>> slices;
                    std::vector<GravityBoxId> spanners_in_w;
                    slices.emplace_back();
                    for (const GravityBoxId ch : flat_ch) {
                        if (is_spanner_child(ch)) {
                            spanners_in_w.push_back(ch);
                            slices.emplace_back();
                        } else {
                            slices.back().push_back(ch);
                        }
                    }
                    const GravityComputedStyle w_orig_st = tree->boxes[wid].style;
                    const GravityBoxKind w_kind = tree->boxes[wid].kind;
                    const size_t num_slices = slices.size();
                    const GravityCssLength zero_px{GRAVITY_LEN_PX, 0.0F, 0.0F};
                    const GravityCssLength auto_len{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                    SplitWrapperTrack sw_track{};
                    if (!is_vert_mc && w_orig_st.height.unit == GRAVITY_LEN_PX &&
                        w_orig_st.height.value > 0.0F) {
                        sw_track.remaining_b = w_orig_st.height.value;
                        sw_track.active = true;
                    }
                    for (size_t si = 0U; si < num_slices; ++si) {
                        GravityBoxId frag_id = wid;
                        if (si > 0U) {
                            frag_id = create_synthetic_box(tree, w_kind, w_orig_st);
                            if (const GravityComputedStyleExt* w_ex = box_ext(tree, wid); w_ex != nullptr) {
                                auto [fit, fins] = tree->synthetic_exts.try_emplace(frag_id);
                                (void)fins;
                                fit->second = *w_ex;
                            }
                        }
                        BoxRecord& fb = tree->boxes[frag_id];
                        if (si > 0U) {
                            if (is_vert_mc) {
                                if (vert_rl_mc) {
                                    fb.style.margin.right = zero_px;
                                    fb.style.padding.right = zero_px;
                                    fb.style.border_width.right = zero_px;
                                } else {
                                    fb.style.margin.left = zero_px;
                                    fb.style.padding.left = zero_px;
                                    fb.style.border_width.left = zero_px;
                                }
                                fb.style.width = auto_len;
                            } else {
                                fb.style.margin.top = zero_px;
                                fb.style.padding.top = zero_px;
                                fb.style.border_width.top = zero_px;
                                fb.style.height = auto_len;
                            }
                        }
                        if (si + 1U < num_slices) {
                            if (is_vert_mc) {
                                if (vert_rl_mc) {
                                    fb.style.margin.left = zero_px;
                                    fb.style.padding.left = zero_px;
                                    fb.style.border_width.left = zero_px;
                                } else {
                                    fb.style.margin.right = zero_px;
                                    fb.style.padding.right = zero_px;
                                    fb.style.border_width.right = zero_px;
                                }
                                fb.style.width = auto_len;
                            } else {
                                fb.style.margin.bottom = zero_px;
                                fb.style.padding.bottom = zero_px;
                                fb.style.border_width.bottom = zero_px;
                                fb.style.height = auto_len;
                            }
                        }
                        if (sw_track.active) {
                            fb.style.height = auto_len;
                            sw_track.frags.push_back(frag_id);
                        }
                        set_children_of(frag_id, slices[si]);
                        out_seq.push_back(frag_id);
                        if (si < spanners_in_w.size()) {
                            out_seq.push_back(spanners_in_w[si]);
                        }
                    }
                    if (sw_track.active && !sw_track.frags.empty()) {
                        split_wrapper_tracks.push_back(std::move(sw_track));
                    }
                };
                std::vector<GravityBoxId> expanded_order;
                expanded_order.reserve(mc_orig_order.size());
                for (const GravityBoxId cid : mc_orig_order) {
                    if (!is_spanner_child(cid) && subtree_has_spanner(subtree_has_spanner, cid, 0U)) {
                        flatten_wrapper(flatten_wrapper, cid, 0U, expanded_order);
                    } else {
                        expanded_order.push_back(cid);
                    }
                }
                mc_orig_order = std::move(expanded_order);
                ex = box_ext(tree, box);
            }

            struct Span {
                float a = 0.0F;
                float b = 0.0F;
                bool monolithic = false;
            };
            struct MarginBand {
                float ms = 0.0F;
                float s = 0.0F;
            };
            auto collect_fragment_spans_under = [&](GravityBoxId root_parent,
                                                    float strip_origin_b,
                                                    float atomic_cap_b,
                                                    std::vector<float>& out_forced_breaks,
                                                    std::vector<MarginBand>& out_margin_bands) -> std::vector<Span> {
                out_forced_breaks.clear();
                out_margin_bands.clear();
                std::vector<Span> spans;
                struct FragWalkItem {
                    GravityBoxId id = GRAVITY_BOX_INVALID;
                    GravityBoxKind parent_kind = GRAVITY_BOX_BLOCK;
                    bool block_before_prop = false;
                    bool block_after_prop = false;
                };
                std::vector<FragWalkItem> stk;
                for (GravityBoxId ch = tree->boxes[root_parent].first_child; ch != GRAVITY_BOX_INVALID;
                     ch = tree->boxes[ch].next_sibling) {
                    stk.push_back(FragWalkItem{ch, tree->boxes[root_parent].kind, false, false});
                }
                while (!stk.empty()) {
                    const FragWalkItem fwi = stk.back();
                    const GravityBoxId bid = fwi.id;
                    const GravityBoxKind parent_kind = fwi.parent_kind;
                    const bool block_before_prop = fwi.block_before_prop;
                    const bool block_after_prop = fwi.block_after_prop;
                    stk.pop_back();
                    const BoxRecord& rec = tree->boxes[bid];
                    if (is_out_of_flow(rec)) continue;
                    auto rect_to_span = [&](const GravityRect& r, const GravityEdgeSizes& mar,
                                            float& os, float& oe) noexcept {
                        if (is_vert_mc) {
                            const float rx0 = r.x - mar.left;
                            const float rx1 = r.x + r.width + mar.right;
                            os = vert_rl_mc ? (strip_origin_b - rx1) : (rx0 - strip_origin_b);
                            oe = vert_rl_mc ? (strip_origin_b - rx0) : (rx1 - strip_origin_b);
                        } else {
                            os = (r.y - mar.top) - strip_origin_b;
                            oe = (r.y + r.height + mar.bottom) - strip_origin_b;
                        }
                    };
                    float s = 0.0F;
                    float e = 0.0F;
                    /* CSS Break 3 §3.1: unforced column breaks truncate adjoining block margins to 0,
                     * so record explicit leading margin bands [ms, s] for truncation while keeping
                     * border-box spans and margin-edge forced break markers exact. */
                    const GravityEdgeSizes zero_span_m{};
                    rect_to_span(rec.border_box, zero_span_m, s, e);
                    float ms = s;
                    float me = e;
                    rect_to_span(rec.border_box, rec.margin, ms, me);
                    if (s > ms + kFlowEps && s > kFlowEps) {
                        out_margin_bands.push_back(MarginBand{std::max(0.0F, ms), s});
                    }
                    if (me > e + kFlowEps && me > kFlowEps) {
                        out_margin_bands.push_back(MarginBand{std::max(0.0F, e), me});
                    }
                    const GravityComputedStyleExt* rec_ex = box_ext(tree, bid);
                    const uint8_t bf = (rec_ex != nullptr) ? rec_ex->break_flags : 0U;
                    /* CSS Contain 2 §3.2 / CSS Break 3 §3.2: layout containment blocks first/last-child
                     * break propagation out of the box while allowing interior Class A breaks between siblings. */
                    if (!block_before_prop && (bf & kBreakFlagBeforeForced) != 0U && ms > kFlowEps) {
                        out_forced_breaks.push_back(ms);
                    }
                    if (!block_after_prop && (bf & kBreakFlagAfterForced) != 0U && me > kFlowEps) {
                        out_forced_breaks.push_back(me);
                    }
                    const bool is_monolithic_size_c =
                        (rec_ex != nullptr && (rec_ex->contain_flags & GRAVITY_CONTAIN_SIZE) != 0U);
                    if (is_monolithic_size_c) {
                        /* CSS Contain 2 §3.1 / CSS Break 3 §4.1: size-contained elements are monolithic;
                         * include visual descendant overflow extent in one unbreakable span. */
                        float mono_e = e;
                        std::vector<GravityBoxId> mstk;
                        for (GravityBoxId ch = rec.first_child; ch != GRAVITY_BOX_INVALID;
                             ch = tree->boxes[ch].next_sibling) {
                            mstk.push_back(ch);
                        }
                        while (!mstk.empty()) {
                            const GravityBoxId mid = mstk.back();
                            mstk.pop_back();
                            const BoxRecord& mb = tree->boxes[mid];
                            if (is_out_of_flow(mb)) continue;
                            float cs = 0.0F;
                            float ce = 0.0F;
                            rect_to_span(mb.border_box, zero_span_m, cs, ce);
                            mono_e = std::max(mono_e, ce);
                            for (const auto& tlf : mb.text_line_frags) {
                                float tfs = 0.0F;
                                float tfe = 0.0F;
                                rect_to_span(tlf.content_box, zero_span_m, tfs, tfe);
                                mono_e = std::max(mono_e, tfe);
                            }
                            for (GravityBoxId ch = mb.first_child; ch != GRAVITY_BOX_INVALID;
                                 ch = tree->boxes[ch].next_sibling) {
                                mstk.push_back(ch);
                            }
                        }
                        if (rec.style.visibility == GRAVITY_VISIBILITY_VISIBLE &&
                            mono_e > s + kFlowEps && mono_e > 0.0F) {
                            spans.push_back(Span{std::max(0.0F, s), mono_e, true});
                        }
                        continue;
                    }
                    if (rec.kind == GRAVITY_BOX_TEXT && rec.text_line_frags.size() > 1U) {
                        if (rec.style.visibility == GRAVITY_VISIBILITY_VISIBLE) {
                            const GravityEdgeSizes zero_m{};
                            for (const auto& tlf : rec.text_line_frags) {
                                float fs = 0.0F;
                                float fe = 0.0F;
                                rect_to_span(tlf.content_box, zero_m, fs, fe);
                                if (fe > fs + kFlowEps && fe > 0.0F) {
                                    spans.push_back(Span{std::max(0.0F, fs), fe, false});
                                }
                            }
                        }
                        continue;
                    }
                    const bool is_atomic_item =
                        ((bf & kBreakFlagInsideAvoid) != 0U) ||
                        ((parent_kind == GRAVITY_BOX_GRID || parent_kind == GRAVITY_BOX_FLEX) &&
                         rec.kind != GRAVITY_BOX_GRID && rec.kind != GRAVITY_BOX_FLEX &&
                         (atomic_cap_b <= 0.0F || (e - s) <= atomic_cap_b + kFlowEps));
                    const bool is_nested_mc =
                        (bid != root_parent && tree->multicol_projections.contains(bid));
                    const bool is_fragmentable_empty_block =
                        (rec.kind == GRAVITY_BOX_BLOCK && rec.first_child == GRAVITY_BOX_INVALID &&
                         !rec.has_intrinsic_hint && !is_atomic_item && !is_nested_mc);
                    const bool is_leaf_unit =
                        is_atomic_item || is_nested_mc ||
                        (rec.kind == GRAVITY_BOX_TEXT ||
                         (rec.first_child == GRAVITY_BOX_INVALID && !is_fragmentable_empty_block));
                    if (is_leaf_unit) {
                        if (rec.style.visibility == GRAVITY_VISIBILITY_VISIBLE &&
                            e > s + kFlowEps && e > 0.0F) {
                            spans.push_back(Span{std::max(0.0F, s), e, false});
                        }
                    } else {
                        const bool is_lc =
                            (rec_ex != nullptr && (rec_ex->contain_flags & GRAVITY_CONTAIN_LAYOUT) != 0U);
                        std::vector<GravityBoxId> in_flow_kids;
                        for (GravityBoxId ch = rec.first_child; ch != GRAVITY_BOX_INVALID;
                             ch = tree->boxes[ch].next_sibling) {
                            if (!is_out_of_flow(tree->boxes[ch])) in_flow_kids.push_back(ch);
                        }
                        for (size_t ki = 0U; ki < in_flow_kids.size(); ++ki) {
                            const bool is_first_k = (ki == 0U);
                            const bool is_last_k = (ki + 1U == in_flow_kids.size());
                            const bool ch_block_b = is_first_k && (block_before_prop || is_lc);
                            const bool ch_block_a = is_last_k && (block_after_prop || is_lc);
                            stk.push_back(FragWalkItem{in_flow_kids[ki], rec.kind, ch_block_b, ch_block_a});
                        }
                    }
                }
                std::sort(spans.begin(), spans.end(),
                          [](const Span& u, const Span& v) noexcept { return u.a < v.a; });
                std::sort(out_forced_breaks.begin(), out_forced_breaks.end());
                out_forced_breaks.erase(
                    std::unique(out_forced_breaks.begin(), out_forced_breaks.end(),
                                [](float a, float b) noexcept { return std::fabs(a - b) <= kFlowEps; }),
                    out_forced_breaks.end());
                return spans;
            };

            const bool has_def_b = is_vert_mc ? has_definite_width : has_def_h;
            const BoxRecord& mc_b_ref = tree->boxes[box];
            const bool has_spec_mc_b = is_vert_mc
                ? (mc_b_ref.style.width.unit != GRAVITY_LEN_AUTO && mc_b_ref.style.width.unit != GRAVITY_LEN_NONE)
                : (mc_b_ref.style.height.unit != GRAVITY_LEN_AUTO && mc_b_ref.style.height.unit != GRAVITY_LEN_NONE);
            const float cap_b = is_vert_mc ? cw : spec_ch;
            const float min_col_px = static_cast<float>(GRAVITY_CSS_MULTICOL_MIN_COLUMN_WIDTH_PX);

            auto solve_group_projection = [&](GravityBoxId grp_id,
                                              float strip_origin_b,
                                              float total_strip_b,
                                              float grp_cap_lim,
                                              bool grp_has_cap,
                                              bool allow_fill_auto,
                                              gravity::layout_internal::MulticolProjection& out_mp) -> float {
                std::vector<float> forced_breaks;
                std::vector<MarginBand> margin_bands;
                const std::vector<Span> frag_spans = collect_fragment_spans_under(
                    grp_id, strip_origin_b, (grp_has_cap && grp_cap_lim > 0.0F) ? grp_cap_lim : 0.0F,
                    forced_breaks, margin_bands);
                bool has_monolithic_span = false;
                float effective_total_b = total_strip_b;
                for (const Span& sp : frag_spans) {
                    if (sp.monolithic) {
                        has_monolithic_span = true;
                        effective_total_b = std::max(effective_total_b, sp.b);
                    }
                }
                auto compute_balanced_page_span = [&]() noexcept -> float {
                    if (effective_total_b <= kFlowEps) return grp_has_cap ? grp_cap_lim : 0.0F;
                    if (allow_fill_auto && ex->column_fill_auto && has_spec_mc_b && grp_has_cap &&
                        grp_cap_lim > 0.0F) {
                        return grp_cap_lim;
                    }
                    if (grp_has_cap && grp_cap_lim > 0.0F &&
                        effective_total_b > static_cast<float>(mc_n) * grp_cap_lim + kFlowEps) {
                        return grp_cap_lim;
                    }
                    if (frag_spans.empty()) {
                        const float eq_s = effective_total_b / static_cast<float>(mc_n);
                        return (grp_has_cap && grp_cap_lim > 0.0F) ? std::min(grp_cap_lim, eq_s) : eq_s;
                    }
                    float lo = std::max(min_col_px, effective_total_b / static_cast<float>(mc_n));
                    for (const Span& sp : frag_spans) lo = std::max(lo, sp.b - sp.a);
                    float hi = std::max(lo, effective_total_b);
                    auto cols_for_cap = [&](float cap, float* out_realized_max) -> uint32_t {
                        uint32_t cnt = 1U;
                        float page_start = 0.0F;
                        float max_used = 0.0F;
                        size_t fbi = 0U;
                        for (const Span& sp : frag_spans) {
                            while (fbi < forced_breaks.size() && forced_breaks[fbi] <= sp.a + kFlowEps) {
                                if (forced_breaks[fbi] > page_start + kFlowEps) {
                                    ++cnt;
                                    page_start = forced_breaks[fbi];
                                }
                                ++fbi;
                            }
                            if (sp.b - page_start > cap + kFlowEps && sp.a > page_start + kFlowEps) {
                                ++cnt;
                                page_start = sp.a;
                            }
                            max_used = std::max(max_used, sp.b - page_start);
                        }
                        if (out_realized_max != nullptr) *out_realized_max = max_used;
                        return cnt;
                    };
                    constexpr size_t kMulticolIters =
                        static_cast<size_t>(GRAVITY_CSS_MULTICOL_BALANCE_MAX_ITER);
                    float best = hi;
                    for (size_t iter = 0U; iter < kMulticolIters; ++iter) {
                        const float mid = lo + (hi - lo) * kHalf;
                        if (cols_for_cap(mid, nullptr) <= mc_n) {
                            best = mid;
                            hi = mid;
                        } else {
                            lo = mid;
                        }
                    }
                    /* Snap page_b up to the exact realized maximum column height so cumulative
                     * pagination never drifts below a line boundary by kFlowEps. */
                    float realized_max = best;
                    (void)cols_for_cap(best, &realized_max);
                    const float exact_best = std::max(best, realized_max);
                    return (grp_has_cap && grp_cap_lim > 0.0F) ? std::min(grp_cap_lim, exact_best)
                                                               : exact_best;
                };

                static constexpr float kMinFragmentainerProgressPx = 1.0F;
                const bool zero_def_cap = (grp_has_cap && grp_cap_lim <= kFlowEps && effective_total_b > kFlowEps);
                const float page_b =
                    (effective_total_b <= kFlowEps)
                        ? 0.0F
                        : (zero_def_cap ? kMinFragmentainerProgressPx
                                        : std::max(min_col_px, compute_balanced_page_span()));
                out_mp = gravity::layout_internal::MulticolProjection{};
                if ((!zero_def_cap || has_monolithic_span) &&
                    (!frag_spans.empty() || !forced_breaks.empty()) &&
                    (effective_total_b > page_b + kFlowEps || !forced_breaks.empty() || has_monolithic_span)) {
                    float p_start = 0.0F;
                    bool prev_break_forced = false;
                    constexpr uint32_t kMaxFragPages = 256U;
                    while (out_mp.page_starts.size() < kMaxFragPages) {
                        /* CSS Break 3 §3.1: truncate adjoining block-start margins to 0 at
                         * unforced column breaks only when p_start lands inside an explicit
                         * block-start margin band [ms, s] (preserving relative offsets/chrome). */
                        if (!out_mp.page_starts.empty() && !prev_break_forced) {
                            float snap_to = p_start;
                            for (const MarginBand& mb : margin_bands) {
                                if (mb.ms <= p_start + kFlowEps && mb.s > snap_to + kFlowEps) {
                                    bool fb_between = false;
                                    for (const float fb : forced_breaks) {
                                        if (fb > p_start + kFlowEps && fb <= mb.s - kFlowEps) {
                                            fb_between = true;
                                            break;
                                        }
                                    }
                                    if (!fb_between) {
                                        snap_to = mb.s;
                                    }
                                }
                            }
                            p_start = snap_to;
                        }
                        float next_break = kUnsetSizeSentinelPx;
                        bool cur_break_forced = false;
                        for (const float fb : forced_breaks) {
                            if (fb > p_start + kFlowEps && fb <= p_start + page_b + kFlowEps) {
                                next_break = fb;
                                cur_break_forced = true;
                                break;
                            }
                        }
                        float mono_overflow_end = kUnsetSizeSentinelPx;
                        if (next_break < 0.0F) {
                            for (const Span& sp : frag_spans) {
                                if (sp.monolithic && sp.a <= p_start + kFlowEps &&
                                    sp.b > p_start + page_b + kFlowEps) {
                                    mono_overflow_end = std::max(mono_overflow_end, sp.b);
                                } else if ((sp.monolithic || (sp.b - sp.a) <= page_b + kFlowEps) &&
                                           sp.b > p_start + page_b + kFlowEps &&
                                           sp.a > p_start + kFlowEps) {
                                    next_break = sp.a;
                                    break;
                                }
                            }
                        }
                        const float p_end = (mono_overflow_end > p_start + page_b + kFlowEps)
                                                ? mono_overflow_end
                                                : ((next_break > p_start + kFlowEps)
                                                       ? std::min(next_break, p_start + page_b)
                                                       : (p_start + page_b));
                        out_mp.page_starts.push_back(p_start);
                        out_mp.page_ends.push_back(p_end);
                        p_start = p_end;
                        prev_break_forced = cur_break_forced;
                        if (p_start >= effective_total_b - kFlowEps &&
                            (out_mp.page_starts.size() >= mc_n || has_monolithic_span)) {
                            break;
                        }
                    }
                } else if (effective_total_b > kFlowEps) {
                    const uint32_t seg_n = safe_ceil_multicol_pages(effective_total_b - kFlowEps, page_b);
                    for (uint32_t pi = 0U; pi < seg_n; ++pi) {
                        const float s_b = static_cast<float>(pi) * page_b;
                        out_mp.page_starts.push_back(s_b);
                        out_mp.page_ends.push_back(s_b + page_b);
                    }
                }
                const uint32_t calc_pages = std::max(
                    mc_n, out_mp.page_starts.empty()
                              ? (effective_total_b <= kFlowEps
                                     ? 0U
                                     : safe_ceil_multicol_pages(effective_total_b - kFlowEps, page_b))
                              : static_cast<uint32_t>(out_mp.page_starts.size()));
                uint32_t populated_cols = 0U;
                if (effective_total_b > kFlowEps) {
                    if (!out_mp.page_starts.empty()) {
                        for (size_t pi = 0U; pi < out_mp.page_starts.size(); ++pi) {
                            if (out_mp.page_starts[pi] < effective_total_b - kFlowEps) {
                                populated_cols = static_cast<uint32_t>(pi + 1U);
                            }
                        }
                    } else if (page_b > kFlowEps) {
                        populated_cols = safe_ceil_multicol_pages(effective_total_b - kFlowEps, page_b);
                    }
                }
                float max_emitted_page_b = page_b;
                for (size_t pi = 0U; pi < out_mp.page_starts.size() && pi < out_mp.page_ends.size(); ++pi) {
                    max_emitted_page_b = std::max(max_emitted_page_b, out_mp.page_ends[pi] - out_mp.page_starts[pi]);
                }
                out_mp.active = true;
                out_mp.is_vert = is_vert_mc;
                out_mp.vert_rl = vert_rl_mc;
                out_mp.rtl = (tree->boxes[box].style.direction == GRAVITY_DIRECTION_RTL);
                out_mp.col_count = populated_cols;
                out_mp.page_count = calc_pages;
                out_mp.col_inline_size = mc_col_il;
                out_mp.col_gap = mc_gap;
                out_mp.page_block_size = max_emitted_page_b;
                out_mp.strip_origin_b = strip_origin_b;
                out_mp.col_start_b = strip_origin_b;
                return page_b;
            };

            if (!has_any_spanner) {
                set_children_of(box, mc_orig_order);
                float total_strip_b = 0.0F;
                const float strip_origin_b =
                    is_vert_mc ? (vert_rl_mc ? (cx + cw) : cx) : cy;
                if (is_vert_mc) {
                    float dummy_h = 0.0F;
                    layout_block_children(tree, styles, box, cx, cy, cw, mc_col_il, true, opts, depth,
                                          float_ctx, dummy_h, out_outcome, &total_strip_b);
                } else {
                    layout_block_children(tree, styles, box, cx, cy, mc_col_il, spec_ch, has_def_h, opts,
                                          depth, float_ctx, total_strip_b, out_outcome, nullptr);
                }
                gravity::layout_internal::MulticolProjection mp{};
                const float page_b = solve_group_projection(box, strip_origin_b, total_strip_b, cap_b,
                                                            has_def_b, true, mp);
                /* CSS Overflow 4 §5.1: continue: discard on a constrained multicol discards overflow
                 * columns and fragments beyond the definite column count mc_n. */
                const bool mc_continue_discard =
                    (styles != nullptr && tree->boxes[box].dom_node != GRAVITY_NODE_INVALID &&
                     gravity_css_continue_is_discard(styles, tree->boxes[box].dom_node));
                if (mc_continue_discard && has_def_b && mc_n > 0U && mp.page_count > mc_n) {
                    const float mc_cut_b =
                        (mc_n <= mp.page_ends.size())
                            ? mp.page_ends[mc_n - 1U]
                            : (static_cast<float>(mc_n) * page_b);
                    if (mp.page_starts.size() > mc_n) {
                        mp.page_starts.resize(mc_n);
                        mp.page_ends.resize(mc_n);
                    }
                    mp.page_count = mc_n;
                    mp.col_count = std::min(mp.col_count, mc_n);
                    std::vector<GravityBoxId> dq;
                    for (GravityBoxId ch = tree->boxes[box].first_child; ch != GRAVITY_BOX_INVALID;
                         ch = tree->boxes[ch].next_sibling) {
                        dq.push_back(ch);
                    }
                    for (size_t di = 0U; di < dq.size(); ++di) {
                        BoxRecord& db = tree->boxes[dq[di]];
                        if (is_out_of_flow(db)) continue;
                        if (db.kind == GRAVITY_BOX_TEXT && db.text_line_frags.size() > 1U) {
                            std::vector<BoxRecord::TextLineFragment> kept;
                            for (auto& tlf : db.text_line_frags) {
                                if (tlf.text.empty()) continue;
                                const float fs = is_vert_mc
                                                     ? (vert_rl_mc
                                                            ? (strip_origin_b - (tlf.content_box.x + tlf.content_box.width))
                                                            : (tlf.content_box.x - strip_origin_b))
                                                     : (tlf.content_box.y - strip_origin_b);
                                if (fs < mc_cut_b - kFlowEps) {
                                    kept.push_back(std::move(tlf));
                                }
                            }
                            if (kept.empty()) {
                                db.text_line_frags.assign(2U, BoxRecord::TextLineFragment{});
                                db.content_box = GravityRect{};
                                db.border_box = GravityRect{};
                            } else {
                                GravityRect u = kept[0].content_box;
                                for (size_t ki = 1U; ki < kept.size(); ++ki) {
                                    const float x0 = std::min(u.x, kept[ki].content_box.x);
                                    const float y0 = std::min(u.y, kept[ki].content_box.y);
                                    const float x1 = std::max(u.x + u.width, kept[ki].content_box.x + kept[ki].content_box.width);
                                    const float y1 = std::max(u.y + u.height, kept[ki].content_box.y + kept[ki].content_box.height);
                                    u = GravityRect{x0, y0, x1 - x0, y1 - y0};
                                }
                                if (kept.size() == 1U) kept.push_back(BoxRecord::TextLineFragment{});
                                db.text_line_frags = std::move(kept);
                                db.content_box = u;
                                update_border_box_from_content(db);
                            }
                            continue;
                        }
                        const float bs = is_vert_mc
                                             ? (vert_rl_mc
                                                    ? (strip_origin_b - (db.border_box.x + db.border_box.width))
                                                    : (db.border_box.x - strip_origin_b))
                                             : (db.border_box.y - strip_origin_b);
                        if (bs >= mc_cut_b - kFlowEps) {
                            if (db.kind == GRAVITY_BOX_TEXT) {
                                db.text_line_frags.assign(2U, BoxRecord::TextLineFragment{});
                            }
                            db.content_box = GravityRect{};
                            db.border_box = GravityRect{};
                            db.style.visibility = GRAVITY_VISIBILITY_HIDDEN;
                        }
                        for (GravityBoxId ch = db.first_child; ch != GRAVITY_BOX_INVALID;
                             ch = tree->boxes[ch].next_sibling) {
                            dq.push_back(ch);
                        }
                    }
                }
                const uint32_t rule_cols = mp.col_count;
                mp.col_count = mc_n;
                if (is_vert_mc && !has_definite_width &&
                    (tree->boxes[box].style.width.unit == GRAVITY_LEN_AUTO ||
                     tree->boxes[box].style.width.unit == GRAVITY_LEN_NONE)) {
                    tree->boxes[box].content_box.width = page_b;
                    if (vert_rl_mc) mp.col_start_b += (page_b - cw);
                }
                const float proj_rect_w = is_vert_mc
                                              ? (has_definite_width ? std::max(cw, page_b) : page_b)
                                              : cw;
                const float proj_rect_h = is_vert_mc
                                              ? mc_avail_il
                                              : (has_def_h ? std::max(spec_ch, page_b) : page_b);
                mp.content_rect = GravityRect{cx, cy, proj_rect_w, proj_rect_h};
                tree->multicol_projections[box] = std::move(mp);
                tree->boxes[box].multicol_count = rule_cols;
                tree->boxes[box].multicol_col_w = mc_col_il;
                tree->boxes[box].multicol_gap = mc_gap;
                used_h = is_vert_mc ? mc_avail_il : page_b;
            } else {
                /* CSS Multicol 1 §6.1: partition direct children into alternating full-width spanners
                 * and synthetic column-group boxes so spanners paint unclipped across all columns and
                 * column rules break cleanly around every spanner (leading, middle, or trailing). */
                const GravityComputedStyle mc_style_copy = tree->boxes[box].style;
                auto mc_ext_copy = std::make_unique<GravityComputedStyleExt>(*ex);
                std::vector<GravityBoxId> new_children;
                float cur_off_b = 0.0F;
                size_t oi = 0U;
                while (oi < mc_orig_order.size()) {
                    if (tree->boxes[mc_orig_order[oi]].pseudo_kind == kSyntheticOutsideMarkerPseudoKind) {
                        /* CSS Lists 3 §3.1: outside ::marker stays a direct child of the list-item
                         * multicol container so the post-layout marker pass positions it cleanly. */
                        new_children.push_back(mc_orig_order[oi++]);
                    } else if (is_out_of_flow(tree->boxes[mc_orig_order[oi]])) {
                        /* CSS Multicol 1 §2: out-of-flow children stay direct children of the
                         * multicol container, never wrapped inside synthetic column-group boxes. */
                        const GravityBoxId oof_ch = mc_orig_order[oi++];
                        if (!tree->boxes[oof_ch].oof_queued) {
                            tree->boxes[oof_ch].oof_queued = true;
                            tree->deferred_oof_boxes.push_back(oof_ch);
                        }
                        tree->boxes[oof_ch].static_pos_x = is_vert_mc ? (vert_rl_mc ? (cx + cw - cur_off_b) : (cx + cur_off_b)) : cx;
                        tree->boxes[oof_ch].static_pos_y = is_vert_mc ? cy : (cy + cur_off_b);
                        tree->boxes[oof_ch].has_static_pos = true;
                        new_children.push_back(oof_ch);
                    } else if (is_spanner_child(mc_orig_order[oi])) {
                        std::vector<GravityBoxId> span_seq;
                        while (oi < mc_orig_order.size() && is_spanner_child(mc_orig_order[oi])) {
                            span_seq.push_back(mc_orig_order[oi++]);
                        }
                        set_children_of(box, span_seq);
                        float span_b = 0.0F;
                        if (is_vert_mc) {
                            float dummy_sh = 0.0F;
                            if (vert_rl_mc) {
                                const float lay_w = std::max(cw, mc_avail_il);
                                layout_block_children(tree, styles, box, cx, cy, lay_w, mc_avail_il, true,
                                                      opts, depth, float_ctx, dummy_sh, out_outcome, &span_b);
                                const float pre_dx = (cx + cw - cur_off_b) - (cx + lay_w);
                                for (const GravityBoxId sp : span_seq) shift_box_subtree(tree, sp, pre_dx, 0.0F);
                            } else {
                                layout_block_children(tree, styles, box, cx + cur_off_b, cy,
                                                      std::max(0.0F, cw - cur_off_b), mc_avail_il, true,
                                                      opts, depth, float_ctx, dummy_sh, out_outcome, &span_b);
                            }
                        } else {
                            layout_block_children(tree, styles, box, cx, cy + cur_off_b, cw, spec_ch,
                                                  has_def_h, opts, depth, float_ctx, span_b, out_outcome,
                                                  nullptr);
                        }
                        cur_off_b += span_b;
                        for (const GravityBoxId sp : span_seq) new_children.push_back(sp);
                    } else {
                        std::vector<GravityBoxId> col_seq;
                        while (oi < mc_orig_order.size() && !is_spanner_child(mc_orig_order[oi]) &&
                               !is_out_of_flow(tree->boxes[mc_orig_order[oi]]) &&
                               tree->boxes[mc_orig_order[oi]].pseudo_kind != kSyntheticOutsideMarkerPseudoKind) {
                            col_seq.push_back(mc_orig_order[oi++]);
                        }
                        GravityComputedStyle grp_st =
                            gravity_css_initial_computed_style(mc_style_copy.font_size_px);
                        grp_st.display = GRAVITY_DISPLAY_BLOCK;
                        grp_st.direction = mc_style_copy.direction;
                        grp_st.color = mc_style_copy.color;
                        grp_st.font_size_px = mc_style_copy.font_size_px;
                        grp_st.line_height_px = mc_style_copy.line_height_px;
                        grp_st.font_weight = mc_style_copy.font_weight;
                        grp_st.text_align = mc_style_copy.text_align;
                        grp_st.white_space = mc_style_copy.white_space;
                        const GravityBoxId grp = create_synthetic_box(tree, GRAVITY_BOX_BLOCK, grp_st);
                        /* Synthetic column group carries ONLY writing-mode/font/column-rule properties
                         * on top of initial ext defaults (opacity=1), never container outline/border/bg. */
                        const GravityComputedStyleExt* def_ext =
                            gravity_css_style_ext_for_node(styles, GRAVITY_NODE_INVALID);
                        GravityComputedStyleExt& grp_ex = tree->synthetic_exts[grp];
                        if (def_ext != nullptr) grp_ex = *def_ext;
                        grp_ex.writing_mode = mc_ext_copy->writing_mode;
                        grp_ex.text_orientation = mc_ext_copy->text_orientation;
                        grp_ex.unicode_bidi_override = mc_ext_copy->unicode_bidi_override;
                        grp_ex.column_count = mc_n;
                        grp_ex.column_rule_style = mc_ext_copy->column_rule_style;
                        grp_ex.column_rule_width_px = mc_ext_copy->column_rule_width_px;
                        grp_ex.column_rule_color = mc_ext_copy->column_rule_color;
                        std::memcpy(grp_ex.font_family, mc_ext_copy->font_family, sizeof(grp_ex.font_family));
                        grp_ex.loaded_font_ch_ratio = mc_ext_copy->loaded_font_ch_ratio;
                        set_children_of(grp, col_seq);

                        const float strip_origin_b =
                            is_vert_mc ? (vert_rl_mc ? (cx + cw - cur_off_b) : (cx + cur_off_b))
                                       : (cy + cur_off_b);
                        float total_strip_b = 0.0F;
                        if (is_vert_mc) {
                            float dummy_gh = 0.0F;
                            const float g_cx = vert_rl_mc ? cx : (cx + cur_off_b);
                            const float g_cw = std::max(0.0F, cw - cur_off_b);
                            layout_block_children(tree, styles, grp, g_cx, cy, g_cw, mc_col_il, true, opts,
                                                  depth, float_ctx, dummy_gh, nullptr, &total_strip_b);
                        } else {
                            layout_block_children(tree, styles, grp, cx, cy + cur_off_b, mc_col_il, spec_ch,
                                                  has_def_h, opts, depth, float_ctx, total_strip_b, nullptr,
                                                  nullptr);
                            /* CSS Break 3 §3 / Multicol 1 §6.1: distribute explicit block-size of a
                             * wrapper block split by spanners across its sequential fragments. */
                            if (!split_wrapper_tracks.empty()) {
                                bool any_sw_adjusted = false;
                                for (const GravityBoxId cid_sw : col_seq) {
                                    for (SplitWrapperTrack& swt : split_wrapper_tracks) {
                                        for (size_t fi = 0U; fi < swt.frags.size(); ++fi) {
                                            if (swt.frags[fi] != cid_sw) continue;
                                            const bool is_last_frag = (fi + 1U == swt.frags.size());
                                            const float natural_h = tree->boxes[cid_sw].content_box.height;
                                            const float alloc_h =
                                                is_last_frag ? swt.remaining_b
                                                             : std::min(natural_h, swt.remaining_b);
                                            swt.remaining_b = std::max(0.0F, swt.remaining_b - alloc_h);
                                            if (std::fabs(alloc_h - natural_h) > kFlowEps) {
                                                tree->boxes[cid_sw].style.height =
                                                    GravityCssLength{GRAVITY_LEN_PX, alloc_h, 0.0F};
                                                any_sw_adjusted = true;
                                            }
                                            break;
                                        }
                                    }
                                }
                                if (any_sw_adjusted) {
                                    total_strip_b = 0.0F;
                                    layout_block_children(tree, styles, grp, cx, cy + cur_off_b, mc_col_il,
                                                          spec_ch, has_def_h, opts, depth, float_ctx,
                                                          total_strip_b, nullptr, nullptr);
                                }
                            }
                        }
                        const bool is_last_seg = (oi >= mc_orig_order.size());
                        const float rem_cap = has_def_b ? std::max(0.0F, cap_b - cur_off_b) : 0.0F;
                        gravity::layout_internal::MulticolProjection gmp{};
                        const float grp_page_b = solve_group_projection(
                            grp, strip_origin_b, total_strip_b, rem_cap, has_def_b,
                            is_last_seg, gmp);
                        const uint32_t grp_rule_cols = gmp.col_count;
                        gmp.col_count = mc_n;
                        /* CSS Multicol 1 §4.5: after the last spanner in a definite block-size
                         * multicol container, column rules extend to the content block-end edge. */
                        const float grp_box_b =
                            (has_def_b && is_last_seg && rem_cap > grp_page_b)
                                ? rem_cap
                                : grp_page_b;
                        if (is_vert_mc) {
                            const float gx = vert_rl_mc ? (cx + cw - cur_off_b - grp_box_b) : (cx + cur_off_b);
                            tree->boxes[grp].content_box = GravityRect{gx, cy, grp_box_b, mc_avail_il};
                        } else {
                            tree->boxes[grp].content_box = GravityRect{cx, cy + cur_off_b, cw, grp_box_b};
                        }
                        update_border_box_from_content(tree->boxes[grp]);
                        gmp.content_rect = tree->boxes[grp].content_box;
                        tree->multicol_projections[grp] = std::move(gmp);
                        tree->boxes[grp].multicol_count = grp_rule_cols;
                        tree->boxes[grp].multicol_col_w = mc_col_il;
                        tree->boxes[grp].multicol_gap = mc_gap;
                        cur_off_b += grp_box_b;
                        new_children.push_back(grp);
                    }
                }
                set_children_of(box, new_children);
                if (is_vert_mc && !has_definite_width &&
                    (tree->boxes[box].style.width.unit == GRAVITY_LEN_AUTO ||
                     tree->boxes[box].style.width.unit == GRAVITY_LEN_NONE)) {
                    tree->boxes[box].content_box.width = cur_off_b;
                    if (vert_rl_mc) {
                        const float shift_dx = cur_off_b - cw;
                        for (const GravityBoxId nc : new_children) {
                            shift_box_subtree(tree, nc, shift_dx, 0.0F);
                            if (auto git = tree->multicol_projections.find(nc);
                                git != tree->multicol_projections.end()) {
                                git->second.content_rect.x += shift_dx;
                                git->second.strip_origin_b += shift_dx;
                                git->second.col_start_b += shift_dx;
                            }
                        }
                    }
                }
                tree->boxes[box].multicol_count = 0U;
                tree->boxes[box].multicol_col_w = 0.0F;
                tree->boxes[box].multicol_gap = 0.0F;
                used_h = is_vert_mc ? mc_avail_il : cur_off_b;
                if (is_vert_mc) used_vert_w = cur_off_b;
                ex = box_ext(tree, box);
            }
        } else {
            float vert_budget_h = spec_ch;
            bool has_vert_budget = eff_def_h;
            if (!has_vert_budget && ex != nullptr && is_vertical_writing_mode(ex->writing_mode)) {
                const BoxRecord& v_cur = tree->boxes[box];
                const float eff_max_pct_h =
                    (eff_pct_h_basis > 0.0F) ? eff_pct_h_basis : container_content_height;
                const bool has_self_max_h =
                    (eff_max_h.unit == GRAVITY_LEN_PX ||
                     ((eff_max_h.unit == GRAVITY_LEN_PERCENT || eff_max_h.unit == GRAVITY_LEN_CALC) &&
                      eff_max_pct_h > 0.0F));
                float self_max_h_px = std::numeric_limits<float>::infinity();
                if (has_self_max_h) {
                    float mhv = resolve_box_prop_px(tree, box, "max-height", eff_max_h,
                                                    eff_max_pct_h, 0.0F);
                    if (v_cur.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
                        mhv = std::max(0.0F, mhv - v_chrome);
                    }
                    self_max_h_px = std::max(0.0F, mhv);
                }
                if (orth_vert_in_htb) {
                    /* CSS Writing Modes 3 §7.3.1: orthogonal vertical-in-horizontal auto inline-size
                     * wraps at min(available, ICB) minus own vertical border/padding/margins. */
                    const float orth_lim = std::min(orth_avail_h, opts.viewport_height_px);
                    float orth_constraint =
                        std::max(0.0F, orth_lim - v_chrome - v_cur.margin.top - v_cur.margin.bottom);
                    if (has_self_max_h) {
                        orth_constraint = std::min(orth_constraint, self_max_h_px);
                    }
                    vert_budget_h = orth_constraint;
                    has_vert_budget = true;
                } else if (has_self_max_h) {
                    vert_budget_h = self_max_h_px;
                    has_vert_budget = true;
                } else if (par_vert_v && container_content_height > 0.0F &&
                           !is_out_of_flow(v_cur) && v_cur.style.float_mode == GRAVITY_FLOAT_NONE &&
                           v_cur.kind == GRAVITY_BOX_BLOCK && !is_inline_display(v_cur.style.display) &&
                           v_cur.parent != GRAVITY_BOX_INVALID &&
                           tree->boxes[v_cur.parent].kind != GRAVITY_BOX_GRID &&
                           tree->boxes[v_cur.parent].kind != GRAVITY_BOX_FLEX) {
                    vert_budget_h = std::max(
                        0.0F, container_content_height - v_chrome - v_cur.margin.top - v_cur.margin.bottom);
                    has_vert_budget = true;
                } else if ((container_content_height > 0.0F ||
                            (container_content_height == 0.0F && v_cur.oof_height_pre_resolved)) &&
                           v_cur.parent != GRAVITY_BOX_INVALID &&
                           tree->boxes[v_cur.parent].kind == GRAVITY_BOX_FLEX) {
                    vert_budget_h = std::max(
                        0.0F, container_content_height - v_chrome - v_cur.margin.top - v_cur.margin.bottom);
                    has_vert_budget = true;
                }
            }
            const bool vert_budget_shrink = (!eff_def_h && has_vert_budget);
            layout_block_children_impl(tree, styles, box, cx, cy, cw, vert_budget_h, has_vert_budget, opts,
                                       depth, float_ctx, used_h, out_outcome, &used_vert_w,
                                       vert_budget_shrink);
            const GravityBoxId cur_par = tree->boxes[box].parent;
            const GravityComputedStyleExt* b_pex =
                (cur_par != GRAVITY_BOX_INVALID && cur_par < tree->boxes.size())
                    ? box_ext(tree, cur_par)
                    : nullptr;
            const bool orth_vert_blk =
                (ex != nullptr && is_vertical_writing_mode(ex->writing_mode) &&
                 (b_pex == nullptr || !is_vertical_writing_mode(b_pex->writing_mode)) &&
                 cur_par != GRAVITY_BOX_INVALID && cur_par < tree->boxes.size() &&
                 tree->boxes[cur_par].kind != GRAVITY_BOX_FLEX &&
                 tree->boxes[cur_par].kind != GRAVITY_BOX_GRID);
            if (ex != nullptr && is_vertical_writing_mode(ex->writing_mode) &&
                !tree->boxes[box].has_intrinsic_hint && eff_ratio <= 0.0F &&
                (!has_definite_width || orth_vert_blk) && !tree->boxes[box].is_stretched_grid_item &&
                (tree->boxes[box].style.width.unit == GRAVITY_LEN_AUTO ||
                 tree->boxes[box].style.width.unit == GRAVITY_LEN_NONE)) {
                const float raw_vert_w =
                    ((ex->contain_flags & GRAVITY_CONTAIN_SIZE) != 0U)
                        ? ((ex->contain_intrinsic_width.unit == GRAVITY_LEN_PX)
                               ? ex->contain_intrinsic_width.value
                               : 0.0F)
                        : used_vert_w;
                const float clamped_w = clamp_dimension_box(
                    tree, box, true, raw_vert_w, tree->boxes[box].style.min_width,
                    tree->boxes[box].style.max_width, container_content_width, nullptr);
                if (is_vertical_rl_order(ex->writing_mode) && std::fabs(clamped_w - cw) > kFlowEps) {
                    const float shift_left = clamped_w - cw;
                    for (GravityBoxId ch = tree->boxes[box].first_child;
                         ch != GRAVITY_BOX_INVALID;
                         ch = tree->boxes[ch].next_sibling) {
                        if (!is_out_of_flow(tree->boxes[ch])) {
                            shift_box_subtree(tree, ch, shift_left, 0.0F);
                        }
                    }
                }
                tree->boxes[box].content_box.width = clamped_w;
            }
        }
    }

    if (fs_legend_box != GRAVITY_BOX_INVALID) {
        if (fs_legend_prev == GRAVITY_BOX_INVALID) {
            tree->boxes[fs_legend_box].next_sibling = tree->boxes[box].first_child;
            tree->boxes[box].first_child = fs_legend_box;
            if (tree->boxes[box].last_child == GRAVITY_BOX_INVALID) {
                tree->boxes[box].last_child = fs_legend_box;
            }
        } else {
            tree->boxes[fs_legend_box].next_sibling = tree->boxes[fs_legend_prev].next_sibling;
            tree->boxes[fs_legend_prev].next_sibling = fs_legend_box;
            if (tree->boxes[fs_legend_box].next_sibling == GRAVITY_BOX_INVALID) {
                tree->boxes[box].last_child = fs_legend_box;
            }
        }
        const BoxRecord& fcur = tree->boxes[box];
        BoxRecord& leg_mut = tree->boxes[fs_legend_box];
        if (!fs_legend_vert) {
            const float f_top = fcur.content_box.y - fcur.padding.top - fcur.border.top;
            const float leg_oh = leg_mut.border_box.height + leg_mut.margin.top + leg_mut.margin.bottom;
            const float top_band = std::max(fcur.border.top, leg_oh);
            const float dst_x = fcur.content_box.x + leg_mut.margin.left;
            const float dst_y = f_top + std::max(0.0F, (top_band - leg_oh) * kHalf) + leg_mut.margin.top;
            shift_box_subtree(tree, fs_legend_box, dst_x - leg_mut.border_box.x, dst_y - leg_mut.border_box.y);
        } else if (fs_legend_vert_rl) {
            const float f_right = fcur.content_box.x + fcur.content_box.width + fcur.padding.right + fcur.border.right;
            const float leg_ow = leg_mut.border_box.width + leg_mut.margin.left + leg_mut.margin.right;
            const float r_band = std::max(fcur.border.right, leg_ow);
            const float dst_x =
                f_right - std::max(0.0F, (r_band - leg_ow) * kHalf) - leg_mut.margin.right - leg_mut.border_box.width;
            const float dst_y = fcur.content_box.y + leg_mut.margin.top;
            shift_box_subtree(tree, fs_legend_box, dst_x - leg_mut.border_box.x, dst_y - leg_mut.border_box.y);
        } else {
            const float f_left = fcur.content_box.x - fcur.padding.left - fcur.border.left;
            const float leg_ow = leg_mut.border_box.width + leg_mut.margin.left + leg_mut.margin.right;
            const float l_band = std::max(fcur.border.left, leg_ow);
            const float dst_x = f_left + std::max(0.0F, (l_band - leg_ow) * kHalf) + leg_mut.margin.left;
            const float dst_y = fcur.content_box.y + leg_mut.margin.top;
            shift_box_subtree(tree, fs_legend_box, dst_x - leg_mut.border_box.x, dst_y - leg_mut.border_box.y);
        }
    }

    /* CSS Lists 3 §3.1: lay out any direct outside ::marker box for this list item. */
    GravityBoxId outside_marker_box = GRAVITY_BOX_INVALID;
    for (GravityBoxId ch = tree->boxes[box].first_child;
         ch != GRAVITY_BOX_INVALID;
         ch = tree->boxes[ch].next_sibling) {
        if (tree->boxes[ch].pseudo_kind == kSyntheticOutsideMarkerPseudoKind) {
            outside_marker_box = ch;
            break;
        }
    }
    if (outside_marker_box != GRAVITY_BOX_INVALID) {
        const GravityComputedStyleExt* mk_ex = box_ext(tree, outside_marker_box);
        const bool mk_vert = (mk_ex != nullptr && is_vertical_writing_mode(mk_ex->writing_mode));
        const BoxRecord& mk_orig = tree->boxes[outside_marker_box];
        const bool mk_has_def_w =
            (mk_orig.style.width.unit != GRAVITY_LEN_AUTO && mk_orig.style.width.unit != GRAVITY_LEN_NONE);
        FloatTracker mk_floats;
        if (!mk_vert) {
            float mk_avail_w = cw;
            if (!mk_has_def_w) {
                const IntrinsicSizes mk_intr = compute_intrinsic_sizes(tree, outside_marker_box, opts);
                mk_avail_w = std::max(0.0F, mk_intr.max_content_width);
            }
            layout_box_node(tree, styles, outside_marker_box, mk_avail_w,
                            has_def_h ? spec_ch : kUnsetSizeSentinelPx, true, opts, depth + 1U,
                            &mk_floats, 0.0F, nullptr);
            const BoxRecord& mk_laid = tree->boxes[outside_marker_box];
            const float mk_outer_h =
                mk_laid.border_box.height + mk_laid.margin.top + mk_laid.margin.bottom;
            if (!has_def_h && used_h <= kFlowEps) {
                used_h = std::max(tree->boxes[box].style.line_height_px, mk_outer_h);
            }
        } else {
            const float mk_pct_h = has_def_h ? spec_ch : kUnsetSizeSentinelPx;
            layout_box_node(tree, styles, outside_marker_box, cw, mk_pct_h, mk_has_def_w, opts,
                            depth + 1U, &mk_floats, 0.0F, nullptr);
        }
    }

    if (tree->boxes[box].kind == GRAVITY_BOX_TABLE) {
        tree->boxes[box].content_box.height = used_h;
    } else {
        float raw_h = has_def_h
                          ? ((tree->boxes[box].kind == GRAVITY_BOX_TABLE_CELL) ? std::max(spec_ch, used_h)
                                                                               : spec_ch)
                          : used_h;
        if (!has_def_h && ex != nullptr) {
            const bool v_box = is_vertical_writing_mode(ex->writing_mode);
            const bool blk_size_c =
                v_box ? ((ex->contain_flags & (GRAVITY_CONTAIN_SIZE | GRAVITY_CONTAIN_INLINE_SIZE)) != 0U)
                      : ((ex->contain_flags & GRAVITY_CONTAIN_SIZE) != 0U);
            if (blk_size_c) raw_h = 0.0F;
        }
        const float box_ratio =
            (ex != nullptr && ex->has_aspect_ratio && ex->aspect_ratio > 0.0F)
                ? ex->aspect_ratio
                : ((tree->boxes[box].has_intrinsic_ratio && tree->boxes[box].intrinsic_hint_w > 0.0F &&
                    tree->boxes[box].intrinsic_hint_h > 0.0F)
                       ? (tree->boxes[box].intrinsic_hint_w / tree->boxes[box].intrinsic_hint_h)
                       : 0.0F);
        if (!has_def_h && box_ratio > 0.0F) {
            raw_h = std::max(raw_h, cw / box_ratio);
        } else if (!has_def_h && tree->boxes[box].has_intrinsic_hint &&
                   tree->boxes[box].intrinsic_hint_h > 0.0F) {
            raw_h = std::max(raw_h, tree->boxes[box].intrinsic_hint_h);
        }
        const bool is_bb_h = (tree->boxes[box].style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX);
        const float vc_h = tree->boxes[box].padding.top + tree->boxes[box].padding.bottom +
                           tree->boxes[box].border.top + tree->boxes[box].border.bottom;
        const float intr_border_h = used_h + vc_h;
        if (ex != nullptr &&
            (ex->calc_size_mask & static_cast<uint8_t>(1U << GRAVITY_CALCSIZE_SLOT_HEIGHT)) != 0U &&
            !tree->boxes[box].oof_height_pre_resolved &&
            tree->styles != nullptr && tree->boxes[box].dom_node != GRAVITY_NODE_INVALID &&
            tree->boxes[box].style.height.unit != GRAVITY_LEN_NONE) {
            float basis_in_h = is_bb_h ? (raw_h + vc_h) : raw_h;
            const float pct_basis_h =
                (container_content_height >= 0.0F) ? container_content_height : 0.0F;
            GravityCssLength raw_cs_bh{};
            bool raw_cs_any_h = false;
            if (gravity_css_calc_size_basis(tree->styles, tree->boxes[box].dom_node,
                                            GRAVITY_CALCSIZE_SLOT_HEIGHT, &raw_cs_bh, &raw_cs_any_h) &&
                !raw_cs_any_h &&
                (raw_cs_bh.unit == GRAVITY_LEN_PX || raw_cs_bh.unit == GRAVITY_LEN_PERCENT ||
                 raw_cs_bh.unit == GRAVITY_LEN_CALC)) {
                const GravityBoxId par_b = tree->boxes[box].parent;
                const bool par_fixed_zero_h =
                    (container_content_height == 0.0F && par_b != GRAVITY_BOX_INVALID &&
                     par_b < tree->boxes.size() &&
                     tree->boxes[par_b].style.height.unit == GRAVITY_LEN_PX);
                const bool parent_indef_h =
                    (container_content_height < 0.0F) ||
                    (container_content_height == 0.0F && !has_def_h && !par_fixed_zero_h);
                constexpr float kPctEps = 1e-4F;
                const bool pct_unresolvable =
                    parent_indef_h &&
                    (raw_cs_bh.unit == GRAVITY_LEN_PERCENT ||
                     (raw_cs_bh.unit == GRAVITY_LEN_CALC &&
                      std::fabs(raw_cs_bh.percent) > kPctEps));
                if (!pct_unresolvable) {
                    basis_in_h =
                        resolve_box_prop_px(tree, box, "height", raw_cs_bh, pct_basis_h, basis_in_h);
                }
            }
            float cs_h = basis_in_h;
            if (gravity_css_eval_calc_size_slot(tree->styles, tree->boxes[box].dom_node,
                                                GRAVITY_CALCSIZE_SLOT_HEIGHT, basis_in_h,
                                                pct_basis_h, &cs_h)) {
                if (is_bb_h) cs_h = std::max(0.0F, cs_h - vc_h);
                raw_h = cs_h;
            }
        }
        const IntrinsicSizes block_intr_h{intr_border_h, intr_border_h};
        const float clamp_h_pct_basis =
            (orth_vert_in_htb && container_content_height <= 0.0F && eff_pct_h_basis > 0.0F)
                ? eff_pct_h_basis
                : container_content_height;
        tree->boxes[box].content_box.height =
            clamp_dimension_box(tree, box, false, raw_h, eff_min_h,
                                eff_max_h, clamp_h_pct_basis, &block_intr_h);
        if (out_outcome != nullptr && tree->boxes[box].content_box.height > kFlowEps) {
            out_outcome->is_self_collapsing = false;
        }
        if (tree->boxes[box].has_intrinsic_hint && box_ratio > 0.0F &&
            !has_def_h && !has_definite_width && !tree->boxes[box].oof_width_pre_resolved &&
            (tree->boxes[box].style.width.unit == GRAVITY_LEN_AUTO ||
             tree->boxes[box].style.width.unit == GRAVITY_LEN_NONE) &&
            std::fabs(tree->boxes[box].content_box.height - (cw / box_ratio)) > kFlowEps) {
            const float h_c = tree->boxes[box].content_box.height;
            const float h_ref = is_bb_h ? (h_c + vc_h) : h_c;
            float w_c = h_ref * box_ratio;
            const float hc_w = tree->boxes[box].padding.left + tree->boxes[box].padding.right +
                               tree->boxes[box].border.left + tree->boxes[box].border.right;
            if (is_bb_h) w_c = std::max(0.0F, w_c - hc_w);
            tree->boxes[box].content_box.width =
                clamp_dimension_box(tree, box, true, w_c, tree->boxes[box].style.min_width,
                                    tree->boxes[box].style.max_width, container_content_width, nullptr);
        }
        if (ex != nullptr &&
            (ex->calc_size_mask & static_cast<uint8_t>(1U << GRAVITY_CALCSIZE_SLOT_HEIGHT)) != 0U &&
            !tree->boxes[box].oof_height_pre_resolved &&
            (ex->calc_size_mask & static_cast<uint8_t>(1U << GRAVITY_CALCSIZE_SLOT_WIDTH)) == 0U &&
            (tree->boxes[box].style.width.unit == GRAVITY_LEN_AUTO ||
             tree->boxes[box].style.width.unit == GRAVITY_LEN_NONE) &&
            box_ratio > 0.0F) {
            const float h_c = tree->boxes[box].content_box.height;
            const float h_ref = is_bb_h ? (h_c + vc_h) : h_c;
            float w_c = h_ref * box_ratio;
            const float hc_w = tree->boxes[box].padding.left + tree->boxes[box].padding.right +
                               tree->boxes[box].border.left + tree->boxes[box].border.right;
            if (is_bb_h) w_c = std::max(0.0F, w_c - hc_w);
            tree->boxes[box].content_box.width =
                clamp_dimension_box(tree, box, true, w_c, tree->boxes[box].style.min_width,
                                    tree->boxes[box].style.max_width, container_content_width, nullptr);
        }
    }

    /* Position outside ::marker relative to finalized content_box & first baseline (before align-content). */
    if (outside_marker_box != GRAVITY_BOX_INVALID) {
        update_border_box_from_content(tree->boxes[box]);
        const BoxRecord& li_b = tree->boxes[box];
        const BoxRecord& mk_b = tree->boxes[outside_marker_box];
        const GravityComputedStyleExt* li_ex_mk = box_ext(tree, box);
        const bool li_vert_mk =
            (li_ex_mk != nullptr && is_vertical_writing_mode(li_ex_mk->writing_mode));
        float target_mk_x = 0.0F;
        float target_mk_y = 0.0F;
        if (!li_vert_mk) {
            const bool li_rtl_mk = (li_b.style.direction == GRAVITY_DIRECTION_RTL);
            /* CSS Lists 3 §3.1: outside ::marker sits outside the list item's border box edge. */
            target_mk_x = li_rtl_mk
                              ? (li_b.border_box.x + li_b.border_box.width + mk_b.margin.left)
                              : (li_b.border_box.x - mk_b.margin.right - mk_b.border_box.width);
            bool has_li_bl = false;
            bool has_mk_bl = false;
            const float li_bl =
                compute_box_baseline_offset(tree, box, false, &has_li_bl, false, false);
            const float mk_bl =
                compute_box_baseline_offset(tree, outside_marker_box, false, &has_mk_bl, false, false);
            static constexpr float kDefaultLineHeightRatio = 1.2F;
            target_mk_y = (has_li_bl && has_mk_bl)
                              ? (li_b.border_box.y + li_bl - mk_bl)
                              : ((mk_b.first_child == GRAVITY_BOX_INVALID && !has_mk_bl)
                                     ? std::round(li_b.content_box.y +
                                                  (li_b.style.line_height_px > 0.0F
                                                       ? li_b.style.line_height_px
                                                       : (li_b.style.font_size_px * kDefaultLineHeightRatio)) *
                                                      kHalf -
                                                  mk_b.border_box.height * kHalf)
                                     : (li_b.content_box.y + mk_b.margin.top));
        } else {
            const bool li_vrl_mk = is_vertical_rl_order(li_ex_mk->writing_mode);
            target_mk_y = li_b.border_box.y - mk_b.margin.bottom - mk_b.border_box.height;
            target_mk_x = li_vrl_mk
                              ? (li_b.content_box.x + li_b.content_box.width - mk_b.margin.right -
                                 mk_b.border_box.width)
                              : (li_b.content_box.x + mk_b.margin.left);
        }
        shift_box_subtree(tree, outside_marker_box, target_mk_x - mk_b.border_box.x,
                          target_mk_y - mk_b.border_box.y);
    }

    /* CSS Box Alignment 3 §5.1: block-container align-content shifts all children (including
       OOF static positions and baselines) along the block axis within the finalized block size.
       Skip whole-box strip shift when fragmented across multiple columns inside an ancestor
       multicol container (matches CSS Align 3 fragmented-block unaligned rendering). */
    ex = box_ext(tree, box);
    if (ex != nullptr && tree->boxes[box].dom_node != GRAVITY_NODE_INVALID &&
        (self_kind == GRAVITY_BOX_BLOCK || self_kind == GRAVITY_BOX_INLINE_BLOCK ||
         self_kind == GRAVITY_BOX_ANONYMOUS_BLOCK) &&
        !tree->multicol_projections.contains(box) &&
        (ex->align_content_flags & GRAVITY_ALIGN_FLAG_NORMAL) == 0U) {
        const bool ac_vert = is_vertical_writing_mode(ex->writing_mode);
        const bool ac_vrl = is_vertical_rl_order(ex->writing_mode);
        const float ac_avail_b = ac_vert ? tree->boxes[box].content_box.width
                                         : tree->boxes[box].content_box.height;
        bool fragmented_in_multicol = false;
        for (GravityBoxId anc = tree->boxes[box].parent;
             anc != GRAVITY_BOX_INVALID && anc < tree->boxes.size();
             anc = tree->boxes[anc].parent) {
            const GravityComputedStyleExt* aex = box_ext(tree, anc);
            if (aex == nullptr) continue;
            const bool anc_mc =
                (aex->column_count > 0U) ||
                (aex->column_width.unit == GRAVITY_LEN_PX && aex->column_width.value > 0.0F);
            if (!anc_mc) continue;
            const BoxRecord& ab = tree->boxes[anc];
            const GravityCssLength anc_blk_len = ac_vert ? ab.style.width : ab.style.height;
            if (anc_blk_len.unit == GRAVITY_LEN_PX && anc_blk_len.value > 0.0F) {
                const float anc_chr =
                    (ab.style.box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                        ? (ac_vert ? (ab.padding.left + ab.padding.right + ab.border.left + ab.border.right)
                                   : (ab.padding.top + ab.padding.bottom + ab.border.top + ab.border.bottom))
                        : 0.0F;
                const float anc_col_b = std::max(0.0F, anc_blk_len.value - anc_chr);
                if (ac_avail_b > anc_col_b + kFlowEps) {
                    fragmented_in_multicol = true;
                }
            }
            break;
        }
        const float ac_content_b = ac_vert ? used_vert_w : used_h;
        const float free_b = ac_avail_b - ac_content_b;
        const GravityCssAlign ac = tree->boxes[box].style.align_content;
        const uint8_t ac_fl = ex->align_content_flags;
        float delta_b = 0.0F;
        if (ac == GRAVITY_ALIGN_CENTER || ac == GRAVITY_ALIGN_SPACE_AROUND ||
            ac == GRAVITY_ALIGN_SPACE_EVENLY) {
            delta_b = free_b * kHalf;
        } else if (ac == GRAVITY_ALIGN_FLEX_END ||
                   (ac == GRAVITY_ALIGN_BASELINE &&
                    (ac_fl & GRAVITY_ALIGN_FLAG_LAST_BASELINE) != 0U)) {
            delta_b = free_b;
        }
        const bool ac_is_scroll =
            ac_vert
                ? (tree->boxes[box].style.overflow_x != GRAVITY_OVERFLOW_VISIBLE &&
                   tree->boxes[box].style.overflow_x != GRAVITY_OVERFLOW_CLIP)
                : (tree->boxes[box].style.overflow_y != GRAVITY_OVERFLOW_VISIBLE &&
                   tree->boxes[box].style.overflow_y != GRAVITY_OVERFLOW_CLIP);
        const bool ac_safe = ((ac_fl & GRAVITY_ALIGN_FLAG_SAFE) != 0U) ||
                             (ac_is_scroll && (ac_fl & GRAVITY_ALIGN_FLAG_UNSAFE) == 0U);
        if (ac_safe && delta_b < 0.0F) {
            delta_b = 0.0F;
        }
        if (!fragmented_in_multicol && std::fabs(delta_b) > kFlowEps) {
            const float ac_dx = ac_vert ? (ac_vrl ? -delta_b : delta_b) : 0.0F;
            const float ac_dy = ac_vert ? 0.0F : delta_b;
            for (GravityBoxId ch = tree->boxes[box].first_child; ch != GRAVITY_BOX_INVALID;
                 ch = tree->boxes[ch].next_sibling) {
                shift_box_subtree(tree, ch, ac_dx, ac_dy);
            }
        }
    }

    /* CSS Overflow 4 line-clamp / line-clamp: auto / -webkit-line-clamp: applies only to block
     * containers (or vertical -webkit-box flex containers). Collect in-flow visual line boxes
     * iteratively, clamp block size to line N, hide lines & boxes past the clamp point (including
     * descendants of independent formatting contexts), append a container-styled block ellipsis
     * at a soft-wrap opportunity, and record first/last baselines. */
    const bool lc_container_eligible =
        (self_kind == GRAVITY_BOX_BLOCK || self_kind == GRAVITY_BOX_INLINE_BLOCK ||
         self_kind == GRAVITY_BOX_TABLE_CELL || self_kind == GRAVITY_BOX_ANONYMOUS_BLOCK ||
         (self_kind == GRAVITY_BOX_FLEX &&
          tree->boxes[box].style.flex_direction == GRAVITY_FLEX_COLUMN));
    /* CSS Overflow 4 §5.1: `line-clamp` (continue: collapse) has no effect on multicol containers. */
    const bool box_is_multicol_lc =
        (ex != nullptr &&
         (ex->column_count > 0U ||
          (ex->column_width.unit == GRAVITY_LEN_PX && ex->column_width.value > 0.0F)));
    const bool cont_discard_block =
        (styles != nullptr && tree->boxes[box].dom_node != GRAVITY_NODE_INVALID &&
         !box_is_multicol_lc && !tree->multicol_projections.contains(box) &&
         gravity_css_continue_is_discard(styles, tree->boxes[box].dom_node));
    const uint32_t eff_line_clamp =
        (ex != nullptr && ex->line_clamp > 0U && !box_is_multicol_lc)
            ? ex->line_clamp
            : (cont_discard_block ? kLineClampAutoSentinel : 0U);
    const bool lc_has_auto_size =
        (eff_line_clamp == kLineClampAutoSentinel) ||
        (styles != nullptr && tree->boxes[box].dom_node != GRAVITY_NODE_INVALID &&
         gravity_css_line_clamp_has_auto_size(styles, tree->boxes[box].dom_node));
    if (ex != nullptr && eff_line_clamp > 0U && lc_container_eligible &&
        !is_out_of_flow(tree->boxes[box])) {
        static constexpr float kLineMergeEpsPx = 0.5F;
        static constexpr float kCenterFactor = 0.5F;
        /* Remove any synthetic block-ellipsis box from an earlier relayout pass iteratively. */
        {
            std::vector<std::pair<GravityBoxId, GravityBoxId>> stale_be;
            std::vector<GravityBoxId> clean_q{box};
            for (size_t qi = 0U; qi < clean_q.size(); ++qi) {
                const GravityBoxId par_c = clean_q[qi];
                for (GravityBoxId ch = tree->boxes[par_c].first_child; ch != GRAVITY_BOX_INVALID;
                     ch = tree->boxes[ch].next_sibling) {
                    if (tree->boxes[ch].dom_node == GRAVITY_NODE_INVALID &&
                        tree->boxes[ch].pseudo_kind == kSyntheticBlockEllipsisPseudoKind) {
                        stale_be.emplace_back(par_c, ch);
                    } else if (tree->boxes[ch].first_child != GRAVITY_BOX_INVALID) {
                        clean_q.push_back(ch);
                    }
                }
            }
            for (const auto& [par_c, sb] : stale_be) {
                remove_box_from_parent(tree, par_c, sb);
            }
        }
        struct ClampLine {
            float start = 0.0F;
            float end = 0.0F;
            float baseline = 0.0F;
            GravityBoxId owner_block = GRAVITY_BOX_INVALID;
            size_t last_dom_order = 0U;
        };
        struct LcWalkFrame {
            GravityBoxId id = GRAVITY_BOX_INVALID;
            bool count_lines = true;
        };
        auto nearest_non_inline_block = [&](GravityBoxId bid) noexcept -> GravityBoxId {
            GravityBoxId cur_b = bid;
            while (cur_b != GRAVITY_BOX_INVALID && cur_b != box && cur_b < tree->boxes.size()) {
                const GravityBoxKind k = tree->boxes[cur_b].kind;
                if (k != GRAVITY_BOX_TEXT && k != GRAVITY_BOX_INLINE) {
                    return cur_b;
                }
                cur_b = tree->boxes[cur_b].parent;
            }
            return box;
        };
        const bool is_vert_lc = is_vertical_writing_mode(ex->writing_mode);
        const bool is_vert_rl_lc = is_vertical_rl_order(ex->writing_mode);
        std::vector<ClampLine> leaf_spans;
        std::vector<std::pair<GravityBoxId, bool>> all_in_flow;
        std::vector<GravityBoxId> ifc_boxes;
        std::vector<LcWalkFrame> stack;
        static constexpr size_t kLcStackReserve = 16U;
        stack.reserve(kLcStackReserve);
        /* Push direct children in reverse order onto the LIFO stack so DFS visits in DOM order. */
        std::vector<GravityBoxId> root_lc_ch;
        for (GravityBoxId ch = tree->boxes[box].first_child; ch != GRAVITY_BOX_INVALID;
             ch = tree->boxes[ch].next_sibling) {
            root_lc_ch.push_back(ch);
        }
        for (size_t ri = root_lc_ch.size(); ri > 0U; --ri) {
            stack.push_back(LcWalkFrame{root_lc_ch[ri - 1U], true});
        }
        while (!stack.empty()) {
            const LcWalkFrame wf = stack.back();
            stack.pop_back();
            const GravityBoxId cur = wf.id;
            if (cur == GRAVITY_BOX_INVALID || cur >= tree->boxes.size()) continue;
            const BoxRecord& cb = tree->boxes[cur];
            if (is_out_of_flow(cb) || cb.style.display == GRAVITY_DISPLAY_NONE ||
                cb.pseudo_kind == kSyntheticOutsideMarkerPseudoKind) {
                continue;
            }
            const size_t cur_dom_ord = all_in_flow.size();
            all_in_flow.emplace_back(cur, wf.count_lines);
            if (wf.count_lines && cb.kind == GRAVITY_BOX_TEXT && cb.text_line_frags.size() > 1U) {
                const GravityBoxId ob = nearest_non_inline_block(cur);
                for (const auto& tlf : cb.text_line_frags) {
                    if (tlf.text.empty() || tlf.content_box.width <= 0.0F || tlf.content_box.height <= 0.0F) {
                        continue;
                    }
                    if (is_vert_lc) {
                        const float s = tlf.content_box.x;
                        const float e = tlf.content_box.x + tlf.content_box.width;
                        leaf_spans.push_back(ClampLine{s, e, (s + e) * kCenterFactor, ob, cur_dom_ord});
                    } else {
                        const float s = tlf.content_box.y;
                        const float e = tlf.content_box.y + tlf.content_box.height;
                        leaf_spans.push_back(ClampLine{s, e, s + text_piece_ascent(cb, tlf.content_box.height), ob, cur_dom_ord});
                    }
                }
                continue;
            }
            /* Atomic inline-blocks contribute a line box to the ancestor IFC while hiding interior
             * lines from line counting. */
            if (wf.count_lines && cb.kind == GRAVITY_BOX_INLINE_BLOCK &&
                cb.style.float_mode == GRAVITY_FLOAT_NONE &&
                cb.border_box.width > 0.0F && cb.border_box.height > 0.0F) {
                const GravityBoxId ob = nearest_non_inline_block(cb.parent);
                if (is_vert_lc) {
                    const float s = cb.border_box.x;
                    const float e = cb.border_box.x + cb.border_box.width;
                    leaf_spans.push_back(ClampLine{s, e, (s + e) * kCenterFactor, ob, cur_dom_ord});
                } else {
                    const float s = cb.border_box.y;
                    const float e = cb.border_box.y + cb.border_box.height;
                    leaf_spans.push_back(ClampLine{s, e, e, ob, cur_dom_ord});
                }
                ifc_boxes.push_back(cur);
                continue;
            }
            /* CSS Overflow 4 §5.1: independent formatting contexts (floats, scroll containers,
             * flex/grid/table/flow-root, orthogonal writing modes, layout/paint/size containment)
             * NEVER contribute line boxes to an ancestor line-clamp count (even when childless)
             * and are hidden as a whole unit when past the clamp point. */
            const GravityComputedStyleExt* cb_ex = box_ext(tree, cur);
            const bool is_indep_fc =
                (cb.style.float_mode != GRAVITY_FLOAT_NONE) ||
                (cb.kind == GRAVITY_BOX_FLEX || cb.kind == GRAVITY_BOX_GRID ||
                 cb.kind == GRAVITY_BOX_TABLE || cb.style.display == GRAVITY_DISPLAY_FLOW_ROOT) ||
                (cb.style.overflow_x != GRAVITY_OVERFLOW_VISIBLE ||
                 cb.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE) ||
                (cb_ex != nullptr &&
                 (cb_ex->overflow_x != GRAVITY_OVERFLOW_VISIBLE ||
                  cb_ex->overflow_y != GRAVITY_OVERFLOW_VISIBLE ||
                  is_vertical_writing_mode(cb_ex->writing_mode) != is_vert_lc ||
                  (cb_ex->contain_flags &
                   (GRAVITY_CONTAIN_LAYOUT | GRAVITY_CONTAIN_PAINT | GRAVITY_CONTAIN_SIZE)) != 0U));
            if (is_indep_fc) {
                ifc_boxes.push_back(cur);
                continue;
            }
            const bool is_leaf_empty_blk =
                (cb.kind == GRAVITY_BOX_BLOCK && cb.first_child == GRAVITY_BOX_INVALID);
            const bool is_leaf_txt = (cb.kind == GRAVITY_BOX_TEXT && !cb.text.empty());
            if (wf.count_lines && (is_leaf_empty_blk || is_leaf_txt) &&
                cb.border_box.width > 0.0F && cb.border_box.height > 0.0F) {
                const GravityBoxId ob = nearest_non_inline_block(cur);
                if (is_vert_lc) {
                    const float s = cb.border_box.x;
                    const float e = cb.border_box.x + cb.border_box.width;
                    leaf_spans.push_back(ClampLine{s, e, (s + e) * kCenterFactor, ob, cur_dom_ord});
                } else {
                    const float s = cb.border_box.y;
                    const float e = cb.border_box.y + cb.border_box.height;
                    const float bl = is_leaf_empty_blk ? e : (s + text_piece_ascent(cb, cb.border_box.height));
                    leaf_spans.push_back(ClampLine{s, e, bl, ob, cur_dom_ord});
                }
                continue;
            }
            /* Push children in reverse so DFS pre-order matches DOM visual order. */
            std::vector<GravityBoxId> rev_ch;
            for (GravityBoxId ch = cb.first_child; ch != GRAVITY_BOX_INVALID;
                 ch = tree->boxes[ch].next_sibling) {
                rev_ch.push_back(ch);
            }
            for (size_t ri = rev_ch.size(); ri > 0U; --ri) {
                stack.push_back(LcWalkFrame{rev_ch[ri - 1U], wf.count_lines});
            }
        }
        leaf_spans.erase(
            std::remove_if(leaf_spans.begin(), leaf_spans.end(),
                           [](const ClampLine& cl) noexcept {
                               return !std::isfinite(cl.start) || !std::isfinite(cl.end) ||
                                      !std::isfinite(cl.baseline);
                           }),
            leaf_spans.end());
        if (!leaf_spans.empty()) {
            /* Preserve DOM block order across distinct owner_blocks (e.g. overflowing lines inside
             * a zero-height definite div followed by sibling lines at the same Y), sorting and
             * merging only within contiguous runs belonging to the same formatting block. */
            std::vector<ClampLine> merged;
            size_t run_begin = 0U;
            while (run_begin < leaf_spans.size()) {
                const GravityBoxId run_owner = leaf_spans[run_begin].owner_block;
                size_t run_end = run_begin + 1U;
                while (run_end < leaf_spans.size() && leaf_spans[run_end].owner_block == run_owner) {
                    ++run_end;
                }
                if (is_vert_rl_lc) {
                    std::sort(leaf_spans.begin() + static_cast<std::ptrdiff_t>(run_begin),
                              leaf_spans.begin() + static_cast<std::ptrdiff_t>(run_end),
                              [](const ClampLine& a, const ClampLine& b) noexcept {
                                  return a.end > b.end;
                              });
                } else {
                    std::sort(leaf_spans.begin() + static_cast<std::ptrdiff_t>(run_begin),
                              leaf_spans.begin() + static_cast<std::ptrdiff_t>(run_end),
                              [](const ClampLine& a, const ClampLine& b) noexcept {
                                  return a.start < b.start;
                              });
                }
                const size_t merged_run_start = merged.size();
                for (size_t ri = run_begin; ri < run_end; ++ri) {
                    const ClampLine& lf = leaf_spans[ri];
                    if (merged.size() == merged_run_start) {
                        merged.push_back(lf);
                        continue;
                    }
                    ClampLine& prev = merged.back();
                    const bool overlaps = is_vert_rl_lc ? (lf.end > prev.start + kLineMergeEpsPx)
                                                        : (lf.start < prev.end - kLineMergeEpsPx);
                    if (overlaps) {
                        prev.start = std::min(prev.start, lf.start);
                        prev.end = std::max(prev.end, lf.end);
                        prev.baseline = is_vert_lc ? ((prev.start + prev.end) * kCenterFactor)
                                                   : std::max(prev.baseline, lf.baseline);
                        prev.last_dom_order = std::max(prev.last_dom_order, lf.last_dom_order);
                    } else {
                        merged.push_back(lf);
                    }
                }
                run_begin = run_end;
            }
            BoxRecord& lcb = tree->boxes[box];
            /* CSS Overflow 4 §5.1: when clamping by block-size (line-clamp: auto), compute the
             * post-clamp block-end extent including enclosing ancestors' padding, border, definite
             * height, and collapsing bottom margins up to the clamp container. */
            /* CSS Sizing 3 §5 / CSS Overflow 4 §5.1: intrinsic height keywords (min/max/fit-content)
             * and percentage heights against an indefinite parent behave as auto for line-clamp. */
            auto has_definite_lc_height = [&](GravityBoxId bid) noexcept -> bool {
                GravityBoxId cur_id = bid;
                while (cur_id != GRAVITY_BOX_INVALID && cur_id < tree->boxes.size()) {
                    const GravityCssLengthUnit hu = tree->boxes[cur_id].style.height.unit;
                    if (hu == GRAVITY_LEN_PX || hu == GRAVITY_LEN_CALC) return true;
                    if (hu != GRAVITY_LEN_PERCENT) return false;
                    if (cur_id == box) return false;
                    cur_id = tree->boxes[cur_id].parent;
                }
                return false;
            };
            auto compute_post_clamp_end_y = [&](float inner_end_y, GravityBoxId start_blk) noexcept -> float {
                float cur_end = inner_end_y;
                float pending_mb = 0.0F;
                for (GravityBoxId anc = start_blk;
                     anc != GRAVITY_BOX_INVALID && anc != box && anc < tree->boxes.size();
                     anc = tree->boxes[anc].parent) {
                    const BoxRecord& ab = tree->boxes[anc];
                    const bool ab_def_h = has_definite_lc_height(anc);
                    const bool ab_stops_collapse =
                        ab_def_h || ab.padding.bottom > kFlowEps || ab.border.bottom > kFlowEps ||
                        establishes_bfc(tree, ab);
                    if (ab_def_h) {
                        /* CSS Overflow 4 §5.1: an ancestor with definite block-size fixes its
                         * contribution to its own border-box end even if lines overflow it. */
                        cur_end = ab.border_box.y + ab.border_box.height;
                        pending_mb = ab.margin.bottom;
                    } else if (ab_stops_collapse) {
                        cur_end += pending_mb + ab.padding.bottom + ab.border.bottom;
                        pending_mb = ab.margin.bottom;
                    } else {
                        pending_mb = collapse_margin_pair(pending_mb, ab.margin.bottom);
                    }
                }
                return cur_end + pending_mb;
            };
            size_t n_clamp = static_cast<size_t>(eff_line_clamp);
            bool auto_ifc_overflowed = false;
            bool auto_clamped_after_ifc = false;
            float auto_ifc_cut_edge = 0.0F;
            if (lc_has_auto_size) {
                /* CSS Overflow 4 §5.1: `line-clamp: auto` (and `line-clamp: <N> auto`) clamps at
                 * the earlier of the N-th line or the last line fitting the container block size. */
                const float avail_blk = is_vert_lc ? lcb.content_box.width : lcb.content_box.height;
                const float orig_b = is_vert_lc
                                         ? (is_vert_rl_lc ? (lcb.content_box.x + lcb.content_box.width)
                                                          : lcb.content_box.x)
                                         : lcb.content_box.y;
                size_t fit_lines = 0U;
                for (size_t mi = 0U; mi < merged.size(); ++mi) {
                    const float eff_end_y =
                        is_vert_lc ? merged[mi].end
                                   : compute_post_clamp_end_y(merged[mi].end, merged[mi].owner_block);
                    const float extent =
                        is_vert_rl_lc ? (orig_b - merged[mi].start) : (eff_end_y - orig_b);
                    if (extent <= avail_blk + kLineMergeEpsPx) {
                        fit_lines = mi + 1U;
                    } else {
                        break;
                    }
                }
                const size_t auto_n = (fit_lines < merged.size()) ? fit_lines : merged.size();
                n_clamp = (eff_line_clamp == kLineClampAutoSentinel)
                              ? auto_n
                              : std::min<size_t>(static_cast<size_t>(eff_line_clamp), auto_n);
                if (!is_vert_lc) {
                    float best_kept_ifc_end = orig_b;
                    const float line_cut_y = (n_clamp > 0U) ? merged[n_clamp - 1U].end : orig_b;
                    for (const GravityBoxId fid : ifc_boxes) {
                        const BoxRecord& fb = tree->boxes[fid];
                        if (fb.style.float_mode != GRAVITY_FLOAT_NONE ||
                            fb.kind == GRAVITY_BOX_INLINE_BLOCK) {
                            continue;
                        }
                        const float fb_bot = fb.border_box.y + fb.border_box.height;
                        const float fb_end =
                            compute_post_clamp_end_y(fb_bot + fb.margin.bottom, fb.parent);
                        if (fb_end - orig_b <= avail_blk + kLineMergeEpsPx) {
                            if (fb.border_box.y >= line_cut_y - kLineMergeEpsPx &&
                                fb_bot > best_kept_ifc_end) {
                                best_kept_ifc_end = fb_bot;
                                auto_clamped_after_ifc = true;
                            }
                        } else {
                            auto_ifc_overflowed = true;
                        }
                    }
                    if (auto_clamped_after_ifc) {
                        auto_ifc_cut_edge = best_kept_ifc_end;
                    }
                }
            }
            const bool did_clamp = (merged.size() > n_clamp) || auto_ifc_overflowed;
            const size_t last_idx = (n_clamp > 0U) ? (std::min<size_t>(merged.size(), n_clamp) - 1U) : 0U;
            float shift_x = 0.0F;
            if (did_clamp) {
                float cut_edge = (n_clamp == 0U)
                                     ? (is_vert_rl_lc ? (lcb.content_box.x + lcb.content_box.width)
                                                      : (is_vert_lc ? lcb.content_box.x : lcb.content_box.y))
                                     : (is_vert_rl_lc ? merged[last_idx].start : merged[last_idx].end);
                if (auto_clamped_after_ifc && auto_ifc_cut_edge > cut_edge) {
                    cut_edge = auto_ifc_cut_edge;
                }
                const GravityBoxId cut_owner_block =
                    (n_clamp > 0U && !auto_clamped_after_ifc) ? merged[last_idx].owner_block
                                                              : GRAVITY_BOX_INVALID;
                /* Only use DOM-order tiebreaking when the clamp line sits inside an overflowing
                 * definite-height descendant block (e.g. height: 0), so subsequent siblings at
                 * overlapping Y coordinates are clamped without hiding pre-clamp floats or
                 * synthetic text-overflow ellipsis boxes appended to the container. */
                const bool cut_in_def_desc =
                    (cut_owner_block != GRAVITY_BOX_INVALID && cut_owner_block != box &&
                     has_definite_lc_height(cut_owner_block));
                const size_t cut_dom_order =
                    (n_clamp > 0U && !auto_clamped_after_ifc && cut_in_def_desc)
                        ? merged[last_idx].last_dom_order
                        : SIZE_MAX;
                auto is_past_cut = [&](float s, float e, size_t dom_ord = 0U,
                                       bool allow_dom_cut = true) noexcept -> bool {
                    if (n_clamp == 0U && !auto_clamped_after_ifc) return true;
                    if (allow_dom_cut && cut_dom_order != SIZE_MAX && dom_ord > cut_dom_order) return true;
                    return is_vert_rl_lc ? (e <= cut_edge + kLineMergeEpsPx)
                                         : (s >= cut_edge - kLineMergeEpsPx);
                };
                /* Resolve block-ellipsis string (CSS Overflow 4 §5.2). */
                std::string block_ell;
                size_t be_len = 0U;
                const char* be_raw =
                    (styles != nullptr && lcb.dom_node != GRAVITY_NODE_INVALID)
                        ? gravity_css_block_ellipsis_for_node(styles, lcb.dom_node, &be_len)
                        : nullptr;
                if (be_raw == nullptr || be_len == 0U) {
                    if (ex->line_clamp > 0U) {
                        append_utf8_cp(block_ell, static_cast<uint32_t>(GRAVITY_LAYOUT_ELLIPSIS_CODEPOINT));
                    }
                } else if (std::string_view(be_raw, be_len) == "auto") {
                    append_utf8_cp(block_ell, static_cast<uint32_t>(GRAVITY_LAYOUT_ELLIPSIS_CODEPOINT));
                } else if (std::string_view(be_raw, be_len) != "none") {
                    std::string_view sv(be_raw, be_len);
                    if (sv.size() >= 2U && sv.front() == '"' && sv.back() == '"') {
                        sv = sv.substr(1U, sv.size() - 2U);
                    }
                    block_ell.assign(sv.data(), sv.size());
                }

                /* Hide overflowing fragments and in-flow boxes past line n_clamp, and locate last text
                 * fragment on line n_clamp for block-ellipsis insertion. */
                GravityBoxId ell_target_box = GRAVITY_BOX_INVALID;
                size_t ell_target_frag = SIZE_MAX;
                float ell_target_inline_end = -std::numeric_limits<float>::infinity();
                bool last_line_has_text_overflow_ell = false;
                /* CSS Overflow 4 §5.1: collect all clamped boxes so abspos boxes whose containing
                 * block lies wholly after the clamp point are hidden, while abspos boxes whose CB
                 * precedes or contains the clamp point remain visible. */
                std::unordered_set<GravityBoxId> clamped_boxes;
                for (size_t ai = 0U; ai < all_in_flow.size(); ++ai) {
                    const GravityBoxId cid = all_in_flow[ai].first;
                    const BoxRecord& cb_chk = tree->boxes[cid];
                    if (cb_chk.kind == GRAVITY_BOX_TEXT) continue;
                    const float bs = is_vert_lc ? cb_chk.border_box.x : cb_chk.border_box.y;
                    const float be = is_vert_lc ? (cb_chk.border_box.x + cb_chk.border_box.width)
                                                : (cb_chk.border_box.y + cb_chk.border_box.height);
                    const bool chk_dom_cut = (cb_chk.style.float_mode == GRAVITY_FLOAT_NONE);
                    if (is_past_cut(bs, be, ai, chk_dom_cut)) {
                        /* Include all non-OOF descendants of clamped IFCs in clamped_boxes too. */
                        std::vector<GravityBoxId> cq{cid};
                        for (size_t cqi = 0U; cqi < cq.size(); ++cqi) {
                            const GravityBoxId cur_c = cq[cqi];
                            if (clamped_boxes.insert(cur_c).second) {
                                for (GravityBoxId ch = tree->boxes[cur_c].first_child;
                                     ch != GRAVITY_BOX_INVALID;
                                     ch = tree->boxes[ch].next_sibling) {
                                    if (!is_out_of_flow(tree->boxes[ch])) {
                                        cq.push_back(ch);
                                    }
                                }
                            }
                        }
                    }
                }
                auto find_abspos_cb_box = [&](GravityBoxId oof_id) noexcept -> GravityBoxId {
                    const BoxRecord& ob = tree->boxes[oof_id];
                    const bool is_fixed = (ob.style.position == GRAVITY_POSITION_FIXED);
                    for (GravityBoxId anc = ob.parent;
                         anc != GRAVITY_BOX_INVALID && anc < tree->boxes.size();
                         anc = tree->boxes[anc].parent) {
                        const BoxRecord& ab = tree->boxes[anc];
                        const GravityComputedStyleExt* aex = box_ext(tree, anc);
                        const bool has_xf =
                            ab.style.transform.has_transform ||
                            (aex != nullptr &&
                             (aex->transform_3d.has_3d || aex->transform_3d.has_pct_translate ||
                              aex->filter.blur_px > 0.0F || aex->filter.has_drop_shadow ||
                              (aex->contain_flags & (GRAVITY_CONTAIN_LAYOUT | GRAVITY_CONTAIN_PAINT)) != 0U));
                        if (has_xf) return anc;
                        if (!is_fixed && ab.style.position != GRAVITY_POSITION_STATIC) return anc;
                    }
                    return GRAVITY_BOX_INVALID;
                };
                auto hide_oof_subtree = [&](GravityBoxId root_oof) {
                    std::vector<GravityBoxId> hq{root_oof};
                    for (size_t hi = 0U; hi < hq.size(); ++hi) {
                        BoxRecord& hb = tree->boxes[hq[hi]];
                        if (hb.kind == GRAVITY_BOX_TEXT) {
                            hb.text_line_frags.assign(2U, BoxRecord::TextLineFragment{});
                        }
                        hb.content_box = GravityRect{};
                        hb.border_box = GravityRect{};
                        hb.style.visibility = GRAVITY_VISIBILITY_HIDDEN;
                        for (GravityBoxId ch = hb.first_child; ch != GRAVITY_BOX_INVALID;
                             ch = tree->boxes[ch].next_sibling) {
                            hq.push_back(ch);
                        }
                    }
                };
                auto hide_clamped_oofs_and_check_preserved = [&](GravityBoxId root_id, bool hide_in_flow_desc) -> bool {
                    bool any_preserved = false;
                    std::vector<GravityBoxId> q{root_id};
                    for (size_t qi = 0U; qi < q.size(); ++qi) {
                        for (GravityBoxId ch = tree->boxes[q[qi]].first_child; ch != GRAVITY_BOX_INVALID;
                             ch = tree->boxes[ch].next_sibling) {
                            if (is_out_of_flow(tree->boxes[ch])) {
                                const GravityBoxId oof_cb = find_abspos_cb_box(ch);
                                if (oof_cb != GRAVITY_BOX_INVALID && clamped_boxes.contains(oof_cb)) {
                                    hide_oof_subtree(ch);
                                } else {
                                    any_preserved = true;
                                }
                            } else {
                                if (hide_in_flow_desc) {
                                    BoxRecord& hcb = tree->boxes[ch];
                                    if (hcb.kind == GRAVITY_BOX_TEXT) {
                                        hcb.text_line_frags.assign(2U, BoxRecord::TextLineFragment{});
                                    }
                                    hcb.content_box = GravityRect{};
                                    hcb.border_box = GravityRect{};
                                    hcb.style.visibility = GRAVITY_VISIBILITY_HIDDEN;
                                }
                                q.push_back(ch);
                            }
                        }
                    }
                    return any_preserved;
                };
                std::unordered_set<GravityBoxId> ifc_set(ifc_boxes.begin(), ifc_boxes.end());
                /* CSS Overflow 4 §5.1: for line-clamp: auto, if an in-flow IFC or zero-height
                 * empty block sits right after line N and fits within the block-size budget, the
                 * clamp point falls between boxes rather than inside line N, suppressing ellipsis. */
                bool suppress_block_ellipsis = auto_clamped_after_ifc;
                if (eff_line_clamp == kLineClampAutoSentinel && n_clamp > 0U) {
                    const float avail_blk_chk = is_vert_lc ? lcb.content_box.width : lcb.content_box.height;
                    const float orig_b_chk = is_vert_lc
                                                 ? (is_vert_rl_lc ? (lcb.content_box.x + lcb.content_box.width)
                                                                  : lcb.content_box.x)
                                                 : lcb.content_box.y;
                    for (const auto& [cid, cid_counts] : all_in_flow) {
                        if (!cid_counts || ifc_set.contains(cid)) continue;
                        const BoxRecord& cb_chk = tree->boxes[cid];
                        if (cb_chk.kind != GRAVITY_BOX_BLOCK || cb_chk.first_child != GRAVITY_BOX_INVALID) {
                            continue;
                        }
                        const float bs = is_vert_lc ? cb_chk.border_box.x : cb_chk.border_box.y;
                        const float be = is_vert_lc ? (cb_chk.border_box.x + cb_chk.border_box.width)
                                                    : (cb_chk.border_box.y + cb_chk.border_box.height);
                        const bool after_last = is_vert_rl_lc ? (be <= cut_edge + kLineMergeEpsPx)
                                                              : (bs >= cut_edge - kLineMergeEpsPx);
                        const float ext_b = is_vert_rl_lc ? (orig_b_chk - bs) : (be - orig_b_chk);
                        if (after_last && (be - bs) <= kFlowEps &&
                            ext_b <= avail_blk_chk + kLineMergeEpsPx) {
                            suppress_block_ellipsis = true;
                            break;
                        }
                    }
                }
                struct LastLineFragRef {
                    GravityBoxId box_id = GRAVITY_BOX_INVALID;
                    size_t frag_idx = SIZE_MAX;
                    float inline_start = 0.0F;
                    float inline_end = 0.0F;
                };
                std::vector<LastLineFragRef> last_line_frags;
                std::vector<GravityBoxId> clamped_anc_blocks;
                std::unordered_set<GravityBoxId> sliced_inlines;
                float max_clamped_end_y =
                    (n_clamp == 0U && !auto_clamped_after_ifc)
                        ? lcb.content_box.y
                        : ((is_vert_lc || auto_clamped_after_ifc)
                               ? cut_edge
                               : compute_post_clamp_end_y(cut_edge, merged[last_idx].owner_block));
                for (size_t ai = 0U; ai < all_in_flow.size(); ++ai) {
                    const GravityBoxId cid = all_in_flow[ai].first;
                    const bool cid_counts = all_in_flow[ai].second;
                    BoxRecord& cb = tree->boxes[cid];
                    if (cb.kind == GRAVITY_BOX_TEXT) {
                        const bool is_to_ell =
                            (cb.dom_node == GRAVITY_NODE_INVALID &&
                             cb.pseudo_kind == kSyntheticEllipsisPseudoKind);
                        const bool cid_on_cut_owner =
                            (cut_owner_block == GRAVITY_BOX_INVALID ||
                             nearest_non_inline_block(cid) == cut_owner_block);
                        if (cb.text_line_frags.size() > 1U) {
                            std::vector<BoxRecord::TextLineFragment> kept;
                            for (auto& tlf : cb.text_line_frags) {
                                if (tlf.text.empty()) continue;
                                const float fs = is_vert_lc ? tlf.content_box.x : tlf.content_box.y;
                                const float fe = is_vert_lc ? (tlf.content_box.x + tlf.content_box.width)
                                                            : (tlf.content_box.y + tlf.content_box.height);
                                if (!is_past_cut(fs, fe, ai, !is_to_ell)) {
                                    kept.push_back(std::move(tlf));
                                }
                            }
                            if (kept.empty()) {
                                /* Keep original cb.text intact for multi-pass relayout; emit two empty
                                 * sentinel fragments so display_list skips painting this box cleanly. */
                                cb.text_line_frags.assign(2U, BoxRecord::TextLineFragment{});
                                cb.content_box = GravityRect{};
                                cb.border_box = GravityRect{};
                            } else {
                                GravityRect u = kept[0].content_box;
                                for (size_t ki = 0U; ki < kept.size(); ++ki) {
                                    const auto& kf = kept[ki];
                                    const float x0 = std::min(u.x, kf.content_box.x);
                                    const float y0 = std::min(u.y, kf.content_box.y);
                                    const float x1 = std::max(u.x + u.width, kf.content_box.x + kf.content_box.width);
                                    const float y1 = std::max(u.y + u.height, kf.content_box.y + kf.content_box.height);
                                    u = GravityRect{x0, y0, x1 - x0, y1 - y0};
                                    const float fs = is_vert_lc ? kf.content_box.x : kf.content_box.y;
                                    const float fe = is_vert_lc ? (kf.content_box.x + kf.content_box.width)
                                                                : (kf.content_box.y + kf.content_box.height);
                                    const bool on_last =
                                        cid_counts && cid_on_cut_owner && n_clamp > 0U &&
                                        (fe > merged[last_idx].start + kLineMergeEpsPx &&
                                         fs < merged[last_idx].end - kLineMergeEpsPx);
                                    if (on_last) {
                                        if (is_to_ell) {
                                            last_line_has_text_overflow_ell = true;
                                        } else {
                                            const float il_start =
                                                is_vert_lc ? kf.content_box.y : kf.content_box.x;
                                            const float il_end = is_vert_lc
                                                                     ? (kf.content_box.y + kf.content_box.height)
                                                                     : (kf.content_box.x + kf.content_box.width);
                                            last_line_frags.push_back(LastLineFragRef{cid, ki, il_start, il_end});
                                            if (il_end >= ell_target_inline_end) {
                                                ell_target_inline_end = il_end;
                                                ell_target_box = cid;
                                                ell_target_frag = ki;
                                            }
                                        }
                                    }
                                }
                                if (kept.size() == 1U) {
                                    kept.push_back(BoxRecord::TextLineFragment{});
                                }
                                cb.text_line_frags = std::move(kept);
                                cb.content_box = u;
                                update_border_box_from_content(cb);
                            }
                        } else if (!cb.text.empty()) {
                            const float fs = is_vert_lc ? cb.border_box.x : cb.border_box.y;
                            const float fe = is_vert_lc ? (cb.border_box.x + cb.border_box.width)
                                                        : (cb.border_box.y + cb.border_box.height);
                            if (is_past_cut(fs, fe, ai, !is_to_ell)) {
                                cb.text_line_frags.assign(kSentinelFragCount, BoxRecord::TextLineFragment{});
                                cb.content_box = GravityRect{};
                                cb.border_box = GravityRect{};
                            } else if (cid_counts && cid_on_cut_owner && n_clamp > 0U &&
                                       (fe > merged[last_idx].start + kLineMergeEpsPx &&
                                        fs < merged[last_idx].end - kLineMergeEpsPx)) {
                                if (is_to_ell) {
                                    last_line_has_text_overflow_ell = true;
                                } else {
                                    const float il_start =
                                        is_vert_lc ? cb.content_box.y : cb.content_box.x;
                                    const float il_end = is_vert_lc ? (cb.content_box.y + cb.content_box.height)
                                                                    : (cb.content_box.x + cb.content_box.width);
                                    last_line_frags.push_back(LastLineFragRef{cid, SIZE_MAX, il_start, il_end});
                                    if (il_end >= ell_target_inline_end) {
                                        ell_target_inline_end = il_end;
                                        ell_target_box = cid;
                                        ell_target_frag = SIZE_MAX;
                                    }
                                }
                            }
                        }
                    } else {
                        const bool is_cid_ifc = ifc_set.contains(cid);
                        const float bs = is_vert_lc ? cb.border_box.x : cb.border_box.y;
                        const float be = is_vert_lc ? (cb.border_box.x + cb.border_box.width)
                                                    : (cb.border_box.y + cb.border_box.height);
                        const bool box_dom_cut = (cb.style.float_mode == GRAVITY_FLOAT_NONE);
                        if (is_past_cut(bs, be, ai, box_dom_cut)) {
                            /* Collapse geometry non-destructively so multi-pass flex/grid relayout
                             * preserves cb.kind while display_list skips zero-sized boxes. */
                            if (!hide_clamped_oofs_and_check_preserved(cid, is_cid_ifc)) {
                                cb.content_box = GravityRect{};
                                cb.border_box = GravityRect{};
                                cb.inline_line_frags.clear();
                                cb.has_inline_frags = false;
                            } else {
                                cb.style.visibility = GRAVITY_VISIBILITY_HIDDEN;
                            }
                        } else if (cb.kind == GRAVITY_BOX_INLINE && cb.has_inline_frags &&
                                   !cb.inline_line_frags.empty()) {
                            std::vector<GravityRect> kept_if;
                            for (const GravityRect& ifr : cb.inline_line_frags) {
                                const float ifs = is_vert_lc ? ifr.x : ifr.y;
                                const float ife = is_vert_lc ? (ifr.x + ifr.width) : (ifr.y + ifr.height);
                                if (!is_past_cut(ifs, ife)) {
                                    kept_if.push_back(ifr);
                                }
                            }
                            if (kept_if.size() < cb.inline_line_frags.size()) {
                                sliced_inlines.insert(cid);
                                if (kept_if.empty()) {
                                    cb.inline_line_frags.clear();
                                    cb.has_inline_frags = false;
                                    cb.content_box = GravityRect{};
                                    cb.border_box = GravityRect{};
                                } else {
                                    if (!is_vert_lc) {
                                        const bool inl_rtl = (cb.style.direction == GRAVITY_DIRECTION_RTL);
                                        if (inl_rtl) {
                                            const float rem_b = cb.border.left;
                                            if (rem_b > kFlowEps) {
                                                kept_if.back().x += rem_b;
                                                kept_if.back().width = std::max(0.0F, kept_if.back().width - rem_b);
                                                cb.border.left = 0.0F;
                                                cb.style.border_width.left = GravityCssLength{GRAVITY_LEN_PX, 0.0F, 0.0F};
                                            }
                                        } else {
                                            const float rem_b = cb.border.right;
                                            if (rem_b > kFlowEps) {
                                                kept_if.back().width = std::max(0.0F, kept_if.back().width - rem_b);
                                                cb.border.right = 0.0F;
                                                cb.style.border_width.right = GravityCssLength{GRAVITY_LEN_PX, 0.0F, 0.0F};
                                            }
                                        }
                                    }
                                    GravityRect u = kept_if[0];
                                    for (size_t fi = 1U; fi < kept_if.size(); ++fi) {
                                        const float x0 = std::min(u.x, kept_if[fi].x);
                                        const float y0 = std::min(u.y, kept_if[fi].y);
                                        const float x1 = std::max(u.x + u.width, kept_if[fi].x + kept_if[fi].width);
                                        const float y1 = std::max(u.y + u.height, kept_if[fi].y + kept_if[fi].height);
                                        u = GravityRect{x0, y0, x1 - x0, y1 - y0};
                                    }
                                    cb.inline_first_frag = kept_if.front();
                                    cb.inline_last_frag = kept_if.back();
                                    cb.inline_line_frags = std::move(kept_if);
                                    cb.border_box = u;
                                    cb.content_box = GravityRect{
                                        u.x + cb.border.left + cb.padding.left,
                                        u.y + cb.border.top + cb.padding.top,
                                        std::max(0.0F, u.width - cb.border.left - cb.border.right -
                                                           cb.padding.left - cb.padding.right),
                                        std::max(0.0F, u.height - cb.border.top - cb.border.bottom -
                                                           cb.padding.top - cb.padding.bottom)};
                                }
                            }
                        } else if (!is_cid_ifc && !is_vert_lc && be > cut_edge + kLineMergeEpsPx &&
                                   (cb.kind == GRAVITY_BOX_BLOCK || cb.kind == GRAVITY_BOX_ANONYMOUS_BLOCK)) {
                            clamped_anc_blocks.push_back(cid);
                        }
                    }
                }
                /* CSS Overflow 4 §5.1: resize clamped auto-height ancestor blocks bottom-up so
                 * nested borders, paddings, margins, and definite descendant heights are respected. */
                for (size_t ai = clamped_anc_blocks.size(); ai > 0U; --ai) {
                    const GravityBoxId anc_id = clamped_anc_blocks[ai - 1U];
                    BoxRecord& ab = tree->boxes[anc_id];
                    if (!has_definite_lc_height(anc_id)) {
                        const bool ab_bfc = establishes_bfc(tree, ab);
                        float child_end = ab.content_box.y;
                        float tail_mb = 0.0F;
                        for (GravityBoxId ch = ab.first_child; ch != GRAVITY_BOX_INVALID;
                             ch = tree->boxes[ch].next_sibling) {
                            const BoxRecord& chb = tree->boxes[ch];
                            if (is_out_of_flow(chb) || chb.style.display == GRAVITY_DISPLAY_NONE) continue;
                            if (clamped_boxes.contains(ch)) continue;
                            if (chb.kind == GRAVITY_BOX_INLINE) continue;
                            if (chb.style.float_mode != GRAVITY_FLOAT_NONE && !ab_bfc) continue;
                            if (chb.border_box.width <= 0.0F && chb.border_box.height <= 0.0F) continue;
                            const float ch_bot = chb.border_box.y + chb.border_box.height;
                            if (ch_bot > child_end) {
                                child_end = ch_bot;
                                tail_mb = (chb.kind == GRAVITY_BOX_TEXT) ? 0.0F : chb.margin.bottom;
                            }
                        }
                        if (cut_edge > child_end) {
                            child_end = cut_edge;
                            tail_mb = 0.0F;
                        }
                        const bool ab_absorbs_tail =
                            ab_bfc || ab.padding.bottom > kFlowEps || ab.border.bottom > kFlowEps;
                        const float target_end = ab_absorbs_tail ? (child_end + tail_mb) : child_end;
                        const float raw_ah = std::max(0.0F, target_end - ab.content_box.y);
                        ab.content_box.height = clamp_dimension_box(
                            tree, anc_id, false, raw_ah, ab.style.min_height, ab.style.max_height,
                            container_content_height);
                        update_border_box_from_content(ab);
                    }
                }
                if (!is_vert_lc) {
                    const bool lcb_bfc = establishes_bfc(tree, tree->boxes[box]);
                    float lcb_end_y = tree->boxes[box].content_box.y;
                    for (GravityBoxId ch = tree->boxes[box].first_child; ch != GRAVITY_BOX_INVALID;
                         ch = tree->boxes[ch].next_sibling) {
                        const BoxRecord& chb = tree->boxes[ch];
                        if (is_out_of_flow(chb) || chb.style.display == GRAVITY_DISPLAY_NONE) continue;
                        if (clamped_boxes.contains(ch)) continue;
                        if (chb.kind == GRAVITY_BOX_INLINE) continue;
                        if (chb.style.float_mode != GRAVITY_FLOAT_NONE && !lcb_bfc) continue;
                        if (chb.border_box.width <= 0.0F && chb.border_box.height <= 0.0F) continue;
                        const float ch_end =
                            chb.border_box.y + chb.border_box.height +
                            ((chb.kind == GRAVITY_BOX_TEXT) ? 0.0F : chb.margin.bottom);
                        lcb_end_y = std::max(lcb_end_y, ch_end);
                    }
                    if (n_clamp > 0U || auto_clamped_after_ifc) {
                        max_clamped_end_y = std::max(max_clamped_end_y, lcb_end_y);
                    } else {
                        max_clamped_end_y = tree->boxes[box].content_box.y;
                    }
                }
                if (!block_ell.empty() && !suppress_block_ellipsis && !last_line_has_text_overflow_ell &&
                    ell_target_box != GRAVITY_BOX_INVALID && n_clamp > 0U) {
                    /* CSS Overflow 4 §5.2: block ellipsis is styled according to the root inline
                     * box of line N (its nearest enclosing block container, not inner inline spans
                     * and not always the outer line-clamp ancestor). */
                    GravityBoxId ell_root_block = tree->boxes[ell_target_box].parent;
                    while (ell_root_block != GRAVITY_BOX_INVALID && ell_root_block != box &&
                           tree->boxes[ell_root_block].kind == GRAVITY_BOX_INLINE) {
                        ell_root_block = tree->boxes[ell_root_block].parent;
                    }
                    if (ell_root_block == GRAVITY_BOX_INVALID || ell_root_block >= tree->boxes.size()) {
                        ell_root_block = box;
                    }
                    const GravityComputedStyle lcb_st_copy = tree->boxes[ell_root_block].style;
                    const GravityComputedStyleExt* erb_ext = box_ext(tree, ell_root_block);
                    auto lcb_ex_copy = std::make_unique<GravityComputedStyleExt>(
                        erb_ext != nullptr ? *erb_ext : *ex);
                    const bool lcb_non_ahem = font_is_explicit_non_ahem(lcb_ex_copy.get());
                    const float ell_w =
                        measure_text(opts, block_ell, lcb_st_copy.font_size_px, lcb_st_copy.font_weight,
                                     lcb_ex_copy->letter_spacing_px, lcb_ex_copy->word_spacing_px,
                                     lcb_non_ahem, lcb_ex_copy->loaded_font_ch_ratio, lcb_ex_copy.get())
                            .width_px;
                    BoxRecord& tb = tree->boxes[ell_target_box];
                    if (ell_target_frag == SIZE_MAX) {
                        /* Promote single-fragment box to text_line_frags so tb.text stays untouched. */
                        tb.text_line_frags.clear();
                        tb.text_line_frags.push_back(BoxRecord::TextLineFragment{tb.content_box, tb.text});
                        tb.text_line_frags.push_back(BoxRecord::TextLineFragment{});
                        ell_target_frag = 0U;
                    }
                    std::string& tstr = tb.text_line_frags[ell_target_frag].text;
                    GravityRect& trect = tb.text_line_frags[ell_target_frag].content_box;
                    float line_limit_end = is_vert_lc
                                               ? (tree->boxes[ell_root_block].content_box.y +
                                                  tree->boxes[ell_root_block].content_box.height)
                                               : (tree->boxes[ell_root_block].content_box.x +
                                                  tree->boxes[ell_root_block].content_box.width);
                    /* CSS Overflow 4 §5.2: reduce line_limit_end by end-side floats overlapping line N. */
                    if (!is_vert_lc) {
                        for (const GravityBoxId fid : ifc_boxes) {
                            const BoxRecord& fb = tree->boxes[fid];
                            if (fb.style.float_mode != GRAVITY_FLOAT_RIGHT) continue;
                            const float f_top = fb.border_box.y - fb.margin.top;
                            const float f_bot = fb.border_box.y + fb.border_box.height + fb.margin.bottom;
                            if (f_bot > merged[last_idx].start + kLineMergeEpsPx &&
                                f_top < merged[last_idx].end - kLineMergeEpsPx) {
                                line_limit_end = std::min(line_limit_end, fb.border_box.x - fb.margin.left);
                            }
                        }
                    }
                    const float frag_start = is_vert_lc ? trect.y : trect.x;
                    float trailing_inline_chrome = 0.0F;
                    for (GravityBoxId anc = tb.parent;
                         anc != GRAVITY_BOX_INVALID && anc != ell_root_block &&
                         tree->boxes[anc].kind == GRAVITY_BOX_INLINE;
                         anc = tree->boxes[anc].parent) {
                        if (sliced_inlines.contains(anc)) continue;
                        const BoxRecord& ab = tree->boxes[anc];
                        trailing_inline_chrome += is_vert_lc
                                                      ? (ab.padding.bottom + ab.border.bottom + ab.margin.bottom)
                                                      : (ab.padding.right + ab.border.right + ab.margin.right);
                    }
                    const float max_frag_w =
                        std::max(0.0F, line_limit_end - frag_start - trailing_inline_chrome);
                    const float cur_frag_w = measure_box_text_fragment(tree, ell_target_box, opts, tstr);
                    /* CSS Overflow 4 §5.2 & CSS Text 3 §9.2: a block ellipsis that qualifies for
                     * hanging-punctuation (last / allow-end / force-end) can hang past the line end. */
                    bool be_can_hang = false;
                    if (lcb_ex_copy->hanging_punctuation_flags != GRAVITY_HANGING_PUNCT_NONE &&
                        !block_ell.empty()) {
                        uint32_t becp = 0U;
                        const size_t bestep = utf8_decode_one(block_ell, 0U, becp);
                        if (bestep == block_ell.size()) {
                            const bool is_close_be = is_hanging_close_punct_cp(becp);
                            const bool is_stop_be = is_hanging_stop_or_comma_cp(becp);
                            be_can_hang =
                                (is_close_be &&
                                 (lcb_ex_copy->hanging_punctuation_flags & GRAVITY_HANGING_PUNCT_LAST) != 0U) ||
                                (is_stop_be &&
                                 (lcb_ex_copy->hanging_punctuation_flags &
                                  (GRAVITY_HANGING_PUNCT_ALLOW_END | GRAVITY_HANGING_PUNCT_FORCE_END)) != 0U);
                        }
                    }
                    const float eff_ell_w_for_fit = be_can_hang ? 0.0F : ell_w;
                    const GravityComputedStyleExt* tb_dis_ex = box_ext(tree, ell_target_box);
                    const bool tb_no_soft_wrap =
                        (tb.style.white_space == GRAVITY_WHITE_SPACE_PRE ||
                         tb.style.white_space == GRAVITY_WHITE_SPACE_NOWRAP ||
                         (tb_dis_ex != nullptr && tb_dis_ex->text_wrap == GRAVITY_TEXT_WRAP_NOWRAP));
                    if (max_frag_w > kFlowEps && cur_frag_w + eff_ell_w_for_fit > max_frag_w + kFlowEps) {
                        /* CSS Overflow 4 §5.2: displace content at the last soft-wrap opportunity
                         * (space or Zs separator boundary) allowing the block ellipsis to fit.
                         * Within text-wrap: nowrap / white-space: pre|nowrap, internal spaces are
                         * not soft wrap opportunities. */
                        const float budget = std::max(0.0F, max_frag_w - ell_w);
                        size_t best_char_byte = 0U;
                        size_t best_wrap_byte = 0U;
                        bool found_wrap_opp = false;
                        size_t pos = 0U;
                        while (pos < tstr.size()) {
                            uint32_t cp = 0U;
                            const size_t step = utf8_decode_one(tstr, pos, cp);
                            const float pw = measure_box_text_fragment(
                                tree, ell_target_box, opts, std::string_view(tstr.data(), pos + step));
                            if (pw > budget + kFlowEps) break;
                            pos += step;
                            best_char_byte = pos;
                            if (!tb_no_soft_wrap &&
                                (cp == ' ' || cp == '\t' || is_other_space_separator_cp(cp))) {
                                size_t trim_end = pos;
                                while (trim_end > 0U) {
                                    size_t tp = trim_end - 1U;
                                    while (tp > 0U && is_flow_utf8_cont(tstr[tp])) --tp;
                                    uint32_t tcp = 0U;
                                    (void)utf8_decode_one(tstr, tp, tcp);
                                    if (tcp == ' ' || tcp == '\t' || is_other_space_separator_cp(tcp)) {
                                        trim_end = tp;
                                    } else {
                                        break;
                                    }
                                }
                                best_wrap_byte = trim_end;
                                found_wrap_opp = true;
                            }
                        }
                        /* CSS Overflow 4 §5.2: block-ellipsis displacement respects soft wrap
                         * opportunities (and word-break: break-all), NOT emergency overflow-wrap. */
                        const bool tb_allow_char_break =
                            !tb_no_soft_wrap &&
                            (tb_dis_ex != nullptr &&
                             (tb_dis_ex->word_break == GRAVITY_WORD_BREAK_BREAK_ALL ||
                              tb_dis_ex->word_break_break_all));
                        tstr.resize(found_wrap_opp ? best_wrap_byte
                                                   : (tb_allow_char_break ? best_char_byte : 0U));
                    }
                    /* CSS Overflow 4 §5.2: if displacing a nowrap inline emptied the last fragment
                     * on line N, trim trailing collapsible spaces from the immediately preceding
                     * text fragment on line N so the ellipsis abuts the preceding word cleanly. */
                    float displaced_prev_end = -std::numeric_limits<float>::infinity();
                    if (tstr.empty() && !last_line_frags.empty()) {
                        const LastLineFragRef* best_prev = nullptr;
                        for (const LastLineFragRef& lr : last_line_frags) {
                            if (lr.box_id == ell_target_box) continue;
                            if (lr.inline_end <= frag_start + kFlowEps &&
                                (best_prev == nullptr || lr.inline_end > best_prev->inline_end)) {
                                best_prev = &lr;
                            }
                        }
                        if (best_prev != nullptr) {
                            BoxRecord& pb = tree->boxes[best_prev->box_id];
                            size_t pfi = best_prev->frag_idx;
                            if (pfi == SIZE_MAX) {
                                pb.text_line_frags.clear();
                                pb.text_line_frags.push_back(BoxRecord::TextLineFragment{pb.content_box, pb.text});
                                pb.text_line_frags.push_back(BoxRecord::TextLineFragment{});
                                pfi = 0U;
                            }
                            if (pfi < pb.text_line_frags.size()) {
                                std::string& pstr = pb.text_line_frags[pfi].text;
                                GravityRect& prect = pb.text_line_frags[pfi].content_box;
                                const GravityComputedStyleExt* pb_ex = box_ext(tree, best_prev->box_id);
                                const GravityCssWhiteSpaceCollapse pb_wsc =
                                    (pb_ex != nullptr) ? pb_ex->white_space_collapse
                                                       : GRAVITY_WS_COLLAPSE_INHERIT_SHORTHAND;
                                const bool pb_pres = ws_preserves_spaces_flow(pb.style.white_space, pb_wsc);
                                const bool pb_brk_sp = (pb_wsc == GRAVITY_WS_COLLAPSE_BREAK_SPACES);
                                while (!pstr.empty() && !pb_brk_sp) {
                                    size_t tp = pstr.size() - 1U;
                                    while (tp > 0U && is_flow_utf8_cont(pstr[tp])) --tp;
                                    uint32_t tcp = 0U;
                                    (void)utf8_decode_one(pstr, tp, tcp);
                                    if (!((!pb_pres && (tcp == ' ' || tcp == '\t')) ||
                                          is_other_space_separator_cp(tcp))) {
                                        break;
                                    }
                                    pstr.resize(tp);
                                }
                                const float pw_trim = measure_box_text_fragment(tree, best_prev->box_id, opts, pstr);
                                if (is_vert_lc) {
                                    prect.height = pw_trim;
                                    displaced_prev_end = prect.y + pw_trim;
                                } else {
                                    prect.width = pw_trim;
                                    displaced_prev_end = prect.x + pw_trim;
                                }
                                if (pb.text_line_frags.size() == kSentinelFragCount &&
                                    pb.text_line_frags[1].text.empty()) {
                                    pb.content_box = prect;
                                    update_border_box_from_content(pb);
                                }
                            }
                        }
                    }
                    /* CSS Overflow 4 §5.2: trim trailing collapsible spaces & Zs separators (phase II)
                     * before inserting the block ellipsis (unless break-spaces). */
                    const GravityComputedStyleExt* tb_ex = box_ext(tree, ell_target_box);
                    const GravityCssWhiteSpaceCollapse tb_wsc =
                        (tb_ex != nullptr) ? tb_ex->white_space_collapse : GRAVITY_WS_COLLAPSE_INHERIT_SHORTHAND;
                    const bool tb_preserves_sp = ws_preserves_spaces_flow(tb.style.white_space, tb_wsc);
                    const bool tb_break_sp = (tb_wsc == GRAVITY_WS_COLLAPSE_BREAK_SPACES);
                    while (!tstr.empty() && !tb_break_sp) {
                        size_t tp = tstr.size() - 1U;
                        while (tp > 0U && is_flow_utf8_cont(tstr[tp])) --tp;
                        uint32_t tcp = 0U;
                        (void)utf8_decode_one(tstr, tp, tcp);
                        const bool is_trim_ascii = (!tb_preserves_sp && (tcp == ' ' || tcp == '\t'));
                        const bool is_trim_zs = is_other_space_separator_cp(tcp);
                        if (!is_trim_ascii && !is_trim_zs) break;
                        tstr.resize(tp);
                    }
                    const float trimmed_w = measure_box_text_fragment(tree, ell_target_box, opts, tstr);
                    if (is_vert_lc) trect.height = trimmed_w;
                    else trect.width = trimmed_w;
                    if (tb.text_line_frags.size() == 2U && tb.text_line_frags[1].text.empty()) {
                        tb.content_box = trect;
                        update_border_box_from_content(tb);
                    }
                    const GravityRect trect_copy = trect;
                    const bool same_metrics =
                        (std::fabs(tb.style.font_size_px - lcb_st_copy.font_size_px) <= kFlowEps &&
                         std::fabs(tb.style.line_height_px - lcb_st_copy.line_height_px) <= kFlowEps);
                    std::string final_ell_str = block_ell;
                    float final_ell_w = ell_w;
                    /* CSS Overflow 4 §5.2: if the block ellipsis itself overflows a container with
                     * text-overflow: ellipsis and non-visible overflow, truncate it with inline ellipsis. */
                    const bool to_ell_on_be =
                        !is_vert_lc &&
                        ((lcb_ex_copy->text_overflow == GRAVITY_TEXT_OVERFLOW_ELLIPSIS &&
                          (lcb_ex_copy->overflow_x != GRAVITY_OVERFLOW_VISIBLE ||
                           lcb_st_copy.overflow_x != GRAVITY_OVERFLOW_VISIBLE)) ||
                         (ex->text_overflow == GRAVITY_TEXT_OVERFLOW_ELLIPSIS &&
                          (ex->overflow_x != GRAVITY_OVERFLOW_VISIBLE ||
                           tree->boxes[box].style.overflow_x != GRAVITY_OVERFLOW_VISIBLE)));
                    const float be_x_raw =
                        std::isfinite(displaced_prev_end)
                            ? displaced_prev_end
                            : (trect_copy.x + trimmed_w + trailing_inline_chrome);
                    if (to_ell_on_be && be_x_raw + final_ell_w > line_limit_end + kFlowEps) {
                        std::string inline_ell;
                        append_utf8_cp(inline_ell, static_cast<uint32_t>(GRAVITY_LAYOUT_ELLIPSIS_CODEPOINT));
                        const float iell_w =
                            measure_text(opts, inline_ell, lcb_st_copy.font_size_px, lcb_st_copy.font_weight,
                                         lcb_ex_copy->letter_spacing_px, lcb_ex_copy->word_spacing_px,
                                         lcb_non_ahem, lcb_ex_copy->loaded_font_ch_ratio, lcb_ex_copy.get())
                                .width_px;
                        const float rem_be_budget = std::max(0.0F, line_limit_end - be_x_raw - iell_w);
                        size_t best_b = 0U;
                        size_t p_b = 0U;
                        while (p_b < final_ell_str.size()) {
                            const size_t next_b = next_grapheme_cluster_end(final_ell_str, p_b);
                            const float pw =
                                measure_text(opts, std::string_view(final_ell_str.data(), next_b),
                                             lcb_st_copy.font_size_px, lcb_st_copy.font_weight,
                                             lcb_ex_copy->letter_spacing_px, lcb_ex_copy->word_spacing_px,
                                             lcb_non_ahem, lcb_ex_copy->loaded_font_ch_ratio, lcb_ex_copy.get())
                                    .width_px;
                            if (pw > rem_be_budget + kFlowEps && best_b > 0U) break;
                            p_b = next_b;
                            best_b = p_b;
                            if (pw > rem_be_budget + kFlowEps) break;
                        }
                        final_ell_str.resize(best_b);
                        final_ell_str.append(inline_ell);
                        final_ell_w =
                            measure_text(opts, final_ell_str, lcb_st_copy.font_size_px, lcb_st_copy.font_weight,
                                         lcb_ex_copy->letter_spacing_px, lcb_ex_copy->word_spacing_px,
                                         lcb_non_ahem, lcb_ex_copy->loaded_font_ch_ratio, lcb_ex_copy.get())
                                .width_px;
                    }
                    /* Strip non-inherited box decorations from synthetic block-ellipsis text box. */
                    GravityComputedStyle be_text_st = lcb_st_copy;
                    be_text_st.background_color = GravityCssColor{0U, 0U, 0U, 0U};
                    be_text_st.border_width = GravityCssEdges{};
                    be_text_st.box_shadow = GravityCssBoxShadow{};
                    be_text_st.padding = GravityCssEdges{};
                    be_text_st.margin = GravityCssEdges{};
                    be_text_st.overflow_x = GRAVITY_OVERFLOW_VISIBLE;
                    be_text_st.overflow_y = GRAVITY_OVERFLOW_VISIBLE;
                    lcb_ex_copy->overflow_x = GRAVITY_OVERFLOW_VISIBLE;
                    lcb_ex_copy->overflow_y = GRAVITY_OVERFLOW_VISIBLE;
                    lcb_ex_copy->extra_shadow_count = 0U;
                    const GravityBoxId be_box = create_synthetic_box(tree, GRAVITY_BOX_TEXT, be_text_st);
                    tree->boxes[be_box].pseudo_kind = kSyntheticBlockEllipsisPseudoKind;
                    tree->boxes[be_box].text = std::move(final_ell_str);
                    tree->synthetic_exts[be_box] = *lcb_ex_copy;
                    insert_box_before(tree, ell_root_block, GRAVITY_BOX_INVALID, be_box);
                    if (is_vert_lc) {
                        const float be_y =
                            std::isfinite(displaced_prev_end)
                                ? displaced_prev_end
                                : (trect_copy.y + trimmed_w + trailing_inline_chrome);
                        const float be_x = merged[last_idx].start;
                        tree->boxes[be_box].content_box =
                            GravityRect{be_x, be_y, lcb_st_copy.line_height_px, final_ell_w};
                    } else {
                        const float be_x = be_x_raw;
                        const float be_asc = text_piece_ascent(tree->boxes[be_box], lcb_st_copy.line_height_px);
                        const float be_y = same_metrics ? trect_copy.y : (merged[last_idx].baseline - be_asc);
                        tree->boxes[be_box].content_box =
                            GravityRect{be_x, be_y, final_ell_w, lcb_st_copy.line_height_px};
                    }
                    update_border_box_from_content(tree->boxes[be_box]);
                }
                BoxRecord& lcb_fin = tree->boxes[box];
                const bool lc_auto_w =
                    (lcb_fin.style.width.unit == GRAVITY_LEN_AUTO || lcb_fin.style.width.unit == GRAVITY_LEN_NONE);
                const bool lc_auto_h =
                    (lcb_fin.style.height.unit == GRAVITY_LEN_AUTO || lcb_fin.style.height.unit == GRAVITY_LEN_NONE);
                if (is_vert_lc) {
                    if (lc_auto_w) {
                        if (is_vert_rl_lc) {
                            const float old_right = lcb_fin.content_box.x + lcb_fin.content_box.width;
                            const float keep_w =
                                (n_clamp == 0U) ? 0.0F : std::max(0.0F, old_right - merged[last_idx].start);
                            shift_x = (n_clamp == 0U) ? 0.0F : (lcb_fin.content_box.x - merged[last_idx].start);
                            if (std::fabs(shift_x) > kFlowEps) {
                                for (GravityBoxId ch = lcb_fin.first_child; ch != GRAVITY_BOX_INVALID;
                                     ch = tree->boxes[ch].next_sibling) {
                                    shift_box_subtree(tree, ch, shift_x, 0.0F);
                                }
                            }
                            lcb_fin.content_box.width = keep_w;
                        } else {
                            lcb_fin.content_box.width =
                                (n_clamp == 0U) ? 0.0F : std::max(0.0F, merged[last_idx].end - lcb_fin.content_box.x);
                        }
                    }
                } else if (lc_auto_h) {
                    const float raw_lc_h =
                        (n_clamp == 0U && !auto_clamped_after_ifc)
                            ? 0.0F
                            : std::max(0.0F, max_clamped_end_y - lcb_fin.content_box.y);
                    lcb_fin.content_box.height = clamp_dimension_box(
                        tree, box, false, raw_lc_h, lcb_fin.style.min_height, lcb_fin.style.max_height,
                        container_content_height);
                }
            }
            BoxRecord& lcb_end = tree->boxes[box];
            lcb_end.border_box = GravityRect{
                lcb_end.content_box.x - lcb_end.padding.left - lcb_end.border.left,
                lcb_end.content_box.y - lcb_end.padding.top - lcb_end.border.top,
                lcb_end.content_box.width + lcb_end.padding.left + lcb_end.padding.right +
                    lcb_end.border.left + lcb_end.border.right,
                lcb_end.content_box.height + lcb_end.padding.top + lcb_end.padding.bottom +
                    lcb_end.border.top + lcb_end.border.bottom};
            if (n_clamp > 0U) {
                lcb_end.line_clamp_has_baseline = true;
                if (is_vert_lc) {
                    lcb_end.line_clamp_first_bl_offset =
                        (merged[0].baseline + shift_x) - lcb_end.border_box.x;
                    lcb_end.line_clamp_last_bl_offset =
                        (merged[last_idx].baseline + shift_x) - lcb_end.border_box.x;
                } else {
                    lcb_end.line_clamp_first_bl_offset = merged[0].baseline - lcb_end.border_box.y;
                    lcb_end.line_clamp_last_bl_offset = merged[last_idx].baseline - lcb_end.border_box.y;
                }
            }
        }
    }

    /* Apply position: relative visual offset after sizing children */
    BoxRecord& finalized = tree->boxes[box];
    if (finalized.style.position == GRAVITY_POSITION_RELATIVE) {
        float dx = 0.0F;
        float dy = 0.0F;
        const bool rtl = (finalized.style.direction == GRAVITY_DIRECTION_RTL);
        compute_relative_inset_offset(tree, box, container_content_width, container_content_height,
                                      rtl, dx, dy);
        shift_box_subtree(tree, box, dx, dy);
    }

    update_border_box_from_content(tree->boxes[box]);
    if (out_outcome != nullptr && tree->boxes[box].content_box.height > kFlowEps) {
        out_outcome->is_self_collapsing = false;
    }
    if (styles != nullptr && tree->boxes[box].dom_node != GRAVITY_NODE_INVALID) {
        (void)gravity_css_resolve_border_radius_px(styles, tree->boxes[box].dom_node,
                                                   tree->boxes[box].border_box.width,
                                                   &tree->boxes[box].style.border_radius);
    }
}

bool is_fieldset_element(const GravityLayoutTree* tree, GravityBoxId box) noexcept {
    if (tree == nullptr || tree->document == nullptr || box == GRAVITY_BOX_INVALID ||
        box >= tree->boxes.size()) {
        return false;
    }
    const GravityNodeId dn = tree->boxes[box].dom_node;
    if (dn == GRAVITY_NODE_INVALID) return false;
    static constexpr std::string_view kTagFieldset = "fieldset";
    const GravityAtomTable* doc_atoms = gravity_document_atoms_const(tree->document);
    if (doc_atoms == nullptr) return false;
    const GravityAtom fa = gravity_atom_lookup(doc_atoms, kTagFieldset.data(), kTagFieldset.size());
    return fa != GRAVITY_ATOM_INVALID && gravity_dom_node_local_name(tree->document, dn) == fa;
}

GravityBoxId find_fieldset_rendered_legend(const GravityLayoutTree* tree,
                                           GravityBoxId fieldset_box) noexcept {
    if (!is_fieldset_element(tree, fieldset_box)) return GRAVITY_BOX_INVALID;
    static constexpr std::string_view kTagLegend = "legend";
    const GravityAtomTable* doc_atoms = gravity_document_atoms_const(tree->document);
    if (doc_atoms == nullptr) return GRAVITY_BOX_INVALID;
    const GravityAtom la = gravity_atom_lookup(doc_atoms, kTagLegend.data(), kTagLegend.size());
    if (la == GRAVITY_ATOM_INVALID) return GRAVITY_BOX_INVALID;
    for (GravityBoxId ch = tree->boxes[fieldset_box].first_child;
         ch != GRAVITY_BOX_INVALID;
         ch = tree->boxes[ch].next_sibling) {
        const BoxRecord& cb = tree->boxes[ch];
        if (cb.dom_node != GRAVITY_NODE_INVALID &&
            gravity_dom_node_local_name(tree->document, cb.dom_node) == la &&
            !is_out_of_flow(cb) && cb.style.float_mode == GRAVITY_FLOAT_NONE) {
            return ch;
        }
    }
    return GRAVITY_BOX_INVALID;
}

bool resolve_multicol_baseline_offset(const GravityLayoutTree* tree,
                                      GravityBoxId mc_box,
                                      bool use_last,
                                      bool is_vert,
                                      bool /*from_right*/,
                                      bool mixed_uses_central,
                                      float& out_abs_pos) noexcept {
    if (tree == nullptr || mc_box == GRAVITY_BOX_INVALID || mc_box >= tree->boxes.size()) {
        return false;
    }
    auto mit = tree->multicol_projections.find(mc_box);
    if (mit == tree->multicol_projections.end() || !mit->second.active) {
        return false;
    }
    const MulticolProjection& mp = mit->second;
    if (mp.is_vert != is_vert) return false;

    auto is_spanner_id = [&](GravityBoxId id) noexcept -> bool {
        for (const GravityBoxId sp : mp.leading_spanners) {
            if (sp == id) return true;
        }
        for (const GravityBoxId sp : mp.trailing_spanners) {
            if (sp == id) return true;
        }
        return false;
    };

    auto eval_subtree_base = [&](GravityBoxId sub_id, bool want_last, bool project_cols,
                                 bool& out_ok, float& out_coord) {
        out_ok = false;
        out_coord = 0.0F;
        auto project_coord = [&](float raw_c) noexcept -> float {
            if (!project_cols) return raw_c;
            const float strip_pos = mp.is_vert
                                        ? (mp.vert_rl ? (mp.strip_origin_b - raw_c)
                                                      : (raw_c - mp.strip_origin_b))
                                        : (raw_c - mp.strip_origin_b);
            size_t page_idx = 0U;
            if (!mp.page_starts.empty()) {
                for (size_t pi = mp.page_starts.size(); pi > 0U; --pi) {
                    if (strip_pos > mp.page_starts[pi - 1U] + kFlowEps) {
                        page_idx = pi - 1U;
                        break;
                    }
                }
                const float local_b = std::max(0.0F, strip_pos - mp.page_starts[page_idx]);
                return mp.is_vert ? (mp.vert_rl ? (mp.col_start_b - local_b) : (mp.col_start_b + local_b))
                                  : (mp.col_start_b + local_b);
            }
            const float pbs = std::max(1.0F, mp.page_block_size);
            if (strip_pos > 0.0F) {
                page_idx = static_cast<size_t>(std::floor((strip_pos + kFlowEps) / pbs));
            }
            const float local_b = std::max(0.0F, strip_pos - static_cast<float>(page_idx) * pbs);
            return mp.is_vert ? (mp.vert_rl ? (mp.col_start_b - local_b) : (mp.col_start_b + local_b))
                              : (mp.col_start_b + local_b);
        };
        auto is_better = [&](float cand) noexcept -> bool {
            if (!out_ok) return true;
            return (mp.is_vert && mp.vert_rl) ? (cand < out_coord) : (cand > out_coord);
        };
        struct MCFrame {
            GravityBoxId id = GRAVITY_BOX_INVALID;
            bool ib_fb = false;
        };
        std::vector<MCFrame> stk{MCFrame{sub_id, false}};
        const size_t max_v = tree->boxes.size() * 2U;
        size_t visits = 0U;
        while (!stk.empty() && visits < max_v) {
            const MCFrame cf = stk.back();
            stk.pop_back();
            ++visits;
            const BoxRecord& cb = tree->boxes[cf.id];
            if (cf.ib_fb) {
                float raw_c = 0.0F;
                if (!mp.is_vert) {
                    raw_c = cb.border_box.y + cb.border_box.height + cb.margin.bottom;
                } else {
                    const GravityComputedStyleExt* ibx = box_ext(tree, cf.id);
                    const bool ib_cen =
                        (ibx == nullptr) ||
                        (ibx->text_orientation != GRAVITY_TEXT_ORIENT_SIDEWAYS &&
                         ibx->writing_mode != GRAVITY_WM_SIDEWAYS_LR &&
                         ibx->writing_mode != GRAVITY_WM_SIDEWAYS_RL);
                    raw_c = ib_cen ? (cb.border_box.x + cb.border_box.width * kHalf)
                                   : ((ibx->writing_mode == GRAVITY_WM_SIDEWAYS_LR)
                                          ? (cb.border_box.x + cb.border_box.width)
                                          : cb.border_box.x);
                }
                const float proj_c = project_coord(raw_c);
                if (!want_last) {
                    out_ok = true;
                    out_coord = proj_c;
                    return;
                }
                if (is_better(proj_c)) {
                    out_ok = true;
                    out_coord = proj_c;
                }
                continue;
            }
            if (cb.kind == GRAVITY_BOX_TEXT && !cb.text.empty()) {
                if (!mp.is_vert && cb.border_box.height > 0.0F) {
                    float line_h = std::min(cb.border_box.height,
                                            std::max(cb.style.font_size_px, cb.style.line_height_px));
                    float line_y = want_last ? (cb.border_box.y + cb.border_box.height - line_h)
                                             : cb.border_box.y;
                    if (cb.text_line_frags.size() > 1U) {
                        /* Skip trailing empty sentinel fragments emitted for single-fragment boxes. */
                        const BoxRecord::TextLineFragment* chosen = nullptr;
                        if (want_last) {
                            for (size_t fi = cb.text_line_frags.size(); fi > 0U; --fi) {
                                const auto& tf = cb.text_line_frags[fi - 1U];
                                if (!tf.text.empty() && tf.content_box.height > 0.0F) {
                                    chosen = &tf;
                                    break;
                                }
                            }
                        } else {
                            for (const auto& tf : cb.text_line_frags) {
                                if (!tf.text.empty() && tf.content_box.height > 0.0F) {
                                    chosen = &tf;
                                    break;
                                }
                            }
                        }
                        if (chosen != nullptr) {
                            line_y = chosen->content_box.y;
                            line_h = chosen->content_box.height;
                        }
                    }
                    const float proj_c = project_coord(line_y + text_piece_ascent(cb, line_h));
                    if (!want_last) {
                        out_ok = true;
                        out_coord = proj_c;
                        return;
                    }
                    if (is_better(proj_c)) {
                        out_ok = true;
                        out_coord = proj_c;
                    }
                    continue;
                }
                if (mp.is_vert && cb.border_box.width > 0.0F) {
                    const GravityComputedStyleExt* bex = box_ext(tree, cf.id);
                    const float line_w = std::min(cb.border_box.width,
                                                  std::max(cb.style.font_size_px, cb.style.line_height_px));
                    const bool rl_blk = (bex != nullptr && is_vertical_rl_order(bex->writing_mode));
                    const bool pick_r = (rl_blk != want_last);
                    const float line_x = pick_r ? (cb.border_box.x + cb.border_box.width - line_w)
                                                : cb.border_box.x;
                    float base_x = line_x + line_w * kHalf;
                    if (bex != nullptr &&
                        (bex->text_orientation == GRAVITY_TEXT_ORIENT_SIDEWAYS ||
                         bex->writing_mode == GRAVITY_WM_SIDEWAYS_LR ||
                         bex->writing_mode == GRAVITY_WM_SIDEWAYS_RL ||
                         (!mixed_uses_central && bex->text_orientation != GRAVITY_TEXT_ORIENT_UPRIGHT))) {
                        const float half_lead = (line_w - cb.style.font_size_px) * kHalf;
                        const float raw_asc = cb.style.font_size_px *
                                              (static_cast<float>(GRAVITY_LAYOUT_ASCENT_NUM) /
                                               static_cast<float>(GRAVITY_LAYOUT_ASCENT_DEN));
                        const float asc = half_lead + std::round(raw_asc);
                        base_x = (bex->writing_mode == GRAVITY_WM_SIDEWAYS_LR) ? (line_x + asc)
                                                                               : (line_x + line_w - asc);
                    }
                    const float proj_c = project_coord(base_x);
                    if (!want_last) {
                        out_ok = true;
                        out_coord = proj_c;
                        return;
                    }
                    if (is_better(proj_c)) {
                        out_ok = true;
                        out_coord = proj_c;
                    }
                    continue;
                }
            }
            if (cb.kind == GRAVITY_BOX_INLINE_BLOCK && cf.id != sub_id) {
                const bool is_br_el = (cb.dom_node != GRAVITY_NODE_INVALID && tree->document != nullptr &&
                                       gravity_dom_node_local_name(tree->document, cb.dom_node) == GRAVITY_ATOM_BR);
                if (!is_br_el) {
                    const float proj_fb_c = [&]() noexcept -> float {
                        if (!mp.is_vert) {
                            return project_coord(cb.border_box.y + cb.border_box.height + cb.margin.bottom);
                        }
                        return project_coord(cb.border_box.x + cb.border_box.width * kHalf);
                    }();
                    if (cb.first_child == GRAVITY_BOX_INVALID) {
                        if (!want_last) {
                            out_ok = true;
                            out_coord = proj_fb_c;
                            return;
                        }
                        if (is_better(proj_fb_c)) {
                            out_ok = true;
                            out_coord = proj_fb_c;
                        }
                        continue;
                    }
                    stk.push_back(MCFrame{cf.id, true});
                }
            }
            std::vector<GravityBoxId> chs;
            for (GravityBoxId ch = cb.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
                const BoxRecord& cch = tree->boxes[ch];
                if (is_out_of_flow(cch) || cch.style.float_mode != GRAVITY_FLOAT_NONE) continue;
                if (cf.id == mc_box && is_spanner_id(ch)) continue;
                chs.push_back(ch);
            }
            for (size_t i = chs.size(); i > 0U; --i) {
                stk.push_back(MCFrame{chs[i - 1U], false});
            }
        }
    };

    if (!use_last) {
        for (const GravityBoxId sp : mp.leading_spanners) {
            bool ok = false;
            float c = 0.0F;
            eval_subtree_base(sp, false, false, ok, c);
            if (ok) {
                out_abs_pos = c;
                return true;
            }
        }
        bool cok = false;
        float cc = 0.0F;
        eval_subtree_base(mc_box, false, true, cok, cc);
        if (cok) {
            out_abs_pos = cc;
            return true;
        }
        for (const GravityBoxId sp : mp.trailing_spanners) {
            bool ok = false;
            float c = 0.0F;
            eval_subtree_base(sp, false, false, ok, c);
            if (ok) {
                out_abs_pos = c;
                return true;
            }
        }
    } else {
        for (size_t i = mp.trailing_spanners.size(); i > 0U; --i) {
            bool ok = false;
            float c = 0.0F;
            eval_subtree_base(mp.trailing_spanners[i - 1U], true, false, ok, c);
            if (ok) {
                out_abs_pos = c;
                return true;
            }
        }
        bool cok = false;
        float cc = 0.0F;
        eval_subtree_base(mc_box, true, true, cok, cc);
        if (cok) {
            out_abs_pos = cc;
            return true;
        }
        for (size_t i = mp.leading_spanners.size(); i > 0U; --i) {
            bool ok = false;
            float c = 0.0F;
            eval_subtree_base(mp.leading_spanners[i - 1U], true, false, ok, c);
            if (ok) {
                out_abs_pos = c;
                return true;
            }
        }
    }
    return false;
}

void select_container_baseline_children(const GravityLayoutTree* tree,
                                        const BoxRecord& b,
                                        bool vertical_cross_axis,
                                        bool want_last,
                                        std::vector<GravityBoxId>& out_children,
                                        bool& out_child_last) noexcept {
    out_children.clear();
    out_child_last = want_last;
    static constexpr std::string_view kTagFieldset = "fieldset";
    static constexpr std::string_view kTagLegend = "legend";
    const GravityAtomTable* doc_atoms =
        (tree->document != nullptr) ? gravity_document_atoms_const(tree->document) : nullptr;
    const GravityAtom fieldset_atom =
        (doc_atoms != nullptr) ? gravity_atom_lookup(doc_atoms, kTagFieldset.data(), kTagFieldset.size())
                               : GRAVITY_ATOM_INVALID;
    const GravityAtom legend_atom =
        (doc_atoms != nullptr) ? gravity_atom_lookup(doc_atoms, kTagLegend.data(), kTagLegend.size())
                               : GRAVITY_ATOM_INVALID;
    const bool is_table_box = (b.kind == GRAVITY_BOX_TABLE);
    const bool is_fieldset_el =
        (b.dom_node != GRAVITY_NODE_INVALID && fieldset_atom != GRAVITY_ATOM_INVALID &&
         gravity_dom_node_local_name(tree->document, b.dom_node) == fieldset_atom);
    for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
        const BoxRecord& cb = tree->boxes[ch];
        if (is_out_of_flow(cb) || cb.style.float_mode != GRAVITY_FLOAT_NONE ||
            cb.pseudo_kind == kSyntheticOutsideMarkerPseudoKind) {
            continue;
        }
        if (is_table_box && cb.style.display == GRAVITY_DISPLAY_TABLE_CAPTION) continue;
        if (is_fieldset_el && cb.dom_node != GRAVITY_NODE_INVALID && legend_atom != GRAVITY_ATOM_INVALID &&
            gravity_dom_node_local_name(tree->document, cb.dom_node) == legend_atom) {
            continue;
        }
        /* CSS Containment 2 §3.2: layout-contained descendants are treated as having no baseline. */
        const GravityComputedStyleExt* cb_bl_ex = box_ext(tree, ch);
        if (cb_bl_ex != nullptr && (cb_bl_ex->contain_flags & GRAVITY_CONTAIN_LAYOUT) != 0U) {
            continue;
        }
        out_children.push_back(ch);
    }
    if (out_children.empty()) return;

    auto prioritize_baseline = [&](bool want_end_pop) {
        const GravityBoxId b_id = static_cast<GravityBoxId>(&b - tree->boxes.data());
        const GravityComputedStyleExt* bex = box_ext(tree, b_id);
        std::vector<GravityBoxId> baseline_ch;
        std::vector<GravityBoxId> other_ch;
        for (const GravityBoxId ch : out_children) {
            const BoxRecord& cb = tree->boxes[ch];
            const GravityComputedStyleExt* cex = box_ext(tree, ch);
            const GravityCssAlign ca = cb.style.has_align_self ? cb.style.align_self : b.style.align_items;
            const uint8_t cfl = cb.style.has_align_self
                                    ? (cex != nullptr ? cex->align_self_flags : 0U)
                                    : (bex != nullptr ? bex->align_items_flags : 0U);
            const bool item_is_last = ((cfl & GRAVITY_ALIGN_FLAG_LAST_BASELINE) != 0U);
            /* CSS Grid L1 §10.6 / Flexbox L1 §9.2: flex containers prioritize all baseline-aligned
             * items; in grid containers, first-baseline search skips items that explicitly override
             * `align-self: last baseline` while spanning past the first row (they belong to their
             * ending row's baseline). Single-row items and container-level `align-items` stay eligible. */
            const bool grid_mismatch =
                (b.kind == GRAVITY_BOX_GRID) && !want_end_pop && item_is_last &&
                cb.style.has_align_self && cb.is_visual_last_flex_line;
            if (ca == GRAVITY_ALIGN_BASELINE && !grid_mismatch) {
                baseline_ch.push_back(ch);
            } else {
                other_ch.push_back(ch);
            }
        }
        if (baseline_ch.empty()) return;
        out_children.clear();
        if (want_end_pop) {
            out_children.insert(out_children.end(), other_ch.begin(), other_ch.end());
            out_children.insert(out_children.end(), baseline_ch.begin(), baseline_ch.end());
        } else {
            out_children.insert(out_children.end(), baseline_ch.begin(), baseline_ch.end());
            out_children.insert(out_children.end(), other_ch.begin(), other_ch.end());
        }
    };

    if (b.kind == GRAVITY_BOX_GRID) {
        std::vector<GravityBoxId> row_children;
        for (const GravityBoxId ch : out_children) {
            const BoxRecord& cb = tree->boxes[ch];
            if (want_last ? cb.is_visual_last_flex_line : cb.is_visual_first_flex_line) {
                row_children.push_back(ch);
            }
        }
        if (!row_children.empty()) out_children.swap(row_children);
        std::stable_sort(out_children.begin(), out_children.end(), [&](GravityBoxId ca, GravityBoxId cb) {
            const BoxRecord& ba = tree->boxes[ca];
            const BoxRecord& bb = tree->boxes[cb];
            return vertical_cross_axis ? (ba.border_box.y < bb.border_box.y)
                                       : (ba.border_box.x < bb.border_box.x);
        });
        prioritize_baseline(out_child_last);
        return;
    }

    if (b.kind == GRAVITY_BOX_FLEX) {
        const GravityBoxId b_id = static_cast<GravityBoxId>(&b - tree->boxes.data());
        const GravityComputedStyleExt* bex = box_ext(tree, b_id);
        const bool b_vert = (bex != nullptr && is_vertical_writing_mode(bex->writing_mode));
        const bool raw_row = (b.style.flex_direction == GRAVITY_FLEX_ROW ||
                              b.style.flex_direction == GRAVITY_FLEX_ROW_REVERSE);
        const bool items_inline_horiz = (raw_row != b_vert);
        std::vector<GravityBoxId> line_children;
        line_children.reserve(out_children.size());
        for (const GravityBoxId ch : out_children) {
            const BoxRecord& cb = tree->boxes[ch];
            if (want_last ? cb.is_visual_last_flex_line : cb.is_visual_first_flex_line) {
                line_children.push_back(ch);
            }
        }
        if (!line_children.empty()) out_children.swap(line_children);
        std::stable_sort(out_children.begin(), out_children.end(), [&](GravityBoxId ca, GravityBoxId cb) noexcept {
            return tree->boxes[ca].style.order < tree->boxes[cb].style.order;
        });
        if (b.style.flex_direction == GRAVITY_FLEX_COLUMN_REVERSE ||
            b.style.flex_direction == GRAVITY_FLEX_ROW_REVERSE) {
            std::reverse(out_children.begin(), out_children.end());
        }
        if (items_inline_horiz == !vertical_cross_axis) {
            prioritize_baseline(out_child_last);
        }
        return;
    }

    auto has_non_base_va = [&](GravityBoxId id) noexcept -> bool {
        const GravityComputedStyleExt* ex = box_ext(tree, id);
        return ex != nullptr && (ex->vertical_align == 1U || ex->vertical_align == 2U || ex->vertical_align == 3U);
    };
    if (is_table_box) {
        std::vector<GravityBoxId> thead_rows;
        std::vector<GravityBoxId> tbody_rows;
        std::vector<GravityBoxId> tfoot_rows;
        auto push_row_box = [&](GravityBoxId r_id, std::vector<GravityBoxId>& dst) {
            if (r_id != GRAVITY_BOX_INVALID && tree->boxes[r_id].style.visibility != GRAVITY_VISIBILITY_COLLAPSE) {
                dst.push_back(r_id);
            }
        };
        for (const GravityBoxId ch : out_children) {
            const BoxRecord& cb = tree->boxes[ch];
            if (cb.style.visibility == GRAVITY_VISIBILITY_COLLAPSE) continue;
            if (cb.style.display == GRAVITY_DISPLAY_TABLE_ROW) {
                push_row_box(ch, tbody_rows);
            } else if (cb.style.display == GRAVITY_DISPLAY_TABLE_HEADER_GROUP ||
                       cb.style.display == GRAVITY_DISPLAY_TABLE_ROW_GROUP ||
                       cb.style.display == GRAVITY_DISPLAY_TABLE_FOOTER_GROUP) {
                std::vector<GravityBoxId>& target_vec =
                    (cb.style.display == GRAVITY_DISPLAY_TABLE_HEADER_GROUP)
                        ? thead_rows
                        : ((cb.style.display == GRAVITY_DISPLAY_TABLE_FOOTER_GROUP) ? tfoot_rows : tbody_rows);
                for (GravityBoxId gc = cb.first_child; gc != GRAVITY_BOX_INVALID;
                     gc = tree->boxes[gc].next_sibling) {
                    const BoxRecord& gcb = tree->boxes[gc];
                    if (gcb.style.display == GRAVITY_DISPLAY_TABLE_ROW) {
                        push_row_box(gc, target_vec);
                    }
                }
            }
        }
        out_children.clear();
        out_child_last = false;
        if (want_last) {
            if (!tfoot_rows.empty()) out_children.push_back(tfoot_rows.back());
            else if (!tbody_rows.empty()) out_children.push_back(tbody_rows.back());
            else if (!thead_rows.empty()) out_children.push_back(thead_rows.back());
        } else {
            if (!thead_rows.empty()) out_children.push_back(thead_rows.front());
            else if (!tbody_rows.empty()) out_children.push_back(tbody_rows.front());
            else if (!tfoot_rows.empty()) out_children.push_back(tfoot_rows.front());
        }
        return;
    }
    if (b.kind == GRAVITY_BOX_TABLE_ROW) {
        std::vector<GravityBoxId> base_cells;
        for (const GravityBoxId ch : out_children) {
            if (!has_non_base_va(ch)) base_cells.push_back(ch);
        }
        out_children.swap(base_cells);
        return;
    }
    std::stable_sort(out_children.begin(), out_children.end(), [&](GravityBoxId ca, GravityBoxId cb) noexcept {
        const bool a_nb = has_non_base_va(ca);
        const bool b_nb = has_non_base_va(cb);
        if (a_nb == b_nb) return false;
        return out_child_last ? (a_nb && !b_nb) : (!a_nb && b_nb);
    });
}

float compute_box_baseline_offset(const GravityLayoutTree* tree,
                                  GravityBoxId box,
                                  bool use_last_line,
                                  bool* out_has_baseline,
                                  bool use_central_baseline,
                                  bool margin_bottom_fallback) noexcept {
    if (out_has_baseline != nullptr) *out_has_baseline = false;
    if (tree == nullptr || box == GRAVITY_BOX_INVALID || box >= tree->boxes.size()) return 0.0F;
    const BoxRecord& root = tree->boxes[box];
    const float root_y = root.border_box.y;
    const float border_bottom = root.border_box.height;
    /* HTML §15.5.4 / CSS Align 3: <button> and <select> synthesize inline fallback baseline
     * from their content-box block-end edge rather than margin-box bottom edge. */
    const bool is_widget_content_bl =
        (!use_central_baseline && margin_bottom_fallback && root.dom_node != GRAVITY_NODE_INVALID &&
         tree->document != nullptr &&
         (gravity_dom_node_local_name(tree->document, root.dom_node) == GRAVITY_ATOM_BUTTON ||
          gravity_dom_node_local_name(tree->document, root.dom_node) == GRAVITY_ATOM_SELECT));
    const float fallback_bottom =
        is_widget_content_bl ? ((root.content_box.y + root.content_box.height) - root_y)
                             : (margin_bottom_fallback ? (border_bottom + root.margin.bottom) : border_bottom);
    const float syn_fallback = use_central_baseline ? (border_bottom * 0.5F) : fallback_bottom;
    if (root.line_clamp_has_baseline && !use_central_baseline) {
        if (out_has_baseline != nullptr) *out_has_baseline = true;
        return use_last_line ? root.line_clamp_last_bl_offset : root.line_clamp_first_bl_offset;
    }
    const GravityComputedStyleExt* rex = box_ext(tree, box);
    /* CSS Containment 2 §3.1: layout containment roots are treated as having no baseline. */
    if (rex != nullptr && (rex->contain_flags & GRAVITY_CONTAIN_LAYOUT) != 0U) {
        return syn_fallback;
    }
    if (rex != nullptr && is_vertical_writing_mode(rex->writing_mode)) {
        const GravityComputedStyleExt* pex =
            (root.parent != GRAVITY_BOX_INVALID) ? box_ext(tree, root.parent) : nullptr;
        if (pex == nullptr || !is_vertical_writing_mode(pex->writing_mode) || use_central_baseline) {
            return syn_fallback;
        }
    }
    if (margin_bottom_fallback && root.kind == GRAVITY_BOX_INLINE_BLOCK &&
        (root.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE ||
         (rex != nullptr && rex->overflow_y != GRAVITY_OVERFLOW_VISIBLE))) {
        return fallback_bottom;
    }

    auto is_y_scroll_container = [&](const BoxRecord& bx, GravityBoxId id) noexcept -> bool {
        const GravityComputedStyleExt* ex = box_ext(tree, id);
        const GravityCssOverflow oy = (ex != nullptr && ex->overflow_y != GRAVITY_OVERFLOW_VISIBLE)
                                          ? ex->overflow_y
                                          : bx.style.overflow_y;
        return oy != GRAVITY_OVERFLOW_VISIBLE && oy != GRAVITY_OVERFLOW_CLIP;
    };

    static constexpr float kUnboundedBaselineLimit = 1e20F;
    struct Frame {
        GravityBoxId id = GRAVITY_BOX_INVALID;
        bool last_mode = false;
        bool is_ib_fallback = false;
        bool is_row_fallback = false;
        float clamp_min_abs = -kUnboundedBaselineLimit;
        float clamp_max_abs = kUnboundedBaselineLimit;
    };
    float init_min = -kUnboundedBaselineLimit;
    float init_max = kUnboundedBaselineLimit;
    if (is_y_scroll_container(root, box)) {
        init_min = root_y;
        init_max = root_y + border_bottom;
    }
    std::vector<Frame> stack;
    stack.push_back(Frame{box, use_last_line, false, false, init_min, init_max});
    const size_t max_visits = tree->boxes.size() * 2U;
    size_t visits = 0U;
    while (!stack.empty() && visits < max_visits) {
        const Frame cur = stack.back();
        stack.pop_back();
        ++visits;
        const BoxRecord& b = tree->boxes[cur.id];
        if (cur.is_row_fallback) {
            bool any_base_cell = false;
            bool any_cell_cb = false;
            float max_base_bot = b.border_box.y;
            float max_all_bot = b.border_box.y;
            for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
                const BoxRecord& cell = tree->boxes[ch];
                if (is_out_of_flow(cell)) continue;
                const float raw_c_bot = cell.content_box.y + cell.content_box.height;
                static constexpr float kRowSpanOverflowTol = 0.5F;
                const float row_bot_lim =
                    b.border_box.y + b.border_box.height - cell.border.bottom - cell.padding.bottom;
                const float c_bot =
                    (cell.border_box.y + cell.border_box.height >
                         b.border_box.y + b.border_box.height + kRowSpanOverflowTol &&
                     row_bot_lim >= cell.content_box.y)
                        ? std::min(raw_c_bot, row_bot_lim)
                        : raw_c_bot;
                any_cell_cb = true;
                max_all_bot = std::max(max_all_bot, c_bot);
                const GravityComputedStyleExt* cex = box_ext(tree, ch);
                if (cex != nullptr && (cex->vertical_align == 1U || cex->vertical_align == 2U || cex->vertical_align == 3U)) {
                    continue;
                }
                any_base_cell = true;
                max_base_bot = std::max(max_base_bot, c_bot);
            }
            if (any_base_cell || any_cell_cb) {
                if (out_has_baseline != nullptr) *out_has_baseline = true;
                return std::max(0.0F, (any_base_cell ? max_base_bot : max_all_bot) - root_y);
            }
            continue;
        }
        if (cur.id != box && b.kind == GRAVITY_BOX_TABLE) {
            if ((b.dom_node == GRAVITY_NODE_INVALID || b.style.display == GRAVITY_DISPLAY_TABLE) &&
                !(root.kind == GRAVITY_BOX_TABLE_CELL && root.dom_node == GRAVITY_NODE_INVALID &&
                  b.dom_node == GRAVITY_NODE_INVALID)) {
                continue;
            }
        }
        if (cur.id != box && b.kind == GRAVITY_BOX_TABLE_ROW) {
            bool has_any_cell = false;
            for (GravityBoxId ch = b.first_child; ch != GRAVITY_BOX_INVALID; ch = tree->boxes[ch].next_sibling) {
                if (!is_out_of_flow(tree->boxes[ch])) {
                    has_any_cell = true;
                    break;
                }
            }
            if (!has_any_cell) {
                if (out_has_baseline != nullptr) *out_has_baseline = true;
                return b.border_box.y - root_y;
            }
        }
        const float eff_min = is_y_scroll_container(b, cur.id)
                                  ? std::max(cur.clamp_min_abs, b.border_box.y)
                                  : cur.clamp_min_abs;
        const float eff_max_raw = is_y_scroll_container(b, cur.id)
                                      ? std::min(cur.clamp_max_abs, b.border_box.y + b.border_box.height)
                                      : cur.clamp_max_abs;
        const float eff_max = std::max(eff_min, eff_max_raw);
        if (cur.is_ib_fallback) {
            /* CSS 2.2 §10.8.1: inline-block with no in-flow line boxes uses bottom margin edge;
             * CSS Grid L1 §10.6 / Flexbox L1 §9.2 / CSS Align L3 §9.2: synthesized grid/flex-item
             * baseline uses border box. */
            const bool is_grid_or_flex_item =
                (b.parent != GRAVITY_BOX_INVALID && b.parent < tree->boxes.size() &&
                 (tree->boxes[b.parent].kind == GRAVITY_BOX_GRID ||
                  tree->boxes[b.parent].kind == GRAVITY_BOX_FLEX) &&
                 b.kind != GRAVITY_BOX_INLINE_BLOCK);
            const float mb = is_grid_or_flex_item ? 0.0F : b.margin.bottom;
            const float abs_y = std::clamp(b.border_box.y + b.border_box.height + mb,
                                           cur.clamp_min_abs,
                                           std::max(cur.clamp_min_abs, cur.clamp_max_abs));
            if (out_has_baseline != nullptr) *out_has_baseline = true;
            return abs_y - root_y;
        }
        {
            float mc_abs_y = 0.0F;
            if (resolve_multicol_baseline_offset(tree, cur.id, cur.last_mode, false, false, true,
                                                 mc_abs_y)) {
                if (out_has_baseline != nullptr) *out_has_baseline = true;
                return std::clamp(mc_abs_y, eff_min, eff_max) - root_y;
            }
        }
        if (b.kind == GRAVITY_BOX_TEXT) {
            if (b.border_box.height > 0.0F && !b.text.empty()) {
                float line_h = std::min(b.border_box.height,
                                        std::max(b.style.font_size_px, b.style.line_height_px));
                const GravityBoxId txt_par = b.parent;
                const GravityBoxId txt_gpar =
                    (txt_par != GRAVITY_BOX_INVALID && txt_par < tree->boxes.size() &&
                     tree->boxes[txt_par].kind == GRAVITY_BOX_ANONYMOUS_BLOCK)
                        ? tree->boxes[txt_par].parent
                        : txt_par;
                const bool is_direct_flex_grid_text =
                    (txt_gpar != GRAVITY_BOX_INVALID && txt_gpar < tree->boxes.size() &&
                     (tree->boxes[txt_gpar].kind == GRAVITY_BOX_FLEX ||
                      tree->boxes[txt_gpar].kind == GRAVITY_BOX_GRID));
                float line_y = (cur.last_mode && !is_direct_flex_grid_text)
                                   ? (b.border_box.y + b.border_box.height - line_h)
                                   : b.border_box.y;
                if (b.text_line_frags.size() > 1U) {
                    const BoxRecord::TextLineFragment* chosen = nullptr;
                    if (cur.last_mode) {
                        for (size_t fi = b.text_line_frags.size(); fi > 0U; --fi) {
                            const auto& tf = b.text_line_frags[fi - 1U];
                            if (!tf.text.empty() && tf.content_box.height > 0.0F) {
                                chosen = &tf;
                                break;
                            }
                        }
                    } else {
                        for (const auto& tf : b.text_line_frags) {
                            if (!tf.text.empty() && tf.content_box.height > 0.0F) {
                                chosen = &tf;
                                break;
                            }
                        }
                    }
                    if (chosen != nullptr) {
                        line_y = chosen->content_box.y;
                        line_h = chosen->content_box.height;
                    }
                }
                const float abs_base = std::clamp(line_y + text_piece_ascent(b, line_h), eff_min, eff_max);
                if (out_has_baseline != nullptr) *out_has_baseline = true;
                return abs_base - root_y;
            }
            continue;
        }
        if (cur.id != box && b.dom_node != GRAVITY_NODE_INVALID && tree->document != nullptr &&
            gravity_dom_node_local_name(tree->document, b.dom_node) == GRAVITY_ATOM_BR) {
            /* CSS 2.2 §10.8.1 / CSS Inline L3: a leading <br> establishes an empty
             * first line box whose baseline contributes to first-baseline alignment. */
            if (!cur.last_mode && b.parent != GRAVITY_BOX_INVALID &&
                b.parent < tree->boxes.size() && tree->boxes[b.parent].first_child == cur.id) {
                const BoxRecord& pb = tree->boxes[b.parent];
                const float br_lh = std::max(b.style.font_size_px, b.style.line_height_px);
                const float line_y = (b.border_box.y > pb.content_box.y) ? b.border_box.y : pb.content_box.y;
                const float abs_y = std::clamp(line_y + text_piece_ascent(b, br_lh), eff_min, eff_max);
                if (out_has_baseline != nullptr) *out_has_baseline = true;
                return abs_y - root_y;
            }
            continue;
        }
        if (margin_bottom_fallback &&
            cur.id != box && b.kind == GRAVITY_BOX_BLOCK && is_y_scroll_container(b, cur.id)) {
            /* CSS Box Alignment 3 §9.2: scroll-container block boxes synthesize their baseline
               from their margin-box bottom edge rather than exporting descendant baselines
               (unlike flex/grid scroll containers, which export clamped child baselines). */
            const float abs_y =
                std::clamp(b.border_box.y + b.border_box.height + b.margin.bottom, eff_min, eff_max);
            if (out_has_baseline != nullptr) *out_has_baseline = true;
            return abs_y - root_y;
        }
        if (b.kind == GRAVITY_BOX_INLINE_BLOCK && cur.id != box) {
            const bool is_br_el = (b.dom_node != GRAVITY_NODE_INVALID && tree->document != nullptr &&
                                   gravity_dom_node_local_name(tree->document, b.dom_node) == GRAVITY_ATOM_BR);
            if (!is_br_el) {
                const GravityComputedStyleExt* ex = box_ext(tree, cur.id);
                const uint8_t valign = (ex != nullptr) ? ex->vertical_align : 0U;
                const BoxRecord* par_b =
                    (b.parent != GRAVITY_BOX_INVALID && b.parent < tree->boxes.size())
                        ? &tree->boxes[b.parent]
                        : nullptr;
                if ((valign == 1U || valign == 4U) && par_b != nullptr &&
                    par_b->style.font_size_px <= kFlowEps &&
                    b.first_child == GRAVITY_BOX_INVALID) {
                    const float abs_y = std::clamp(b.border_box.y - b.margin.top, eff_min, eff_max);
                    if (out_has_baseline != nullptr) *out_has_baseline = true;
                    return abs_y - root_y;
                }
                if (b.style.overflow_y != GRAVITY_OVERFLOW_VISIBLE ||
                    (ex != nullptr && ex->overflow_y != GRAVITY_OVERFLOW_VISIBLE)) {
                    const float abs_y =
                        std::clamp(b.border_box.y + b.border_box.height + b.margin.bottom, eff_min, eff_max);
                    if (out_has_baseline != nullptr) *out_has_baseline = true;
                    return abs_y - root_y;
                }
                stack.push_back(Frame{cur.id, true, true, false, eff_min, eff_max});
            }
        }
        std::vector<GravityBoxId> children;
        bool child_last = cur.last_mode;
        select_container_baseline_children(tree, b, false, cur.last_mode, children, child_last);
        if (cur.id != box && b.kind == GRAVITY_BOX_TABLE_ROW) {
            stack.push_back(Frame{cur.id, cur.last_mode, false, true, eff_min, eff_max});
        }
        if (children.empty()) continue;
        if (b.kind == GRAVITY_BOX_GRID || b.kind == GRAVITY_BOX_FLEX) {
            const GravityBoxId fb_item = child_last ? children.back() : children.front();
            stack.push_back(Frame{fb_item, child_last, true, false, eff_min, eff_max});
        }
        if (child_last) {
            for (const GravityBoxId ch : children) stack.push_back(Frame{ch, true, false, false, eff_min, eff_max});
        } else {
            for (size_t ci = children.size(); ci > 0U; --ci) {
                stack.push_back(Frame{children[ci - 1U], false, false, false, eff_min, eff_max});
            }
        }
    }
    if (is_y_scroll_container(root, box)) {
        return std::clamp(syn_fallback, 0.0F, border_bottom);
    }
    return syn_fallback;
}

void compute_relative_inset_offset(const GravityLayoutTree* tree,
                                   GravityBoxId box,
                                   float container_content_width,
                                   float container_content_height,
                                   bool container_is_rtl,
                                   float& out_dx,
                                   float& out_dy) noexcept {
    out_dx = 0.0F;
    out_dy = 0.0F;
    if (tree == nullptr || box == GRAVITY_BOX_INVALID) return;
    const BoxRecord& b = tree->boxes[box];
    if (b.style.position != GRAVITY_POSITION_RELATIVE) return;
    /* CSS Writing Modes 3 §7.1 / CSS Positioned Layout 3 §3.2: over-constrained inset axis
     * resolution follows the containing block's writing-mode and direction (start edge wins). */
    GravityCssWritingMode cb_wm = GRAVITY_WM_HORIZONTAL_TB;
    for (GravityBoxId anc = b.parent;
         anc != GRAVITY_BOX_INVALID && anc < tree->boxes.size();
         anc = tree->boxes[anc].parent) {
        if (tree->boxes[anc].kind == GRAVITY_BOX_ANONYMOUS_BLOCK ||
            tree->boxes[anc].kind == GRAVITY_BOX_INLINE) {
            continue;
        }
        if (const GravityComputedStyleExt* aex = box_ext(tree, anc); aex != nullptr) {
            cb_wm = aex->writing_mode;
        }
        break;
    }
    const bool cb_is_vert = is_vertical_writing_mode(cb_wm);
    const bool horiz_right_wins = cb_is_vert ? is_vertical_rl_order(cb_wm) : container_is_rtl;
    const bool vert_bottom_wins =
        cb_is_vert && ((cb_wm == GRAVITY_WM_SIDEWAYS_LR) ? !container_is_rtl : container_is_rtl);
    const bool has_left = (b.style.inset.left.unit != GRAVITY_LEN_AUTO);
    const bool has_right = (b.style.inset.right.unit != GRAVITY_LEN_AUTO);
    if (has_left && has_right) {
        if (horiz_right_wins) {
            out_dx = -resolve_box_prop_px(tree, box, "right", b.style.inset.right,
                                          container_content_width, 0.0F);
        } else {
            out_dx = resolve_box_prop_px(tree, box, "left", b.style.inset.left,
                                         container_content_width, 0.0F);
        }
    } else if (has_left) {
        out_dx = resolve_box_prop_px(tree, box, "left", b.style.inset.left,
                                     container_content_width, 0.0F);
    } else if (has_right) {
        out_dx = -resolve_box_prop_px(tree, box, "right", b.style.inset.right,
                                      container_content_width, 0.0F);
    }
    const bool definite_cb_h = relative_cb_has_definite_height(tree, box, container_content_height);
    auto inset_has_pct = [](GravityCssLength l) noexcept -> bool {
        return l.unit == GRAVITY_LEN_PERCENT || l.unit == GRAVITY_LEN_CALC;
    };
    const bool has_top = (b.style.inset.top.unit != GRAVITY_LEN_AUTO);
    const bool has_bottom = (b.style.inset.bottom.unit != GRAVITY_LEN_AUTO);
    if (has_top && has_bottom) {
        if (vert_bottom_wins) {
            out_dy = (!definite_cb_h && inset_has_pct(b.style.inset.bottom))
                         ? 0.0F
                         : -resolve_box_prop_px(tree, box, "bottom", b.style.inset.bottom,
                                                container_content_height, 0.0F);
        } else {
            out_dy = (!definite_cb_h && inset_has_pct(b.style.inset.top))
                         ? 0.0F
                         : resolve_box_prop_px(tree, box, "top", b.style.inset.top,
                                               container_content_height, 0.0F);
        }
    } else if (has_top) {
        out_dy = (!definite_cb_h && inset_has_pct(b.style.inset.top))
                     ? 0.0F
                     : resolve_box_prop_px(tree, box, "top", b.style.inset.top,
                                           container_content_height, 0.0F);
    } else if (has_bottom) {
        out_dy = (!definite_cb_h && inset_has_pct(b.style.inset.bottom))
                     ? 0.0F
                     : -resolve_box_prop_px(tree, box, "bottom", b.style.inset.bottom,
                                            container_content_height, 0.0F);
    }
}

} /* namespace gravity::layout_internal */
