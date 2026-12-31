#include "css_cascade_internal.hpp"
#include "css_color.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace gravity::css_internal {

namespace {

constexpr double kCssAlphaChannelMax = static_cast<double>(GRAVITY_CSS_CHANNEL_MAX);
constexpr double kCssAlphaRoundScale = 1000000.0;
constexpr double kCssAlphaIntEps = 1e-6;
constexpr size_t kCssAlphaBufCap = 32U;

/* CSS Color 4 §4.3 / CSS Color 5 §3: deferred currentColor propagation across inherit without
   polluting CSSOM extra_ser_props. Indexed per active GravityStyleTree & GravityNodeId. */
enum class DeferredColorSlot : size_t {
    BackgroundColor = 0U,
    BorderTopColor = 1U,
    BorderRightColor = 2U,
    BorderBottomColor = 3U,
    BorderLeftColor = 4U,
    OutlineColor = 5U,
    TextDecorationColor = 6U,
    AccentColor = 7U,
    BackgroundImage = 8U,
    BoxShadow = 9U,
    Count = 10U
};

struct DeferredNodeColorEntry {
    uint16_t implicit_cc_mask = 0U;
    uint32_t box_shadow_cc_mask = 0U;
    std::array<std::vector<Token>, static_cast<size_t>(DeferredColorSlot::Count)> expr_tokens{};
    std::array<std::vector<Token>, static_cast<size_t>(GRAVITY_CSS_MAX_SHADOWS) + 1U> box_shadow_color_tokens{};
};

struct DeferredCurrentColorCache {
    const GravityStyleTree* tree = nullptr;
    std::unordered_map<GravityNodeId, DeferredNodeColorEntry> nodes;

    void sync_tree(const GravityStyleTree* cur_tree, bool is_root) {
        if (cur_tree != tree || is_root) {
            tree = cur_tree;
            nodes.clear();
        }
    }
};

DeferredCurrentColorCache& deferred_currentcolor_cache() {
    thread_local DeferredCurrentColorCache s_cache;
    return s_cache;
}

bool tokens_contain_currentcolor(const std::vector<Token>& toks) noexcept {
    for (const Token& tk : toks) {
        if (tk.kind == TokenKind::Ident && ascii_lower(tk.text) == "currentcolor") {
            return true;
        }
    }
    return false;
}

/* CSS Cascade 4 §6.1 / CSS Custom Properties 1 §3: pick highest-priority valid declaration,
   skipping syntactically invalid non-var() declarations while treating invalid var() as unset. */
template <typename ValidatorFn>
const CandidateDecl* select_valid_candidate_or_unset(std::vector<CandidateDecl>& cands,
                                                     const std::string& prop,
                                                     bool inherited,
                                                     int& out_mode,
                                                     ValidatorFn&& validator) {
    while (!cands.empty()) {
        const CandidateDecl* w = select_winning_candidate(cands);
        const int mode = eval_keyword(prop, inherited, w);
        if (mode == 1 || mode == 2) {
            out_mode = mode;
            return w;
        }
        if (validator(*w)) {
            out_mode = 0;
            return w;
        }
        if (w->key.from_arbitrary_subst) {
            out_mode = inherited ? 1 : 2;
            return nullptr;
        }
        const size_t idx = static_cast<size_t>(w - cands.data());
        cands.erase(cands.begin() + static_cast<std::ptrdiff_t>(idx));
    }
    out_mode = inherited ? 1 : 2;
    return nullptr;
}


bool extract_any_url_token(const std::vector<Token>& toks, std::string& out_url) {
    for (size_t ti = 0U; ti < toks.size(); ++ti) {
        const Token& tk = toks[ti];
        if (tk.kind == TokenKind::Url) {
            if (tk.attr_tainted) return false;
            out_url = tk.text;
            return true;
        }
        if (tk.kind == TokenKind::Function && ascii_lower(tk.text) == "url") {
            if (tk.attr_tainted) return false;
            out_url.clear();
            for (size_t k = ti + 1U; k < toks.size(); ++k) {
                if (toks[k].attr_tainted) return false;
                if (toks[k].kind == TokenKind::String || toks[k].kind == TokenKind::Ident) {
                    out_url = toks[k].text;
                    return true;
                }
                if (toks[k].kind == TokenKind::RightParen) return true;
            }
            return true;
        }
    }
    return false;
}

bool tokens_look_like_bg_image(const std::vector<Token>& grp,
                                 std::string& out_url) {
    if (extract_any_url_token(grp, out_url)) return true;
    for (const Token& tk : grp) {
        if (tk.kind == TokenKind::Function) {
            const std::string fn = ascii_lower(tk.text);
            if (fn == "src" || fn == "image" || fn == "image-set" ||
                fn == "-webkit-image-set" || fn == "cross-fade" || fn == "light-dark" ||
                fn == "linear-gradient" || fn == "repeating-linear-gradient" ||
                fn == "radial-gradient" || fn == "repeating-radial-gradient" ||
                fn == "conic-gradient" || fn == "repeating-conic-gradient") {
                return true;
            }
        }
    }
    return false;
}

constexpr float kGradDefaultCenterPct = 50.0F;
constexpr float kGradFullPct = 100.0F;
constexpr float kGradDefaultLinearDeg = 180.0F;
constexpr float kGradRightDeg = 90.0F;
constexpr float kGradLeftDeg = 270.0F;
constexpr float kGradTopRightDeg = 45.0F;
constexpr float kGradBottomRightDeg = 135.0F;
constexpr float kGradBottomLeftDeg = 225.0F;
constexpr float kGradTopLeftDeg = 315.0F;
constexpr float kGradFullTurnDeg = 360.0F;
constexpr float kGradRadCircleBit = 4.0F;
constexpr float kGradRadExtentFarthestCorner = 0.0F;
constexpr float kGradRadExtentClosestSide = 1.0F;
constexpr float kGradRadExtentFarthestSide = 2.0F;
constexpr float kGradRadExtentClosestCorner = 3.0F;
constexpr float kGradInfStopClamp = 1.0e5F;
constexpr double kCssDpiPerDppx = static_cast<double>(GRAVITY_CSS_DPI_BASE);
constexpr double kCssCmPerInch =
    static_cast<double>(GRAVITY_CSS_CM_PER_INCH_NUM) /
    static_cast<double>(GRAVITY_CSS_CM_PER_INCH_DEN);
constexpr float kBgPosCenterPct = 50.0F;
constexpr float kBgPosEndPct = 100.0F;

bool is_supported_image_mime_type(std::string_view raw_mime) noexcept {
    std::string lw;
    lw.reserve(raw_mime.size());
    for (const char ch : raw_mime) {
        if (ch == ';') break;
        if (ch != ' ' && ch != '\t') {
            lw.push_back((ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : ch);
        }
    }
    static constexpr std::array<std::string_view, 10> kSupported = {{
        "image/png", "image/jpeg", "image/jpg", "image/gif", "image/webp",
        "image/svg+xml", "image/bmp", "image/x-icon", "image/vnd.microsoft.icon", "image/apng"
    }};
    for (const std::string_view m : kSupported) {
        if (lw == m) return true;
    }
    return false;
}

bool parse_color_interp_space_kw(std::string_view lw,
                                 GravityCssColorInterpolationSpace& out_sp,
                                 bool& out_is_polar) noexcept {
    out_is_polar = false;
    if (lw == "srgb") { out_sp = GRAVITY_COLOR_SPACE_SRGB; return true; }
    if (lw == "srgb-linear") { out_sp = GRAVITY_COLOR_SPACE_SRGB_LINEAR; return true; }
    if (lw == "oklab") { out_sp = GRAVITY_COLOR_SPACE_OKLAB; return true; }
    if (lw == "oklch") { out_sp = GRAVITY_COLOR_SPACE_OKLCH; out_is_polar = true; return true; }
    if (lw == "lab") { out_sp = GRAVITY_COLOR_SPACE_LAB; return true; }
    if (lw == "lch") { out_sp = GRAVITY_COLOR_SPACE_LCH; out_is_polar = true; return true; }
    if (lw == "hsl") { out_sp = GRAVITY_COLOR_SPACE_HSL; out_is_polar = true; return true; }
    if (lw == "hwb") { out_sp = GRAVITY_COLOR_SPACE_HWB; out_is_polar = true; return true; }
    if (lw == "display-p3") { out_sp = GRAVITY_COLOR_SPACE_DISPLAY_P3; return true; }
    if (lw == "a98-rgb") { out_sp = GRAVITY_COLOR_SPACE_A98_RGB; return true; }
    if (lw == "prophoto-rgb") { out_sp = GRAVITY_COLOR_SPACE_PROPHOTO_RGB; return true; }
    if (lw == "rec2020") { out_sp = GRAVITY_COLOR_SPACE_REC2020; return true; }
    if (lw == "xyz-d50") { out_sp = GRAVITY_COLOR_SPACE_XYZ_D50; return true; }
    if (lw == "xyz" || lw == "xyz-d65") { out_sp = GRAVITY_COLOR_SPACE_XYZ_D65; return true; }
    return false;
}

CssColorSpace to_internal_color_space(GravityCssColorInterpolationSpace sp) noexcept {
    switch (sp) {
        case GRAVITY_COLOR_SPACE_SRGB: return CssColorSpace::Srgb;
        case GRAVITY_COLOR_SPACE_SRGB_LINEAR: return CssColorSpace::SrgbLinear;
        case GRAVITY_COLOR_SPACE_OKLAB: return CssColorSpace::Oklab;
        case GRAVITY_COLOR_SPACE_OKLCH: return CssColorSpace::Oklch;
        case GRAVITY_COLOR_SPACE_LAB: return CssColorSpace::Lab;
        case GRAVITY_COLOR_SPACE_LCH: return CssColorSpace::Lch;
        case GRAVITY_COLOR_SPACE_HSL: return CssColorSpace::Hsl;
        case GRAVITY_COLOR_SPACE_HWB: return CssColorSpace::Hwb;
        case GRAVITY_COLOR_SPACE_DISPLAY_P3: return CssColorSpace::DisplayP3;
        case GRAVITY_COLOR_SPACE_A98_RGB: return CssColorSpace::A98Rgb;
        case GRAVITY_COLOR_SPACE_PROPHOTO_RGB: return CssColorSpace::ProphotoRgb;
        case GRAVITY_COLOR_SPACE_REC2020: return CssColorSpace::Rec2020;
        case GRAVITY_COLOR_SPACE_XYZ_D50: return CssColorSpace::XyzD50;
        case GRAVITY_COLOR_SPACE_XYZ_D65: return CssColorSpace::XyzD65;
        default: return CssColorSpace::Srgb;
    }
}

bool parse_bg_repeat_axis_kw(std::string_view lw, GravityCssBgRepeatAxis& out) noexcept {
    if (lw == "repeat") { out = GRAVITY_BG_REPEAT_AXIS_REPEAT; return true; }
    if (lw == "no-repeat") { out = GRAVITY_BG_REPEAT_AXIS_NO_REPEAT; return true; }
    if (lw == "round") { out = GRAVITY_BG_REPEAT_AXIS_ROUND; return true; }
    if (lw == "space") { out = GRAVITY_BG_REPEAT_AXIS_SPACE; return true; }
    return false;
}

GravityCssBgRepeat legacy_repeat_from_axes(GravityCssBgRepeatAxis rx,
                                           GravityCssBgRepeatAxis ry) noexcept {
    if (rx == GRAVITY_BG_REPEAT_AXIS_ROUND && ry == GRAVITY_BG_REPEAT_AXIS_ROUND) {
        return GRAVITY_BG_REPEAT_ROUND;
    }
    if (rx == GRAVITY_BG_REPEAT_AXIS_SPACE && ry == GRAVITY_BG_REPEAT_AXIS_SPACE) {
        return GRAVITY_BG_REPEAT_SPACE;
    }
    if (rx == GRAVITY_BG_REPEAT_AXIS_NO_REPEAT && ry == GRAVITY_BG_REPEAT_AXIS_NO_REPEAT) {
        return GRAVITY_BG_NO_REPEAT;
    }
    if (rx == GRAVITY_BG_REPEAT_AXIS_REPEAT && ry == GRAVITY_BG_REPEAT_AXIS_NO_REPEAT) {
        return GRAVITY_BG_REPEAT_X;
    }
    if (rx == GRAVITY_BG_REPEAT_AXIS_NO_REPEAT && ry == GRAVITY_BG_REPEAT_AXIS_REPEAT) {
        return GRAVITY_BG_REPEAT_Y;
    }
    return GRAVITY_BG_REPEAT;
}

bool parse_repeat_layer_tokens(const std::vector<Token>& layer_toks,
                               GravityCssBgRepeatAxis& out_rx,
                               GravityCssBgRepeatAxis& out_ry) {
    const auto ws = split_tokens_by_space(layer_toks);
    if (ws.empty() || ws.size() > 2U) return false;
    if (ws.size() == 1U) {
        if (ws[0].size() != 1U || ws[0][0].kind != TokenKind::Ident) return false;
        const std::string lw = ascii_lower(ws[0][0].text);
        if (lw == "repeat-x") {
            out_rx = GRAVITY_BG_REPEAT_AXIS_REPEAT;
            out_ry = GRAVITY_BG_REPEAT_AXIS_NO_REPEAT;
            return true;
        }
        if (lw == "repeat-y") {
            out_rx = GRAVITY_BG_REPEAT_AXIS_NO_REPEAT;
            out_ry = GRAVITY_BG_REPEAT_AXIS_REPEAT;
            return true;
        }
        GravityCssBgRepeatAxis a{};
        if (!parse_bg_repeat_axis_kw(lw, a)) return false;
        out_rx = a;
        out_ry = a;
        return true;
    }
    if (ws[0].size() != 1U || ws[0][0].kind != TokenKind::Ident ||
        ws[1].size() != 1U || ws[1][0].kind != TokenKind::Ident) {
        return false;
    }
    return parse_bg_repeat_axis_kw(ascii_lower(ws[0][0].text), out_rx) &&
           parse_bg_repeat_axis_kw(ascii_lower(ws[1][0].text), out_ry);
}

bool parse_box_area_kw(std::string_view lw,
                       bool allow_text_and_border_area,
                       bool allow_no_clip,
                       GravityCssBoxArea& out) noexcept {
    if (lw == "border-box") { out = GRAVITY_BOX_AREA_BORDER_BOX; return true; }
    if (lw == "padding-box") { out = GRAVITY_BOX_AREA_PADDING_BOX; return true; }
    if (lw == "content-box") { out = GRAVITY_BOX_AREA_CONTENT_BOX; return true; }
    if (allow_text_and_border_area && lw == "text") { out = GRAVITY_BOX_AREA_TEXT; return true; }
    if (allow_text_and_border_area && lw == "border-area") { out = GRAVITY_BOX_AREA_STROKE_BOX; return true; }
    if (allow_no_clip && lw == "no-clip") { out = GRAVITY_BOX_AREA_NO_CLIP; return true; }
    return false;
}

uint8_t legacy_bg_clip_from_box_area(GravityCssBoxArea a) noexcept {
    switch (a) {
        case GRAVITY_BOX_AREA_PADDING_BOX: return 1U;
        case GRAVITY_BOX_AREA_CONTENT_BOX: return 2U;
        case GRAVITY_BOX_AREA_TEXT: return 3U;
        case GRAVITY_BOX_AREA_STROKE_BOX: return 4U;
        case GRAVITY_BOX_AREA_BORDER_BOX:
        default: return 0U;
    }
}

bool parse_gradient_at_pos(const std::vector<std::vector<Token>>& pos_parts,
                           const GravityCssCalcContext& calc_ctx,
                           const CssFontMetricHint* font_hint,
                           float basis_w_px,
                           float basis_h_px,
                           float& out_cx_pct,
                           float& out_cy_pct) {
    if (pos_parts.empty()) return false;
    auto eval_axis = [&](const std::vector<Token>& t, bool is_x, float& out_pct) -> bool {
        const float basis = is_x ? basis_w_px : basis_h_px;
        if (t.size() == 1U && t[0].kind == TokenKind::Ident) {
            const std::string lw = ascii_lower(t[0].text);
            if (lw == "center") { out_pct = kGradDefaultCenterPct; return true; }
            if (is_x && lw == "left") { out_pct = 0.0F; return true; }
            if (is_x && lw == "right") { out_pct = kGradFullPct; return true; }
            if (!is_x && lw == "top") { out_pct = 0.0F; return true; }
            if (!is_x && lw == "bottom") { out_pct = kGradFullPct; return true; }
            return false;
        }
        if (t.size() == 1U && t[0].kind == TokenKind::Percentage) {
            out_pct = static_cast<float>(t[0].number_value);
            return true;
        }
        GravityCssCalcContext pctx = calc_ctx;
        pctx.percentage_basis_px = (basis > 0.0F) ? basis : -1.0F;
        GravityCssLength lv{};
        bool is_def = false;
        if (parse_length_or_deferred_calc(t, pctx, false, lv, is_def, font_hint)) {
            if (lv.unit == GRAVITY_LEN_PERCENT) {
                if (std::isnan(lv.value)) return false;
                out_pct = lv.value;
                return true;
            }
            if (lv.unit == GRAVITY_LEN_PX) {
                if (std::isnan(lv.value)) return false;
                if (std::isinf(lv.value)) {
                    out_pct = (lv.value > 0.0F) ? std::numeric_limits<float>::infinity()
                                                : -std::numeric_limits<float>::infinity();
                    return true;
                }
                out_pct = (basis > 0.0F)
                              ? static_cast<float>((static_cast<double>(lv.value) / static_cast<double>(basis)) *
                                                   static_cast<double>(kGradFullPct))
                              : kGradDefaultCenterPct;
                return true;
            }
            if (lv.unit == GRAVITY_LEN_CALC) {
                if (std::isnan(lv.value) || std::isnan(lv.percent)) return false;
                if (std::isinf(lv.value) || std::isinf(lv.percent)) {
                    if (std::isinf(lv.value) && std::isinf(lv.percent) &&
                        std::signbit(lv.value) != std::signbit(lv.percent)) {
                        return false;
                    }
                    const float sig = std::isinf(lv.value) ? lv.value : lv.percent;
                    out_pct = (sig > 0.0F) ? std::numeric_limits<float>::infinity()
                                           : -std::numeric_limits<float>::infinity();
                    return true;
                }
                out_pct = (basis > 0.0F)
                              ? static_cast<float>(static_cast<double>(lv.percent) +
                                                   (static_cast<double>(lv.value) / static_cast<double>(basis)) *
                                                       static_cast<double>(kGradFullPct))
                              : lv.percent;
                return true;
            }
        }
        return false;
    };
    out_cx_pct = kGradDefaultCenterPct;
    out_cy_pct = kGradDefaultCenterPct;
    if (pos_parts.size() == 1U) {
        if (pos_parts[0].size() == 1U && pos_parts[0][0].kind == TokenKind::Ident) {
            const std::string lw = ascii_lower(pos_parts[0][0].text);
            if (lw == "top" || lw == "bottom") {
                return eval_axis(pos_parts[0], false, out_cy_pct);
            }
        }
        return eval_axis(pos_parts[0], true, out_cx_pct);
    }
    if (pos_parts.size() == 2U) {
        const bool p0_y = (pos_parts[0].size() == 1U && pos_parts[0][0].kind == TokenKind::Ident &&
                           (ascii_lower(pos_parts[0][0].text) == "top" || ascii_lower(pos_parts[0][0].text) == "bottom"));
        const bool p1_x = (pos_parts[1].size() == 1U && pos_parts[1][0].kind == TokenKind::Ident &&
                           (ascii_lower(pos_parts[1][0].text) == "left" || ascii_lower(pos_parts[1][0].text) == "right"));
        if (p0_y || p1_x) {
            return eval_axis(pos_parts[1], true, out_cx_pct) && eval_axis(pos_parts[0], false, out_cy_pct);
        }
        return eval_axis(pos_parts[0], true, out_cx_pct) && eval_axis(pos_parts[1], false, out_cy_pct);
    }
    return eval_axis(pos_parts[0], true, out_cx_pct);
}

/* CSS Images 4 §3 / CSS Color 4 §12: full linear/radial/conic gradient parser supporting
   color interpolation spaces, polar hue interpolation, single-stop gradients, calc() angle/length
   stops, color transition hints, double-position stops, and CSS Color 4/5 stops. */
bool parse_gradient_visual_fx(const std::vector<Token>& raw_tokens,
                              const CssColorValue& current_color_val,
                              bool prefers_dark,
                              const GravityCssCalcContext& calc_ctx,
                              GravityCssGradient& out_grad,
                              GravityCssGradientKind& out_kind,
                              bool& out_repeating,
                              float& out_cx_pct,
                              float& out_cy_pct,
                              float basis_w_px = 0.0F,
                              float basis_h_px = 0.0F,
                              const CssFontMetricHint* font_hint = nullptr) {
    out_grad = GravityCssGradient{};
    out_kind = GRAVITY_GRADIENT_LINEAR;
    out_repeating = false;
    out_cx_pct = kGradDefaultCenterPct;
    out_cy_pct = kGradDefaultCenterPct;

    const auto toks = trim_ws_token_edges(raw_tokens);
    if (toks.size() < 2U || toks[0].kind != TokenKind::Function || toks.back().kind != TokenKind::RightParen) {
        return false;
    }
    /* Verify outer function closes at toks.size() - 1 */
    size_t d = 1U;
    size_t close_pos = 1U;
    while (close_pos < toks.size() && d > 0U) {
        if (toks[close_pos].kind == TokenKind::Function || toks[close_pos].kind == TokenKind::LeftParen) ++d;
        else if (toks[close_pos].kind == TokenKind::RightParen) { --d; if (d == 0U) break; }
        ++close_pos;
    }
    if (d != 0U || close_pos != toks.size() - 1U) return false;

    const std::string fn = ascii_lower(toks[0].text);
    if (fn == "linear-gradient") {
        out_kind = GRAVITY_GRADIENT_LINEAR;
        out_repeating = false;
    } else if (fn == "repeating-linear-gradient") {
        out_kind = GRAVITY_GRADIENT_LINEAR;
        out_repeating = true;
    } else if (fn == "radial-gradient") {
        out_kind = GRAVITY_GRADIENT_RADIAL;
        out_repeating = false;
    } else if (fn == "repeating-radial-gradient") {
        out_kind = GRAVITY_GRADIENT_RADIAL;
        out_repeating = true;
    } else if (fn == "conic-gradient") {
        out_kind = GRAVITY_GRADIENT_CONIC;
        out_repeating = false;
    } else if (fn == "repeating-conic-gradient") {
        out_kind = GRAVITY_GRADIENT_CONIC;
        out_repeating = true;
    } else {
        return false;
    }

    std::vector<Token> inner(toks.begin() + 1U, toks.end() - 1U);
    const auto args = split_tokens_by_comma(inner);
    if (args.empty()) return false;

    out_grad.angle_deg = (out_kind == GRAVITY_GRADIENT_LINEAR) ? kGradDefaultLinearDeg : 0.0F;
    bool has_explicit_space = false;
    GravityCssColorInterpolationSpace explicit_space = GRAVITY_COLOR_SPACE_SRGB;
    GravityCssHueInterpolation explicit_hue = GRAVITY_HUE_INTERP_SHORTER;

    size_t stop_start = 0U;
    {
        /* Try parsing args[0] as gradient prelude (direction/shape/from/at and/or "in <color-space>"). */
        auto pgroups = split_tokens_by_space(args[0]);
        bool saw_in_clause = false;
        bool in_clause_invalid = false;
        std::vector<std::vector<Token>> rem;
        rem.reserve(pgroups.size());
        for (size_t i = 0U; i < pgroups.size(); ) {
            if (pgroups[i].size() == 1U && pgroups[i][0].kind == TokenKind::Ident &&
                ascii_lower(pgroups[i][0].text) == "in") {
                if (saw_in_clause || i + 1U >= pgroups.size() ||
                    pgroups[i + 1U].size() != 1U || pgroups[i + 1U][0].kind != TokenKind::Ident) {
                    in_clause_invalid = true;
                    break;
                }
                bool is_polar = false;
                if (!parse_color_interp_space_kw(ascii_lower(pgroups[i + 1U][0].text), explicit_space, is_polar)) {
                    in_clause_invalid = true;
                    break;
                }
                saw_in_clause = true;
                has_explicit_space = true;
                i += 2U;
                if (i + 1U < pgroups.size() &&
                    pgroups[i].size() == 1U && pgroups[i][0].kind == TokenKind::Ident &&
                    pgroups[i + 1U].size() == 1U && pgroups[i + 1U][0].kind == TokenKind::Ident &&
                    ascii_lower(pgroups[i + 1U][0].text) == "hue") {
                    if (!is_polar) { in_clause_invalid = true; break; }
                    const std::string hm = ascii_lower(pgroups[i][0].text);
                    if (hm == "shorter") explicit_hue = GRAVITY_HUE_INTERP_SHORTER;
                    else if (hm == "longer") explicit_hue = GRAVITY_HUE_INTERP_LONGER;
                    else if (hm == "increasing") explicit_hue = GRAVITY_HUE_INTERP_INCREASING;
                    else if (hm == "decreasing") explicit_hue = GRAVITY_HUE_INTERP_DECREASING;
                    else { in_clause_invalid = true; break; }
                    i += 2U;
                }
                continue;
            }
            rem.push_back(pgroups[i]);
            ++i;
        }
        if (in_clause_invalid) return false;

        bool prelude_matched = false;
        if (saw_in_clause && rem.empty()) {
            prelude_matched = true;
        } else if (out_kind == GRAVITY_GRADIENT_LINEAR) {
            if (rem.size() == 1U) {
                double deg = 0.0;
                if (evaluate_angle_calc_deg(rem[0], 0U, rem[0].size(), calc_ctx, deg) && std::isfinite(deg)) {
                    out_grad.angle_deg = static_cast<float>(deg);
                    prelude_matched = true;
                }
            } else if ((rem.size() == 2U || rem.size() == 3U) &&
                       rem[0].size() == 1U && rem[0][0].kind == TokenKind::Ident &&
                       ascii_lower(rem[0][0].text) == "to") {
                bool saw_top = false, saw_bottom = false, saw_left = false, saw_right = false;
                bool ok_dir = true;
                for (size_t k = 1U; k < rem.size(); ++k) {
                    if (rem[k].size() != 1U || rem[k][0].kind != TokenKind::Ident) { ok_dir = false; break; }
                    const std::string dkw = ascii_lower(rem[k][0].text);
                    if (dkw == "top" && !saw_top && !saw_bottom) saw_top = true;
                    else if (dkw == "bottom" && !saw_bottom && !saw_top) saw_bottom = true;
                    else if (dkw == "left" && !saw_left && !saw_right) saw_left = true;
                    else if (dkw == "right" && !saw_right && !saw_left) saw_right = true;
                    else { ok_dir = false; break; }
                }
                if (ok_dir) {
                    prelude_matched = true;
                    if (saw_top && saw_right) {
                        out_grad.angle_deg = kGradTopRightDeg;
                        out_cx_pct = kGradFullPct; out_cy_pct = 0.0F;
                    } else if (saw_bottom && saw_right) {
                        out_grad.angle_deg = kGradBottomRightDeg;
                        out_cx_pct = kGradFullPct; out_cy_pct = kGradFullPct;
                    } else if (saw_bottom && saw_left) {
                        out_grad.angle_deg = kGradBottomLeftDeg;
                        out_cx_pct = 0.0F; out_cy_pct = kGradFullPct;
                    } else if (saw_top && saw_left) {
                        out_grad.angle_deg = kGradTopLeftDeg;
                        out_cx_pct = 0.0F; out_cy_pct = 0.0F;
                    } else if (saw_top) {
                        out_grad.angle_deg = 0.0F;
                    } else if (saw_right) {
                        out_grad.angle_deg = kGradRightDeg;
                    } else if (saw_bottom) {
                        out_grad.angle_deg = kGradDefaultLinearDeg;
                    } else if (saw_left) {
                        out_grad.angle_deg = kGradLeftDeg;
                    }
                }
            }
        } else if (out_kind == GRAVITY_GRADIENT_RADIAL) {
            bool is_circle = false;
            float extent_code = kGradRadExtentFarthestCorner;
            bool saw_radial_kw = false;
            bool ok_rad = true;
            std::vector<std::vector<Token>> at_pos;
            bool in_at = false;
            for (size_t k = 0U; k < rem.size(); ++k) {
                if (in_at) { at_pos.push_back(rem[k]); continue; }
                if (rem[k].size() == 1U && rem[k][0].kind == TokenKind::Ident) {
                    const std::string kw = ascii_lower(rem[k][0].text);
                    if (kw == "at") { in_at = true; saw_radial_kw = true; continue; }
                    if (kw == "circle") { is_circle = true; saw_radial_kw = true; continue; }
                    if (kw == "ellipse") { is_circle = false; saw_radial_kw = true; continue; }
                    if (kw == "closest-side") { extent_code = kGradRadExtentClosestSide; saw_radial_kw = true; continue; }
                    if (kw == "farthest-side") { extent_code = kGradRadExtentFarthestSide; saw_radial_kw = true; continue; }
                    if (kw == "closest-corner") { extent_code = kGradRadExtentClosestCorner; saw_radial_kw = true; continue; }
                    if (kw == "farthest-corner") { extent_code = kGradRadExtentFarthestCorner; saw_radial_kw = true; continue; }
                    ok_rad = false;
                    break;
                }
                GravityCssLength lv{};
                if (parse_length_from_tokens(rem[k], calc_ctx, false, lv, font_hint)) {
                    saw_radial_kw = true;
                    continue;
                }
                ok_rad = false;
                break;
            }
            if (ok_rad && saw_radial_kw) {
                if (in_at && !parse_gradient_at_pos(at_pos, calc_ctx, font_hint, basis_w_px, basis_h_px, out_cx_pct, out_cy_pct)) {
                    return false;
                }
                out_grad.angle_deg = (is_circle ? kGradRadCircleBit : 0.0F) + extent_code;
                prelude_matched = true;
            }
        } else if (out_kind == GRAVITY_GRADIENT_CONIC) {
            bool saw_conic_kw = false;
            bool ok_conic = true;
            std::vector<std::vector<Token>> at_pos;
            bool in_at = false;
            for (size_t k = 0U; k < rem.size(); ) {
                if (in_at) { at_pos.push_back(rem[k++]); continue; }
                if (rem[k].size() == 1U && rem[k][0].kind == TokenKind::Ident) {
                    const std::string kw = ascii_lower(rem[k][0].text);
                    if (kw == "from" && k + 1U < rem.size()) {
                        double deg = 0.0;
                        if (!evaluate_angle_calc_deg(rem[k + 1U], 0U, rem[k + 1U].size(), calc_ctx, deg) ||
                            !std::isfinite(deg)) {
                            ok_conic = false;
                            break;
                        }
                        out_grad.angle_deg = static_cast<float>(deg);
                        saw_conic_kw = true;
                        k += 2U;
                        continue;
                    }
                    if (kw == "at") { in_at = true; saw_conic_kw = true; ++k; continue; }
                }
                ok_conic = false;
                break;
            }
            if (ok_conic && saw_conic_kw) {
                if (in_at && !parse_gradient_at_pos(at_pos, calc_ctx, font_hint, basis_w_px, basis_h_px, out_cx_pct, out_cy_pct)) {
                    return false;
                }
                prelude_matched = true;
            }
        }

        if (prelude_matched) {
            stop_start = 1U;
        } else if (saw_in_clause) {
            return false;
        }
    }

    if (stop_start >= args.size()) return false;

    struct RawStop {
        CssColorValue cv{};
        GravityCssColor color{};
        float position = 0.0F;
        bool is_length_px = false;
        bool has_position = false;
        float offset_px = 0.0F;
        bool is_hint = false;
    };
    std::vector<RawStop> raw_stops;
    raw_stops.reserve(args.size() * 2U);
    bool any_non_legacy = false;
    bool any_missing_channel = false;

    auto parse_stop_pos = [&](const std::vector<Token>& pt,
                              float& out_pos,
                              bool& out_is_px,
                              float& out_off_px) -> bool {
        out_pos = 0.0F;
        out_is_px = false;
        out_off_px = 0.0F;
        if (out_kind == GRAVITY_GRADIENT_CONIC) {
            if (pt.size() == 1U && pt[0].kind == TokenKind::Number && pt[0].number_value == 0.0) {
                out_pos = 0.0F;
                return true;
            }
            if (pt.size() == 1U && pt[0].kind == TokenKind::Percentage) {
                out_pos = static_cast<float>(pt[0].number_value / static_cast<double>(kGradFullPct));
                return true;
            }
            double deg = 0.0;
            if (evaluate_angle_calc_deg(pt, 0U, pt.size(), calc_ctx, deg)) {
                if (std::isnan(deg)) return false;
                if (std::isinf(deg)) out_pos = (deg > 0.0) ? kGradInfStopClamp : -kGradInfStopClamp;
                else out_pos = static_cast<float>(deg / static_cast<double>(kGradFullTurnDeg));
                return true;
            }
            bool is_pct = false;
            double mv = 0.0;
            if (evaluate_scalar_or_pct_calc_ex(pt, 0U, pt.size(), calc_ctx, false, true, is_pct, mv) && is_pct) {
                if (std::isnan(mv)) return false;
                if (std::isinf(mv)) out_pos = (mv > 0.0) ? kGradInfStopClamp : -kGradInfStopClamp;
                else out_pos = static_cast<float>(mv / static_cast<double>(kGradFullPct));
                return true;
            }
            /* Conic calc() mixing angle and percentage (e.g. calc(90deg + 25%)): evaluate deg with % = 360deg */
            if (!pt.empty() && pt[0].kind == TokenKind::Function &&
                is_css_math_function_name(ascii_lower(pt[0].text))) {
                std::vector<Token> sub;
                sub.reserve(pt.size());
                for (const Token& tk : pt) {
                    if (tk.kind == TokenKind::Percentage) {
                        Token dt = tk;
                        dt.kind = TokenKind::Dimension;
                        dt.unit = "deg";
                        dt.number_value = (tk.number_value / static_cast<double>(kGradFullPct)) *
                                          static_cast<double>(kGradFullTurnDeg);
                        sub.push_back(std::move(dt));
                    } else {
                        sub.push_back(tk);
                    }
                }
                if (evaluate_angle_calc_deg(sub, 0U, sub.size(), calc_ctx, deg) && !std::isnan(deg)) {
                    if (std::isinf(deg)) out_pos = (deg > 0.0) ? kGradInfStopClamp : -kGradInfStopClamp;
                    else out_pos = static_cast<float>(deg / static_cast<double>(kGradFullTurnDeg));
                    return true;
                }
            }
            return false;
        }
        GravityCssLength lv{};
        bool is_def = false;
        if (!parse_length_or_deferred_calc(pt, calc_ctx, false, lv, is_def, font_hint)) {
            return false;
        }
        if (lv.unit == GRAVITY_LEN_PERCENT) {
            if (std::isnan(lv.value)) return false;
            out_pos = std::isfinite(lv.value) ? (lv.value / kGradFullPct)
                                              : (lv.value > 0.0F ? std::numeric_limits<float>::infinity()
                                                                 : -std::numeric_limits<float>::infinity());
            out_is_px = false;
            return true;
        }
        if (lv.unit == GRAVITY_LEN_PX) {
            if (std::isnan(lv.value)) return false;
            out_pos = std::isfinite(lv.value) ? lv.value
                                              : (lv.value > 0.0F ? std::numeric_limits<float>::infinity()
                                                                 : -std::numeric_limits<float>::infinity());
            out_is_px = true;
            return true;
        }
        if (lv.unit == GRAVITY_LEN_CALC) {
            if (std::isnan(lv.value) || std::isnan(lv.percent)) return false;
            if (std::isinf(lv.value) || std::isinf(lv.percent)) {
                if (std::isinf(lv.value) && std::isinf(lv.percent) &&
                    std::signbit(lv.value) != std::signbit(lv.percent)) {
                    return false;
                }
                const float sig = std::isinf(lv.percent) ? lv.percent : lv.value;
                out_pos = (sig > 0.0F) ? std::numeric_limits<float>::infinity()
                                       : -std::numeric_limits<float>::infinity();
                out_off_px = 0.0F;
                out_is_px = std::isinf(lv.value) && !std::isinf(lv.percent);
                return true;
            }
            out_pos = lv.percent / kGradFullPct;
            out_off_px = lv.value;
            out_is_px = false;
            return true;
        }
        return false;
    };

    for (size_t ai = stop_start; ai < args.size(); ++ai) {
        const auto parts = split_tokens_by_space(args[ai]);
        if (parts.empty() || parts.size() > 3U) return false;
        /* Check if this arg is a color transition hint (only 1 position, no color). */
        if (parts.size() == 1U) {
            float hp = 0.0F, hoff = 0.0F;
            bool his_px = false;
            if (parse_stop_pos(parts[0], hp, his_px, hoff)) {
                if (raw_stops.empty() || raw_stops.back().is_hint || ai + 1U >= args.size()) {
                    return false;
                }
                RawStop hs{};
                hs.is_hint = true;
                hs.position = hp;
                hs.is_length_px = his_px;
                hs.offset_px = hoff;
                hs.has_position = true;
                raw_stops.push_back(hs);
                continue;
            }
        }
        CssColorValue cv{};
        if (!parse_css_color_value(parts[0], current_color_val, prefers_dark, cv, &calc_ctx)) {
            return false;
        }
        if (!cv.is_legacy_srgb) any_non_legacy = true;
        if (cv.has_missing_channel()) any_missing_channel = true;
        const GravityCssColor c8 = css_color_to_u8(cv);
        if (parts.size() == 1U) {
            RawStop st{};
            st.cv = cv;
            st.color = c8;
            raw_stops.push_back(st);
        } else {
            for (size_t pi = 1U; pi < parts.size(); ++pi) {
                float sp = 0.0F, soff = 0.0F;
                bool sis_px = false;
                if (!parse_stop_pos(parts[pi], sp, sis_px, soff)) return false;
                RawStop st{};
                st.cv = cv;
                st.color = c8;
                st.position = sp;
                st.is_length_px = sis_px;
                st.offset_px = soff;
                st.has_position = true;
                raw_stops.push_back(st);
            }
        }
    }

    if (raw_stops.empty()) return false;

    const GravityCssColorInterpolationSpace final_space =
        has_explicit_space ? explicit_space
                           : (any_non_legacy ? GRAVITY_COLOR_SPACE_OKLAB : GRAVITY_COLOR_SPACE_SRGB);
    out_grad.color_space = final_space;
    out_grad.hue_interpolation = explicit_hue;
    out_grad.srgb_linear = (final_space == GRAVITY_COLOR_SPACE_SRGB_LINEAR);

    /* Fold color hints into stop list (if hint sits between two percentage/implicit stops, emit midpoint). */
    std::vector<RawStop> final_stops;
    final_stops.reserve(raw_stops.size());
    for (size_t i = 0U; i < raw_stops.size(); ++i) {
        if (!raw_stops[i].is_hint) {
            final_stops.push_back(raw_stops[i]);
        } else if (!final_stops.empty() && i + 1U < raw_stops.size() && !raw_stops[i + 1U].is_hint) {
            const RawStop& a = final_stops.back();
            const RawStop& b = raw_stops[i + 1U];
            RawStop mid{};
            mid.position = raw_stops[i].position;
            mid.is_length_px = raw_stops[i].is_length_px;
            mid.offset_px = raw_stops[i].offset_px;
            mid.has_position = true;
            /* Premultiplied 50/50 midpoint color at the transition hint */
            constexpr float kGradHintAlphaEps = 1.0e-6F;
            constexpr long kChanMaxL = static_cast<long>(GRAVITY_CSS_CHANNEL_MAX);
            const float aa = static_cast<float>(a.color.a) / static_cast<float>(GRAVITY_CSS_CHANNEL_MAX);
            const float ab = static_cast<float>(b.color.a) / static_cast<float>(GRAVITY_CSS_CHANNEL_MAX);
            const float am = 0.5F * (aa + ab);
            if (am > kGradHintAlphaEps) {
                const float inv = 0.5F / am;
                mid.color.r = static_cast<uint8_t>(std::clamp(std::lround((a.color.r * aa + b.color.r * ab) * inv), 0L, kChanMaxL));
                mid.color.g = static_cast<uint8_t>(std::clamp(std::lround((a.color.g * aa + b.color.g * ab) * inv), 0L, kChanMaxL));
                mid.color.b = static_cast<uint8_t>(std::clamp(std::lround((a.color.b * aa + b.color.b * ab) * inv), 0L, kChanMaxL));
                mid.color.a = static_cast<uint8_t>(std::clamp(std::lround(am * static_cast<float>(GRAVITY_CSS_CHANNEL_MAX)), 0L, kChanMaxL));
            }
            mid.cv = css_color_from_u8(mid.color);
            final_stops.push_back(mid);
        }
    }

    constexpr float kGradOffsetEps = 1.0e-4F;
    constexpr float kGradSegSpanEps = 1.0e-5F;
    constexpr double kGradPremulAlphaEps = 1.0e-7;
    constexpr double kGradOpaqueAlphaEps = 1.0e-6;
    constexpr double kGradChannelDiffEps = 1.0e-9;

    const bool all_relative_stops = [&]() noexcept {
        for (const RawStop& rs : final_stops) {
            if (rs.is_length_px || std::fabs(rs.offset_px) > kGradOffsetEps ||
                (rs.has_position && !std::isfinite(rs.position))) {
                return false;
            }
        }
        return !final_stops.empty();
    }();
    const bool all_px_stops = [&]() noexcept {
        if (final_stops.size() < 2U) return false;
        if (!final_stops.front().has_position || !final_stops.back().has_position) return false;
        for (const RawStop& rs : final_stops) {
            if (rs.has_position && (!rs.is_length_px || !std::isfinite(rs.position))) return false;
            if (std::fabs(rs.offset_px) > kGradOffsetEps) return false;
        }
        return true;
    }();
    const bool can_resolve_positions = (all_relative_stops || all_px_stops);
    auto resolve_uniform_stop_positions = [&](std::vector<RawStop>& stops) {
        if (stops.empty()) return;
        std::vector<float> pos(stops.size(), 0.0F);
        for (size_t i = 0U; i < stops.size(); ++i) {
            pos[i] = stops[i].position;
        }
        if (!stops[0].has_position) { pos[0] = 0.0F; stops[0].has_position = true; }
        const size_t last_i = stops.size() - 1U;
        if (!stops[last_i].has_position) { pos[last_i] = 1.0F; stops[last_i].has_position = true; }
        float max_so_far = pos[0];
        for (size_t i = 1U; i < stops.size(); ++i) {
            if (stops[i].has_position) {
                if (pos[i] < max_so_far) pos[i] = max_so_far;
                else max_so_far = pos[i];
            }
        }
        for (size_t i = 0U; i < stops.size(); ++i) {
            if (stops[i].has_position) continue;
            const size_t prev = i - 1U;
            size_t next = i + 1U;
            while (next < stops.size() && !stops[next].has_position) ++next;
            if (next < stops.size()) {
                const float span = pos[next] - pos[prev];
                const size_t gap = next - prev;
                for (size_t k = 1U; k < gap; ++k) {
                    pos[prev + k] = pos[prev] + span * (static_cast<float>(k) / static_cast<float>(gap));
                    stops[prev + k].has_position = true;
                    stops[prev + k].is_length_px = all_px_stops;
                }
            }
        }
        for (size_t i = 0U; i < stops.size(); ++i) stops[i].position = pos[i];
    };

    /* CSS Color 4 §12.2: carry forward missing (`none`) and powerless analogous components
       in the interpolation color space, splitting interior stops whose left/right neighbors
       supply different values for a missing channel. */
    const CssColorSpace interp_sp = to_internal_color_space(final_space);
    bool any_conv_missing = any_missing_channel;
    std::vector<CssColorValue> conv(final_stops.size());
    for (size_t i = 0U; i < final_stops.size(); ++i) {
        conv[i] = convert_css_color(final_stops[i].cv, interp_sp, true);
        if (conv[i].has_missing_channel()) any_conv_missing = true;
    }
    if (any_conv_missing && final_stops.size() >= 2U) {
        if (can_resolve_positions) {
            resolve_uniform_stop_positions(final_stops);
        }
        auto fill_from_neighbor = [](const CssColorValue& base, const CssColorValue& nb) noexcept -> CssColorValue {
            CssColorValue r = base;
            for (size_t ch = 0U; ch < 3U; ++ch) {
                if (r.missing[ch]) {
                    r.c[ch] = nb.missing[ch] ? 0.0 : nb.c[ch];
                    r.missing[ch] = false;
                }
            }
            if (r.missing_alpha) {
                r.alpha = nb.missing_alpha ? 0.0 : nb.alpha;
                r.missing_alpha = false;
            }
            return r;
        };
        auto filled_differs = [&](const CssColorValue& orig,
                                  const CssColorValue& a,
                                  const CssColorValue& b) noexcept -> bool {
            for (size_t ch = 0U; ch < 3U; ++ch) {
                if (orig.missing[ch] && std::fabs(a.c[ch] - b.c[ch]) > kGradChannelDiffEps) return true;
            }
            if (orig.missing_alpha && std::fabs(a.alpha - b.alpha) > kGradChannelDiffEps) return true;
            return false;
        };
        std::vector<RawStop> split_stops;
        split_stops.reserve(final_stops.size() * 2U);
        for (size_t i = 0U; i < final_stops.size(); ++i) {
            if (!conv[i].has_missing_channel()) {
                split_stops.push_back(final_stops[i]);
                continue;
            }
            if (i == 0U) {
                RawStop rs = final_stops[i];
                rs.cv = fill_from_neighbor(conv[i], conv[1U]);
                rs.color = css_color_to_u8(rs.cv);
                split_stops.push_back(rs);
            } else if (i + 1U == final_stops.size()) {
                RawStop rs = final_stops[i];
                rs.cv = fill_from_neighbor(conv[i], conv[i - 1U]);
                rs.color = css_color_to_u8(rs.cv);
                split_stops.push_back(rs);
            } else {
                const CssColorValue left_cv = fill_from_neighbor(conv[i], conv[i - 1U]);
                const CssColorValue right_cv = fill_from_neighbor(conv[i], conv[i + 1U]);
                RawStop ls = final_stops[i];
                ls.cv = left_cv;
                ls.color = css_color_to_u8(left_cv);
                split_stops.push_back(ls);
                if (filled_differs(conv[i], left_cv, right_cv) && final_stops[i].has_position) {
                    RawStop rs = final_stops[i];
                    rs.cv = right_cv;
                    rs.color = css_color_to_u8(right_cv);
                    split_stops.push_back(rs);
                }
            }
        }
        final_stops = std::move(split_stops);
    }

    /* CSS Color 4 §12: pre-sample intermediate stops in full double-precision CssColorSpace
       before sRGB gamut mapping when stops have non-legacy wide-gamut values, missing channels,
       or relative polar interpolation; keep in-gamut legacy px-stop polar gradients (e.g. HSL/HWB)
       on the exact per-pixel rasterizer evaluator to avoid piecewise chord approximation error. */
    const bool is_polar_interp =
        (final_space == GRAVITY_COLOR_SPACE_LCH || final_space == GRAVITY_COLOR_SPACE_OKLCH ||
         final_space == GRAVITY_COLOR_SPACE_HSL || final_space == GRAVITY_COLOR_SPACE_HWB);
    const bool any_out_of_srgb_gamut = [&]() noexcept {
        constexpr double kSrgbGamutSlack = 1.0e-5;
        for (const RawStop& rs : final_stops) {
            if (rs.cv.is_legacy_srgb) continue;
            const CssColorValue srgb_c = convert_css_color(rs.cv, CssColorSpace::Srgb, false);
            for (size_t ch = 0U; ch < 3U; ++ch) {
                if (!srgb_c.missing[ch] &&
                    (srgb_c.c[ch] < -kSrgbGamutSlack || srgb_c.c[ch] > 1.0 + kSrgbGamutSlack)) {
                    return true;
                }
            }
        }
        return false;
    }();
    const bool need_dense_presample =
        (all_relative_stops && (any_non_legacy || is_polar_interp || any_conv_missing)) ||
        (all_px_stops && (any_out_of_srgb_gamut || any_missing_channel));
    if (need_dense_presample &&
        final_stops.size() >= 2U && final_stops.size() < static_cast<size_t>(GRAVITY_CSS_MAX_GRADIENT_STOPS)) {
        resolve_uniform_stop_positions(final_stops);

        const int hue_idx =
            (interp_sp == CssColorSpace::Hsl || interp_sp == CssColorSpace::Hwb)
                ? 0
                : ((interp_sp == CssColorSpace::Lch || interp_sp == CssColorSpace::Oklch) ? 2 : -1);
        auto interp_hue_d = [&](double h1, double h2, double u) noexcept -> double {
            auto nh = [](double h) noexcept {
                h = std::fmod(h, static_cast<double>(kGradFullTurnDeg));
                return (h < 0.0) ? (h + static_cast<double>(kGradFullTurnDeg)) : h;
            };
            h1 = nh(h1);
            h2 = nh(h2);
            const double diff = h2 - h1;
            const double half = static_cast<double>(kGradDefaultLinearDeg);
            const double full = static_cast<double>(kGradFullTurnDeg);
            switch (explicit_hue) {
                case GRAVITY_HUE_INTERP_LONGER:
                    if (diff > 0.0 && diff < half) h1 += full;
                    else if (diff > -half && diff <= 0.0) h2 += full;
                    break;
                case GRAVITY_HUE_INTERP_INCREASING:
                    if (h2 < h1) h2 += full;
                    break;
                case GRAVITY_HUE_INTERP_DECREASING:
                    if (h1 < h2) h1 += full;
                    break;
                case GRAVITY_HUE_INTERP_SHORTER:
                default:
                    if (diff > half) h1 += full;
                    else if (diff < -half) h2 += full;
                    break;
            }
            return nh(h1 + (h2 - h1) * u);
        };

        std::vector<size_t> active_seg;
        for (size_t i = 0U; i + 1U < final_stops.size(); ++i) {
            if (final_stops[i + 1U].position - final_stops[i].position > kGradSegSpanEps) {
                active_seg.push_back(i);
            }
        }
        if (!active_seg.empty()) {
            const size_t extra_budget =
                static_cast<size_t>(GRAVITY_CSS_MAX_GRADIENT_STOPS) - final_stops.size();
            const size_t base_extra = extra_budget / active_seg.size();
            size_t rem_extra = extra_budget % active_seg.size();
            std::vector<RawStop> dense;
            dense.reserve(static_cast<size_t>(GRAVITY_CSS_MAX_GRADIENT_STOPS));
            for (size_t i = 0U; i < final_stops.size(); ++i) {
                dense.push_back(final_stops[i]);
                if (i + 1U >= final_stops.size()) break;
                const float p0 = final_stops[i].position;
                const float p1 = final_stops[i + 1U].position;
                if (p1 - p0 <= kGradSegSpanEps) continue;
                const size_t ins = base_extra + (rem_extra > 0U ? 1U : 0U);
                if (rem_extra > 0U) --rem_extra;
                if (ins == 0U) continue;
                const CssColorValue c0 = convert_css_color(final_stops[i].cv, interp_sp, true);
                const CssColorValue c1 = convert_css_color(final_stops[i + 1U].cv, interp_sp, true);
                const double a0 = c0.missing_alpha ? (c1.missing_alpha ? 1.0 : c1.alpha) : c0.alpha;
                const double a1 = c1.missing_alpha ? (c0.missing_alpha ? 1.0 : c0.alpha) : c1.alpha;
                for (size_t s = 1U; s <= ins; ++s) {
                    const double u = static_cast<double>(s) / static_cast<double>(ins + 1U);
                    const double w0 = 1.0 - u;
                    const double out_a = a0 * w0 + a1 * u;
                    CssColorValue mid_cv{};
                    mid_cv.space = interp_sp;
                    mid_cv.alpha = out_a;
                    for (size_t ch = 0U; ch < 3U; ++ch) {
                        const bool m0 = c0.missing[ch];
                        const bool m1 = c1.missing[ch];
                        if (m0 && m1) {
                            mid_cv.c[ch] = 0.0;
                            mid_cv.missing[ch] = true;
                        } else {
                            /* CSS Color 4 §12.2 & §12.4: carry forward missing channel before hue/linear interp. */
                            const double v0 = m0 ? c1.c[ch] : c0.c[ch];
                            const double v1 = m1 ? c0.c[ch] : c1.c[ch];
                            if (static_cast<int>(ch) == hue_idx) {
                                mid_cv.c[ch] = interp_hue_d(v0, v1, u);
                            } else if (out_a > kGradPremulAlphaEps &&
                                       (a0 < 1.0 - kGradOpaqueAlphaEps || a1 < 1.0 - kGradOpaqueAlphaEps)) {
                                mid_cv.c[ch] = (v0 * a0 * w0 + v1 * a1 * u) / out_a;
                            } else {
                                mid_cv.c[ch] = v0 * w0 + v1 * u;
                            }
                        }
                    }
                    RawStop ms{};
                    ms.cv = mid_cv;
                    ms.color = css_color_to_u8(mid_cv);
                    ms.position = p0 + (p1 - p0) * static_cast<float>(u);
                    ms.is_length_px = all_px_stops;
                    ms.has_position = true;
                    dense.push_back(ms);
                }
            }
            final_stops = std::move(dense);
            /* Preserve linear sRGB/sRGB-linear interpolation when requested; use Cartesian OKLab
               between dense gamut-mapped wide-gamut/polar samples to prevent polar hue-wrap artifacts. */
            if (final_space == GRAVITY_COLOR_SPACE_SRGB) {
                out_grad.color_space = GRAVITY_COLOR_SPACE_SRGB;
                out_grad.srgb_linear = false;
            } else if (final_space == GRAVITY_COLOR_SPACE_SRGB_LINEAR) {
                out_grad.color_space = GRAVITY_COLOR_SPACE_SRGB_LINEAR;
                out_grad.srgb_linear = true;
            } else {
                out_grad.color_space = GRAVITY_COLOR_SPACE_OKLAB;
                out_grad.srgb_linear = false;
            }
            out_grad.hue_interpolation = GRAVITY_HUE_INTERP_SHORTER;
        }
    }

    const size_t cnt = std::min(final_stops.size(), static_cast<size_t>(GRAVITY_CSS_MAX_GRADIENT_STOPS));
    out_grad.has_gradient = (cnt >= 1U);
    out_grad.stop_count = static_cast<uint8_t>(cnt);
    for (size_t i = 0U; i < cnt; ++i) {
        out_grad.stops[i].color = final_stops[i].color;
        out_grad.stops[i].position = final_stops[i].position;
        out_grad.stops[i].is_length_px = final_stops[i].is_length_px;
        out_grad.stops[i].has_position = final_stops[i].has_position;
        out_grad.stops[i].offset_px = final_stops[i].offset_px;
    }
    return out_grad.has_gradient;
}

GravityCssGradient make_solid_color_gradient(GravityCssColor col) noexcept {
    GravityCssGradient g{};
    g.has_gradient = true;
    g.stop_count = 1U;
    g.color_space = GRAVITY_COLOR_SPACE_SRGB;
    g.hue_interpolation = GRAVITY_HUE_INTERP_SHORTER;
    g.stops[0].color = col;
    g.stops[0].position = 0.0F;
    g.stops[0].has_position = true;
    return g;
}

bool parse_border_image_repeat_kw(std::string_view lw, GravityCssBorderImageRepeat& out) noexcept {
    if (lw == "stretch") { out = GRAVITY_BORDER_IMAGE_REPEAT_STRETCH; return true; }
    if (lw == "repeat") { out = GRAVITY_BORDER_IMAGE_REPEAT_REPEAT; return true; }
    if (lw == "round") { out = GRAVITY_BORDER_IMAGE_REPEAT_ROUND; return true; }
    if (lw == "space") { out = GRAVITY_BORDER_IMAGE_REPEAT_SPACE; return true; }
    return false;
}

/* CSS Masking 1 §5.1 & CSS Shapes 1/2 shared encoding constants (matched in display_list.cpp & rasterizer.cpp). */
constexpr GravityCssBoxArea kClipPathMarginBoxArea = GRAVITY_BOX_AREA_TEXT;
constexpr uint8_t kClipExtParamsTag = 0xFFU;
constexpr float kClipRadModeExplicit = 0.0F;
constexpr float kClipRadModeClosestSide = 1.0F;
constexpr float kClipRadModeFarthestSide = 2.0F;
constexpr float kClipRadModeClosestCorner = 3.0F;
constexpr float kClipRadModeFarthestCorner = 4.0F;
constexpr float kClipDefaultCenterFrac = 0.5F;
constexpr float kClipHalfBorderBoxFlag = 1.0F;
constexpr float kClipHalfFactor = 0.5F;
constexpr float kClipSqrt2 = 1.4142135623730950488F;
constexpr size_t kClipInsetTopPctIdx = 0U;
constexpr size_t kClipInsetTopPxIdx = 1U;
constexpr size_t kClipInsetRightPctIdx = 2U;
constexpr size_t kClipInsetRightPxIdx = 3U;
constexpr size_t kClipInsetBottomPctIdx = 4U;
constexpr size_t kClipInsetBottomPxIdx = 5U;
constexpr size_t kClipInsetLeftPctIdx = 6U;
constexpr size_t kClipInsetLeftPxIdx = 7U;
constexpr size_t kClipInsetRxBaseIdx = 8U;
constexpr size_t kClipInsetRyBaseIdx = 16U;
constexpr size_t kClipInsetHasRadIdx = 24U;
constexpr size_t kClipHbTopIdx = 10U;
constexpr size_t kClipHbRightIdx = 11U;
constexpr size_t kClipHbBottomIdx = 12U;
constexpr size_t kClipHbLeftIdx = 13U;
constexpr size_t kClipHbFlagIdx = 14U;
constexpr size_t kMaskMetaSig0Idx = static_cast<size_t>(GRAVITY_CSS_URL_MAX) - 5U;
constexpr size_t kMaskMetaSig1Idx = static_cast<size_t>(GRAVITY_CSS_URL_MAX) - 4U;
constexpr size_t kMaskMetaRepXIdx = static_cast<size_t>(GRAVITY_CSS_URL_MAX) - 3U;
constexpr size_t kMaskMetaRepYIdx = static_cast<size_t>(GRAVITY_CSS_URL_MAX) - 2U;
constexpr size_t kMaskMetaFlagsIdx = static_cast<size_t>(GRAVITY_CSS_URL_MAX) - 1U;
constexpr char kMaskMetaSig0 = 'G';
constexpr char kMaskMetaSig1 = 'M';
constexpr uint8_t kMaskFlagSameSecondLayer = 1U << 0U;

void write_mask_meta_tail(char (&url_buf)[GRAVITY_CSS_URL_MAX],
                          GravityCssBgRepeatAxis rx,
                          GravityCssBgRepeatAxis ry,
                          uint8_t flags) noexcept {
    if (std::strlen(url_buf) >= kMaskMetaSig0Idx) return;
    url_buf[kMaskMetaSig0Idx] = kMaskMetaSig0;
    url_buf[kMaskMetaSig1Idx] = kMaskMetaSig1;
    url_buf[kMaskMetaRepXIdx] = static_cast<char>(static_cast<uint8_t>(rx));
    url_buf[kMaskMetaRepYIdx] = static_cast<char>(static_cast<uint8_t>(ry));
    url_buf[kMaskMetaFlagsIdx] = static_cast<char>(flags);
}

void read_mask_meta_tail(const char (&url_buf)[GRAVITY_CSS_URL_MAX],
                         GravityCssBgRepeatAxis& out_rx,
                         GravityCssBgRepeatAxis& out_ry,
                         uint8_t& out_flags) noexcept {
    out_rx = GRAVITY_BG_REPEAT_AXIS_INHERIT;
    out_ry = GRAVITY_BG_REPEAT_AXIS_INHERIT;
    out_flags = 0U;
    if (url_buf[kMaskMetaSig0Idx] == kMaskMetaSig0 && url_buf[kMaskMetaSig1Idx] == kMaskMetaSig1) {
        out_rx = static_cast<GravityCssBgRepeatAxis>(static_cast<uint8_t>(url_buf[kMaskMetaRepXIdx]));
        out_ry = static_cast<GravityCssBgRepeatAxis>(static_cast<uint8_t>(url_buf[kMaskMetaRepYIdx]));
        out_flags = static_cast<uint8_t>(url_buf[kMaskMetaFlagsIdx]);
    }
}

bool parse_clip_geometry_box_kw(std::string_view lw, GravityCssBoxArea& out_box) noexcept {
    if (lw == "border-box") { out_box = GRAVITY_BOX_AREA_BORDER_BOX; return true; }
    if (lw == "padding-box") { out_box = GRAVITY_BOX_AREA_PADDING_BOX; return true; }
    if (lw == "content-box") { out_box = GRAVITY_BOX_AREA_CONTENT_BOX; return true; }
    if (lw == "margin-box") { out_box = kClipPathMarginBoxArea; return true; }
    if (lw == "fill-box") { out_box = GRAVITY_BOX_AREA_FILL_BOX; return true; }
    if (lw == "stroke-box") { out_box = GRAVITY_BOX_AREA_STROKE_BOX; return true; }
    if (lw == "view-box") { out_box = GRAVITY_BOX_AREA_VIEW_BOX; return true; }
    return false;
}

struct ClipAffineCoord {
    float pct_frac = 0.0F; /* fraction of basis (e.g. 0.5 for 50%) */
    float px = 0.0F;
};

bool parse_clip_affine_length(const std::vector<Token>& toks,
                              const GravityCssCalcContext& calc_ctx,
                              const CssFontMetricHint& font_hint,
                              ClipAffineCoord& out) {
    out = ClipAffineCoord{};
    if (toks.empty()) return false;
    GravityCssCalcContext cctx = calc_ctx;
    cctx.percentage_basis_px = -1.0F;
    GravityCssLength lv{};
    bool is_def = false;
    if (!parse_length_or_deferred_calc(toks, cctx, false, lv, is_def, &font_hint)) {
        return false;
    }
    if (lv.unit == GRAVITY_LEN_PX) {
        out.pct_frac = 0.0F;
        out.px = std::isfinite(lv.value) ? lv.value : 0.0F;
        return true;
    }
    if (lv.unit == GRAVITY_LEN_PERCENT) {
        out.pct_frac = std::isfinite(lv.value) ? (lv.value / kGradFullPct) : 0.0F;
        out.px = 0.0F;
        return true;
    }
    if (lv.unit == GRAVITY_LEN_CALC) {
        out.pct_frac = std::isfinite(lv.percent) ? (lv.percent / kGradFullPct) : 0.0F;
        out.px = std::isfinite(lv.value) ? lv.value : 0.0F;
        return true;
    }
    return false;
}

bool parse_clip_position(const std::vector<std::vector<Token>>& pos_parts,
                         const GravityCssCalcContext& calc_ctx,
                         const CssFontMetricHint& font_hint,
                         ClipAffineCoord& out_x,
                         ClipAffineCoord& out_y) {
    out_x = ClipAffineCoord{kClipDefaultCenterFrac, 0.0F};
    out_y = ClipAffineCoord{kClipDefaultCenterFrac, 0.0F};
    if (pos_parts.empty() || pos_parts.size() > 4U) return false;
    auto is_kw = [](const std::vector<Token>& t, std::string& kw_out) -> bool {
        if (t.size() == 1U && t[0].kind == TokenKind::Ident) {
            kw_out = ascii_lower(t[0].text);
            return kw_out == "left" || kw_out == "right" || kw_out == "top" ||
                   kw_out == "bottom" || kw_out == "center";
        }
        return false;
    };
    auto is_h = [](std::string_view k) noexcept { return k == "left" || k == "right"; };
    auto is_v = [](std::string_view k) noexcept { return k == "top" || k == "bottom"; };
    auto kw_coord = [](std::string_view k) noexcept -> ClipAffineCoord {
        if (k == "left" || k == "top") return ClipAffineCoord{0.0F, 0.0F};
        if (k == "right" || k == "bottom") return ClipAffineCoord{1.0F, 0.0F};
        return ClipAffineCoord{kClipDefaultCenterFrac, 0.0F};
    };
    auto apply_edge_offset = [](std::string_view edge, const ClipAffineCoord& off) noexcept -> ClipAffineCoord {
        if (edge == "right" || edge == "bottom") {
            return ClipAffineCoord{1.0F - off.pct_frac, -off.px};
        }
        return off;
    };

    if (pos_parts.size() == 1U) {
        std::string k0;
        if (is_kw(pos_parts[0], k0)) {
            if (is_v(k0)) out_y = kw_coord(k0);
            else out_x = kw_coord(k0);
            return true;
        }
        return parse_clip_affine_length(pos_parts[0], calc_ctx, font_hint, out_x);
    }
    if (pos_parts.size() == 2U) {
        std::string k0, k1;
        const bool w0 = is_kw(pos_parts[0], k0);
        const bool w1 = is_kw(pos_parts[1], k1);
        if (w0 && w1) {
            if ((is_h(k0) && is_h(k1)) || (is_v(k0) && is_v(k1))) return false;
            if (is_v(k0) || is_h(k1)) { out_y = kw_coord(k0); out_x = kw_coord(k1); }
            else { out_x = kw_coord(k0); out_y = kw_coord(k1); }
            return true;
        }
        if (w0) {
            if (is_v(k0)) return false;
            out_x = kw_coord(k0);
            return parse_clip_affine_length(pos_parts[1], calc_ctx, font_hint, out_y);
        }
        if (w1) {
            if (is_h(k1)) return false;
            out_y = kw_coord(k1);
            return parse_clip_affine_length(pos_parts[0], calc_ctx, font_hint, out_x);
        }
        return parse_clip_affine_length(pos_parts[0], calc_ctx, font_hint, out_x) &&
               parse_clip_affine_length(pos_parts[1], calc_ctx, font_hint, out_y);
    }
    /* 3- or 4-value <position> */
    bool set_x = false, set_y = false;
    for (size_t i = 0U; i < pos_parts.size(); ) {
        std::string kw;
        if (!is_kw(pos_parts[i], kw)) return false;
        const bool h = is_h(kw);
        const bool v = is_v(kw);
        if ((h && set_x) || (v && set_y)) return false;
        std::string next_kw;
        const bool has_off = (i + 1U < pos_parts.size()) && !is_kw(pos_parts[i + 1U], next_kw);
        if (has_off) {
            if (kw == "center") return false;
            ClipAffineCoord off{};
            if (!parse_clip_affine_length(pos_parts[i + 1U], calc_ctx, font_hint, off)) return false;
            if (h) { out_x = apply_edge_offset(kw, off); set_x = true; }
            else { out_y = apply_edge_offset(kw, off); set_y = true; }
            i += 2U;
        } else {
            if (h) { out_x = kw_coord(kw); set_x = true; }
            else if (v) { out_y = kw_coord(kw); set_y = true; }
            else {
                if (!set_x) { out_x = kw_coord(kw); set_x = true; }
                else if (!set_y) { out_y = kw_coord(kw); set_y = true; }
                else return false;
            }
            ++i;
        }
    }
    return true;
}

bool parse_clip_round_radii(const std::vector<std::vector<Token>>& rtoks,
                            const GravityCssCalcContext& calc_ctx,
                            const CssFontMetricHint& font_hint,
                            std::array<ClipAffineCoord, 4>& out_rx,
                            std::array<ClipAffineCoord, 4>& out_ry,
                            bool& out_any_nonzero) {
    out_any_nonzero = false;
    if (rtoks.empty()) return false;
    std::vector<std::vector<Token>> h_parts, v_parts;
    bool saw_slash = false;
    for (const auto& g : rtoks) {
        if (g.size() == 1U && g[0].kind == TokenKind::Delim && g[0].delim == '/') {
            if (saw_slash) return false;
            saw_slash = true;
            continue;
        }
        if (saw_slash) v_parts.push_back(g);
        else h_parts.push_back(g);
    }
    if (h_parts.empty() || h_parts.size() > 4U) return false;
    if (saw_slash && (v_parts.empty() || v_parts.size() > 4U)) return false;
    auto parse_quad = [&](const std::vector<std::vector<Token>>& src,
                          std::array<ClipAffineCoord, 4>& dst) -> bool {
        std::array<ClipAffineCoord, 4> tmp{};
        for (size_t i = 0U; i < src.size(); ++i) {
            if (!parse_clip_affine_length(src[i], calc_ctx, font_hint, tmp[i])) return false;
            if (tmp[i].pct_frac < 0.0F && tmp[i].px <= 0.0F) return false;
            if (tmp[i].px < 0.0F && tmp[i].pct_frac <= 0.0F) return false;
        }
        dst[0] = tmp[0];
        dst[1] = (src.size() >= 2U) ? tmp[1] : dst[0];
        dst[2] = (src.size() >= 3U) ? tmp[2] : dst[0];
        dst[3] = (src.size() >= 4U) ? tmp[3] : dst[1];
        return true;
    };
    if (!parse_quad(h_parts, out_rx)) return false;
    if (saw_slash) {
        if (!parse_quad(v_parts, out_ry)) return false;
    } else {
        out_ry = out_rx;
    }
    for (size_t i = 0U; i < 4U; ++i) {
        if (out_rx[i].pct_frac > 0.0F || out_rx[i].px > 0.0F ||
            out_ry[i].pct_frac > 0.0F || out_ry[i].px > 0.0F) {
            out_any_nonzero = true;
            break;
        }
    }
    return true;
}

struct FlattenedClipPathBuilder {
    GravityCssClipPath& cp;
    float cur_x = 0.0F;
    float cur_y = 0.0F;
    float start_x = 0.0F;
    float start_y = 0.0F;
    uint16_t sub_start = 0U;
    bool has_open_sub = false;

    void add_pt(float x, float y) noexcept {
        constexpr float kPathDedupEpsPx = 1.0e-3F;
        if (cp.path_point_count >= static_cast<uint16_t>(GRAVITY_CSS_CLIP_PATH_MAX_SEGMENTS)) return;
        if (cp.path_point_count > sub_start) {
            const float px = cp.path_xy[(cp.path_point_count - 1U) * 2U + 0U];
            const float py = cp.path_xy[(cp.path_point_count - 1U) * 2U + 1U];
            if (std::fabs(px - x) < kPathDedupEpsPx && std::fabs(py - y) < kPathDedupEpsPx) return;
        }
        cp.path_xy[cp.path_point_count * 2U + 0U] = x;
        cp.path_xy[cp.path_point_count * 2U + 1U] = y;
        ++cp.path_point_count;
    }

    void finish_subpath() noexcept {
        if (!has_open_sub) return;
        if (cp.path_point_count > sub_start + 2U &&
            cp.path_subpath_count < static_cast<uint8_t>(GRAVITY_CSS_CLIP_PATH_MAX_SUBPATHS)) {
            cp.path_subpath_ends[cp.path_subpath_count++] = cp.path_point_count;
        } else {
            cp.path_point_count = sub_start;
        }
        has_open_sub = false;
    }

    void move_to(float x, float y) noexcept {
        finish_subpath();
        sub_start = cp.path_point_count;
        has_open_sub = true;
        cur_x = start_x = x;
        cur_y = start_y = y;
        add_pt(x, y);
    }

    void line_to(float x, float y) noexcept {
        if (!has_open_sub) move_to(cur_x, cur_y);
        cur_x = x;
        cur_y = y;
        add_pt(x, y);
    }

    void quad_to(float cx, float cy, float x, float y) noexcept {
        if (!has_open_sub) move_to(cur_x, cur_y);
        const float x0 = cur_x, y0 = cur_y;
        constexpr int kSteps = 6;
        for (int s = 1; s <= kSteps; ++s) {
            const float t = static_cast<float>(s) / static_cast<float>(kSteps);
            const float mt = 1.0F - t;
            add_pt(mt * mt * x0 + 2.0F * mt * t * cx + t * t * x,
                   mt * mt * y0 + 2.0F * mt * t * cy + t * t * y);
        }
        cur_x = x;
        cur_y = y;
    }

    void cubic_to(float c1x, float c1y, float c2x, float c2y, float x, float y) noexcept {
        if (!has_open_sub) move_to(cur_x, cur_y);
        const float x0 = cur_x, y0 = cur_y;
        constexpr int kSteps = 8;
        for (int s = 1; s <= kSteps; ++s) {
            const float t = static_cast<float>(s) / static_cast<float>(kSteps);
            const float mt = 1.0F - t;
            const float mt2 = mt * mt;
            const float t2 = t * t;
            add_pt(mt2 * mt * x0 + 3.0F * mt2 * t * c1x + 3.0F * mt * t2 * c2x + t2 * t * x,
                   mt2 * mt * y0 + 3.0F * mt2 * t * c1y + 3.0F * mt * t2 * c2y + t2 * t * y);
        }
        cur_x = x;
        cur_y = y;
    }

    void arc_to(float rx_in, float ry_in, float x_rot_deg, bool large_arc, bool sweep,
                float x2, float y2) noexcept {
        if (!has_open_sub) move_to(cur_x, cur_y);
        const double x1 = static_cast<double>(cur_x);
        const double y1 = static_cast<double>(cur_y);
        const double ex = static_cast<double>(x2);
        const double ey = static_cast<double>(y2);
        constexpr double kArcChordMinPx = 1.0e-4;
        constexpr double kArcRadMinPx = 1.0e-5;
        constexpr double kArcHalfTurnDeg = 180.0;
        constexpr double kArcDenomEps = 1.0e-12;
        constexpr double kArcStepAngleDiv = 8.0; /* pi/8 = 22.5 deg max chord sweep per segment */
        constexpr int kArcMinSteps = 2;
        constexpr int kArcMaxSteps = 16;
        if (std::hypot(ex - x1, ey - y1) < kArcChordMinPx) return;
        double rx = std::fabs(static_cast<double>(rx_in));
        double ry = std::fabs(static_cast<double>(ry_in));
        if (rx < kArcRadMinPx || ry < kArcRadMinPx) { line_to(x2, y2); return; }
        /* SVG 2 §9.5.1 endpoint-to-center elliptical arc parameterization */
        constexpr double kPiD = 3.14159265358979323846;
        const double phi = static_cast<double>(x_rot_deg) * kPiD / kArcHalfTurnDeg;
        const double cphi = std::cos(phi);
        const double sphi = std::sin(phi);
        const double dx2 = 0.5 * (x1 - ex);
        const double dy2 = 0.5 * (y1 - ey);
        const double x1p = cphi * dx2 + sphi * dy2;
        const double y1p = -sphi * dx2 + cphi * dy2;
        const double lam = (x1p * x1p) / (rx * rx) + (y1p * y1p) / (ry * ry);
        if (lam > 1.0) {
            const double sc = std::sqrt(lam);
            rx *= sc;
            ry *= sc;
        }
        const double rx2 = rx * rx, ry2 = ry * ry;
        const double x1p2 = x1p * x1p, y1p2 = y1p * y1p;
        const double num = std::max(0.0, rx2 * ry2 - rx2 * y1p2 - ry2 * x1p2);
        const double den = std::max(kArcDenomEps, rx2 * y1p2 + ry2 * x1p2);
        const double coef = ((large_arc == sweep) ? -1.0 : 1.0) * std::sqrt(num / den);
        const double cxp = coef * (rx * y1p / ry);
        const double cyp = coef * (-ry * x1p / rx);
        const double cx = cphi * cxp - sphi * cyp + 0.5 * (x1 + ex);
        const double cy = sphi * cxp + cphi * cyp + 0.5 * (y1 + ey);
        auto vec_ang = [](double ux, double uy, double vx, double vy) noexcept -> double {
            constexpr double kVecLenEps = 1.0e-12;
            const double dot = ux * vx + uy * vy;
            const double len = std::max(kVecLenEps, std::hypot(ux, uy) * std::hypot(vx, vy));
            const double a = std::acos(std::clamp(dot / len, -1.0, 1.0));
            return (ux * vy - uy * vx < 0.0) ? -a : a;
        };
        const double vx1 = (x1p - cxp) / rx, vy1 = (y1p - cyp) / ry;
        const double vx2 = (-x1p - cxp) / rx, vy2 = (-y1p - cyp) / ry;
        const double theta1 = vec_ang(1.0, 0.0, vx1, vy1);
        double dtheta = vec_ang(vx1, vy1, vx2, vy2);
        if (!sweep && dtheta > 0.0) dtheta -= 2.0 * kPiD;
        else if (sweep && dtheta < 0.0) dtheta += 2.0 * kPiD;
        const int steps = std::clamp(
            static_cast<int>(std::ceil(std::fabs(dtheta) / (kPiD / kArcStepAngleDiv))),
            kArcMinSteps, kArcMaxSteps);
        for (int s = 1; s <= steps; ++s) {
            const double ang = theta1 + dtheta * (static_cast<double>(s) / static_cast<double>(steps));
            const double ca = std::cos(ang), sa = std::sin(ang);
            const double px = cphi * (rx * ca) - sphi * (ry * sa) + cx;
            const double py = sphi * (rx * ca) + cphi * (ry * sa) + cy;
            add_pt(static_cast<float>(px), static_cast<float>(py));
        }
        cur_x = x2;
        cur_y = y2;
    }

    void close_subpath() noexcept {
        cur_x = start_x;
        cur_y = start_y;
        finish_subpath();
    }
};

bool flatten_svg_path_string_into_clip(std::string_view d, float zoom_scale, GravityCssClipPath& cp) {
    FlattenedClipPathBuilder b{cp};
    size_t i = 0U;
    const size_t n = d.size();
    auto skip_ws_comma = [&]() noexcept {
        while (i < n && (d[i] == ' ' || d[i] == '\t' || d[i] == '\n' || d[i] == '\r' || d[i] == ',')) ++i;
    };
    auto read_num = [&](float& out_v) noexcept -> bool {
        skip_ws_comma();
        if (i >= n) return false;
        const size_t start = i;
        if (d[i] == '+' || d[i] == '-') ++i;
        bool digits = false;
        while (i < n && d[i] >= '0' && d[i] <= '9') { digits = true; ++i; }
        if (i < n && d[i] == '.') {
            ++i;
            while (i < n && d[i] >= '0' && d[i] <= '9') { digits = true; ++i; }
        }
        if (!digits) { i = start; return false; }
        if (i < n && (d[i] == 'e' || d[i] == 'E')) {
            const size_t exp_pos = i++;
            if (i < n && (d[i] == '+' || d[i] == '-')) ++i;
            bool ed = false;
            while (i < n && d[i] >= '0' && d[i] <= '9') { ed = true; ++i; }
            if (!ed) i = exp_pos;
        }
        constexpr size_t kPathNumBufCap = 64U;
        char buf[kPathNumBufCap]{};
        const size_t len = std::min(i - start, sizeof(buf) - 1U);
        std::memcpy(buf, d.data() + start, len);
        out_v = static_cast<float>(std::strtod(buf, nullptr));
        return std::isfinite(out_v);
    };
    auto read_flag = [&](bool& out_f) noexcept -> bool {
        skip_ws_comma();
        if (i >= n || (d[i] != '0' && d[i] != '1')) return false;
        out_f = (d[i++] == '1');
        return true;
    };

    char cmd = '\0';
    float last_cx = 0.0F, last_cy = 0.0F;
    char last_cmd = '\0';
    const float sc = (zoom_scale > 0.0F) ? zoom_scale : 1.0F;
    while (true) {
        skip_ws_comma();
        if (i >= n) break;
        const char ch = d[i];
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z')) {
            cmd = ch;
            ++i;
        } else if (cmd == '\0') {
            return false;
        }
        const bool rel = (cmd >= 'a' && cmd <= 'z');
        const char up = rel ? static_cast<char>(cmd - 'a' + 'A') : cmd;
        if (up == 'Z') {
            b.close_subpath();
            last_cmd = up;
            cmd = '\0';
            continue;
        }
        if (up == 'M' || up == 'L' || up == 'T') {
            float x = 0.0F, y = 0.0F;
            if (!read_num(x) || !read_num(y)) return false;
            x *= sc; y *= sc;
            if (rel) { x += b.cur_x; y += b.cur_y; }
            if (up == 'M') {
                b.move_to(x, y);
                cmd = rel ? 'l' : 'L';
            } else if (up == 'L') {
                b.line_to(x, y);
            } else {
                const float qx = (last_cmd == 'Q' || last_cmd == 'T') ? (2.0F * b.cur_x - last_cx) : b.cur_x;
                const float qy = (last_cmd == 'Q' || last_cmd == 'T') ? (2.0F * b.cur_y - last_cy) : b.cur_y;
                b.quad_to(qx, qy, x, y);
                last_cx = qx; last_cy = qy;
            }
            last_cmd = up;
        } else if (up == 'H' || up == 'V') {
            float v = 0.0F;
            if (!read_num(v)) return false;
            v *= sc;
            if (up == 'H') b.line_to(rel ? (b.cur_x + v) : v, b.cur_y);
            else b.line_to(b.cur_x, rel ? (b.cur_y + v) : v);
            last_cmd = up;
        } else if (up == 'Q') {
            float qx = 0.0F, qy = 0.0F, x = 0.0F, y = 0.0F;
            if (!read_num(qx) || !read_num(qy) || !read_num(x) || !read_num(y)) return false;
            qx *= sc; qy *= sc; x *= sc; y *= sc;
            if (rel) { qx += b.cur_x; qy += b.cur_y; x += b.cur_x; y += b.cur_y; }
            b.quad_to(qx, qy, x, y);
            last_cx = qx; last_cy = qy;
            last_cmd = up;
        } else if (up == 'C') {
            float c1x = 0.0F, c1y = 0.0F, c2x = 0.0F, c2y = 0.0F, x = 0.0F, y = 0.0F;
            if (!read_num(c1x) || !read_num(c1y) || !read_num(c2x) || !read_num(c2y) ||
                !read_num(x) || !read_num(y)) return false;
            c1x *= sc; c1y *= sc; c2x *= sc; c2y *= sc; x *= sc; y *= sc;
            if (rel) { c1x += b.cur_x; c1y += b.cur_y; c2x += b.cur_x; c2y += b.cur_y; x += b.cur_x; y += b.cur_y; }
            b.cubic_to(c1x, c1y, c2x, c2y, x, y);
            last_cx = c2x; last_cy = c2y;
            last_cmd = up;
        } else if (up == 'S') {
            float c2x = 0.0F, c2y = 0.0F, x = 0.0F, y = 0.0F;
            if (!read_num(c2x) || !read_num(c2y) || !read_num(x) || !read_num(y)) return false;
            c2x *= sc; c2y *= sc; x *= sc; y *= sc;
            if (rel) { c2x += b.cur_x; c2y += b.cur_y; x += b.cur_x; y += b.cur_y; }
            const float c1x = (last_cmd == 'C' || last_cmd == 'S') ? (2.0F * b.cur_x - last_cx) : b.cur_x;
            const float c1y = (last_cmd == 'C' || last_cmd == 'S') ? (2.0F * b.cur_y - last_cy) : b.cur_y;
            b.cubic_to(c1x, c1y, c2x, c2y, x, y);
            last_cx = c2x; last_cy = c2y;
            last_cmd = up;
        } else if (up == 'A') {
            float rx = 0.0F, ry = 0.0F, rot = 0.0F, x = 0.0F, y = 0.0F;
            bool la = false, sw = false;
            if (!read_num(rx) || !read_num(ry) || !read_num(rot) ||
                !read_flag(la) || !read_flag(sw) || !read_num(x) || !read_num(y)) return false;
            rx *= sc; ry *= sc; x *= sc; y *= sc;
            if (rel) { x += b.cur_x; y += b.cur_y; }
            b.arc_to(rx, ry, rot, la, sw, x, y);
            last_cmd = up;
        } else {
            return false;
        }
    }
    b.finish_subpath();
    return cp.path_subpath_count > 0U;
}

bool parse_clip_path_visual_fx(const std::vector<Token>& raw_tokens,
                               const GravityCssCalcContext& calc_ctx,
                               const CssFontMetricHint& font_hint,
                               const GravityComputedStyle& style,
                               GravityCssBoxSizing eff_box_sizing,
                               float effective_zoom,
                               GravityCssClipPath& out_cp,
                               const std::array<GravityStyleTree::BorderRadiusPair, 4>* corner_pairs = nullptr) {
    out_cp = GravityCssClipPath{};
    const auto toks = trim_ws_token_edges(raw_tokens);
    if (toks.empty()) return false;
    if (is_keyword_token(toks, "none")) return true;

    const auto groups = split_tokens_by_space(toks);
    if (groups.empty() || groups.size() > 2U) return false;

    GravityCssBoxArea ref_box = GRAVITY_BOX_AREA_BORDER_BOX;
    bool has_ref_box = false;
    bool is_half_border_box = false;
    const std::vector<Token>* shape_grp = nullptr;
    for (const auto& g : groups) {
        if (g.size() == 1U && g[0].kind == TokenKind::Ident) {
            const std::string lw = ascii_lower(g[0].text);
            if (lw == "half-border-box") {
                if (has_ref_box) return false;
                ref_box = GRAVITY_BOX_AREA_BORDER_BOX;
                has_ref_box = true;
                is_half_border_box = true;
                continue;
            }
            GravityCssBoxArea b{};
            if (parse_clip_geometry_box_kw(lw, b)) {
                if (has_ref_box) return false;
                ref_box = b;
                has_ref_box = true;
                continue;
            }
            return false;
        }
        if (g.size() >= 2U && g[0].kind == TokenKind::Function && g.back().kind == TokenKind::RightParen) {
            if (shape_grp != nullptr) return false;
            shape_grp = &g;
            continue;
        }
        return false;
    }

    const float hb_t = is_half_border_box && style.border_width.top.unit == GRAVITY_LEN_PX
                           ? (std::max(0.0F, style.border_width.top.value) * kClipHalfFactor)
                           : 0.0F;
    const float hb_r = is_half_border_box && style.border_width.right.unit == GRAVITY_LEN_PX
                           ? (std::max(0.0F, style.border_width.right.value) * kClipHalfFactor)
                           : 0.0F;
    const float hb_b = is_half_border_box && style.border_width.bottom.unit == GRAVITY_LEN_PX
                           ? (std::max(0.0F, style.border_width.bottom.value) * kClipHalfFactor)
                           : 0.0F;
    const float hb_l = is_half_border_box && style.border_width.left.unit == GRAVITY_LEN_PX
                           ? (std::max(0.0F, style.border_width.left.value) * kClipHalfFactor)
                           : 0.0F;

    out_cp.reference_box = ref_box;
    if (shape_grp == nullptr) {
        if (!has_ref_box) return false;
        if (is_half_border_box) {
            /* CSS Shapes 1 §2.2 / CSS Masking 1: half-border-box is inset by half each border width,
               with corner radii reduced by half the corresponding adjacent border width, clamped to 0. */
            out_cp.kind = GRAVITY_CLIP_PATH_INSET;
            out_cp.point_count = kClipExtParamsTag;
            out_cp.poly_xy[kClipInsetTopPctIdx] = 0.0F;    out_cp.poly_xy[kClipInsetTopPxIdx] = hb_t;
            out_cp.poly_xy[kClipInsetRightPctIdx] = 0.0F;  out_cp.poly_xy[kClipInsetRightPxIdx] = hb_r;
            out_cp.poly_xy[kClipInsetBottomPctIdx] = 0.0F; out_cp.poly_xy[kClipInsetBottomPxIdx] = hb_b;
            out_cp.poly_xy[kClipInsetLeftPctIdx] = 0.0F;   out_cp.poly_xy[kClipInsetLeftPxIdx] = hb_l;
            const float adj_h[4]{hb_l, hb_r, hb_r, hb_l};
            const float adj_v[4]{hb_t, hb_t, hb_b, hb_b};
            const float br_fallback[4]{
                style.border_radius.top_left, style.border_radius.top_right,
                style.border_radius.bottom_right, style.border_radius.bottom_left};
            bool any_r = false;
            for (size_t c = 0U; c < 4U; ++c) {
                float rh_pct = 0.0F, rh_px = br_fallback[c];
                float rv_pct = 0.0F, rv_px = br_fallback[c];
                if (corner_pairs != nullptr) {
                    const GravityCssLength& lh = (*corner_pairs)[c].horiz;
                    const GravityCssLength& lv = (*corner_pairs)[c].vert;
                    if (lh.unit == GRAVITY_LEN_PERCENT) { rh_pct = lh.value / kGradFullPct; rh_px = 0.0F; }
                    else if (lh.unit == GRAVITY_LEN_CALC) { rh_pct = lh.percent / kGradFullPct; rh_px = lh.value; }
                    else if (lh.unit == GRAVITY_LEN_PX) { rh_pct = 0.0F; rh_px = lh.value; }
                    if (lv.unit == GRAVITY_LEN_PERCENT) { rv_pct = lv.value / kGradFullPct; rv_px = 0.0F; }
                    else if (lv.unit == GRAVITY_LEN_CALC) { rv_pct = lv.percent / kGradFullPct; rv_px = lv.value; }
                    else if (lv.unit == GRAVITY_LEN_PX) { rv_pct = 0.0F; rv_px = lv.value; }
                }
                const float eff_rh_px = (rh_pct > 0.0F) ? (rh_px - adj_h[c]) : std::max(0.0F, rh_px - adj_h[c]);
                const float eff_rv_px = (rv_pct > 0.0F) ? (rv_px - adj_v[c]) : std::max(0.0F, rv_px - adj_v[c]);
                out_cp.poly_xy[kClipInsetRxBaseIdx + c * 2U + 0U] = rh_pct;
                out_cp.poly_xy[kClipInsetRxBaseIdx + c * 2U + 1U] = eff_rh_px;
                out_cp.poly_xy[kClipInsetRyBaseIdx + c * 2U + 0U] = rv_pct;
                out_cp.poly_xy[kClipInsetRyBaseIdx + c * 2U + 1U] = eff_rv_px;
                out_cp.inset_radii[c] = std::max(0.0F, eff_rh_px);
                if (rh_pct > 0.0F || eff_rh_px > 0.0F || rv_pct > 0.0F || eff_rv_px > 0.0F) {
                    any_r = true;
                }
            }
            out_cp.poly_xy[kClipInsetHasRadIdx] = any_r ? 1.0F : 0.0F;
            return true;
        }
        out_cp.kind = GRAVITY_CLIP_PATH_BOX_ONLY;
        return true;
    }

    auto resolve_shape_ref_box_px = [&](float& out_ref_w, float& out_ref_h) noexcept {
        const float bw = (style.width.unit == GRAVITY_LEN_PX && style.width.value > 0.0F) ? style.width.value : 0.0F;
        const float bh = (style.height.unit == GRAVITY_LEN_PX && style.height.value > 0.0F) ? style.height.value : 0.0F;
        const float pl = (style.padding.left.unit == GRAVITY_LEN_PX) ? style.padding.left.value : 0.0F;
        const float pr = (style.padding.right.unit == GRAVITY_LEN_PX) ? style.padding.right.value : 0.0F;
        const float pt = (style.padding.top.unit == GRAVITY_LEN_PX) ? style.padding.top.value : 0.0F;
        const float pb = (style.padding.bottom.unit == GRAVITY_LEN_PX) ? style.padding.bottom.value : 0.0F;
        const float bl = (style.border_width.left.unit == GRAVITY_LEN_PX) ? style.border_width.left.value : 0.0F;
        const float br = (style.border_width.right.unit == GRAVITY_LEN_PX) ? style.border_width.right.value : 0.0F;
        const float bt = (style.border_width.top.unit == GRAVITY_LEN_PX) ? style.border_width.top.value : 0.0F;
        const float bb = (style.border_width.bottom.unit == GRAVITY_LEN_PX) ? style.border_width.bottom.value : 0.0F;
        out_ref_w = bw;
        out_ref_h = bh;
        if (bw > 0.0F && bh > 0.0F) {
            const float pad_w = (eff_box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) ? std::max(0.0F, bw - bl - br) : (bw + pl + pr);
            const float pad_h = (eff_box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) ? std::max(0.0F, bh - bt - bb) : (bh + pt + pb);
            const float border_w = (eff_box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) ? bw : (bw + pl + pr + bl + br);
            const float border_h = (eff_box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) ? bh : (bh + pt + pb + bt + bb);
            const float content_w = std::max(0.0F, pad_w - pl - pr);
            const float content_h = std::max(0.0F, pad_h - pt - pb);
            if (is_half_border_box) {
                out_ref_w = std::max(0.0F, border_w - hb_l - hb_r);
                out_ref_h = std::max(0.0F, border_h - hb_t - hb_b);
            } else if (ref_box == GRAVITY_BOX_AREA_PADDING_BOX) { out_ref_w = pad_w; out_ref_h = pad_h; }
            else if (ref_box == GRAVITY_BOX_AREA_CONTENT_BOX) { out_ref_w = content_w; out_ref_h = content_h; }
            else { out_ref_w = border_w; out_ref_h = border_h; }
        }
    };

    const std::string fn = ascii_lower((*shape_grp)[0].text);
    std::vector<Token> inner(shape_grp->begin() + 1U, shape_grp->end() - 1U);

    if (fn == "inset" || fn == "rect" || fn == "xywh") {
        const auto parts = split_tokens_by_space(inner);
        std::vector<std::vector<Token>> edge_parts;
        std::vector<std::vector<Token>> round_parts;
        bool in_round = false;
        for (const auto& p : parts) {
            if (!in_round && p.size() == 1U && p[0].kind == TokenKind::Ident && ascii_lower(p[0].text) == "round") {
                in_round = true;
                continue;
            }
            if (in_round) round_parts.push_back(p);
            else edge_parts.push_back(p);
        }
        ClipAffineCoord top{}, right{}, bottom{}, left{};
        if (fn == "inset") {
            if (edge_parts.empty() || edge_parts.size() > 4U) return false;
            std::array<ClipAffineCoord, 4> e{};
            for (size_t k = 0U; k < edge_parts.size(); ++k) {
                if (!parse_clip_affine_length(edge_parts[k], calc_ctx, font_hint, e[k])) return false;
            }
            top = e[0];
            right = (edge_parts.size() >= 2U) ? e[1] : top;
            bottom = (edge_parts.size() >= 3U) ? e[2] : top;
            left = (edge_parts.size() >= 4U) ? e[3] : right;
        } else if (fn == "rect") {
            if (edge_parts.size() != 4U) return false;
            auto parse_rect_edge = [&](const std::vector<Token>& t, bool is_end, ClipAffineCoord& dst) -> bool {
                if (is_keyword_token(t, "auto")) {
                    dst = ClipAffineCoord{is_end ? 1.0F : 0.0F, 0.0F};
                    return true;
                }
                return parse_clip_affine_length(t, calc_ctx, font_hint, dst);
            };
            ClipAffineCoord rt{}, rr{}, rb{}, rl{};
            if (!parse_rect_edge(edge_parts[0], false, rt) || !parse_rect_edge(edge_parts[1], true, rr) ||
                !parse_rect_edge(edge_parts[2], true, rb) || !parse_rect_edge(edge_parts[3], false, rl)) {
                return false;
            }
            top = rt;
            left = rl;
            right = ClipAffineCoord{1.0F - rr.pct_frac, -rr.px};
            bottom = ClipAffineCoord{1.0F - rb.pct_frac, -rb.px};
        } else {
            /* xywh(x y w h) */
            if (edge_parts.size() != 4U) return false;
            ClipAffineCoord x{}, y{}, w{}, h{};
            if (!parse_clip_affine_length(edge_parts[0], calc_ctx, font_hint, x) ||
                !parse_clip_affine_length(edge_parts[1], calc_ctx, font_hint, y) ||
                !parse_clip_affine_length(edge_parts[2], calc_ctx, font_hint, w) ||
                !parse_clip_affine_length(edge_parts[3], calc_ctx, font_hint, h)) {
                return false;
            }
            if ((w.pct_frac < 0.0F && w.px <= 0.0F) || (w.px < 0.0F && w.pct_frac <= 0.0F) ||
                (h.pct_frac < 0.0F && h.px <= 0.0F) || (h.px < 0.0F && h.pct_frac <= 0.0F)) {
                return false;
            }
            left = x;
            top = y;
            right = ClipAffineCoord{1.0F - x.pct_frac - w.pct_frac, -(x.px + w.px)};
            bottom = ClipAffineCoord{1.0F - y.pct_frac - h.pct_frac, -(y.px + h.px)};
        }

        if (is_half_border_box) {
            top = ClipAffineCoord{top.pct_frac, hb_t + top.px - top.pct_frac * (hb_t + hb_b)};
            bottom = ClipAffineCoord{bottom.pct_frac, hb_b + bottom.px - bottom.pct_frac * (hb_t + hb_b)};
            left = ClipAffineCoord{left.pct_frac, hb_l + left.px - left.pct_frac * (hb_l + hb_r)};
            right = ClipAffineCoord{right.pct_frac, hb_r + right.px - right.pct_frac * (hb_l + hb_r)};
        }

        std::array<ClipAffineCoord, 4> rx{}, ry{};
        bool any_r = false;
        if (in_round) {
            if (!parse_clip_round_radii(round_parts, calc_ctx, font_hint, rx, ry, any_r)) return false;
            if (is_half_border_box) {
                for (size_t c = 0U; c < 4U; ++c) {
                    rx[c].px -= rx[c].pct_frac * (hb_l + hb_r);
                    ry[c].px -= ry[c].pct_frac * (hb_t + hb_b);
                }
            }
        }
        out_cp.kind = GRAVITY_CLIP_PATH_INSET;
        out_cp.point_count = kClipExtParamsTag;
        out_cp.poly_xy[0] = top.pct_frac;    out_cp.poly_xy[1] = top.px;
        out_cp.poly_xy[2] = right.pct_frac;  out_cp.poly_xy[3] = right.px;
        out_cp.poly_xy[4] = bottom.pct_frac; out_cp.poly_xy[5] = bottom.px;
        out_cp.poly_xy[6] = left.pct_frac;   out_cp.poly_xy[7] = left.px;
        for (size_t c = 0U; c < 4U; ++c) {
            out_cp.poly_xy[8U + c * 2U + 0U] = rx[c].pct_frac;
            out_cp.poly_xy[8U + c * 2U + 1U] = rx[c].px;
            out_cp.poly_xy[16U + c * 2U + 0U] = ry[c].pct_frac;
            out_cp.poly_xy[16U + c * 2U + 1U] = ry[c].px;
            out_cp.inset_radii[c] = rx[c].px;
        }
        out_cp.poly_xy[24] = any_r ? 1.0F : 0.0F;
        return true;
    }

    if (fn == "circle" || fn == "ellipse") {
        const auto parts = split_tokens_by_space(inner);
        std::vector<std::vector<Token>> rad_parts, pos_parts;
        bool in_at = false;
        for (const auto& p : parts) {
            if (!in_at && p.size() == 1U && p[0].kind == TokenKind::Ident && ascii_lower(p[0].text) == "at") {
                in_at = true;
                continue;
            }
            if (in_at) pos_parts.push_back(p);
            else rad_parts.push_back(p);
        }
        ClipAffineCoord cx{kClipDefaultCenterFrac, 0.0F};
        ClipAffineCoord cy{kClipDefaultCenterFrac, 0.0F};
        if (in_at && !parse_clip_position(pos_parts, calc_ctx, font_hint, cx, cy)) return false;

        auto parse_shape_radius = [&](const std::vector<Token>& t, float& out_mode, ClipAffineCoord& out_c) -> bool {
            out_mode = kClipRadModeExplicit;
            out_c = ClipAffineCoord{};
            if (t.size() == 1U && t[0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(t[0].text);
                if (lw == "closest-side") { out_mode = kClipRadModeClosestSide; return true; }
                if (lw == "farthest-side") { out_mode = kClipRadModeFarthestSide; return true; }
                if (lw == "closest-corner") { out_mode = kClipRadModeClosestCorner; return true; }
                if (lw == "farthest-corner") { out_mode = kClipRadModeFarthestCorner; return true; }
                return false;
            }
            if (!parse_clip_affine_length(t, calc_ctx, font_hint, out_c)) return false;
            if ((out_c.pct_frac < 0.0F && out_c.px <= 0.0F) || (out_c.px < 0.0F && out_c.pct_frac <= 0.0F)) {
                return false;
            }
            return true;
        };

        if (fn == "circle") {
            if (rad_parts.size() > 1U) return false;
            float rmode = kClipRadModeClosestSide;
            ClipAffineCoord rc{};
            if (rad_parts.size() == 1U && !parse_shape_radius(rad_parts[0], rmode, rc)) return false;
            out_cp.kind = GRAVITY_CLIP_PATH_CIRCLE;
            out_cp.point_count = kClipExtParamsTag;
            out_cp.poly_xy[0] = cx.pct_frac; out_cp.poly_xy[1] = cx.px;
            out_cp.poly_xy[2] = cy.pct_frac; out_cp.poly_xy[3] = cy.px;
            out_cp.poly_xy[4] = rmode;
            out_cp.poly_xy[5] = rc.pct_frac; out_cp.poly_xy[6] = rc.px;
            if (is_half_border_box) {
                out_cp.poly_xy[kClipHbTopIdx] = hb_t; out_cp.poly_xy[kClipHbRightIdx] = hb_r;
                out_cp.poly_xy[kClipHbBottomIdx] = hb_b; out_cp.poly_xy[kClipHbLeftIdx] = hb_l;
                out_cp.poly_xy[kClipHbFlagIdx] = kClipHalfBorderBoxFlag;
            }
            return true;
        }
        /* ellipse() */
        if (rad_parts.size() != 0U && rad_parts.size() != 2U) return false;
        float rx_mode = kClipRadModeClosestSide, ry_mode = kClipRadModeClosestSide;
        ClipAffineCoord rxc{}, ryc{};
        if (rad_parts.size() == 2U) {
            if (!parse_shape_radius(rad_parts[0], rx_mode, rxc) ||
                !parse_shape_radius(rad_parts[1], ry_mode, ryc)) {
                return false;
            }
        }
        out_cp.kind = GRAVITY_CLIP_PATH_ELLIPSE;
        out_cp.point_count = kClipExtParamsTag;
        out_cp.poly_xy[0] = cx.pct_frac; out_cp.poly_xy[1] = cx.px;
        out_cp.poly_xy[2] = cy.pct_frac; out_cp.poly_xy[3] = cy.px;
        out_cp.poly_xy[4] = rx_mode; out_cp.poly_xy[5] = rxc.pct_frac; out_cp.poly_xy[6] = rxc.px;
        out_cp.poly_xy[7] = ry_mode; out_cp.poly_xy[8] = ryc.pct_frac; out_cp.poly_xy[9] = ryc.px;
        if (is_half_border_box) {
            out_cp.poly_xy[kClipHbTopIdx] = hb_t; out_cp.poly_xy[kClipHbRightIdx] = hb_r;
            out_cp.poly_xy[kClipHbBottomIdx] = hb_b; out_cp.poly_xy[kClipHbLeftIdx] = hb_l;
            out_cp.poly_xy[kClipHbFlagIdx] = kClipHalfBorderBoxFlag;
        }
        return true;
    }

    if (fn == "polygon") {
        const auto args = split_tokens_by_comma(inner);
        if (args.empty()) return false;
        size_t start_arg = 0U;
        bool has_round = false;
        ClipAffineCoord round_rad{};
        {
            /* CSS Shapes 1 & 2 §3.1: optional [<fill-rule>]? [round <length>]? prelude before vertex list. */
            const auto p0 = split_tokens_by_space(args[0]);
            size_t pi = 0U;
            bool saw_fill = false;
            bool saw_round = false;
            bool ok_pre = true;
            while (pi < p0.size()) {
                if (!saw_fill && p0[pi].size() == 1U && p0[pi][0].kind == TokenKind::Ident) {
                    const std::string fr = ascii_lower(p0[pi][0].text);
                    if (fr == "evenodd") { out_cp.evenodd = true; saw_fill = true; ++pi; continue; }
                    if (fr == "nonzero") { out_cp.evenodd = false; saw_fill = true; ++pi; continue; }
                }
                if (!saw_round && p0[pi].size() == 1U && p0[pi][0].kind == TokenKind::Ident &&
                    ascii_lower(p0[pi][0].text) == "round" && pi + 1U < p0.size()) {
                    ClipAffineCoord rr{};
                    if (parse_clip_affine_length(p0[pi + 1U], calc_ctx, font_hint, rr) &&
                        !(rr.pct_frac < 0.0F && rr.px <= 0.0F) && !(rr.px < 0.0F && rr.pct_frac <= 0.0F)) {
                        round_rad = rr;
                        saw_round = true;
                        pi += 2U;
                        continue;
                    }
                    return false;
                }
                ok_pre = false;
                break;
            }
            if (ok_pre && (saw_fill || saw_round)) {
                start_arg = 1U;
                has_round = saw_round;
            }
        }
        constexpr size_t kMaxPolyVerts = static_cast<size_t>(GRAVITY_CSS_CLIP_PATH_MAX_SEGMENTS) / 2U;
        std::vector<std::pair<ClipAffineCoord, ClipAffineCoord>> verts;
        verts.reserve(args.size());
        for (size_t ai = start_arg; ai < args.size(); ++ai) {
            const auto pts = split_tokens_by_space(args[ai]);
            if (pts.size() != 2U) return false;
            ClipAffineCoord vx{}, vy{};
            if (!parse_clip_affine_length(pts[0], calc_ctx, font_hint, vx) ||
                !parse_clip_affine_length(pts[1], calc_ctx, font_hint, vy)) {
                return false;
            }
            if (is_half_border_box) {
                vx = ClipAffineCoord{vx.pct_frac, hb_l + vx.px - vx.pct_frac * (hb_l + hb_r)};
                vy = ClipAffineCoord{vy.pct_frac, hb_t + vy.px - vy.pct_frac * (hb_t + hb_b)};
            }
            verts.emplace_back(vx, vy);
        }
        if (verts.size() < 3U) return false;
        if (has_round) {
            float ref_w = 0.0F, ref_h = 0.0F;
            resolve_shape_ref_box_px(ref_w, ref_h);
            constexpr float kPolyMinEdgeEps = 1.0e-4F;
            constexpr double kPolyMinSinEps = 1.0e-5;
            /* CSS Shapes 2: an axis-aligned 4-vertex polygon(round R, ...) is geometrically
               identical to inset(t r b l round R); emit exact analytical rounded-box SDF. */
            if (verts.size() == 4U) {
                auto coord_eq = [&](const ClipAffineCoord& a, const ClipAffineCoord& b) noexcept -> bool {
                    return std::fabs(a.pct_frac - b.pct_frac) <= kPolyMinEdgeEps &&
                           std::fabs(a.px - b.px) <= kPolyMinEdgeEps;
                };
                const bool case_a =
                    coord_eq(verts[0].second, verts[1].second) &&
                    coord_eq(verts[1].first, verts[2].first) &&
                    coord_eq(verts[2].second, verts[3].second) &&
                    coord_eq(verts[3].first, verts[0].first);
                const bool case_b =
                    coord_eq(verts[0].first, verts[1].first) &&
                    coord_eq(verts[1].second, verts[2].second) &&
                    coord_eq(verts[2].first, verts[3].first) &&
                    coord_eq(verts[3].second, verts[0].second);
                if (case_a || case_b) {
                    const ClipAffineCoord xa = verts[0].first;
                    const ClipAffineCoord xb = case_a ? verts[1].first : verts[2].first;
                    const ClipAffineCoord ya = verts[0].second;
                    const ClipAffineCoord yb = case_a ? verts[2].second : verts[1].second;
                    const float box_w = is_half_border_box ? (ref_w + hb_l + hb_r) : ref_w;
                    const float box_h = is_half_border_box ? (ref_h + hb_t + hb_b) : ref_h;
                    auto order_axis = [&](const ClipAffineCoord& a, const ClipAffineCoord& b,
                                          float dim_px, ClipAffineCoord& out_lo,
                                          ClipAffineCoord& out_hi) noexcept -> bool {
                        if (coord_eq(a, b)) return false;
                        if (a.pct_frac <= b.pct_frac + kPolyMinEdgeEps && a.px <= b.px + kPolyMinEdgeEps) {
                            out_lo = a; out_hi = b; return true;
                        }
                        if (b.pct_frac <= a.pct_frac + kPolyMinEdgeEps && b.px <= a.px + kPolyMinEdgeEps) {
                            out_lo = b; out_hi = a; return true;
                        }
                        if (dim_px > 0.0F) {
                            const float va = a.pct_frac * dim_px + a.px;
                            const float vb = b.pct_frac * dim_px + b.px;
                            if (va <= vb) { out_lo = a; out_hi = b; }
                            else { out_lo = b; out_hi = a; }
                            return true;
                        }
                        return false;
                    };
                    ClipAffineCoord x_lo{}, x_hi{}, y_lo{}, y_hi{};
                    if (order_axis(xa, xb, box_w, x_lo, x_hi) && order_axis(ya, yb, box_h, y_lo, y_hi)) {
                        const ClipAffineCoord in_top = y_lo;
                        const ClipAffineCoord in_left = x_lo;
                        const ClipAffineCoord in_right{1.0F - x_hi.pct_frac, -x_hi.px};
                        const ClipAffineCoord in_bottom{1.0F - y_hi.pct_frac, -y_hi.px};
                        ClipAffineCoord cr = round_rad;
                        if (cr.pct_frac > 0.0F && ref_w > 0.0F && ref_h > 0.0F) {
                            cr = ClipAffineCoord{0.0F, std::max(0.0F, cr.pct_frac * std::min(ref_w, ref_h) + cr.px)};
                        }
                        const bool any_r = (cr.pct_frac > 0.0F || cr.px > 0.0F);
                        out_cp.kind = GRAVITY_CLIP_PATH_INSET;
                        out_cp.point_count = kClipExtParamsTag;
                        out_cp.poly_xy[kClipInsetTopPctIdx] = in_top.pct_frac;    out_cp.poly_xy[kClipInsetTopPxIdx] = in_top.px;
                        out_cp.poly_xy[kClipInsetRightPctIdx] = in_right.pct_frac;  out_cp.poly_xy[kClipInsetRightPxIdx] = in_right.px;
                        out_cp.poly_xy[kClipInsetBottomPctIdx] = in_bottom.pct_frac; out_cp.poly_xy[kClipInsetBottomPxIdx] = in_bottom.px;
                        out_cp.poly_xy[kClipInsetLeftPctIdx] = in_left.pct_frac;   out_cp.poly_xy[kClipInsetLeftPxIdx] = in_left.px;
                        for (size_t c = 0U; c < 4U; ++c) {
                            out_cp.poly_xy[kClipInsetRxBaseIdx + c * 2U + 0U] = cr.pct_frac;
                            out_cp.poly_xy[kClipInsetRxBaseIdx + c * 2U + 1U] = cr.px;
                            out_cp.poly_xy[kClipInsetRyBaseIdx + c * 2U + 0U] = cr.pct_frac;
                            out_cp.poly_xy[kClipInsetRyBaseIdx + c * 2U + 1U] = cr.px;
                            out_cp.inset_radii[c] = cr.px;
                        }
                        out_cp.poly_xy[kClipInsetHasRadIdx] = any_r ? 1.0F : 0.0F;
                        return true;
                    }
                }
            }
            const float box_w = is_half_border_box ? (ref_w + hb_l + hb_r) : ref_w;
            const float box_h = is_half_border_box ? (ref_h + hb_t + hb_b) : ref_h;
            const float r_px = std::max(0.0F, round_rad.pct_frac * std::min(ref_w, ref_h) + round_rad.px);
            if (r_px > kPolyMinEdgeEps && box_w > 0.0F && box_h > 0.0F) {
                const size_t n = verts.size();
                std::vector<std::pair<float, float>> pts_px(n);
                for (size_t i = 0U; i < n; ++i) {
                    pts_px[i] = {verts[i].first.pct_frac * box_w + verts[i].first.px,
                                 verts[i].second.pct_frac * box_h + verts[i].second.px};
                }
                out_cp.kind = GRAVITY_CLIP_PATH_PATH;
                FlattenedClipPathBuilder b{out_cp};
                bool started = false;
                for (size_t i = 0U; i < n; ++i) {
                    const auto [px, py] = pts_px[(i + n - 1U) % n];
                    const auto [cx, cy] = pts_px[i];
                    const auto [nx, ny] = pts_px[(i + 1U) % n];
                    const double v1x = static_cast<double>(px - cx);
                    const double v1y = static_cast<double>(py - cy);
                    const double v2x = static_cast<double>(nx - cx);
                    const double v2y = static_cast<double>(ny - cy);
                    const double l1 = std::hypot(v1x, v1y);
                    const double l2 = std::hypot(v2x, v2y);
                    if (l1 < static_cast<double>(kPolyMinEdgeEps) || l2 < static_cast<double>(kPolyMinEdgeEps)) {
                        if (!started) { b.move_to(cx, cy); started = true; }
                        else b.line_to(cx, cy);
                        continue;
                    }
                    const double u1x = v1x / l1, u1y = v1y / l1;
                    const double u2x = v2x / l2, u2y = v2y / l2;
                    const double dot = std::clamp(u1x * u2x + u1y * u2y, -1.0, 1.0);
                    const double cross = u1x * u2y - u1y * u2x;
                    const double half_ang = 0.5 * std::acos(dot);
                    const double tan_half = std::tan(half_ang);
                    if (std::fabs(cross) < kPolyMinSinEps || tan_half < kPolyMinSinEps) {
                        if (!started) { b.move_to(cx, cy); started = true; }
                        else b.line_to(cx, cy);
                        continue;
                    }
                    const double max_d = 0.5 * std::min(l1, l2);
                    const double d = std::min(static_cast<double>(r_px) / tan_half, max_d);
                    const float r_eff = static_cast<float>(d * tan_half);
                    const float in_x = static_cast<float>(static_cast<double>(cx) + u1x * d);
                    const float in_y = static_cast<float>(static_cast<double>(cy) + u1y * d);
                    const float out_x = static_cast<float>(static_cast<double>(cx) + u2x * d);
                    const float out_y = static_cast<float>(static_cast<double>(cy) + u2y * d);
                    if (!started) { b.move_to(in_x, in_y); started = true; }
                    else b.line_to(in_x, in_y);
                    const bool sweep_cw = (cross < 0.0);
                    b.arc_to(r_eff, r_eff, 0.0F, false, sweep_cw, out_x, out_y);
                }
                b.close_subpath();
                if (out_cp.path_subpath_count > 0U) return true;
            }
        }
        const size_t vcount = std::min(verts.size(), kMaxPolyVerts);
        for (size_t i = 0U; i < vcount; ++i) {
            out_cp.path_xy[i * 4U + 0U] = verts[i].first.pct_frac;
            out_cp.path_xy[i * 4U + 1U] = verts[i].first.px;
            out_cp.path_xy[i * 4U + 2U] = verts[i].second.pct_frac;
            out_cp.path_xy[i * 4U + 3U] = verts[i].second.px;
        }
        out_cp.kind = GRAVITY_CLIP_PATH_POLYGON;
        out_cp.point_count = static_cast<uint8_t>(vcount);
        out_cp.path_point_count = static_cast<uint16_t>(vcount);
        return true;
    }

    if (fn == "path") {
        const auto args = split_tokens_by_comma(inner);
        if (args.empty() || args.size() > 2U) return false;
        size_t str_arg = 0U;
        if (args.size() == 2U) {
            const auto a0 = trim_ws_token_edges(args[0]);
            if (a0.size() != 1U || a0[0].kind != TokenKind::Ident) return false;
            const std::string fr = ascii_lower(a0[0].text);
            if (fr == "evenodd") out_cp.evenodd = true;
            else if (fr == "nonzero") out_cp.evenodd = false;
            else return false;
            str_arg = 1U;
        }
        const auto sa = trim_ws_token_edges(args[str_arg]);
        if (sa.size() != 1U || sa[0].kind != TokenKind::String) return false;
        out_cp.kind = GRAVITY_CLIP_PATH_PATH;
        return flatten_svg_path_string_into_clip(sa[0].text, effective_zoom, out_cp);
    }

    if (fn == "shape") {
        /* CSS Shapes 2 §3.1: shape([nonzero|evenodd] from <pos>, <shape-command>#) */
        const auto args = split_tokens_by_comma(inner);
        if (args.size() < 2U) return false;
        float ref_w = 0.0F, ref_h = 0.0F;
        resolve_shape_ref_box_px(ref_w, ref_h);
        const float orig_off_x = is_half_border_box ? hb_l : 0.0F;
        const float orig_off_y = is_half_border_box ? hb_t : 0.0F;
        auto eval_x = [&](const ClipAffineCoord& c) noexcept { return c.pct_frac * ref_w + c.px; };
        auto eval_y = [&](const ClipAffineCoord& c) noexcept { return c.pct_frac * ref_h + c.px; };
        auto abs_x = [&](const ClipAffineCoord& c) noexcept { return orig_off_x + eval_x(c); };
        auto abs_y = [&](const ClipAffineCoord& c) noexcept { return orig_off_y + eval_y(c); };

        const auto head = split_tokens_by_space(args[0]);
        size_t hi = 0U;
        if (hi < head.size() && head[hi].size() == 1U && head[hi][0].kind == TokenKind::Ident) {
            const std::string kw = ascii_lower(head[hi][0].text);
            if (kw == "evenodd") { out_cp.evenodd = true; ++hi; }
            else if (kw == "nonzero") { out_cp.evenodd = false; ++hi; }
        }
        if (hi >= head.size() || !is_keyword_token(head[hi], "from")) return false;
        ++hi;
        std::vector<std::vector<Token>> from_pos(head.begin() + static_cast<std::ptrdiff_t>(hi), head.end());
        ClipAffineCoord fx{}, fy{};
        if (!parse_clip_position(from_pos, calc_ctx, font_hint, fx, fy)) return false;

        out_cp.kind = GRAVITY_CLIP_PATH_PATH;
        FlattenedClipPathBuilder b{out_cp};
        b.move_to(abs_x(fx), abs_y(fy));

        enum class ShapeLastCurve : uint8_t { None, Quad, Cubic };
        ShapeLastCurve last_curve = ShapeLastCurve::None;
        float last_cx = b.cur_x;
        float last_cy = b.cur_y;

        auto parse_hv_val = [&](const std::vector<Token>& t, bool is_x, bool is_rel, float& out_v) -> bool {
            if (t.size() == 1U && t[0].kind == TokenKind::Ident) {
                const std::string kw = ascii_lower(t[0].text);
                if (is_rel) return false;
                if (kw == "center") { out_v = (is_x ? orig_off_x : orig_off_y) + kClipDefaultCenterFrac * (is_x ? ref_w : ref_h); return true; }
                if (is_x && (kw == "left" || kw == "x-start")) { out_v = orig_off_x; return true; }
                if (is_x && (kw == "right" || kw == "x-end")) { out_v = orig_off_x + ref_w; return true; }
                if (!is_x && (kw == "top" || kw == "y-start")) { out_v = orig_off_y; return true; }
                if (!is_x && (kw == "bottom" || kw == "y-end")) { out_v = orig_off_y + ref_h; return true; }
                return false;
            }
            ClipAffineCoord c{};
            if (!parse_clip_affine_length(t, calc_ctx, font_hint, c)) return false;
            out_v = is_rel ? (is_x ? eval_x(c) : eval_y(c)) : (is_x ? abs_x(c) : abs_y(c));
            return true;
        };

        /* CSS Shapes 2 §3.1: <control-point> = <position> | <coordinate-pair> [from [start|end|origin]]? */
        auto parse_shape_control_point = [&](const std::vector<std::vector<Token>>& cp_toks,
                                             bool default_rel,
                                             float seg_sx, float seg_sy,
                                             float seg_ex, float seg_ey,
                                             float& out_px, float& out_py) -> bool {
            if (cp_toks.empty()) return false;
            enum class CpOrigin : uint8_t { Start, End, Origin };
            CpOrigin orig = default_rel ? CpOrigin::Start : CpOrigin::Origin;
            bool explicit_from = false;
            size_t coord_end = cp_toks.size();
            if (cp_toks.size() >= 3U &&
                cp_toks[cp_toks.size() - 2U].size() == 1U &&
                cp_toks[cp_toks.size() - 2U][0].kind == TokenKind::Ident &&
                ascii_lower(cp_toks[cp_toks.size() - 2U][0].text) == "from" &&
                cp_toks.back().size() == 1U && cp_toks.back()[0].kind == TokenKind::Ident) {
                const std::string okw = ascii_lower(cp_toks.back()[0].text);
                if (okw == "start") orig = CpOrigin::Start;
                else if (okw == "end") orig = CpOrigin::End;
                else if (okw == "origin") orig = CpOrigin::Origin;
                else return false;
                explicit_from = true;
                coord_end = cp_toks.size() - 2U;
            }
            std::vector<std::vector<Token>> coords(cp_toks.begin(),
                                                   cp_toks.begin() + static_cast<std::ptrdiff_t>(coord_end));
            ClipAffineCoord cx{}, cy{};
            if (!explicit_from && orig == CpOrigin::Origin) {
                if (!parse_clip_position(coords, calc_ctx, font_hint, cx, cy)) return false;
                out_px = abs_x(cx);
                out_py = abs_y(cy);
                return true;
            }
            if (coords.size() != 2U || !parse_clip_affine_length(coords[0], calc_ctx, font_hint, cx) ||
                !parse_clip_affine_length(coords[1], calc_ctx, font_hint, cy)) {
                return false;
            }
            if (orig == CpOrigin::Start) {
                out_px = seg_sx + eval_x(cx);
                out_py = seg_sy + eval_y(cy);
            } else if (orig == CpOrigin::End) {
                out_px = seg_ex + eval_x(cx);
                out_py = seg_ey + eval_y(cy);
            } else {
                out_px = abs_x(cx);
                out_py = abs_y(cy);
            }
            return true;
        };

        for (size_t ai = 1U; ai < args.size(); ++ai) {
            const auto ws = split_tokens_by_space(args[ai]);
            if (ws.empty() || ws[0].size() != 1U || ws[0][0].kind != TokenKind::Ident) return false;
            const std::string cmd = ascii_lower(ws[0][0].text);
            if (cmd == "close") {
                b.close_subpath();
                last_curve = ShapeLastCurve::None;
                continue;
            }
            if (ws.size() < 3U || ws[1].size() != 1U || ws[1][0].kind != TokenKind::Ident) return false;
            const std::string mode = ascii_lower(ws[1][0].text);
            const bool is_rel = (mode == "by");
            if (!is_rel && mode != "to") return false;
            if (cmd == "hline" && ws.size() == 3U) {
                float v = 0.0F;
                if (!parse_hv_val(ws[2], true, is_rel, v)) return false;
                b.line_to(is_rel ? (b.cur_x + v) : v, b.cur_y);
                last_curve = ShapeLastCurve::None;
            } else if (cmd == "vline" && ws.size() == 3U) {
                float v = 0.0F;
                if (!parse_hv_val(ws[2], false, is_rel, v)) return false;
                b.line_to(b.cur_x, is_rel ? (b.cur_y + v) : v);
                last_curve = ShapeLastCurve::None;
            } else if ((cmd == "line" || cmd == "move") && ws.size() >= 3U) {
                std::vector<std::vector<Token>> pp(ws.begin() + 2U, ws.end());
                ClipAffineCoord px{}, py{};
                if (is_rel) {
                    if (pp.size() != 2U || !parse_clip_affine_length(pp[0], calc_ctx, font_hint, px) ||
                        !parse_clip_affine_length(pp[1], calc_ctx, font_hint, py)) return false;
                    const float nx = b.cur_x + eval_x(px);
                    const float ny = b.cur_y + eval_y(py);
                    if (cmd == "move") b.move_to(nx, ny);
                    else b.line_to(nx, ny);
                } else {
                    if (!parse_clip_position(pp, calc_ctx, font_hint, px, py)) return false;
                    if (cmd == "move") b.move_to(abs_x(px), abs_y(py));
                    else b.line_to(abs_x(px), abs_y(py));
                }
                last_curve = ShapeLastCurve::None;
            } else if (cmd == "curve") {
                size_t wi = 2U;
                while (wi < ws.size() && !(ws[wi].size() == 1U && ws[wi][0].kind == TokenKind::Ident && ascii_lower(ws[wi][0].text) == "with")) ++wi;
                if (wi <= 2U || wi + 1U >= ws.size()) return false;
                ClipAffineCoord ex{}, ey{};
                std::vector<std::vector<Token>> ep(ws.begin() + 2U, ws.begin() + static_cast<std::ptrdiff_t>(wi));
                if (is_rel) {
                    if (ep.size() != 2U || !parse_clip_affine_length(ep[0], calc_ctx, font_hint, ex) ||
                        !parse_clip_affine_length(ep[1], calc_ctx, font_hint, ey)) return false;
                } else if (!parse_clip_position(ep, calc_ctx, font_hint, ex, ey)) return false;
                const float sx = b.cur_x;
                const float sy = b.cur_y;
                const float x2 = is_rel ? (sx + eval_x(ex)) : abs_x(ex);
                const float y2 = is_rel ? (sy + eval_y(ey)) : abs_y(ey);
                size_t sl = wi + 1U;
                while (sl < ws.size() && !(ws[sl].size() == 1U && ws[sl][0].kind == TokenKind::Delim && ws[sl][0].delim == '/')) ++sl;
                std::vector<std::vector<Token>> cp1(ws.begin() + static_cast<std::ptrdiff_t>(wi + 1U), ws.begin() + static_cast<std::ptrdiff_t>(sl));
                float p1x = 0.0F, p1y = 0.0F;
                if (!parse_shape_control_point(cp1, is_rel, sx, sy, x2, y2, p1x, p1y)) return false;
                if (sl < ws.size()) {
                    std::vector<std::vector<Token>> cp2(ws.begin() + static_cast<std::ptrdiff_t>(sl + 1U), ws.end());
                    float p2x = 0.0F, p2y = 0.0F;
                    if (!parse_shape_control_point(cp2, is_rel, sx, sy, x2, y2, p2x, p2y)) return false;
                    b.cubic_to(p1x, p1y, p2x, p2y, x2, y2);
                    last_cx = p2x;
                    last_cy = p2y;
                    last_curve = ShapeLastCurve::Cubic;
                } else {
                    b.quad_to(p1x, p1y, x2, y2);
                    last_cx = p1x;
                    last_cy = p1y;
                    last_curve = ShapeLastCurve::Quad;
                }
            } else if (cmd == "smooth") {
                size_t wi = 2U;
                while (wi < ws.size() && !(ws[wi].size() == 1U && ws[wi][0].kind == TokenKind::Ident && ascii_lower(ws[wi][0].text) == "with")) ++wi;
                if (wi <= 2U) return false;
                ClipAffineCoord ex{}, ey{};
                std::vector<std::vector<Token>> ep(ws.begin() + 2U, ws.begin() + static_cast<std::ptrdiff_t>(wi));
                if (is_rel) {
                    if (ep.size() != 2U || !parse_clip_affine_length(ep[0], calc_ctx, font_hint, ex) ||
                        !parse_clip_affine_length(ep[1], calc_ctx, font_hint, ey)) return false;
                } else if (!parse_clip_position(ep, calc_ctx, font_hint, ex, ey)) return false;
                const float sx = b.cur_x;
                const float sy = b.cur_y;
                const float x2 = is_rel ? (sx + eval_x(ex)) : abs_x(ex);
                const float y2 = is_rel ? (sy + eval_y(ey)) : abs_y(ey);
                if (wi < ws.size()) {
                    if (wi + 1U >= ws.size()) return false;
                    std::vector<std::vector<Token>> cp2(ws.begin() + static_cast<std::ptrdiff_t>(wi + 1U), ws.end());
                    float p2x = 0.0F, p2y = 0.0F;
                    if (!parse_shape_control_point(cp2, is_rel, sx, sy, x2, y2, p2x, p2y)) return false;
                    const float c1x = (last_curve == ShapeLastCurve::Cubic) ? (2.0F * sx - last_cx) : sx;
                    const float c1y = (last_curve == ShapeLastCurve::Cubic) ? (2.0F * sy - last_cy) : sy;
                    b.cubic_to(c1x, c1y, p2x, p2y, x2, y2);
                    last_cx = p2x;
                    last_cy = p2y;
                    last_curve = ShapeLastCurve::Cubic;
                } else {
                    const float qx = (last_curve == ShapeLastCurve::Quad) ? (2.0F * sx - last_cx) : sx;
                    const float qy = (last_curve == ShapeLastCurve::Quad) ? (2.0F * sy - last_cy) : sy;
                    b.quad_to(qx, qy, x2, y2);
                    last_cx = qx;
                    last_cy = qy;
                    last_curve = ShapeLastCurve::Quad;
                }
            } else if (cmd == "arc") {
                size_t of_i = 2U;
                while (of_i < ws.size() && !(ws[of_i].size() == 1U && ws[of_i][0].kind == TokenKind::Ident && ascii_lower(ws[of_i][0].text) == "of")) ++of_i;
                if (of_i <= 2U || of_i + 1U >= ws.size()) return false;
                ClipAffineCoord ex{}, ey{};
                std::vector<std::vector<Token>> ep(ws.begin() + 2U, ws.begin() + static_cast<std::ptrdiff_t>(of_i));
                if (is_rel) {
                    if (ep.size() != 2U || !parse_clip_affine_length(ep[0], calc_ctx, font_hint, ex) ||
                        !parse_clip_affine_length(ep[1], calc_ctx, font_hint, ey)) return false;
                } else if (!parse_clip_position(ep, calc_ctx, font_hint, ex, ey)) return false;
                ClipAffineCoord rx{}, ry{};
                size_t ri = of_i + 1U;
                if (!parse_clip_affine_length(ws[ri++], calc_ctx, font_hint, rx)) return false;
                bool single_radius = true;
                ry = rx;
                if (ri < ws.size()) {
                    ClipAffineCoord tmp_ry{};
                    if (parse_clip_affine_length(ws[ri], calc_ctx, font_hint, tmp_ry)) {
                        ry = tmp_ry;
                        single_radius = false;
                        ++ri;
                    }
                }
                bool sweep = false, large_arc = false;
                float rot_deg = 0.0F;
                while (ri < ws.size()) {
                    if (ws[ri].size() == 1U && ws[ri][0].kind == TokenKind::Ident) {
                        const std::string kw = ascii_lower(ws[ri][0].text);
                        if (kw == "cw") { sweep = true; ++ri; continue; }
                        if (kw == "ccw") { sweep = false; ++ri; continue; }
                        if (kw == "large") { large_arc = true; ++ri; continue; }
                        if (kw == "small") { large_arc = false; ++ri; continue; }
                        if (kw == "rotate" && ri + 1U < ws.size()) {
                            double rd = 0.0;
                            if (evaluate_angle_calc_deg(ws[ri + 1U], 0U, ws[ri + 1U].size(), calc_ctx, rd)) {
                                rot_deg = static_cast<float>(rd);
                                ri += 2U;
                                continue;
                            }
                        }
                    }
                    return false;
                }
                const float x2 = is_rel ? (b.cur_x + eval_x(ex)) : abs_x(ex);
                const float y2 = is_rel ? (b.cur_y + eval_y(ey)) : abs_y(ey);
                /* CSS Shapes 2 §3.1: single-radius arc percentage resolves against normalized diagonal
                   hypot(ref_w, ref_h) / sqrt(2) and sets both rx and ry equally. */
                if (single_radius) {
                    const float diag_basis = std::hypot(ref_w, ref_h) / kClipSqrt2;
                    const float r_px = rx.pct_frac * diag_basis + rx.px;
                    b.arc_to(r_px, r_px, rot_deg, large_arc, sweep, x2, y2);
                } else {
                    b.arc_to(eval_x(rx), eval_y(ry), rot_deg, large_arc, sweep, x2, y2);
                }
                last_curve = ShapeLastCurve::None;
            } else {
                return false;
            }
        }
        b.finish_subpath();
        return out_cp.path_subpath_count > 0U;
    }

    return false;
}

/* CSS Backgrounds 3 §7.1: strict box-shadow parser validating exclusive `none` vs `<shadow>#`,
   2..4 contiguous lengths (non-negative blur), optional `inset`, CSS Color 4/5 color, and
   tracking which shadow slots depend on `currentcolor` (explicit or omitted) for `inherit`. */
bool parse_box_shadow_visual_fx(const std::vector<Token>& raw_tokens,
                                const CssColorValue& current_color_val,
                                GravityCssColor current_color_u8,
                                bool prefers_dark,
                                const GravityCssCalcContext& elem_ctx,
                                const CssFontMetricHint& font_hint,
                                GravityCssBoxShadow& out_first,
                                bool& out_first_inset,
                                uint8_t& out_extra_count,
                                GravityCssBoxShadow* out_extra,
                                bool* out_extra_inset,
                                uint32_t& out_cc_mask,
                                std::array<std::vector<Token>, static_cast<size_t>(GRAVITY_CSS_MAX_SHADOWS) + 1U>& out_cc_toks) {
    out_first = GravityCssBoxShadow{};
    out_first_inset = false;
    out_extra_count = 0U;
    out_cc_mask = 0U;
    for (auto& vt : out_cc_toks) vt.clear();

    const auto toks = trim_ws_token_edges(raw_tokens);
    if (toks.empty()) return false;
    if (is_keyword_token(toks, "none")) return true;

    const auto items = split_tokens_by_comma(toks);
    if (items.empty()) return false;
    constexpr size_t kMaxAllShadows = static_cast<size_t>(GRAVITY_CSS_MAX_SHADOWS) + 1U;
    size_t idx = 0U;
    for (const auto& raw_item : items) {
        const auto parts = split_tokens_by_space(raw_item);
        if (parts.empty()) return false;
        std::array<float, 4> dims{0.0F, 0.0F, 0.0F, 0.0F};
        size_t dim_count = 0U;
        bool in_lengths = false;
        bool done_lengths = false;
        bool is_inset = false;
        bool has_col = false;
        bool col_uses_cc = false;
        std::vector<Token> col_toks;
        GravityCssColor col = current_color_u8;

        for (const auto& grp : parts) {
            if (grp.empty()) continue;
            if (grp.size() == 1U && grp[0].kind == TokenKind::Ident &&
                ascii_lower(grp[0].text) == "inset") {
                if (is_inset) return false;
                if (in_lengths) done_lengths = true;
                is_inset = true;
                continue;
            }
            GravityCssLength lv{};
            if (!done_lengths && dim_count < dims.size() &&
                parse_length_from_tokens(grp, elem_ctx, false, lv, &font_hint) &&
                lv.unit == GRAVITY_LEN_PX && std::isfinite(lv.value)) {
                dims[dim_count++] = lv.value;
                in_lengths = true;
                continue;
            }
            if (in_lengths) done_lengths = true;
            if (!has_col) {
                CssColorValue cv{};
                GravityCssColor legacy_c{};
                if (parse_css_color_value(grp, current_color_val, prefers_dark, cv, &elem_ctx)) {
                    col = css_color_to_u8(cv);
                    has_col = true;
                    if (tokens_contain_currentcolor(grp)) {
                        col_uses_cc = true;
                        col_toks = grp;
                    }
                    continue;
                }
                if (parse_color_with_scheme(grp, current_color_u8, prefers_dark, legacy_c, &elem_ctx)) {
                    col = legacy_c;
                    has_col = true;
                    if (tokens_contain_currentcolor(grp)) {
                        col_uses_cc = true;
                        col_toks = grp;
                    }
                    continue;
                }
            }
            return false;
        }
        /* CSS Backgrounds 3 §7.1: 2..4 lengths required; negative blur radius (3rd length) is invalid. */
        if (dim_count < 2U || (dim_count >= 3U && dims[2] < 0.0F)) return false;
        if (!has_col) {
            col = current_color_u8;
            col_uses_cc = true;
        }
        const GravityCssBoxShadow sh{true, dims[0], dims[1], dims[2], dims[3], col};
        if (idx < kMaxAllShadows && col_uses_cc) {
            out_cc_mask |= (1U << idx);
            out_cc_toks[idx] = std::move(col_toks);
        }
        if (idx == 0U) {
            out_first = sh;
            out_first_inset = is_inset;
        } else if (out_extra != nullptr && out_extra_inset != nullptr &&
                   out_extra_count < static_cast<uint8_t>(GRAVITY_CSS_MAX_SHADOWS)) {
            out_extra[out_extra_count] = sh;
            out_extra_inset[out_extra_count] = is_inset;
            ++out_extra_count;
        }
        ++idx;
    }
    return idx > 0U;
}

} /* namespace */

std::string format_css_color_srgb(GravityCssColor c) {
    std::string s;
    if (c.a == static_cast<uint8_t>(kCssAlphaChannelMax)) {
        s.append("rgb(");
        s.append(std::to_string(c.r));
        s.append(", ");
        s.append(std::to_string(c.g));
        s.append(", ");
        s.append(std::to_string(c.b));
        s.push_back(')');
        return s;
    }
    s.append("rgba(");
    s.append(std::to_string(c.r));
    s.append(", ");
    s.append(std::to_string(c.g));
    s.append(", ");
    s.append(std::to_string(c.b));
    s.append(", ");
    const double av = static_cast<double>(c.a) / kCssAlphaChannelMax;
    const double a2 = std::round(av * 100.0) / 100.0;
    const double a3 = std::round(av * 1000.0) / 1000.0;
    double rv = std::round(av * kCssAlphaRoundScale) / kCssAlphaRoundScale;
    if (std::lround(a2 * kCssAlphaChannelMax) == static_cast<long>(c.a)) rv = a2;
    else if (std::lround(a3 * kCssAlphaChannelMax) == static_cast<long>(c.a)) rv = a3;
    if (std::abs(rv - std::round(rv)) < kCssAlphaIntEps) {
        s.append(std::to_string(static_cast<long long>(std::llround(rv))));
    } else {
        char buf[kCssAlphaBufCap];
        const int n = std::snprintf(buf, sizeof(buf), "%.6g", rv);
        if (n > 0) s.append(buf, static_cast<size_t>(n));
    }
    s.push_back(')');
    return s;
}


bool expand_visual_fx_shorthand(PropMap& map,
                                const std::string& name_lower,
                                const std::vector<Token>& resolved_tokens,
                                const CascadeKey& key) {
    if (name_lower == "border-width") {
        push_quad_edges(map, "border", "-width", key, split_tokens_by_space(resolved_tokens));
        return true;
    }
    if (name_lower == "border-style") {
        push_quad_edges(map, "border", "-style", key, split_tokens_by_space(resolved_tokens));
        return true;
    }
    if (name_lower == "border-color") {
        push_quad_edges(map, "border", "-color", key, split_tokens_by_space(resolved_tokens));
        return true;
    }
    if (name_lower == "outline") {
        if (is_css_wide_kw_toks(resolved_tokens)) {
            push_candidate(map, "outline-width", key, resolved_tokens);
            push_candidate(map, "outline-style", key, resolved_tokens);
            push_candidate(map, "outline-color", key, resolved_tokens);
            return true;
        }
        std::vector<Token> wt, st, ct;
        extract_line_box_parts(resolved_tokens, wt, st, ct, true);
        if (!wt.empty() || !st.empty() || !ct.empty()) {
            push_candidate(map, "outline-width", key, wt.empty() ? make_ident_toks("medium") : wt);
            push_candidate(map, "outline-style", key, st.empty() ? make_ident_toks("none") : st);
            push_candidate(map, "outline-color", key, ct.empty() ? make_ident_toks("currentcolor") : ct);
        }
        return true;
    }
    if (name_lower == "border" || name_lower == "border-top" || name_lower == "border-right" ||
        name_lower == "border-bottom" || name_lower == "border-left" ||
        name_lower == "border-inline" || name_lower == "border-block" ||
        name_lower == "border-inline-start" || name_lower == "border-inline-end" ||
        name_lower == "border-block-start" || name_lower == "border-block-end") {
        if (is_css_wide_kw_toks(resolved_tokens)) {
            auto emit_kw_side = [&](const std::string& side_prefix) {
                push_candidate(map, side_prefix + "-width", key, resolved_tokens);
                push_candidate(map, side_prefix + "-style", key, resolved_tokens);
                push_candidate(map, side_prefix + "-color", key, resolved_tokens);
            };
            if (name_lower == "border") {
                push_quad_edges(map, "border", "-width", key, {resolved_tokens});
                push_quad_edges(map, "border", "-style", key, {resolved_tokens});
                push_quad_edges(map, "border", "-color", key, {resolved_tokens});
            } else if (name_lower == "border-inline") {
                emit_kw_side("border-inline-start");
                emit_kw_side("border-inline-end");
            } else if (name_lower == "border-block") {
                emit_kw_side("border-block-start");
                emit_kw_side("border-block-end");
            } else {
                emit_kw_side(name_lower);
            }
            return true;
        }
        std::vector<Token> width_toks, style_toks, color_toks;
        extract_line_box_parts(resolved_tokens, width_toks, style_toks, color_toks, false);
        if (width_toks.empty() && style_toks.empty() && color_toks.empty()) {
            return true;
        }
        if (width_toks.empty()) width_toks = make_ident_toks("medium");
        if (style_toks.empty()) style_toks = make_ident_toks("none");
        if (color_toks.empty()) color_toks = make_ident_toks("currentcolor");
        auto emit_side = [&](const std::string& side_prefix) {
            push_candidate(map, side_prefix + "-width", key, width_toks);
            push_candidate(map, side_prefix + "-style", key, style_toks);
            push_candidate(map, side_prefix + "-color", key, color_toks);
        };
        if (name_lower == "border") {
            push_quad_edges(map, "border", "-width", key, {width_toks});
            push_quad_edges(map, "border", "-style", key, {style_toks});
            push_quad_edges(map, "border", "-color", key, {color_toks});
        } else if (name_lower == "border-inline") {
            emit_side("border-inline-start");
            emit_side("border-inline-end");
        } else if (name_lower == "border-block") {
            emit_side("border-block-start");
            emit_side("border-block-end");
        } else {
            emit_side(name_lower);
        }
        return true;
    }
    if (name_lower == "border-inline-width" || name_lower == "border-inline-style" ||
        name_lower == "border-inline-color") {
        const std::string suf = name_lower.substr(13U); /* -width / -style / -color */
        const auto parts = split_tokens_by_space(resolved_tokens);
        if (parts.size() >= 1U) {
            push_candidate(map, "border-inline-start" + suf, key, parts[0]);
            push_candidate(map, "border-inline-end" + suf, key, (parts.size() >= 2U) ? parts[1] : parts[0]);
        }
        return true;
    }
    if (name_lower == "border-block-width" || name_lower == "border-block-style" ||
        name_lower == "border-block-color") {
        const std::string suf = name_lower.substr(12U);
        const auto parts = split_tokens_by_space(resolved_tokens);
        if (parts.size() >= 1U) {
            push_candidate(map, "border-block-start" + suf, key, parts[0]);
            push_candidate(map, "border-block-end" + suf, key, (parts.size() >= 2U) ? parts[1] : parts[0]);
        }
        return true;
    }
    if (name_lower == "border-radius") {
        std::vector<Token> left_toks, right_toks;
        bool saw_slash = false;
        size_t pd = 0U;
        for (const Token& tk : resolved_tokens) {
            if (tk.kind == TokenKind::Function || tk.kind == TokenKind::LeftParen) ++pd;
            else if (tk.kind == TokenKind::RightParen && pd > 0U) --pd;
            if (pd == 0U && tk.kind == TokenKind::Delim && tk.delim == '/') {
                if (saw_slash) return true;
                saw_slash = true;
            } else if (saw_slash) {
                right_toks.push_back(tk);
            } else {
                left_toks.push_back(tk);
            }
        }
        const auto hparts = split_tokens_by_space(left_toks);
        const auto vparts = saw_slash ? split_tokens_by_space(right_toks) : hparts;
        if (hparts.size() >= 1U && hparts.size() <= 4U &&
            vparts.size() >= 1U && vparts.size() <= 4U) {
            auto pick = [](const std::vector<std::vector<Token>>& p, size_t idx) -> const std::vector<Token>& {
                const size_t n = p.size();
                if (idx == 0U) return p[0];
                if (idx == 1U) return (n >= 2U) ? p[1] : p[0];
                if (idx == 2U) return (n >= 3U) ? p[2] : p[0];
                return (n == 4U) ? p[3] : ((n >= 2U) ? p[1] : p[0]);
            };
            static constexpr const char* kCornerNames[4] = {
                "border-top-left-radius", "border-top-right-radius",
                "border-bottom-right-radius", "border-bottom-left-radius"
            };
            const Token sp_tok{TokenKind::Whitespace, " ", {}, 0.0, false, false, '\0'};
            for (size_t ci = 0U; ci < 4U; ++ci) {
                std::vector<Token> merged = pick(hparts, ci);
                merged.push_back(sp_tok);
                const auto& vp = pick(vparts, ci);
                merged.insert(merged.end(), vp.begin(), vp.end());
                push_candidate(map, kCornerNames[ci], key, merged);
            }
        }
        return true;
    }
    if (name_lower == "-webkit-mask-image") {
        push_candidate(map, "mask-image", key, resolved_tokens);
        return true;
    }
    if (name_lower == "-webkit-mask-size") {
        push_candidate(map, "mask-size", key, resolved_tokens);
        return true;
    }
    if (name_lower == "-webkit-mask-position") {
        push_candidate(map, "mask-position", key, resolved_tokens);
        return true;
    }
    if (name_lower == "-webkit-mask-repeat") {
        push_candidate(map, "mask-repeat", key, resolved_tokens);
        return true;
    }
    if (name_lower == "mask" || name_lower == "-webkit-mask") {
        /* CSS Masking 1 §7.14: expand mask shorthand into image, position, size, repeat, origin, clip, mode, composite. */
        if (is_css_wide_kw_toks(resolved_tokens)) {
            push_candidate(map, "mask-image", key, resolved_tokens);
            push_candidate(map, "mask-position", key, resolved_tokens);
            push_candidate(map, "mask-size", key, resolved_tokens);
            push_candidate(map, "mask-repeat", key, resolved_tokens);
            push_candidate(map, "mask-origin", key, resolved_tokens);
            push_candidate(map, "mask-clip", key, resolved_tokens);
            push_candidate(map, "mask-mode", key, resolved_tokens);
            push_candidate(map, "mask-composite", key, resolved_tokens);
            return true;
        }
        const std::vector<Token> init_tok = make_ident_toks("initial");
        const Token sp_tok{TokenKind::Whitespace, " ", {}, 0.0, false, false, '\0'};
        const Token comma_tok{TokenKind::Comma, ",", {}, 0.0, false, false, '\0'};
        const auto layers = split_tokens_by_comma(resolved_tokens);
        std::vector<Token> img_all, pos_all, size_all, rep_all, orig_all, clip_all, mode_all, comp_all;
        auto append_layer = [&](std::vector<Token>& dst, const std::vector<Token>& src, const char* def_kw) {
            if (!dst.empty()) dst.push_back(comma_tok);
            if (!src.empty()) dst.insert(dst.end(), src.begin(), src.end());
            else dst.push_back(Token{TokenKind::Ident, def_kw, {}, 0.0, false, false, '\0'});
        };
        auto append_grp = [&](std::vector<Token>& dst, const std::vector<Token>& grp) {
            if (!dst.empty()) dst.push_back(sp_tok);
            dst.insert(dst.end(), grp.begin(), grp.end());
        };
        for (const auto& layer : layers) {
            const auto parts = split_tokens_by_space(layer);
            std::vector<Token> img_t, pos_t, size_t, rep_t, orig_t, clip_t, mode_t, comp_t;
            bool after_slash = false;
            int box_count = 0;
            for (const auto& grp : parts) {
                if (grp.empty()) continue;
                if (grp.size() == 1U && grp[0].kind == TokenKind::Delim && grp[0].delim == '/') {
                    after_slash = true;
                    continue;
                }
                std::string dummy_u;
                if (tokens_look_like_bg_image(grp, dummy_u)) {
                    img_t = grp;
                    after_slash = false;
                    continue;
                }
                if (grp.size() == 1U && grp[0].kind == TokenKind::Ident) {
                    const std::string lw = ascii_lower(grp[0].text);
                    if (lw == "none") { img_t = grp; after_slash = false; continue; }
                    if (lw == "repeat" || lw == "no-repeat" || lw == "repeat-x" || lw == "repeat-y" ||
                        lw == "space" || lw == "round") {
                        append_grp(rep_t, grp);
                        after_slash = false;
                        continue;
                    }
                    if (lw == "cover" || lw == "contain") {
                        size_t = grp;
                        after_slash = false;
                        continue;
                    }
                    if (lw == "no-clip") {
                        clip_t = grp;
                        after_slash = false;
                        continue;
                    }
                    if (lw == "border-box" || lw == "padding-box" || lw == "content-box" ||
                        lw == "fill-box" || lw == "stroke-box" || lw == "view-box") {
                        if (box_count == 0) { orig_t = grp; clip_t = grp; }
                        else { clip_t = grp; }
                        ++box_count;
                        after_slash = false;
                        continue;
                    }
                    if (lw == "add" || lw == "subtract" || lw == "intersect" || lw == "exclude") {
                        comp_t = grp;
                        after_slash = false;
                        continue;
                    }
                    if (lw == "alpha" || lw == "luminance" || lw == "match-source") {
                        mode_t = grp;
                        after_slash = false;
                        continue;
                    }
                    if (lw == "left" || lw == "right" || lw == "top" || lw == "bottom" || lw == "center") {
                        append_grp(pos_t, grp);
                        continue;
                    }
                    if (after_slash && lw == "auto") {
                        append_grp(size_t, grp);
                        continue;
                    }
                }
                if (after_slash) {
                    append_grp(size_t, grp);
                } else if (grp[0].kind == TokenKind::Dimension || grp[0].kind == TokenKind::Percentage ||
                           grp[0].kind == TokenKind::Number || grp[0].kind == TokenKind::Function) {
                    append_grp(pos_t, grp);
                }
            }
            append_layer(img_all, img_t, "none");
            append_layer(pos_all, pos_t, "center");
            append_layer(size_all, size_t, "auto");
            append_layer(rep_all, rep_t, "repeat");
            append_layer(orig_all, orig_t, "border-box");
            append_layer(clip_all, clip_t, "border-box");
            append_layer(mode_all, mode_t, "match-source");
            append_layer(comp_all, comp_t, "add");
        }
        push_candidate(map, "mask-image", key, img_all.empty() ? init_tok : img_all);
        push_candidate(map, "mask-repeat", key, rep_all.empty() ? init_tok : rep_all);
        push_candidate(map, "mask-position", key, pos_all.empty() ? init_tok : pos_all);
        push_candidate(map, "mask-size", key, size_all.empty() ? init_tok : size_all);
        push_candidate(map, "mask-origin", key, orig_all.empty() ? init_tok : orig_all);
        push_candidate(map, "mask-clip", key, clip_all.empty() ? init_tok : clip_all);
        push_candidate(map, "mask-mode", key, mode_all.empty() ? init_tok : mode_all);
        push_candidate(map, "mask-composite", key, comp_all.empty() ? init_tok : comp_all);
        return true;
    }
    if (name_lower == "-webkit-mask-image") { push_candidate(map, "mask-image", key, resolved_tokens); return true; }
    if (name_lower == "-webkit-mask-repeat") { push_candidate(map, "mask-repeat", key, resolved_tokens); return true; }
    if (name_lower == "-webkit-mask-position") { push_candidate(map, "mask-position", key, resolved_tokens); return true; }
    if (name_lower == "-webkit-mask-size") { push_candidate(map, "mask-size", key, resolved_tokens); return true; }
    if (name_lower == "-webkit-mask-origin") { push_candidate(map, "mask-origin", key, resolved_tokens); return true; }
    if (name_lower == "-webkit-mask-clip") { push_candidate(map, "mask-clip", key, resolved_tokens); return true; }
    if (name_lower == "-webkit-mask-mode") { push_candidate(map, "mask-mode", key, resolved_tokens); return true; }
    if (name_lower == "-webkit-mask-composite") { push_candidate(map, "mask-composite", key, resolved_tokens); return true; }
    if (name_lower == "-webkit-background-clip") {
        push_candidate(map, "background-clip", key, resolved_tokens);
        return true;
    }
    if (name_lower == "-webkit-background-origin") {
        push_candidate(map, "background-origin", key, resolved_tokens);
        return true;
    }
    if (name_lower == "border-image") {
        /* CSS Backgrounds 3 §6.6: border-image shorthand */
        if (is_css_wide_kw_toks(resolved_tokens)) {
            push_candidate(map, "border-image-source", key, resolved_tokens);
            push_candidate(map, "border-image-slice", key, resolved_tokens);
            push_candidate(map, "border-image-width", key, resolved_tokens);
            push_candidate(map, "border-image-outset", key, resolved_tokens);
            push_candidate(map, "border-image-repeat", key, resolved_tokens);
            return true;
        }
        const std::vector<Token> init_tok = make_ident_toks("initial");
        const Token sp_tok{TokenKind::Whitespace, " ", {}, 0.0, false, false, '\0'};
        const auto parts = split_tokens_by_space(resolved_tokens);
        std::vector<Token> src_toks, slice_toks, width_toks, outset_toks, rep_toks;
        int slash_stage = 0; /* 0 = slice, 1 = width, 2 = outset */
        bool saw_any = false;
        auto append_grp = [&](std::vector<Token>& dst, const std::vector<Token>& grp) {
            if (!dst.empty()) dst.push_back(sp_tok);
            dst.insert(dst.end(), grp.begin(), grp.end());
        };
        for (const auto& grp : parts) {
            if (grp.empty()) continue;
            if (grp.size() == 1U && grp[0].kind == TokenKind::Delim && grp[0].delim == '/') {
                ++slash_stage;
                continue;
            }
            std::string dummy_u;
            if (tokens_look_like_bg_image(grp, dummy_u)) {
                src_toks = grp;
                slash_stage = 0;
                saw_any = true;
                continue;
            }
            if (grp.size() == 1U && grp[0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(grp[0].text);
                if (lw == "none") {
                    src_toks = grp;
                    slash_stage = 0;
                    saw_any = true;
                    continue;
                }
                if (lw == "fill") {
                    append_grp(slice_toks, grp);
                    saw_any = true;
                    continue;
                }
                GravityCssBorderImageRepeat dummy_r{};
                if (parse_border_image_repeat_kw(lw, dummy_r)) {
                    append_grp(rep_toks, grp);
                    slash_stage = 0;
                    saw_any = true;
                    continue;
                }
                if (lw == "auto" && slash_stage == 1) {
                    append_grp(width_toks, grp);
                    saw_any = true;
                    continue;
                }
            }
            if (slash_stage == 0) {
                append_grp(slice_toks, grp);
                saw_any = true;
            } else if (slash_stage == 1) {
                append_grp(width_toks, grp);
                saw_any = true;
            } else if (slash_stage == 2) {
                append_grp(outset_toks, grp);
                saw_any = true;
            }
        }
        if (saw_any) {
            push_candidate(map, "border-image-source", key, src_toks.empty() ? init_tok : src_toks);
            push_candidate(map, "border-image-slice", key, slice_toks.empty() ? init_tok : slice_toks);
            push_candidate(map, "border-image-width", key, width_toks.empty() ? init_tok : width_toks);
            push_candidate(map, "border-image-outset", key, outset_toks.empty() ? init_tok : outset_toks);
            push_candidate(map, "border-image-repeat", key, rep_toks.empty() ? init_tok : rep_toks);
        }
        return true;
    }
    if (name_lower == "background") {
        if (is_css_wide_kw_toks(resolved_tokens)) {
            push_candidate(map, "background-clip", key, resolved_tokens);
            push_candidate(map, "background-origin", key, resolved_tokens);
            push_candidate(map, "background-color", key, resolved_tokens);
            push_candidate(map, "background-image", key, resolved_tokens);
            push_candidate(map, "background-position", key, resolved_tokens);
            push_candidate(map, "background-repeat", key, resolved_tokens);
            push_candidate(map, "background-size", key, resolved_tokens);
            return true;
        }
        const std::vector<Token> init_tok = make_ident_toks("initial");
        const Token sp_tok{TokenKind::Whitespace, " ", {}, 0.0, false, false, '\0'};
        const Token comma_tok{TokenKind::Comma, ",", {}, 0.0, false, false, '\0'};
        const auto raw_layers = split_tokens_by_comma(resolved_tokens);
        if (raw_layers.empty()) return true;

        std::vector<Token> all_img, all_pos, all_size, all_rep, all_origin, all_clip, final_color;
        bool any_layer_ok = false;
        bool saw_color = false;
        bool saw_pos = false;
        bool saw_size = false;
        bool saw_rep = false;
        bool saw_origin = false;
        bool saw_clip = false;

        auto append_comma = [&](std::vector<Token>& dst, const std::vector<Token>& item, size_t li) {
            if (li > 0U) {
                dst.push_back(comma_tok);
                dst.push_back(sp_tok);
            }
            dst.insert(dst.end(), item.begin(), item.end());
        };
        auto append_sp = [&](std::vector<Token>& dst, const std::vector<Token>& grp) {
            if (!dst.empty()) dst.push_back(sp_tok);
            dst.insert(dst.end(), grp.begin(), grp.end());
        };

        for (size_t li = 0U; li < raw_layers.size(); ++li) {
            const auto parts = split_tokens_by_space(raw_layers[li]);
            std::vector<Token> l_img, l_pos, l_size, l_rep;
            std::vector<std::vector<Token>> l_boxes;
            bool after_slash = false;
            bool layer_has_tok = false;
            for (const auto& grp : parts) {
                if (grp.empty()) continue;
                if (grp.size() == 1U && grp[0].kind == TokenKind::Delim && grp[0].delim == '/') {
                    after_slash = true;
                    continue;
                }
                std::string grp_url;
                if (tokens_look_like_bg_image(grp, grp_url)) {
                    l_img = grp;
                    after_slash = false;
                    layer_has_tok = true;
                    continue;
                }
                if (grp.size() == 1U && grp[0].kind == TokenKind::Ident) {
                    const std::string lw = ascii_lower(grp[0].text);
                    if (lw == "none") {
                        l_img = grp;
                        after_slash = false;
                        layer_has_tok = true;
                        continue;
                    }
                    if (lw == "scroll" || lw == "fixed" || lw == "local") {
                        after_slash = false;
                        layer_has_tok = true;
                        continue;
                    }
                    if (lw == "border-box" || lw == "padding-box" || lw == "content-box" ||
                        lw == "text" || lw == "border-area") {
                        l_boxes.push_back(grp);
                        after_slash = false;
                        layer_has_tok = true;
                        continue;
                    }
                    if (lw == "repeat" || lw == "no-repeat" || lw == "repeat-x" || lw == "repeat-y" ||
                        lw == "round" || lw == "space") {
                        append_sp(l_rep, grp);
                        after_slash = false;
                        layer_has_tok = true;
                        continue;
                    }
                    if (after_slash && (lw == "cover" || lw == "contain" || lw == "auto")) {
                        append_sp(l_size, grp);
                        layer_has_tok = true;
                        continue;
                    }
                    if (lw == "left" || lw == "right" || lw == "top" || lw == "bottom" || lw == "center") {
                        append_sp(l_pos, grp);
                        layer_has_tok = true;
                        continue;
                    }
                }
                if (after_slash) {
                    append_sp(l_size, grp);
                    layer_has_tok = true;
                    continue;
                }
                GravityCssColor dummy{};
                CssColorValue dummy_cv{};
                constexpr GravityCssColor kProbeBlack{0U, 0U, 0U, static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX)};
                if (li + 1U == raw_layers.size() &&
                    (parse_css_color_value(grp, css_color_from_u8(kProbeBlack), false, dummy_cv) ||
                     parse_color_from_tokens(grp, kProbeBlack, dummy))) {
                    final_color = grp;
                    saw_color = true;
                    layer_has_tok = true;
                    continue;
                }
                if (grp[0].kind == TokenKind::Dimension || grp[0].kind == TokenKind::Percentage ||
                    grp[0].kind == TokenKind::Number ||
                    (grp[0].kind == TokenKind::Function && is_css_math_function_name(ascii_lower(grp[0].text)))) {
                    append_sp(l_pos, grp);
                    layer_has_tok = true;
                    continue;
                }
            }
            if (!layer_has_tok) continue;
            any_layer_ok = true;
            append_comma(all_img, l_img.empty() ? make_ident_toks("none") : l_img, li);
            if (!l_pos.empty()) saw_pos = true;
            append_comma(all_pos, l_pos.empty() ? make_ident_toks("left") : l_pos, li);
            if (!l_size.empty()) saw_size = true;
            append_comma(all_size, l_size.empty() ? make_ident_toks("auto") : l_size, li);
            if (!l_rep.empty()) saw_rep = true;
            append_comma(all_rep, l_rep.empty() ? make_ident_toks("repeat") : l_rep, li);
            if (l_boxes.size() == 1U) {
                const std::string b0 = ascii_lower(l_boxes[0][0].text);
                if (b0 == "text" || b0 == "border-area") {
                    append_comma(all_origin, make_ident_toks("padding-box"), li);
                    append_comma(all_clip, l_boxes[0], li);
                    saw_clip = true;
                } else {
                    append_comma(all_origin, l_boxes[0], li);
                    append_comma(all_clip, l_boxes[0], li);
                    saw_origin = true;
                    saw_clip = true;
                }
            } else if (l_boxes.size() >= 2U) {
                append_comma(all_origin, l_boxes[0], li);
                append_comma(all_clip, l_boxes[1], li);
                saw_origin = true;
                saw_clip = true;
            } else {
                append_comma(all_origin, make_ident_toks("padding-box"), li);
                append_comma(all_clip, make_ident_toks("border-box"), li);
            }
        }
        if (any_layer_ok) {
            push_candidate(map, "background-color", key, saw_color ? final_color : init_tok);
            push_candidate(map, "background-image", key, all_img.empty() ? init_tok : all_img);
            push_candidate(map, "background-position", key, saw_pos ? all_pos : init_tok);
            push_candidate(map, "background-size", key, saw_size ? all_size : init_tok);
            push_candidate(map, "background-repeat", key, saw_rep ? all_rep : init_tok);
            push_candidate(map, "background-origin", key, saw_origin ? all_origin : init_tok);
            push_candidate(map, "background-clip", key, saw_clip ? all_clip : init_tok);
        }
        return true;
    }
    return false;
}

void apply_visual_fx_color_scheme_and_color(CascadeApplyContext& ctx) {
    PropMap& prop_map = ctx.prop_map;
    const GravityComputedStyle& parent_style = ctx.parent_style;
    const GravityComputedStyleExt& parent_ext = ctx.parent_ext;
    const GravityComputedStyle& initial_style = ctx.initial_style;
    const GravityComputedStyleExt& initial_ext = ctx.initial_ext;
    const GravityCssResolveOptions& opts = ctx.opts;
    GravityComputedStyle& style = ctx.style;
    GravityComputedStyleExt& ext = ctx.ext;
    const GravityCssCalcContext& font_prop_ctx = ctx.font_prop_ctx;
    const GravityStyleTree::ExtraCssValues& parent_extra_vals = ctx.parent_extra_vals;
    GravityStyleTree::ExtraCssValues& extra_vals = ctx.extra_vals;

    /* CSS Color Adjust 1 §2.2 / CSS Color 5 §2.1: resolve `color-scheme` BEFORE color properties
       so `light-dark()` and system colors honor the element's own used color scheme. */
    if (auto it = prop_map.find("color-scheme"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("color-scheme", true, w);
        if (mode == 1) {
            ext.color_scheme_flags = parent_ext.color_scheme_flags;
            if (const auto pit = parent_extra_vals.extra_ser_props.find("color-scheme");
                pit != parent_extra_vals.extra_ser_props.end()) {
                extra_vals.extra_ser_props["color-scheme"] = pit->second;
            }
        } else if (mode == 2) {
            ext.color_scheme_flags = initial_ext.color_scheme_flags;
        } else {
            uint8_t cf = 0U;
            bool saw_only = false;
            std::string ser;
            for (const Token& tk : w->tokens) {
                if (tk.kind != TokenKind::Ident) continue;
                const std::string kw = ascii_lower(tk.text);
                if (kw == "normal") {
                    cf |= 1U;
                    ser = "normal";
                    break;
                }
                if (kw == "only") {
                    cf |= 8U;
                    saw_only = true;
                    continue;
                }
                if (kw == "light") cf |= 2U;
                else if (kw == "dark") cf |= 4U;
                if (!ser.empty()) ser.push_back(' ');
                ser.append((kw == "light" || kw == "dark") ? kw : tk.text);
            }
            if (saw_only && !ser.empty() && ser != "normal") ser.append(" only");
            ext.color_scheme_flags = (cf == 0U) ? 1U : cf;
            if (!ser.empty()) extra_vals.extra_ser_props["color-scheme"] = std::move(ser);
        }
    } else {
        ext.color_scheme_flags = parent_ext.color_scheme_flags;
        if (const auto pit = parent_extra_vals.extra_ser_props.find("color-scheme");
            pit != parent_extra_vals.extra_ser_props.end()) {
            extra_vals.extra_ser_props["color-scheme"] = pit->second;
        }
    }
    const bool has_cs_light = (ext.color_scheme_flags & 2U) != 0U;
    const bool has_cs_dark = (ext.color_scheme_flags & 4U) != 0U;
    const bool elem_prefers_dark =
        (has_cs_dark && !has_cs_light)
            ? true
            : ((has_cs_light && !has_cs_dark) ? false : opts.prefers_dark_color_scheme);

    CssColorValue resolved_color_val = css_color_from_u8(parent_style.color);
    {
        auto pcit = parent_extra_vals.extra_ser_props.find("color");
        if (pcit != parent_extra_vals.extra_ser_props.end() && !pcit->second.empty()) {
            std::vector<Token> ptks;
            tokenize_css(pcit->second, ptks);
            CssColorValue pcv{};
            if (parse_css_color_value(ptks, resolved_color_val, elem_prefers_dark, pcv)) {
                resolved_color_val = pcv;
            }
        }
        auto it = prop_map.find("color");
        int mode = 1;
        CssColorValue parsed_cv{};
        GravityCssColor parsed_u8 = parent_style.color;
        std::array<double, 4> rel_srgb01{};
        enum class ColorParseKind : uint8_t { None, Modern, Relative, Legacy };
        ColorParseKind parse_kind = ColorParseKind::None;
        const CandidateDecl* w = nullptr;
        if (it != prop_map.end()) {
            w = select_valid_candidate_or_unset(
                it->second, "color", true, mode, [&](const CandidateDecl& cand) -> bool {
                    if (parse_css_color_value(cand.tokens, resolved_color_val,
                                              elem_prefers_dark, parsed_cv, &font_prop_ctx)) {
                        parse_kind = ColorParseKind::Modern;
                        return true;
                    }
                    if (resolve_relative_css_color(cand.tokens, parent_style.color,
                                                   elem_prefers_dark, rel_srgb01, parsed_u8)) {
                        parse_kind = ColorParseKind::Relative;
                        return true;
                    }
                    if (parse_color_with_scheme(cand.tokens, parent_style.color,
                                                elem_prefers_dark, parsed_u8, &font_prop_ctx)) {
                        parse_kind = ColorParseKind::Legacy;
                        return true;
                    }
                    return false;
                });
        }
        (void)w;
        if (mode == 1) {
            style.color = parent_style.color;
            extra_vals.has_color_srgb = parent_extra_vals.has_color_srgb;
            extra_vals.color_srgb01 = parent_extra_vals.color_srgb01;
            if (pcit != parent_extra_vals.extra_ser_props.end()) {
                extra_vals.extra_ser_props["color"] = pcit->second;
            }
        } else if (mode == 2) {
            style.color = initial_style.color;
            resolved_color_val = css_color_from_u8(initial_style.color);
            extra_vals.has_color_srgb = false;
        } else if (parse_kind == ColorParseKind::Modern) {
            resolved_color_val = parsed_cv;
            style.color = css_color_to_u8(parsed_cv);
            if (!parsed_cv.is_legacy_srgb || parsed_cv.has_missing_channel()) {
                extra_vals.extra_ser_props["color"] = serialize_computed_css_color(parsed_cv);
                if (parsed_cv.space == CssColorSpace::Srgb) {
                    extra_vals.has_color_srgb = true;
                    extra_vals.color_srgb01 = {parsed_cv.c[0], parsed_cv.c[1], parsed_cv.c[2], parsed_cv.alpha};
                }
            }
        } else if (parse_kind == ColorParseKind::Relative) {
            style.color = parsed_u8;
            extra_vals.has_color_srgb = true;
            extra_vals.color_srgb01 = rel_srgb01;
            resolved_color_val = css_color_from_u8(style.color);
        } else {
            style.color = parsed_u8;
            resolved_color_val = css_color_from_u8(style.color);
        }
    }
    ctx.elem_prefers_dark = elem_prefers_dark;
    ctx.resolved_color_val = resolved_color_val;
}

void apply_visual_fx_properties(CascadeApplyContext& ctx) {
    PropMap& prop_map = ctx.prop_map;
    const GravityNodeId node = ctx.node;
    const GravityComputedStyle& parent_style = ctx.parent_style;
    const GravityComputedStyleExt& parent_ext = ctx.parent_ext;
    const GravityComputedStyle& initial_style = ctx.initial_style;
    const GravityComputedStyleExt& initial_ext = ctx.initial_ext;
    GravityStyleTree* const out_tree = ctx.out_tree;
    GravityComputedStyle& style = ctx.style;
    GravityComputedStyleExt& ext = ctx.ext;
    const GravityCssCalcContext& elem_ctx = ctx.elem_ctx;
    const GravityCssCalcContext& font_prop_ctx = ctx.font_prop_ctx;
    const CssFontMetricHint& font_metric_hint = ctx.font_metric_hint;
    const GravityStyleTree::ExtraCssValues& parent_extra_vals = ctx.parent_extra_vals;
    GravityStyleTree::ExtraCssValues& extra_vals = ctx.extra_vals;
    const bool elem_prefers_dark = ctx.elem_prefers_dark;
    const CssColorValue& resolved_color_val = ctx.resolved_color_val;

    auto apply_border_edge_width = [&](const std::string& w_prop, GravityCssLength& dst,
                                         GravityCssLength init_val, GravityCssLength parent_val,
                                         bool& out_explicit_w) {
        out_explicit_w = false;
        auto it = prop_map.find(w_prop);
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword(w_prop, false, w);
        if (mode == 1) {
            dst = parent_val;
            out_explicit_w = true;
        } else if (mode == 2) {
            dst = init_val;
        } else if (is_keyword_token(w->tokens, "thin")) {
            dst = GravityCssLength{GRAVITY_LEN_PX, static_cast<float>(GRAVITY_CSS_BORDER_THIN_PX), 0.0F};
            out_explicit_w = true;
        } else if (is_keyword_token(w->tokens, "medium")) {
            dst = GravityCssLength{GRAVITY_LEN_PX, static_cast<float>(GRAVITY_CSS_BORDER_MEDIUM_PX), 0.0F};
            out_explicit_w = true;
        } else if (is_keyword_token(w->tokens, "thick")) {
            dst = GravityCssLength{GRAVITY_LEN_PX, static_cast<float>(GRAVITY_CSS_BORDER_THICK_PX), 0.0F};
            out_explicit_w = true;
        } else {
            bool is_deferred = false;
            GravityCssLength tmp_bw{};
            if (!parse_length_or_deferred_calc(w->tokens, elem_ctx, false, tmp_bw, is_deferred,
                                               &font_metric_hint) ||
                is_deferred || tmp_bw.unit != GRAVITY_LEN_PX) {
                dst = init_val;
            } else {
                tmp_bw.value = clamp_css_float(tmp_bw.value, true);
                dst = tmp_bw;
                out_explicit_w = true;
            }
        }
    };
    bool has_bw_edge[4] = {false, false, false, false};
    apply_border_edge_width("border-top-width", style.border_width.top, initial_style.border_width.top, parent_style.border_width.top, has_bw_edge[0]);
    apply_border_edge_width("border-right-width", style.border_width.right, initial_style.border_width.right, parent_style.border_width.right, has_bw_edge[1]);
    apply_border_edge_width("border-bottom-width", style.border_width.bottom, initial_style.border_width.bottom, parent_style.border_width.bottom, has_bw_edge[2]);
    apply_border_edge_width("border-left-width", style.border_width.left, initial_style.border_width.left, parent_style.border_width.left, has_bw_edge[3]);

    auto apply_radius = [&](const std::string& prop, size_t corner_idx,
                            float& dst, float init_val, float parent_val) {
        auto it = prop_map.find(prop);
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword(prop, false, w);
        GravityCssLength h_len{GRAVITY_LEN_PX, init_val, 0.0F};
        GravityCssLength v_len{GRAVITY_LEN_PX, init_val, 0.0F};
        if (mode == 1) {
            dst = parent_val;
            h_len = GravityCssLength{GRAVITY_LEN_PX, dst, 0.0F};
            v_len = h_len;
        } else if (mode == 2) {
            dst = init_val;
            h_len = GravityCssLength{GRAVITY_LEN_PX, dst, 0.0F};
            v_len = h_len;
        } else {
            const auto rparts = split_tokens_by_space(w->tokens);
            GravityCssCalcContext r_ctx = elem_ctx;
            r_ctx.percentage_basis_px = -1.0F;
            auto parse_rad_part = [&](const std::vector<Token>& rtoks, GravityCssLength& out_rl) -> bool {
                bool is_def = false;
                if (!parse_length_or_deferred_calc(rtoks, r_ctx, false, out_rl, is_def, &font_metric_hint)) {
                    return false;
                }
                if (out_rl.unit == GRAVITY_LEN_PX && out_rl.value < 0.0F) out_rl.value = 0.0F;
                if (out_rl.unit == GRAVITY_LEN_PERCENT && out_rl.value < 0.0F) out_rl.value = 0.0F;
                return true;
            };
            if (!rparts.empty() && rparts.size() <= 2U && parse_rad_part(rparts[0], h_len)) {
                v_len = h_len;
                GravityCssLength render_len{GRAVITY_LEN_PX, dst, 0.0F};
                const bool ok_ren =
                    parse_length_from_tokens(rparts[0], elem_ctx, false, render_len, &font_metric_hint);
                if (rparts.size() == 2U && !parse_rad_part(rparts[1], v_len)) {
                    h_len = GravityCssLength{GRAVITY_LEN_PX, init_val, 0.0F};
                    v_len = h_len;
                    dst = init_val;
                } else {
                    dst = ok_ren ? render_len.value : init_val;
                }
            } else {
                h_len = GravityCssLength{GRAVITY_LEN_PX, init_val, 0.0F};
                v_len = h_len;
                dst = init_val;
            }
        }
    if (out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
            auto& pairs = out_tree->border_radius_pairs[node];
            pairs[corner_idx].horiz = h_len;
            pairs[corner_idx].vert = v_len;
        }
    };
    apply_radius("border-top-left-radius", 0U, style.border_radius.top_left,
                 initial_style.border_radius.top_left, parent_style.border_radius.top_left);
    apply_radius("border-top-right-radius", 1U, style.border_radius.top_right,
                 initial_style.border_radius.top_right, parent_style.border_radius.top_right);
    apply_radius("border-bottom-right-radius", 2U, style.border_radius.bottom_right,
                 initial_style.border_radius.bottom_right, parent_style.border_radius.bottom_right);
    apply_radius("border-bottom-left-radius", 3U, style.border_radius.bottom_left,
                 initial_style.border_radius.bottom_left, parent_style.border_radius.bottom_left);

    DeferredCurrentColorCache& cc_cache = deferred_currentcolor_cache();
    cc_cache.sync_tree(out_tree, ctx.is_root_element);
    const GravityNodeId cc_parent_node =
        (ctx.doc != nullptr && node != GRAVITY_NODE_INVALID)
            ? gravity_dom_flat_parent(ctx.doc, node)
            : GRAVITY_NODE_INVALID;
    const DeferredNodeColorEntry* parent_cc_entry = nullptr;
    if (cc_parent_node != GRAVITY_NODE_INVALID) {
        if (const auto pit = cc_cache.nodes.find(cc_parent_node); pit != cc_cache.nodes.end()) {
            parent_cc_entry = &pit->second;
        }
    }
    DeferredNodeColorEntry cur_cc_entry{};
    bool cur_cc_any = false;

    auto apply_color_prop = [&](const std::string& prop,
                                DeferredColorSlot slot,
                                bool initial_is_currentcolor,
                                bool record_ser_prop,
                                GravityCssColor& dst,
                                GravityCssColor init_val,
                                GravityCssColor parent_val) {
        const size_t si = static_cast<size_t>(slot);
        const uint16_t sbit = static_cast<uint16_t>(1U << si);
        int mode = 2;
        CssColorValue parsed_cv{};
        GravityCssColor parsed_u8 = init_val;
        bool parsed_modern = false;
        const CandidateDecl* w = nullptr;
        if (auto it = prop_map.find(prop); it != prop_map.end()) {
            w = select_valid_candidate_or_unset(
                it->second, prop, false, mode, [&](const CandidateDecl& cand) -> bool {
                    if (parse_css_color_value(cand.tokens, resolved_color_val,
                                              elem_prefers_dark, parsed_cv, &font_prop_ctx)) {
                        parsed_modern = true;
                        return true;
                    }
                    if (parse_color_with_scheme(cand.tokens, style.color,
                                                elem_prefers_dark, parsed_u8, &font_prop_ctx)) {
                        parsed_modern = false;
                        return true;
                    }
                    return false;
                });
        }
        if (mode == 1) {
            if (parent_cc_entry != nullptr && !parent_cc_entry->expr_tokens[si].empty()) {
                cur_cc_entry.expr_tokens[si] = parent_cc_entry->expr_tokens[si];
                cur_cc_any = true;
                CssColorValue re_cv{};
                if (parse_css_color_value(cur_cc_entry.expr_tokens[si], resolved_color_val,
                                          elem_prefers_dark, re_cv, &font_prop_ctx)) {
                    dst = css_color_to_u8(re_cv);
                    if (record_ser_prop && (!re_cv.is_legacy_srgb || re_cv.has_missing_channel())) {
                        extra_vals.extra_ser_props[prop] = serialize_computed_css_color(re_cv);
                    }
                } else {
                    dst = style.color;
                }
            } else if (parent_cc_entry != nullptr && (parent_cc_entry->implicit_cc_mask & sbit) != 0U) {
                cur_cc_entry.implicit_cc_mask |= sbit;
                cur_cc_any = true;
                dst = style.color;
            } else {
                dst = parent_val;
                if (record_ser_prop) {
                    if (const auto pit = parent_extra_vals.extra_ser_props.find(prop);
                        pit != parent_extra_vals.extra_ser_props.end()) {
                        extra_vals.extra_ser_props[prop] = pit->second;
                    }
                }
            }
        } else if (mode == 2) {
            dst = init_val;
            if (initial_is_currentcolor) {
                cur_cc_entry.implicit_cc_mask |= sbit;
                cur_cc_any = true;
            }
        } else {
            if (parsed_modern) {
                dst = css_color_to_u8(parsed_cv);
                if (record_ser_prop && (!parsed_cv.is_legacy_srgb || parsed_cv.has_missing_channel())) {
                    extra_vals.extra_ser_props[prop] = serialize_computed_css_color(parsed_cv);
                }
            } else {
                dst = parsed_u8;
            }
            if (w != nullptr && tokens_contain_currentcolor(w->tokens)) {
                cur_cc_entry.expr_tokens[si] = w->tokens;
                cur_cc_any = true;
            }
        }
    };

    apply_color_prop("background-color", DeferredColorSlot::BackgroundColor, false, true,
                     style.background_color, initial_style.background_color, parent_style.background_color);
    apply_color_prop("border-top-color", DeferredColorSlot::BorderTopColor, true, false,
                     style.border_top_color, style.color, parent_style.border_top_color);
    apply_color_prop("border-right-color", DeferredColorSlot::BorderRightColor, true, false,
                     style.border_right_color, style.color, parent_style.border_right_color);
    apply_color_prop("border-bottom-color", DeferredColorSlot::BorderBottomColor, true, false,
                     style.border_bottom_color, style.color, parent_style.border_bottom_color);
    apply_color_prop("border-left-color", DeferredColorSlot::BorderLeftColor, true, false,
                     style.border_left_color, style.color, parent_style.border_left_color);
    apply_color_prop("outline-color", DeferredColorSlot::OutlineColor, true, false,
                     ext.outline_color, style.color, parent_ext.outline_color);
    apply_color_prop("text-decoration-color", DeferredColorSlot::TextDecorationColor, true, false,
                     ext.text_decoration_color, style.color, parent_ext.text_decoration_color);
    {
        const size_t si = static_cast<size_t>(DeferredColorSlot::AccentColor);
        int mode = 1;
        bool is_auto = false;
        CssColorValue parsed_cv{};
        GravityCssColor parsed_u8{0, 0, 0, 0};
        bool parsed_modern = false;
        const CandidateDecl* w = nullptr;
        if (auto it = prop_map.find("accent-color"); it != prop_map.end()) {
            w = select_valid_candidate_or_unset(
                it->second, "accent-color", true, mode, [&](const CandidateDecl& cand) -> bool {
                    if (is_keyword_token(cand.tokens, "auto")) {
                        is_auto = true;
                        return true;
                    }
                    is_auto = false;
                    if (parse_css_color_value(cand.tokens, resolved_color_val,
                                              elem_prefers_dark, parsed_cv, &font_prop_ctx)) {
                        parsed_modern = true;
                        return true;
                    }
                    if (parse_color_with_scheme(cand.tokens, style.color,
                                                elem_prefers_dark, parsed_u8, &font_prop_ctx)) {
                        parsed_modern = false;
                        return true;
                    }
                    return false;
                });
        }
        if (mode == 1) {
            if (parent_cc_entry != nullptr && !parent_cc_entry->expr_tokens[si].empty()) {
                cur_cc_entry.expr_tokens[si] = parent_cc_entry->expr_tokens[si];
                cur_cc_any = true;
                CssColorValue re_cv{};
                if (parse_css_color_value(cur_cc_entry.expr_tokens[si], resolved_color_val,
                                          elem_prefers_dark, re_cv, &font_prop_ctx)) {
                    ext.has_accent_color = true;
                    ext.accent_color = css_color_to_u8(re_cv);
                } else {
                    ext.has_accent_color = parent_ext.has_accent_color;
                    ext.accent_color = parent_ext.accent_color;
                }
            } else {
                ext.has_accent_color = parent_ext.has_accent_color;
                ext.accent_color = parent_ext.accent_color;
            }
        } else if (mode == 2 || is_auto) {
            ext.has_accent_color = false;
            ext.accent_color = GravityCssColor{0, 0, 0, 0};
        } else {
            ext.has_accent_color = true;
            ext.accent_color = parsed_modern ? css_color_to_u8(parsed_cv) : parsed_u8;
            if (w != nullptr && tokens_contain_currentcolor(w->tokens)) {
                cur_cc_entry.expr_tokens[si] = w->tokens;
                cur_cc_any = true;
            }
        }
    }
    if (node != GRAVITY_NODE_INVALID) {
        if (cur_cc_any) {
            cc_cache.nodes[node] = std::move(cur_cc_entry);
        } else {
            cc_cache.nodes.erase(node);
        }
    }

    static constexpr std::array<std::string_view, 4> kBorderStyleProps = {
        "border-top-style", "border-right-style", "border-bottom-style", "border-left-style"};
    for (size_t edge = 0U; edge < kBorderStyleProps.size(); ++edge) {
        auto it = prop_map.find(std::string(kBorderStyleProps[edge]));
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword(std::string(kBorderStyleProps[edge]), false, w);
        if (mode == 1) style.border_style[edge] = parent_style.border_style[edge];
        else if (mode == 2) style.border_style[edge] = initial_style.border_style[edge];
        else style.border_style[edge] = parse_border_style_kw(ident_lower(w->tokens));

        GravityCssLength* bw_dst =
            (edge == 0U) ? &style.border_width.top
                         : ((edge == 1U) ? &style.border_width.right
                                         : ((edge == 2U) ? &style.border_width.bottom
                                                         : &style.border_width.left));
        if (style.border_style[edge] == GRAVITY_BORDER_NONE ||
            style.border_style[edge] == GRAVITY_BORDER_HIDDEN) {
            *bw_dst = GravityCssLength{GRAVITY_LEN_PX, 0.0F, 0.0F};
        } else if (!has_bw_edge[edge]) {
            *bw_dst = GravityCssLength{GRAVITY_LEN_PX,
                                       static_cast<float>(GRAVITY_CSS_BORDER_MEDIUM_PX), 0.0F};
        }
    }
    auto extract_src_or_url = [&](const std::vector<Token>& u_toks,
                                  bool allow_string_url,
                                  std::string& out_u,
                                  std::string* out_full_ser = nullptr) -> bool {
        const auto ut = trim_ws_token_edges(u_toks);
        auto resolve_against_tok = [&](std::string_view raw) -> std::string {
            if (ut.empty() || ut[0].url_base.empty()) return std::string(raw);
            return resolve_css_relative_url(ut[0].url_base, raw);
        };
        if (ut.size() == 1U && ut[0].kind == TokenKind::Url) {
            if (ut[0].attr_tainted) return false;
            out_u = resolve_against_tok(ut[0].text);
            if (out_full_ser != nullptr) *out_full_ser = "url(\"" + out_u + "\")";
            return true;
        }
        if (allow_string_url && ut.size() == 1U && ut[0].kind == TokenKind::String) {
            if (ut[0].attr_tainted) return false;
            out_u = resolve_against_tok(ut[0].text);
            if (out_full_ser != nullptr) *out_full_ser = "url(\"" + out_u + "\")";
            return true;
        }
        if (ut.size() >= 2U && ut[0].kind == TokenKind::Function &&
            ut.back().kind == TokenKind::RightParen) {
            const std::string fn = ascii_lower(ut[0].text);
            if (fn == "url" || fn == "src") {
                for (const Token& tk : ut) {
                    if (tk.attr_tainted) return false;
                }
                if (ut[0].attr_tainted) return false;
                if (fn == "url") {
                    std::string canon, raw_u;
                    bool has_mods = false;
                    if (!parse_and_serialize_url_call(ut, canon, &raw_u, &has_mods)) {
                        return false;
                    }
                    out_u = resolve_against_tok(raw_u);
                    if (out_full_ser != nullptr) {
                        *out_full_ser = has_mods ? canon : ("url(\"" + out_u + "\")");
                    }
                    return true;
                }
                std::vector<Token> inner_s(ut.begin() + 1U, ut.end() - 1U);
                const auto is_tr = trim_ws_token_edges(inner_s);
                if (is_tr.size() == 1U &&
                    (is_tr[0].kind == TokenKind::String || is_tr[0].kind == TokenKind::Url)) {
                    out_u = resolve_against_tok(is_tr[0].text);
                    return true;
                }
                if (is_tr.size() >= 2U && is_tr[0].kind == TokenKind::Function &&
                    ascii_lower(is_tr[0].text) == "string" &&
                    is_tr.back().kind == TokenKind::RightParen) {
                    std::string combined;
                    for (size_t k = 1U; k + 1U < is_tr.size(); ++k) {
                        if (is_tr[k].kind == TokenKind::String) combined.append(is_tr[k].text);
                        else if (is_tr[k].kind != TokenKind::Whitespace) return false;
                    }
                    out_u = resolve_against_tok(combined);
                    return true;
                }
                return extract_any_url_token(is_tr, out_u);
            }
        }
        return false;
    };

    auto parse_resolution_dppx_val = [&](const std::vector<Token>& rtoks,
                                         double& out_dppx,
                                         std::string& out_res_s) -> bool {
        out_dppx = 1.0;
        const auto rt = trim_ws_token_edges(rtoks);
        if (rt.empty()) return false;
        for (const Token& tk : rt) {
            if (tk.attr_tainted) return false;
        }
        if (rt.size() == 1U && rt[0].kind == TokenKind::Dimension) {
            const std::string u = ascii_lower(rt[0].unit);
            double dppx = 0.0;
            if (u == "x" || u == "dppx") dppx = rt[0].number_value;
            else if (u == "dpi") dppx = rt[0].number_value / kCssDpiPerDppx;
            else if (u == "dpcm") dppx = rt[0].number_value * kCssCmPerInch / kCssDpiPerDppx;
            else return false;
            if (!(dppx >= 0.0)) return false;
            out_dppx = dppx;
            std::ostringstream os;
            os << dppx << "dppx";
            out_res_s = os.str();
            return true;
        }
        double dppx = 0.0;
        if (evaluate_resolution_calc_dppx(rt, 0U, rt.size(), elem_ctx, dppx)) {
            out_dppx = dppx;
            if (std::isnan(dppx)) {
                out_res_s = "calc(NaN * 1dppx)";
            } else if (std::isinf(dppx)) {
                out_res_s = (dppx < 0.0) ? "calc(-infinity * 1dppx)" : "calc(infinity * 1dppx)";
            } else {
                std::ostringstream os;
                os << dppx << "dppx";
                out_res_s = os.str();
            }
            return true;
        }
        return false;
    };

    /* Note: Phase 9 resolves style.box_sizing & ext.aspect_ratio after Phase 7; preview both from
       prop_map here so Phase 7 gradient basis & clip-path reference boxes see exact box geometry. */
    GravityCssBoxSizing phase7_box_sizing = style.box_sizing;
    if (auto bs_it = prop_map.find("box-sizing"); bs_it != prop_map.end()) {
        const CandidateDecl* bsw = select_winning_candidate(bs_it->second);
        const int bsm = eval_keyword("box-sizing", false, bsw);
        if (bsm == 1) phase7_box_sizing = parent_style.box_sizing;
        else if (bsm == 2) phase7_box_sizing = initial_style.box_sizing;
        else if (bsw != nullptr) {
            const std::string kw = ident_lower(bsw->tokens);
            if (kw == "border-box") phase7_box_sizing = GRAVITY_BOX_SIZING_BORDER_BOX;
            else if (kw == "content-box") phase7_box_sizing = GRAVITY_BOX_SIZING_CONTENT_BOX;
        }
    }
    bool phase7_has_aspect_ratio = ext.has_aspect_ratio;
    float phase7_aspect_ratio = ext.aspect_ratio;
    if (auto ar_it = prop_map.find("aspect-ratio"); ar_it != prop_map.end()) {
        if (const CandidateDecl* arw = select_winning_candidate(ar_it->second)) {
            const int arm = eval_keyword("aspect-ratio", false, arw);
            if (arm == 1) {
                phase7_has_aspect_ratio = parent_ext.has_aspect_ratio;
                phase7_aspect_ratio = parent_ext.aspect_ratio;
            } else if (arm == 2) {
                phase7_has_aspect_ratio = false;
                phase7_aspect_ratio = 0.0F;
            } else {
                const auto parts = split_tokens_by_space(arw->tokens);
                std::vector<const std::vector<Token>*> ratio_parts;
                ratio_parts.reserve(parts.size());
                for (const auto& p : parts) {
                    if (p.size() == 1U && p[0].kind == TokenKind::Ident && ascii_lower(p[0].text) == "auto") {
                        continue;
                    }
                    ratio_parts.push_back(&p);
                }
                auto eval_pos_num = [&](const std::vector<Token>& vt, double& out_v) -> bool {
                    if (vt.size() == 1U && vt[0].kind == TokenKind::Number &&
                        std::isfinite(vt[0].number_value) && vt[0].number_value > 0.0) {
                        out_v = vt[0].number_value;
                        return true;
                    }
                    bool is_pct = false;
                    double mv = 0.0;
                    if (evaluate_scalar_or_pct_calc_ex(vt, 0U, vt.size(), elem_ctx, true, false, is_pct, mv) &&
                        !is_pct && std::isfinite(mv) && mv > 0.0) {
                        out_v = mv;
                        return true;
                    }
                    return false;
                };
                if (ratio_parts.size() == 1U) {
                    double num = 0.0;
                    if (eval_pos_num(*ratio_parts[0], num)) {
                        phase7_has_aspect_ratio = true;
                        phase7_aspect_ratio = static_cast<float>(num);
                    }
                } else if (ratio_parts.size() == 3U && ratio_parts[1]->size() == 1U &&
                           (*ratio_parts[1])[0].kind == TokenKind::Delim && (*ratio_parts[1])[0].delim == '/') {
                    double num = 0.0, den = 0.0;
                    if (eval_pos_num(*ratio_parts[0], num) && eval_pos_num(*ratio_parts[2], den)) {
                        phase7_has_aspect_ratio = true;
                        phase7_aspect_ratio = static_cast<float>(num / den);
                    }
                }
            }
        }
    }

    if (auto it = prop_map.find("background-image"); it != prop_map.end()) {
        /* Compute explicit CSS px basis for radial/conic `at <position>` positioning when known,
           including CSS Sizing 4 §5.1 aspect-ratio derivation when one axis is auto. */
        float grad_basis_w_px = 0.0F;
        float grad_basis_h_px = 0.0F;
        const float pad_l = (style.padding.left.unit == GRAVITY_LEN_PX) ? style.padding.left.value : 0.0F;
        const float pad_r = (style.padding.right.unit == GRAVITY_LEN_PX) ? style.padding.right.value : 0.0F;
        const float pad_t = (style.padding.top.unit == GRAVITY_LEN_PX) ? style.padding.top.value : 0.0F;
        const float pad_b = (style.padding.bottom.unit == GRAVITY_LEN_PX) ? style.padding.bottom.value : 0.0F;
        const float brd_l = (style.border_width.left.unit == GRAVITY_LEN_PX) ? style.border_width.left.value : 0.0F;
        const float brd_r = (style.border_width.right.unit == GRAVITY_LEN_PX) ? style.border_width.right.value : 0.0F;
        const float brd_t = (style.border_width.top.unit == GRAVITY_LEN_PX) ? style.border_width.top.value : 0.0F;
        const float brd_b = (style.border_width.bottom.unit == GRAVITY_LEN_PX) ? style.border_width.bottom.value : 0.0F;
        if (style.width.unit == GRAVITY_LEN_PX && style.width.value > 0.0F) {
            grad_basis_w_px = (phase7_box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                  ? std::max(0.0F, style.width.value - brd_l - brd_r)
                                  : (style.width.value + pad_l + pad_r);
        }
        if (style.height.unit == GRAVITY_LEN_PX && style.height.value > 0.0F) {
            grad_basis_h_px = (phase7_box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX)
                                  ? std::max(0.0F, style.height.value - brd_t - brd_b)
                                  : (style.height.value + pad_t + pad_b);
        }
        if (phase7_has_aspect_ratio && phase7_aspect_ratio > 0.0F && std::isfinite(phase7_aspect_ratio)) {
            if (grad_basis_w_px > 0.0F && grad_basis_h_px <= 0.0F) {
                if (phase7_box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
                    grad_basis_h_px = std::max(0.0F, (style.width.value / phase7_aspect_ratio) - brd_t - brd_b);
                } else {
                    grad_basis_h_px = (style.width.value / phase7_aspect_ratio) + pad_t + pad_b;
                }
            } else if (grad_basis_h_px > 0.0F && grad_basis_w_px <= 0.0F) {
                if (phase7_box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX) {
                    grad_basis_w_px = std::max(0.0F, (style.height.value * phase7_aspect_ratio) - brd_l - brd_r);
                } else {
                    grad_basis_w_px = (style.height.value * phase7_aspect_ratio) + pad_l + pad_r;
                }
            }
        }
        struct ParsedBgImageState {
            GravityCssGradient primary_grad{};
            GravityCssGradientKind primary_kind = GRAVITY_GRADIENT_LINEAR;
            bool primary_rep = false;
            float primary_cx = kGradDefaultCenterPct;
            float primary_cy = kGradDefaultCenterPct;
            uint8_t layer_count = 0U;
            std::array<GravityCssBackgroundLayer, GRAVITY_CSS_MAX_BG_LAYERS> layers{};
            std::string url;
            std::string ser;
        };
        ParsedBgImageState parsed_bg{};
        auto try_parse_bg_image_tokens = [&](const std::vector<Token>& cand_toks,
                                             ParsedBgImageState& st) -> bool {
            st = ParsedBgImageState{};
            const auto layers = split_tokens_by_comma(cand_toks);
            if (layers.empty()) return false;
            bool set_primary = false;
            auto push_none_layer = [&]() {
                if (layers.size() > 1U &&
                    st.layer_count < static_cast<uint8_t>(GRAVITY_CSS_MAX_BG_LAYERS)) {
                    GravityCssBackgroundLayer& l = st.layers[st.layer_count++];
                    l = GravityCssBackgroundLayer{};
                    l.active = false;
                    l.pos_x = GravityCssLength{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                    l.pos_y = GravityCssLength{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                    l.size_w = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                    l.size_h = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                    l.size_kind = GRAVITY_BG_SIZE_AUTO;
                    l.repeat = GRAVITY_BG_REPEAT;
                }
            };
            auto push_url_layer = [&](const std::string& u, float res_dppx) {
                if (!u.empty() && st.url.empty()) st.url = u;
                if (st.layer_count < static_cast<uint8_t>(GRAVITY_CSS_MAX_BG_LAYERS)) {
                    GravityCssBackgroundLayer& l = st.layers[st.layer_count++];
                    l = GravityCssBackgroundLayer{};
                    l.active = true;
                    l.pos_x = GravityCssLength{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                    l.pos_y = GravityCssLength{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                    l.size_w = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                    l.size_h = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                    l.size_kind = GRAVITY_BG_SIZE_AUTO;
                    /* Store non-1dppx image-set resolution in size_w_px while size_kind==AUTO. */
                    constexpr float kImageSetResEps = 1.0e-4F;
                    l.size_w_px = (res_dppx > 0.0F && std::fabs(res_dppx - 1.0F) > kImageSetResEps) ? res_dppx : 0.0F;
                    l.repeat = GRAVITY_BG_REPEAT;
                }
            };
            auto push_grad_layer = [&](const GravityCssGradient& g, GravityCssGradientKind gk,
                                       bool rep, float cx, float cy) {
                if (!set_primary) {
                    st.primary_grad = g;
                    st.primary_kind = gk;
                    st.primary_rep = rep;
                    st.primary_cx = cx;
                    st.primary_cy = cy;
                    set_primary = true;
                }
                if (st.layer_count < static_cast<uint8_t>(GRAVITY_CSS_MAX_BG_LAYERS)) {
                    GravityCssBackgroundLayer& l = st.layers[st.layer_count++];
                    l = GravityCssBackgroundLayer{};
                    l.active = true;
                    l.gradient = g;
                    l.grad_kind = gk;
                    l.grad_repeating = rep;
                    l.grad_cx_pct = cx;
                    l.grad_cy_pct = cy;
                    l.pos_x = GravityCssLength{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                    l.pos_y = GravityCssLength{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                    l.size_w = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                    l.size_h = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                    l.size_kind = GRAVITY_BG_SIZE_AUTO;
                    l.repeat = GRAVITY_BG_REPEAT;
                }
            };

            for (const auto& raw_layer : layers) {
                auto layer_toks = trim_ws_token_edges(raw_layer);
                if (layer_toks.empty()) return false;
                /* CSS Color 5 §9.1: light-dark(<image1>, <image2>) image selection by color-scheme. */
                if (layer_toks.size() >= 2U && layer_toks[0].kind == TokenKind::Function &&
                    ascii_lower(layer_toks[0].text) == "light-dark" &&
                    layer_toks.back().kind == TokenKind::RightParen) {
                    std::vector<Token> inner_ld(layer_toks.begin() + 1U, layer_toks.end() - 1U);
                    const auto ld_args = split_tokens_by_comma(inner_ld);
                    if (ld_args.size() != 2U) return false;
                    layer_toks = trim_ws_token_edges(ld_args[elem_prefers_dark ? 1U : 0U]);
                    if (layer_toks.empty()) return false;
                }
                if (is_keyword_token(layer_toks, "none")) {
                    if (!st.ser.empty()) st.ser.append(", ");
                    st.ser.append("none");
                    push_none_layer();
                    continue;
                }
                std::string any_url, full_url_ser;
                if (extract_src_or_url(layer_toks, false, any_url, &full_url_ser)) {
                    if (!st.ser.empty()) st.ser.append(", ");
                    st.ser.append(!full_url_ser.empty() ? full_url_ser : ("url(\"" + any_url + "\")"));
                    push_url_layer(any_url, 1.0F);
                    continue;
                }
                if (layer_toks.size() >= 2U && layer_toks[0].kind == TokenKind::Function &&
                    layer_toks.back().kind == TokenKind::RightParen) {
                    const std::string fn = ascii_lower(layer_toks[0].text);
                    if (fn == "image") {
                        /* CSS Images 4 §2.3: image( [ <image-src>, ]* [ <image-src> | <color> ] ) */
                        std::vector<Token> inner_img(layer_toks.begin() + 1U, layer_toks.end() - 1U);
                        const auto img_args = split_tokens_by_comma(inner_img);
                        if (img_args.empty()) return false;
                        std::string chosen_u;
                        bool has_fallback_col = false;
                        GravityCssColor fallback_col{};
                        std::string img_ser = "image(";
                        for (size_t ia = 0U; ia < img_args.size(); ++ia) {
                            const auto at = trim_ws_token_edges(img_args[ia]);
                            if (at.empty()) return false;
                            std::string iu;
                            CssColorValue cv{};
                            if (extract_src_or_url(at, true, iu)) {
                                if (chosen_u.empty() && !iu.empty()) chosen_u = iu;
                                if (ia > 0U) img_ser.append(", ");
                                img_ser.append("url(\"" + iu + "\")");
                            } else if (ia + 1U == img_args.size() &&
                                       parse_css_color_value(at, resolved_color_val, elem_prefers_dark, cv, &elem_ctx)) {
                                fallback_col = css_color_to_u8(cv);
                                has_fallback_col = true;
                                if (ia > 0U) img_ser.append(", ");
                                img_ser.append(format_css_color_srgb(fallback_col));
                            } else {
                                return false;
                            }
                        }
                        img_ser.push_back(')');
                        if (!st.ser.empty()) st.ser.append(", ");
                        st.ser.append(img_ser);
                        if (!chosen_u.empty()) {
                            push_url_layer(chosen_u, 1.0F);
                        } else if (has_fallback_col) {
                            push_grad_layer(make_solid_color_gradient(fallback_col),
                                            GRAVITY_GRADIENT_LINEAR, false,
                                            kGradDefaultCenterPct, kGradDefaultCenterPct);
                        }
                        continue;
                    }
                    if (fn == "cross-fade") {
                        /* CSS Images 4 §4.1: cross-fade( <cf-image># ) */
                        std::vector<Token> inner_cf(layer_toks.begin() + 1U, layer_toks.end() - 1U);
                        const auto cf_items = split_tokens_by_comma(inner_cf);
                        if (cf_items.empty()) return false;
                        struct CrossFadeItem {
                            bool is_solid = false;
                            bool is_grad = false;
                            GravityCssColor col{};
                            GravityCssGradient grad{};
                            GravityCssGradientKind kind = GRAVITY_GRADIENT_LINEAR;
                            bool repeating = false;
                            float cx = kGradDefaultCenterPct;
                            float cy = kGradDefaultCenterPct;
                            double pct = 0.0;
                            bool has_pct = false;
                        };
                        std::string cf_ser = "cross-fade(";
                        bool all_solid_colors = true;
                        bool all_grads_or_solids = true;
                        std::vector<CrossFadeItem> items;
                        items.reserve(cf_items.size());
                        for (size_t ci = 0U; ci < cf_items.size(); ++ci) {
                            const auto parts = split_tokens_by_space(cf_items[ci]);
                            if (parts.empty()) return false;
                            std::string item_s, pct_s;
                            bool has_p = false;
                            double p_val = 0.0;
                            bool got_item = false;
                            CrossFadeItem cf_it{};
                            for (const auto& p : parts) {
                                const auto pt = trim_ws_token_edges(p);
                                if (pt.empty()) continue;
                                constexpr double kCrossFadeFullPct = 100.0;
                                if (!has_p && pt.size() == 1U && pt[0].kind == TokenKind::Percentage) {
                                    if (pt[0].number_value < 0.0 || pt[0].number_value > kCrossFadeFullPct) return false;
                                    p_val = pt[0].number_value;
                                    has_p = true;
                                    pct_s = std::to_string(static_cast<long long>(std::llround(p_val))) + "%";
                                    continue;
                                }
                                if (got_item) return false;
                                std::string iu, fs, gs;
                                GravityCssGradient ig{};
                                GravityCssGradientKind igk = GRAVITY_GRADIENT_LINEAR;
                                bool irep = false;
                                float icx = kGradDefaultCenterPct, icy = kGradDefaultCenterPct;
                                CssColorValue cv{};
                                if (extract_src_or_url(pt, false, iu, &fs)) {
                                    item_s = !fs.empty() ? fs : ("url(\"" + iu + "\")");
                                    all_solid_colors = false;
                                    all_grads_or_solids = false;
                                    got_item = true;
                                } else if (pt.size() >= 2U && pt[0].kind == TokenKind::Function &&
                                           ascii_lower(pt[0].text) == "image" &&
                                           pt.back().kind == TokenKind::RightParen) {
                                    std::vector<Token> ii(pt.begin() + 1U, pt.end() - 1U);
                                    if (parse_css_color_value(ii, resolved_color_val, elem_prefers_dark, cv, &elem_ctx)) {
                                        cf_it.col = css_color_to_u8(cv);
                                        cf_it.is_solid = true;
                                        item_s = "image(" + format_css_color_srgb(cf_it.col) + ")";
                                        got_item = true;
                                    } else {
                                        return false;
                                    }
                                } else if (parse_gradient_visual_fx(pt, resolved_color_val, elem_prefers_dark,
                                                                    elem_ctx, ig, igk, irep, icx, icy,
                                                                    grad_basis_w_px, grad_basis_h_px,
                                                                    &font_metric_hint)) {
                                    if (format_gradient_computed_string(pt, style.color, elem_prefers_dark, &elem_ctx, gs)) {
                                        item_s = std::move(gs);
                                    } else {
                                        item_s = "linear-gradient(rgb(0, 0, 0), rgb(0, 0, 0))";
                                    }
                                    cf_it.is_grad = true;
                                    cf_it.grad = ig;
                                    cf_it.kind = igk;
                                    cf_it.repeating = irep;
                                    cf_it.cx = icx;
                                    cf_it.cy = icy;
                                    all_solid_colors = false;
                                    got_item = true;
                                } else if (parse_css_color_value(pt, resolved_color_val, elem_prefers_dark, cv, &elem_ctx)) {
                                    cf_it.col = css_color_to_u8(cv);
                                    cf_it.is_solid = true;
                                    item_s = format_css_color_srgb(cf_it.col);
                                    got_item = true;
                                } else {
                                    return false;
                                }
                            }
                            if (!got_item) return false;
                            cf_it.pct = p_val;
                            cf_it.has_pct = has_p;
                            items.push_back(cf_it);
                            if (ci > 0U) cf_ser.append(", ");
                            cf_ser.append(item_s);
                            if (!pct_s.empty()) { cf_ser.push_back(' '); cf_ser.append(pct_s); }
                        }
                        cf_ser.push_back(')');
                        if (!st.ser.empty()) st.ser.append(", ");
                        st.ser.append(cf_ser);
                        if (all_grads_or_solids && !items.empty()) {
                            /* CSS Images 4 §4.1 percentage normalization + weighted premultiplied blending. */
                            constexpr double kCrossFadeFullPct = 100.0;
                            constexpr double kCrossFadeAlphaEps = 1.0e-6;
                            constexpr float kCrossFadeCompatEps = 1.0e-3F;
                            constexpr long kChanMaxL = static_cast<long>(GRAVITY_CSS_CHANNEL_MAX);
                            double sum_spec = 0.0;
                            size_t num_omitted = 0U;
                            for (const CrossFadeItem& it_cf : items) {
                                if (it_cf.has_pct) sum_spec += it_cf.pct;
                                else ++num_omitted;
                            }
                            if (num_omitted > 0U) {
                                const double each = std::max(0.0, kCrossFadeFullPct - sum_spec) / static_cast<double>(num_omitted);
                                for (CrossFadeItem& it_cf : items) {
                                    if (!it_cf.has_pct) it_cf.pct = each;
                                }
                            }
                            double total = 0.0;
                            for (const CrossFadeItem& it_cf : items) total += it_cf.pct;
                            const double denom = (total > kCrossFadeFullPct) ? total : kCrossFadeFullPct;

                            if (all_solid_colors) {
                                double pr = 0.0, pg = 0.0, pb = 0.0, pa = 0.0;
                                for (const CrossFadeItem& it_cf : items) {
                                    const double w = it_cf.pct / denom;
                                    const double a = static_cast<double>(it_cf.col.a) / kCssAlphaChannelMax;
                                    pr += static_cast<double>(it_cf.col.r) * a * w;
                                    pg += static_cast<double>(it_cf.col.g) * a * w;
                                    pb += static_cast<double>(it_cf.col.b) * a * w;
                                    pa += a * w;
                                }
                                GravityCssColor blended{};
                                if (pa > kCrossFadeAlphaEps) {
                                    blended.r = static_cast<uint8_t>(std::clamp(std::lround(pr / pa), 0L, kChanMaxL));
                                    blended.g = static_cast<uint8_t>(std::clamp(std::lround(pg / pa), 0L, kChanMaxL));
                                    blended.b = static_cast<uint8_t>(std::clamp(std::lround(pb / pa), 0L, kChanMaxL));
                                    blended.a = static_cast<uint8_t>(std::clamp(std::lround(pa * kCssAlphaChannelMax), 0L, kChanMaxL));
                                }
                                push_grad_layer(make_solid_color_gradient(blended),
                                                GRAVITY_GRADIENT_LINEAR, false,
                                                kGradDefaultCenterPct, kGradDefaultCenterPct);
                            } else {
                                /* Composite compatible relative-stop gradients & solids analytically. */
                                bool has_ref = false;
                                bool compatible = true;
                                GravityCssGradientKind ref_kind = GRAVITY_GRADIENT_LINEAR;
                                bool ref_rep = false;
                                float ref_ang = kGradDefaultLinearDeg;
                                float ref_cx = kGradDefaultCenterPct;
                                float ref_cy = kGradDefaultCenterPct;
                                for (CrossFadeItem& it_cf : items) {
                                    if (!it_cf.is_grad) continue;
                                    if (!it_cf.grad.has_gradient || it_cf.grad.stop_count == 0U ||
                                        !std::isfinite(it_cf.grad.angle_deg) ||
                                        !std::isfinite(it_cf.cx) || !std::isfinite(it_cf.cy)) {
                                        compatible = false;
                                        break;
                                    }
                                    for (uint8_t si = 0U; si < it_cf.grad.stop_count; ++si) {
                                        if (it_cf.grad.stops[si].is_length_px ||
                                            !std::isfinite(it_cf.grad.stops[si].offset_px) ||
                                            std::fabs(it_cf.grad.stops[si].offset_px) > kCrossFadeCompatEps ||
                                            (it_cf.grad.stops[si].has_position &&
                                             !std::isfinite(it_cf.grad.stops[si].position))) {
                                            compatible = false;
                                            break;
                                        }
                                    }
                                    if (!compatible) break;
                                    if (!has_ref) {
                                        ref_kind = it_cf.kind;
                                        ref_rep = it_cf.repeating;
                                        ref_ang = it_cf.grad.angle_deg;
                                        ref_cx = it_cf.cx;
                                        ref_cy = it_cf.cy;
                                        has_ref = true;
                                    } else if (it_cf.kind != ref_kind || it_cf.repeating != ref_rep ||
                                               std::fabs(it_cf.grad.angle_deg - ref_ang) > kCrossFadeCompatEps ||
                                               std::fabs(it_cf.cx - ref_cx) > kCrossFadeCompatEps ||
                                               std::fabs(it_cf.cy - ref_cy) > kCrossFadeCompatEps) {
                                        compatible = false;
                                        break;
                                    }
                                    /* CSS Images 4 §3.4.3: assign endpoint defaults, enforce monotonic
                                       non-decreasing positions on explicit stops, then interpolate omitted stops. */
                                    GravityCssGradient& g = it_cf.grad;
                                    if (!g.stops[0].has_position) { g.stops[0].position = 0.0F; g.stops[0].has_position = true; }
                                    const uint8_t last_s = static_cast<uint8_t>(g.stop_count - 1U);
                                    if (!g.stops[last_s].has_position) { g.stops[last_s].position = 1.0F; g.stops[last_s].has_position = true; }
                                    float mp = g.stops[0].position;
                                    for (uint8_t si = 1U; si < g.stop_count; ++si) {
                                        if (g.stops[si].has_position) {
                                            if (g.stops[si].position < mp) g.stops[si].position = mp;
                                            else mp = g.stops[si].position;
                                        }
                                    }
                                    for (uint8_t si = 1U; si < last_s; ++si) {
                                        if (g.stops[si].has_position) continue;
                                        uint8_t ns = static_cast<uint8_t>(si + 1U);
                                        while (ns < last_s && !g.stops[ns].has_position) ++ns;
                                        const float p0 = g.stops[si - 1U].position;
                                        const float p1 = g.stops[ns].position;
                                        const float span = static_cast<float>(ns - (si - 1U));
                                        for (uint8_t k = si; k < ns; ++k) {
                                            g.stops[k].position = p0 + (p1 - p0) * (static_cast<float>(k - (si - 1U)) / span);
                                            g.stops[k].has_position = true;
                                        }
                                    }
                                }
                                if (compatible && has_ref) {
                                    std::vector<float> u_pos;
                                    u_pos.reserve(static_cast<size_t>(GRAVITY_CSS_MAX_GRADIENT_STOPS) * 2U);
                                    for (const CrossFadeItem& it_cf : items) {
                                        if (!it_cf.is_grad) continue;
                                        for (uint8_t si = 0U; si < it_cf.grad.stop_count; ++si) {
                                            u_pos.push_back(it_cf.grad.stops[si].position);
                                        }
                                    }
                                    std::sort(u_pos.begin(), u_pos.end());
                                    std::vector<float> stops_pos;
                                    stops_pos.reserve(u_pos.size());
                                    for (float pv : u_pos) {
                                        if (stops_pos.empty() || std::fabs(pv - stops_pos.back()) > kCrossFadeCompatEps) {
                                            stops_pos.push_back(pv);
                                        }
                                    }
                                    if (stops_pos.size() > static_cast<size_t>(GRAVITY_CSS_MAX_GRADIENT_STOPS)) {
                                        const float pmin = stops_pos.front();
                                        const float pmax = stops_pos.back();
                                        stops_pos.resize(static_cast<size_t>(GRAVITY_CSS_MAX_GRADIENT_STOPS));
                                        for (size_t k = 0U; k < stops_pos.size(); ++k) {
                                            const float frac = static_cast<float>(k) / static_cast<float>(stops_pos.size() - 1U);
                                            stops_pos[k] = pmin + (pmax - pmin) * frac;
                                        }
                                    }
                                    auto eval_grad_srgb = [](const GravityCssGradient& g, float t) noexcept -> GravityCssColor {
                                        constexpr double kGradSpanEps = 1.0e-7;
                                        constexpr double kGradAlphaEps = 1.0e-6;
                                        constexpr long kMaxChL = static_cast<long>(GRAVITY_CSS_CHANNEL_MAX);
                                        if (g.stop_count == 0U) return GravityCssColor{};
                                        if (g.stop_count == 1U || t <= g.stops[0].position) return g.stops[0].color;
                                        const uint8_t last_s = static_cast<uint8_t>(g.stop_count - 1U);
                                        if (t >= g.stops[last_s].position) return g.stops[last_s].color;
                                        for (uint8_t si = 0U; si < last_s; ++si) {
                                            const float p0 = g.stops[si].position;
                                            const float p1 = g.stops[si + 1U].position;
                                            if (t >= p0 && t <= p1) {
                                                const double span = static_cast<double>(p1 - p0);
                                                const double u = (span > kGradSpanEps) ? std::clamp((static_cast<double>(t) - p0) / span, 0.0, 1.0) : 1.0;
                                                const double w0 = 1.0 - u;
                                                const double a0 = static_cast<double>(g.stops[si].color.a) / kCssAlphaChannelMax;
                                                const double a1 = static_cast<double>(g.stops[si + 1U].color.a) / kCssAlphaChannelMax;
                                                const double oa = a0 * w0 + a1 * u;
                                                if (oa <= kGradAlphaEps) return GravityCssColor{0U, 0U, 0U, 0U};
                                                const double inv = 1.0 / oa;
                                                return GravityCssColor{
                                                    static_cast<uint8_t>(std::clamp(std::lround((g.stops[si].color.r * a0 * w0 + g.stops[si + 1U].color.r * a1 * u) * inv), 0L, kMaxChL)),
                                                    static_cast<uint8_t>(std::clamp(std::lround((g.stops[si].color.g * a0 * w0 + g.stops[si + 1U].color.g * a1 * u) * inv), 0L, kMaxChL)),
                                                    static_cast<uint8_t>(std::clamp(std::lround((g.stops[si].color.b * a0 * w0 + g.stops[si + 1U].color.b * a1 * u) * inv), 0L, kMaxChL)),
                                                    static_cast<uint8_t>(std::clamp(std::lround(oa * kCssAlphaChannelMax), 0L, kMaxChL))};
                                            }
                                        }
                                        return g.stops[last_s].color;
                                    };
                                    GravityCssGradient out_cf_g{};
                                    out_cf_g.has_gradient = !stops_pos.empty();
                                    out_cf_g.angle_deg = ref_ang;
                                    out_cf_g.color_space = GRAVITY_COLOR_SPACE_SRGB;
                                    out_cf_g.hue_interpolation = GRAVITY_HUE_INTERP_SHORTER;
                                    out_cf_g.stop_count = static_cast<uint8_t>(stops_pos.size());
                                    for (size_t si = 0U; si < stops_pos.size(); ++si) {
                                        const float t = stops_pos[si];
                                        double pr = 0.0, pg = 0.0, pb = 0.0, pa = 0.0;
                                        for (const CrossFadeItem& it_cf : items) {
                                            const double w = it_cf.pct / denom;
                                            const GravityCssColor c = it_cf.is_grad ? eval_grad_srgb(it_cf.grad, t) : it_cf.col;
                                            const double a = static_cast<double>(c.a) / kCssAlphaChannelMax;
                                            pr += static_cast<double>(c.r) * a * w;
                                            pg += static_cast<double>(c.g) * a * w;
                                            pb += static_cast<double>(c.b) * a * w;
                                            pa += a * w;
                                        }
                                        GravityCssColor blended{};
                                        if (pa > kCrossFadeAlphaEps) {
                                            blended.r = static_cast<uint8_t>(std::clamp(std::lround(pr / pa), 0L, kChanMaxL));
                                            blended.g = static_cast<uint8_t>(std::clamp(std::lround(pg / pa), 0L, kChanMaxL));
                                            blended.b = static_cast<uint8_t>(std::clamp(std::lround(pb / pa), 0L, kChanMaxL));
                                            blended.a = static_cast<uint8_t>(std::clamp(std::lround(pa * kCssAlphaChannelMax), 0L, kChanMaxL));
                                        }
                                        out_cf_g.stops[si].color = blended;
                                        out_cf_g.stops[si].position = t;
                                        out_cf_g.stops[si].has_position = true;
                                        out_cf_g.stops[si].is_length_px = false;
                                        out_cf_g.stops[si].offset_px = 0.0F;
                                    }
                                    push_grad_layer(out_cf_g, ref_kind, ref_rep, ref_cx, ref_cy);
                                }
                            }
                        }
                        continue;
                    }
                    if (fn == "image-set" || fn == "-webkit-image-set") {
                        /* CSS Images 4 §2.2: parse, validate, serialize, AND select winning candidate. */
                        std::vector<Token> inner_is(layer_toks.begin() + 1U, layer_toks.end() - 1U);
                        const auto opts_list = split_tokens_by_comma(inner_is);
                        if (opts_list.empty()) return false;
                        struct IsCand {
                            bool is_grad = false;
                            bool supported = true;
                            double dppx = 1.0;
                            std::string url;
                            GravityCssGradient grad{};
                            GravityCssGradientKind gkind = GRAVITY_GRADIENT_LINEAR;
                            bool grepeat = false;
                            float gcx = kGradDefaultCenterPct;
                            float gcy = kGradDefaultCenterPct;
                        };
                        std::vector<IsCand> cands;
                        cands.reserve(opts_list.size());
                        std::string is_ser = "image-set(";
                        for (size_t oi = 0U; oi < opts_list.size(); ++oi) {
                            const auto parts = split_tokens_by_space(opts_list[oi]);
                            if (parts.empty()) return false;
                            std::string item_img_ser;
                            std::string item_res = "1dppx";
                            std::string item_type;
                            IsCand cand{};
                            bool saw_img = false, saw_res = false, saw_type = false;
                            for (const auto& p : parts) {
                                const auto pt = trim_ws_token_edges(p);
                                if (pt.empty()) continue;
                                if (!saw_type && pt.size() >= 2U && pt[0].kind == TokenKind::Function &&
                                    ascii_lower(pt[0].text) == "type" &&
                                    pt.back().kind == TokenKind::RightParen) {
                                    for (const Token& ttk : pt) {
                                        if (ttk.attr_tainted) return false;
                                    }
                                    std::vector<Token> ti(pt.begin() + 1U, pt.end() - 1U);
                                    const auto tit = trim_ws_token_edges(ti);
                                    if (tit.size() == 1U && tit[0].kind == TokenKind::String) {
                                        item_type = "type(\"" + tit[0].text + "\")";
                                        cand.supported = is_supported_image_mime_type(tit[0].text);
                                        saw_type = true;
                                        continue;
                                    }
                                    return false;
                                }
                                if (!saw_img) {
                                    std::string iu;
                                    GravityCssGradient ig{};
                                    GravityCssGradientKind igk = GRAVITY_GRADIENT_LINEAR;
                                    bool irep = false;
                                    float icx = kGradDefaultCenterPct, icy = kGradDefaultCenterPct;
                                    std::string ig_ser;
                                    if (extract_src_or_url(pt, true, iu)) {
                                        item_img_ser = "url(\"" + iu + "\")";
                                        cand.is_grad = false;
                                        cand.url = iu;
                                        saw_img = true;
                                        continue;
                                    }
                                    if (parse_gradient_visual_fx(pt, resolved_color_val, elem_prefers_dark,
                                                                 elem_ctx, ig, igk, irep, icx, icy,
                                                                 grad_basis_w_px, grad_basis_h_px,
                                                                 &font_metric_hint)) {
                                        if (!format_gradient_computed_string(pt, style.color, elem_prefers_dark, &elem_ctx, ig_ser)) {
                                            ig_ser = "linear-gradient(rgb(0, 0, 0), rgb(0, 0, 0))";
                                        }
                                        item_img_ser = std::move(ig_ser);
                                        cand.is_grad = true;
                                        cand.grad = ig;
                                        cand.gkind = igk;
                                        cand.grepeat = irep;
                                        cand.gcx = icx;
                                        cand.gcy = icy;
                                        saw_img = true;
                                        continue;
                                    }
                                }
                                double parsed_dppx = 1.0;
                                if (!saw_res && parse_resolution_dppx_val(pt, parsed_dppx, item_res)) {
                                    /* CSS Images 4 §2.2: negative resolution in calc() or literal invalidates image-set(). */
                                    if (std::isfinite(parsed_dppx) && parsed_dppx < 0.0) return false;
                                    cand.dppx = parsed_dppx;
                                    saw_res = true;
                                    continue;
                                }
                                return false;
                            }
                            if (!saw_img) return false;
                            if (oi > 0U) is_ser.append(", ");
                            is_ser.append(item_img_ser);
                            is_ser.push_back(' ');
                            is_ser.append(item_res);
                            if (saw_type) {
                                is_ser.push_back(' ');
                                is_ser.append(item_type);
                            }
                            cands.push_back(std::move(cand));
                        }
                        is_ser.push_back(')');
                        if (!st.ser.empty()) st.ser.append(", ");
                        st.ser.append(is_ser);

                        /* Select best candidate for 1dppx: smallest >= 1.0, else largest > 0; first wins ties. */
                        constexpr double kDeviceDppx = 1.0;
                        int best_idx = -1;
                        for (size_t ci = 0U; ci < cands.size(); ++ci) {
                            const IsCand& c = cands[ci];
                            if (!c.supported || !std::isfinite(c.dppx) || c.dppx <= 0.0) continue;
                            if (best_idx < 0) {
                                best_idx = static_cast<int>(ci);
                                continue;
                            }
                            const IsCand& b = cands[static_cast<size_t>(best_idx)];
                            const bool b_ge = (b.dppx >= kDeviceDppx);
                            const bool c_ge = (c.dppx >= kDeviceDppx);
                            if (c_ge && !b_ge) {
                                best_idx = static_cast<int>(ci);
                            } else if (c_ge && b_ge && c.dppx < b.dppx) {
                                best_idx = static_cast<int>(ci);
                            } else if (!c_ge && !b_ge && c.dppx > b.dppx) {
                                best_idx = static_cast<int>(ci);
                            }
                        }
                        if (best_idx >= 0) {
                            const IsCand& win = cands[static_cast<size_t>(best_idx)];
                            if (win.is_grad) {
                                push_grad_layer(win.grad, win.gkind, win.grepeat, win.gcx, win.gcy);
                            } else {
                                push_url_layer(win.url, static_cast<float>(win.dppx));
                            }
                        }
                        continue;
                    }
                }
                bool grad_has_tainted_url = false;
                for (size_t gi = 0U; gi < layer_toks.size(); ++gi) {
                    if (layer_toks[gi].attr_tainted &&
                        (layer_toks[gi].kind == TokenKind::Url ||
                         (layer_toks[gi].kind == TokenKind::Function && ascii_lower(layer_toks[gi].text) == "url"))) {
                        grad_has_tainted_url = true;
                        break;
                    }
                }
                if (!grad_has_tainted_url && tokens_have_random_fn(layer_toks)) {
                    std::string grad_rand_s;
                    for (size_t gi = 0U; gi < layer_toks.size(); ++gi) {
                        const Token& gt = layer_toks[gi];
                        if (gt.kind == TokenKind::Function) {
                            grad_rand_s.append(gt.text);
                            grad_rand_s.push_back('(');
                        } else if (gt.kind == TokenKind::RightParen) {
                            if (!grad_rand_s.empty() && grad_rand_s.back() == ' ') grad_rand_s.pop_back();
                            grad_rand_s.push_back(')');
                        } else if (gt.kind == TokenKind::Comma) {
                            if (!grad_rand_s.empty() && grad_rand_s.back() == ' ') grad_rand_s.pop_back();
                            grad_rand_s.append(", ");
                        } else if (gt.kind == TokenKind::Whitespace) {
                            if (!grad_rand_s.empty() && grad_rand_s.back() != ' ' && grad_rand_s.back() != '(') {
                                grad_rand_s.push_back(' ');
                            }
                        } else if (gt.kind == TokenKind::Percentage) {
                            grad_rand_s.append(gt.text);
                            grad_rand_s.push_back('%');
                        } else if (gt.kind == TokenKind::Dimension) {
                            grad_rand_s.append(gt.text);
                            grad_rand_s.append(gt.unit);
                        } else if (gt.kind == TokenKind::Ident) {
                            GravityCssColor nc{};
                            if (parse_color_from_tokens(std::vector<Token>{gt}, style.color, nc)) {
                                grad_rand_s.append(format_css_color_srgb(nc));
                            } else {
                                grad_rand_s.append(gt.text);
                            }
                        } else {
                            grad_rand_s.append(gt.text);
                        }
                    }
                    if (!st.ser.empty()) st.ser.append(", ");
                    st.ser.append(trim_ascii_ws(grad_rand_s));
                    continue;
                }
                GravityCssGradient g{};
                GravityCssGradientKind gk = GRAVITY_GRADIENT_LINEAR;
                bool rep = false;
                float cx = kGradDefaultCenterPct, cy = kGradDefaultCenterPct;
                if (grad_has_tainted_url ||
                    (!parse_gradient_visual_fx(layer_toks, resolved_color_val, elem_prefers_dark,
                                               elem_ctx, g, gk, rep, cx, cy,
                                               grad_basis_w_px, grad_basis_h_px, &font_metric_hint) &&
                     !parse_gradient_ex_from_tokens(layer_toks, style.color, g, gk, rep, cx, cy,
                                                    &elem_ctx))) {
                    return false;
                }
                std::string grad_s;
                if (format_gradient_computed_string(layer_toks, style.color,
                                                    elem_prefers_dark, &elem_ctx, grad_s)) {
                    if (!st.ser.empty()) st.ser.append(", ");
                    st.ser.append(grad_s);
                }
                push_grad_layer(g, gk, rep, cx, cy);
            }
            return true;
        };

        int mode = 2;
        const CandidateDecl* bg_w = select_valid_candidate_or_unset(
            it->second, "background-image", false, mode, [&](const CandidateDecl& cand) -> bool {
                return try_parse_bg_image_tokens(cand.tokens, parsed_bg);
            });
        constexpr size_t kBgImgSlot = static_cast<size_t>(DeferredColorSlot::BackgroundImage);
        if (mode == 1) {
            bool re_eval_ok = false;
            if (parent_cc_entry != nullptr && !parent_cc_entry->expr_tokens[kBgImgSlot].empty()) {
                if (node != GRAVITY_NODE_INVALID) {
                    cc_cache.nodes[node].expr_tokens[kBgImgSlot] = parent_cc_entry->expr_tokens[kBgImgSlot];
                }
                ParsedBgImageState re_bg{};
                if (try_parse_bg_image_tokens(parent_cc_entry->expr_tokens[kBgImgSlot], re_bg)) {
                    parsed_bg = std::move(re_bg);
                    re_eval_ok = true;
                }
            }
            if (re_eval_ok) {
                style.background_gradient = parsed_bg.primary_grad;
                ext.gradient_kind = parsed_bg.primary_kind;
                ext.gradient_repeating = parsed_bg.primary_rep;
                ext.gradient_cx_pct = parsed_bg.primary_cx;
                ext.gradient_cy_pct = parsed_bg.primary_cy;
                ext.extra_bg_layer_count = parsed_bg.layer_count;
                for (size_t li = 0U; li < static_cast<size_t>(GRAVITY_CSS_MAX_BG_LAYERS); ++li) {
                    ext.bg_layers[li] = parsed_bg.layers[li];
                }
                if (!parsed_bg.url.empty()) {
                    const size_t n = std::min(parsed_bg.url.size(),
                                              static_cast<size_t>(GRAVITY_CSS_URL_MAX - 1));
                    std::memcpy(ext.background_image_url, parsed_bg.url.data(), n);
                    ext.background_image_url[n] = '\0';
                } else {
                    ext.background_image_url[0] = '\0';
                }
                if (!parsed_bg.ser.empty()) {
                    extra_vals.has_bg_image = true;
                    extra_vals.bg_image_str = std::move(parsed_bg.ser);
                }
            } else {
                style.background_gradient = parent_style.background_gradient;
                ext.gradient_kind = parent_ext.gradient_kind;
                ext.gradient_repeating = parent_ext.gradient_repeating;
                ext.gradient_cx_pct = parent_ext.gradient_cx_pct;
                ext.gradient_cy_pct = parent_ext.gradient_cy_pct;
                ext.extra_bg_layer_count = parent_ext.extra_bg_layer_count;
                for (size_t li = 0U; li < static_cast<size_t>(GRAVITY_CSS_MAX_BG_LAYERS); ++li) {
                    ext.bg_layers[li] = parent_ext.bg_layers[li];
                }
                std::memcpy(ext.background_image_url, parent_ext.background_image_url,
                            sizeof(ext.background_image_url));
                extra_vals.has_bg_image = parent_extra_vals.has_bg_image;
                extra_vals.bg_image_str = parent_extra_vals.bg_image_str;
            }
        } else if (mode == 2) {
            style.background_gradient = initial_style.background_gradient;
            ext.gradient_kind = initial_ext.gradient_kind;
            ext.gradient_repeating = initial_ext.gradient_repeating;
            ext.gradient_cx_pct = initial_ext.gradient_cx_pct;
            ext.gradient_cy_pct = initial_ext.gradient_cy_pct;
            ext.bg_layers[0].pos_x = GravityCssLength{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
            ext.bg_layers[0].pos_y = GravityCssLength{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
            ext.bg_layers[0].size_w = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
            ext.bg_layers[0].size_h = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
            ext.bg_layers[0].size_kind = GRAVITY_BG_SIZE_AUTO;
            ext.extra_bg_layer_count = 0U;
            ext.background_image_url[0] = '\0';
            extra_vals.has_bg_image = true;
            extra_vals.bg_image_str = "none";
        } else {
            if (bg_w != nullptr && node != GRAVITY_NODE_INVALID &&
                tokens_contain_currentcolor(bg_w->tokens)) {
                cc_cache.nodes[node].expr_tokens[kBgImgSlot] = bg_w->tokens;
            }
            style.background_gradient = parsed_bg.primary_grad;
            ext.gradient_kind = parsed_bg.primary_kind;
            ext.gradient_repeating = parsed_bg.primary_rep;
            ext.gradient_cx_pct = parsed_bg.primary_cx;
            ext.gradient_cy_pct = parsed_bg.primary_cy;
            ext.extra_bg_layer_count = parsed_bg.layer_count;
            for (size_t li = 0U; li < static_cast<size_t>(GRAVITY_CSS_MAX_BG_LAYERS); ++li) {
                ext.bg_layers[li] = parsed_bg.layers[li];
            }
            if (parsed_bg.layer_count == 0U) {
                ext.bg_layers[0].pos_x = GravityCssLength{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                ext.bg_layers[0].pos_y = GravityCssLength{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                ext.bg_layers[0].size_w = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                ext.bg_layers[0].size_h = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                ext.bg_layers[0].size_kind = GRAVITY_BG_SIZE_AUTO;
            }
            if (!parsed_bg.url.empty()) {
                const size_t n = std::min(parsed_bg.url.size(),
                                          static_cast<size_t>(GRAVITY_CSS_URL_MAX - 1));
                std::memcpy(ext.background_image_url, parsed_bg.url.data(), n);
                ext.background_image_url[n] = '\0';
            } else {
                ext.background_image_url[0] = '\0';
            }
            if (!parsed_bg.ser.empty()) {
                extra_vals.has_bg_image = true;
                extra_vals.bg_image_str = std::move(parsed_bg.ser);
            }
        }
    }
    if (auto it = prop_map.find("background-repeat"); it != prop_map.end()) {
        std::vector<std::pair<GravityCssBgRepeatAxis, GravityCssBgRepeatAxis>> rep_layers;
        int mode = 2;
        (void)select_valid_candidate_or_unset(
            it->second, "background-repeat", false, mode, [&](const CandidateDecl& cand) -> bool {
                rep_layers.clear();
                const auto layers = split_tokens_by_comma(cand.tokens);
                if (layers.empty()) return false;
                for (const auto& ltoks : layers) {
                    GravityCssBgRepeatAxis rx{}, ry{};
                    if (!parse_repeat_layer_tokens(ltoks, rx, ry)) return false;
                    rep_layers.emplace_back(rx, ry);
                }
                return true;
            });
        const uint8_t bg_cnt = std::max<uint8_t>(1U, ext.extra_bg_layer_count);
        if (mode == 1) {
            for (uint8_t li = 0U; li < bg_cnt; ++li) {
                ext.bg_layers[li].repeat = parent_ext.bg_layers[li].repeat;
                ext.bg_layers[li].repeat_x = parent_ext.bg_layers[li].repeat_x;
                ext.bg_layers[li].repeat_y = parent_ext.bg_layers[li].repeat_y;
            }
        } else if (mode == 2) {
            for (uint8_t li = 0U; li < bg_cnt; ++li) {
                ext.bg_layers[li].repeat = GRAVITY_BG_REPEAT;
                ext.bg_layers[li].repeat_x = GRAVITY_BG_REPEAT_AXIS_REPEAT;
                ext.bg_layers[li].repeat_y = GRAVITY_BG_REPEAT_AXIS_REPEAT;
            }
        } else if (!rep_layers.empty()) {
            for (uint8_t li = 0U; li < bg_cnt; ++li) {
                const auto [rx, ry] = rep_layers[static_cast<size_t>(li) % rep_layers.size()];
                ext.bg_layers[li].repeat_x = rx;
                ext.bg_layers[li].repeat_y = ry;
                ext.bg_layers[li].repeat = legacy_repeat_from_axes(rx, ry);
            }
        }
    }
    if (auto it = prop_map.find("background-origin"); it != prop_map.end()) {
        std::vector<GravityCssBoxArea> orig_layers;
        int mode = 2;
        (void)select_valid_candidate_or_unset(
            it->second, "background-origin", false, mode, [&](const CandidateDecl& cand) -> bool {
                orig_layers.clear();
                const auto layers = split_tokens_by_comma(cand.tokens);
                if (layers.empty()) return false;
                for (const auto& ltoks : layers) {
                    const auto tr = trim_ws_token_edges(ltoks);
                    if (tr.size() != 1U || tr[0].kind != TokenKind::Ident) return false;
                    GravityCssBoxArea a{};
                    if (!parse_box_area_kw(ascii_lower(tr[0].text), false, false, a)) return false;
                    orig_layers.push_back(a);
                }
                return true;
            });
        const uint8_t bg_cnt = std::max<uint8_t>(1U, ext.extra_bg_layer_count);
        if (mode == 1) {
            ext.has_background_origin = parent_ext.has_background_origin;
            ext.background_origin = parent_ext.background_origin;
            for (uint8_t li = 0U; li < bg_cnt; ++li) {
                ext.bg_layers[li].has_origin = parent_ext.bg_layers[li].has_origin;
                ext.bg_layers[li].origin = parent_ext.bg_layers[li].origin;
            }
        } else if (mode == 2) {
            ext.has_background_origin = false;
            ext.background_origin = GRAVITY_BOX_AREA_PADDING_BOX;
            for (uint8_t li = 0U; li < bg_cnt; ++li) {
                ext.bg_layers[li].has_origin = false;
                ext.bg_layers[li].origin = GRAVITY_BOX_AREA_PADDING_BOX;
            }
        } else if (!orig_layers.empty()) {
            ext.has_background_origin = true;
            ext.background_origin = orig_layers[0];
            for (uint8_t li = 0U; li < bg_cnt; ++li) {
                ext.bg_layers[li].has_origin = true;
                ext.bg_layers[li].origin = orig_layers[static_cast<size_t>(li) % orig_layers.size()];
            }
        }
    }
    {
        auto parse_bg_pos_comp = [&](const char* dp_name,
                                     const std::vector<Token>& vt,
                                     bool horiz,
                                     float& out_pct,
                                     float& out_px,
                                     bool& out_is_px,
                                     GravityCssLength& out_len) {
            if (vt.empty()) return;
            if (vt[0].kind == TokenKind::Percentage) {
                out_pct = static_cast<float>(vt[0].number_value);
                out_is_px = false;
                out_len = GravityCssLength{GRAVITY_LEN_PERCENT, out_pct, 0.0F};
            } else if (vt[0].kind == TokenKind::Ident) {
                const std::string kw = ascii_lower(vt[0].text);
                if (kw == "center") out_pct = 50.0F;
                else if ((horiz && kw == "right") || (!horiz && kw == "bottom")) out_pct = 100.0F;
                else out_pct = 0.0F;
                out_is_px = false;
                out_len = GravityCssLength{GRAVITY_LEN_PERCENT, out_pct, 0.0F};
            } else {
                GravityCssLength lv{};
                bool is_def = false;
                if (parse_length_or_deferred_calc(vt, elem_ctx, false, lv, is_def,
                                                  &font_metric_hint)) {
                    out_px = lv.value;
                    out_is_px = (lv.unit != GRAVITY_LEN_PERCENT);
                    out_len = lv;
                    if ((is_def || token_slice_is_calc(vt)) && out_tree != nullptr &&
                        node != GRAVITY_NODE_INVALID && dp_name != nullptr) {
                        DeferredCalcEntry dce;
                        dce.tokens = vt;
                        dce.ctx = elem_ctx;
                        dce.metric_hint = font_metric_hint;
                        dce.allow_auto = false;
                        out_tree->deferred_calcs[node][dp_name] = std::move(dce);
                    }
                }
            }
        };
        if (auto it = prop_map.find("background-position"); it != prop_map.end()) {
            if (const CandidateDecl* w = select_winning_candidate(it->second)) {
                const int bp_mode = eval_keyword("background-position", false, w);
                if (bp_mode == 1) {
                    const uint8_t bg_cnt = std::max<uint8_t>(1U, ext.extra_bg_layer_count);
                    for (uint8_t li = 0U; li < bg_cnt; ++li) {
                        ext.bg_layers[li].pos_x_pct = parent_ext.bg_layers[0].pos_x_pct;
                        ext.bg_layers[li].pos_y_pct = parent_ext.bg_layers[0].pos_y_pct;
                        ext.bg_layers[li].pos_x_px = parent_ext.bg_layers[0].pos_x_px;
                        ext.bg_layers[li].pos_y_px = parent_ext.bg_layers[0].pos_y_px;
                        ext.bg_layers[li].pos_x = parent_ext.bg_layers[0].pos_x;
                        ext.bg_layers[li].pos_y = parent_ext.bg_layers[0].pos_y;
                        ext.bg_layers[li].pos_x_is_px = parent_ext.bg_layers[0].pos_x_is_px;
                        ext.bg_layers[li].pos_y_is_px = parent_ext.bg_layers[0].pos_y_is_px;
                    }
                } else if (bp_mode == 2) {
                    const uint8_t bg_cnt = std::max<uint8_t>(1U, ext.extra_bg_layer_count);
                    for (uint8_t li = 0U; li < bg_cnt; ++li) {
                        ext.bg_layers[li].pos_x_pct = 0.0F;
                        ext.bg_layers[li].pos_y_pct = 0.0F;
                        ext.bg_layers[li].pos_x_px = 0.0F;
                        ext.bg_layers[li].pos_y_px = 0.0F;
                        ext.bg_layers[li].pos_x = GravityCssLength{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                        ext.bg_layers[li].pos_y = GravityCssLength{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                        ext.bg_layers[li].pos_x_is_px = false;
                        ext.bg_layers[li].pos_y_is_px = false;
                    }
                } else {
                const auto layers = split_tokens_by_comma(w->tokens);
                struct ParsedBgPos {
                    float px = 0.0F, py = 0.0F, px_px = 0.0F, py_px = 0.0F;
                    bool x_is_px = false, y_is_px = false;
                    GravityCssLength lx{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                    GravityCssLength ly{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                };
                auto is_h_kw = [](std::string_view k) noexcept { return k == "left" || k == "right"; };
                auto is_v_kw = [](std::string_view k) noexcept { return k == "top" || k == "bottom"; };
                auto parse_one_bg_pos_layer = [&](const std::vector<Token>& ltoks,
                                                  bool record_deferred) -> ParsedBgPos {
                    ParsedBgPos r{};
                    const auto ws = split_tokens_by_space(ltoks);
                    const char* x_prop = record_deferred ? "background-position-x" : nullptr;
                    const char* y_prop = record_deferred ? "background-position-y" : nullptr;
                    if (ws.size() >= 3U) {
                        r.px = kBgPosCenterPct; r.py = kBgPosCenterPct;
                        r.lx = GravityCssLength{GRAVITY_LEN_PERCENT, kBgPosCenterPct, 0.0F};
                        r.ly = GravityCssLength{GRAVITY_LEN_PERCENT, kBgPosCenterPct, 0.0F};
                        for (size_t wi = 0U; wi < ws.size(); ) {
                            if (ws[wi].size() == 1U && ws[wi][0].kind == TokenKind::Ident) {
                                const std::string kw = ascii_lower(ws[wi][0].text);
                                const bool has_val = (wi + 1U < ws.size()) &&
                                                     !(ws[wi + 1U].size() == 1U && ws[wi + 1U][0].kind == TokenKind::Ident &&
                                                       (is_h_kw(ascii_lower(ws[wi + 1U][0].text)) ||
                                                        is_v_kw(ascii_lower(ws[wi + 1U][0].text)) ||
                                                        ascii_lower(ws[wi + 1U][0].text) == "center"));
                                float ov_pct = 0.0F, ov_px = 0.0F;
                                bool ov_is_px = false;
                                GravityCssLength ov_l{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                                if (has_val) {
                                    parse_bg_pos_comp(is_h_kw(kw) ? x_prop : y_prop,
                                                      ws[wi + 1U], is_h_kw(kw), ov_pct, ov_px, ov_is_px, ov_l);
                                    wi += 2U;
                                } else {
                                    wi += 1U;
                                }
                                if (kw == "left") {
                                    r.px = ov_is_px ? 0.0F : ov_pct;
                                    r.px_px = ov_is_px ? ov_px : 0.0F;
                                    r.x_is_px = ov_is_px;
                                    r.lx = ov_is_px ? GravityCssLength{GRAVITY_LEN_PX, ov_px, 0.0F}
                                                    : GravityCssLength{GRAVITY_LEN_PERCENT, ov_pct, 0.0F};
                                } else if (kw == "right") {
                                    r.px = ov_is_px ? kBgPosEndPct : (kBgPosEndPct - ov_pct);
                                    r.px_px = ov_is_px ? -ov_px : 0.0F;
                                    r.x_is_px = ov_is_px;
                                    r.lx = ov_is_px ? GravityCssLength{GRAVITY_LEN_CALC, -ov_px, kBgPosEndPct}
                                                    : GravityCssLength{GRAVITY_LEN_PERCENT, kBgPosEndPct - ov_pct, 0.0F};
                                } else if (kw == "top") {
                                    r.py = ov_is_px ? 0.0F : ov_pct;
                                    r.py_px = ov_is_px ? ov_px : 0.0F;
                                    r.y_is_px = ov_is_px;
                                    r.ly = ov_is_px ? GravityCssLength{GRAVITY_LEN_PX, ov_px, 0.0F}
                                                    : GravityCssLength{GRAVITY_LEN_PERCENT, ov_pct, 0.0F};
                                } else if (kw == "bottom") {
                                    r.py = ov_is_px ? kBgPosEndPct : (kBgPosEndPct - ov_pct);
                                    r.py_px = ov_is_px ? -ov_px : 0.0F;
                                    r.y_is_px = ov_is_px;
                                    r.ly = ov_is_px ? GravityCssLength{GRAVITY_LEN_CALC, -ov_px, kBgPosEndPct}
                                                    : GravityCssLength{GRAVITY_LEN_PERCENT, kBgPosEndPct - ov_pct, 0.0F};
                                }
                                continue;
                            }
                            wi += 1U;
                        }
                    } else {
                        const bool swap_xy = (ws.size() >= 2U) &&
                                             (ws[0].size() == 1U && ws[0][0].kind == TokenKind::Ident) &&
                                             (ws[1].size() == 1U && ws[1][0].kind == TokenKind::Ident) &&
                                             ((is_v_kw(ascii_lower(ws[0][0].text)) &&
                                               (is_h_kw(ascii_lower(ws[1][0].text)) || ascii_lower(ws[1][0].text) == "center")) ||
                                              (ascii_lower(ws[0][0].text) == "center" && is_h_kw(ascii_lower(ws[1][0].text))));
                        const auto& wx = swap_xy ? ws[1] : ws[0];
                        const auto& wy = swap_xy ? ws[0] : ws[1];
                        if (!ws.empty()) parse_bg_pos_comp(x_prop, wx, true, r.px, r.px_px, r.x_is_px, r.lx);
                        if (ws.size() >= 2U) {
                            parse_bg_pos_comp(y_prop, wy, false, r.py, r.py_px, r.y_is_px, r.ly);
                        } else if (!ws.empty() && ws[0].size() == 1U && ws[0][0].kind == TokenKind::Ident) {
                            const std::string kw = ascii_lower(ws[0][0].text);
                            if (kw == "top") {
                                r.py = 0.0F; r.px = kBgPosCenterPct;
                                r.lx = GravityCssLength{GRAVITY_LEN_PERCENT, kBgPosCenterPct, 0.0F};
                                r.ly = GravityCssLength{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                            } else if (kw == "bottom") {
                                r.py = kBgPosEndPct; r.px = kBgPosCenterPct;
                                r.lx = GravityCssLength{GRAVITY_LEN_PERCENT, kBgPosCenterPct, 0.0F};
                                r.ly = GravityCssLength{GRAVITY_LEN_PERCENT, kBgPosEndPct, 0.0F};
                            } else {
                                r.py = kBgPosCenterPct;
                                r.ly = GravityCssLength{GRAVITY_LEN_PERCENT, kBgPosCenterPct, 0.0F};
                            }
                        } else {
                            r.py = kBgPosCenterPct;
                            r.ly = GravityCssLength{GRAVITY_LEN_PERCENT, kBgPosCenterPct, 0.0F};
                        }
                    }
                    return r;
                };
                std::vector<ParsedBgPos> parsed_pos;
                parsed_pos.reserve(std::max<size_t>(1U, layers.size()));
                if (layers.empty()) {
                    parsed_pos.push_back(parse_one_bg_pos_layer(w->tokens, true));
                } else {
                    for (size_t li_m = 0U; li_m < layers.size(); ++li_m) {
                        parsed_pos.push_back(parse_one_bg_pos_layer(layers[li_m], li_m == 0U));
                    }
                }
                if (parsed_pos.size() > 1U) {
                    std::string ml_ser;
                    auto fmt_bp_len = [](const GravityCssLength& l) -> std::string {
                        constexpr size_t kBgPosFmtBufCap = 64U;
                        char lbuf[kBgPosFmtBufCap]{};
                        if (l.unit == GRAVITY_LEN_PX) {
                            std::snprintf(lbuf, sizeof(lbuf), "%gpx", static_cast<double>(l.value));
                        } else {
                            std::snprintf(lbuf, sizeof(lbuf), "%g%%", static_cast<double>(l.value));
                        }
                        return std::string(lbuf);
                    };
                    for (size_t li_m = 0U; li_m < parsed_pos.size(); ++li_m) {
                        if (li_m > 0U) ml_ser.append(", ");
                        ml_ser.append(fmt_bp_len(parsed_pos[li_m].lx));
                        ml_ser.push_back(' ');
                        ml_ser.append(fmt_bp_len(parsed_pos[li_m].ly));
                    }
                    extra_vals.extra_ser_props["background-position"] = std::move(ml_ser);
                }
                const uint8_t bg_cnt = std::max<uint8_t>(1U, ext.extra_bg_layer_count);
                for (uint8_t li = 0U; li < bg_cnt; ++li) {
                    const ParsedBgPos& pp = parsed_pos[static_cast<size_t>(li) % parsed_pos.size()];
                    ext.bg_layers[li].pos_x_pct = pp.px;
                    ext.bg_layers[li].pos_y_pct = pp.py;
                    ext.bg_layers[li].pos_x_px = pp.px_px;
                    ext.bg_layers[li].pos_y_px = pp.py_px;
                    ext.bg_layers[li].pos_x = pp.lx;
                    ext.bg_layers[li].pos_y = pp.ly;
                    ext.bg_layers[li].pos_x_is_px = pp.x_is_px;
                    ext.bg_layers[li].pos_y_is_px = pp.y_is_px;
                }
                }
            }
        }
        auto parse_bg_pos_axis_tokens = [&](const char* dp_name,
                                            const std::vector<std::vector<Token>>& ws,
                                            bool horiz,
                                            float& out_pct,
                                            float& out_px,
                                            bool& out_is_px,
                                            GravityCssLength& out_len) {
            if (ws.empty()) return;
            /* CSS Backgrounds 4 §3.6: 2-value <edge> <offset> syntax (e.g. right 100px, bottom 100px). */
            if (ws.size() >= 2U && ws[0].size() == 1U && ws[0][0].kind == TokenKind::Ident) {
                const std::string kw = ascii_lower(ws[0][0].text);
                const bool is_end_edge = (horiz && kw == "right") || (!horiz && kw == "bottom");
                const bool is_start_edge = (horiz && kw == "left") || (!horiz && kw == "top");
                if (is_end_edge || is_start_edge) {
                    GravityCssLength off{};
                    bool is_def = false;
                    if (parse_length_or_deferred_calc(ws[1], elem_ctx, false, off, is_def, &font_metric_hint)) {
                        if (is_start_edge) {
                            out_len = off;
                            out_is_px = (off.unit == GRAVITY_LEN_PX);
                            out_px = (off.unit == GRAVITY_LEN_PX) ? off.value : 0.0F;
                            out_pct = (off.unit == GRAVITY_LEN_PERCENT) ? off.value : 0.0F;
                        } else if (off.unit == GRAVITY_LEN_PERCENT) {
                            out_pct = kBgPosEndPct - off.value;
                            out_is_px = false;
                            out_len = GravityCssLength{GRAVITY_LEN_PERCENT, out_pct, 0.0F};
                        } else if (off.unit == GRAVITY_LEN_PX) {
                            out_pct = kBgPosEndPct;
                            out_px = -off.value;
                            out_is_px = false;
                            out_len = GravityCssLength{GRAVITY_LEN_CALC, -off.value, kBgPosEndPct};
                        } else if (off.unit == GRAVITY_LEN_CALC) {
                            out_pct = kBgPosEndPct - off.percent;
                            out_px = -off.value;
                            out_is_px = false;
                            out_len = GravityCssLength{GRAVITY_LEN_CALC, -off.value, kBgPosEndPct - off.percent};
                        }
                        return;
                    }
                }
            }
            parse_bg_pos_comp(dp_name, ws[0], horiz, out_pct, out_px, out_is_px, out_len);
        };
        if (auto it = prop_map.find("background-position-x"); it != prop_map.end()) {
            if (const CandidateDecl* w = select_winning_candidate(it->second)) {
                const auto ws = split_tokens_by_space(w->tokens);
                if (!ws.empty()) {
                    float px = 0.0F, px_px = 0.0F;
                    bool x_is_px = false;
                    GravityCssLength lx{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                    parse_bg_pos_axis_tokens("background-position-x", ws, true, px, px_px, x_is_px, lx);
                    const uint8_t bg_cnt = std::max<uint8_t>(1U, ext.extra_bg_layer_count);
                    for (uint8_t li = 0U; li < bg_cnt; ++li) {
                        ext.bg_layers[li].pos_x_pct = px;
                        ext.bg_layers[li].pos_x_px = px_px;
                        ext.bg_layers[li].pos_x = lx;
                        ext.bg_layers[li].pos_x_is_px = x_is_px;
                    }
                }
            }
        }
        if (auto it = prop_map.find("background-position-y"); it != prop_map.end()) {
            if (const CandidateDecl* w = select_winning_candidate(it->second)) {
                const auto ws = split_tokens_by_space(w->tokens);
                if (!ws.empty()) {
                    float py = 0.0F, py_px = 0.0F;
                    bool y_is_px = false;
                    GravityCssLength ly{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                    parse_bg_pos_axis_tokens("background-position-y", ws, false, py, py_px, y_is_px, ly);
                    const uint8_t bg_cnt = std::max<uint8_t>(1U, ext.extra_bg_layer_count);
                    for (uint8_t li = 0U; li < bg_cnt; ++li) {
                        ext.bg_layers[li].pos_y_pct = py;
                        ext.bg_layers[li].pos_y_px = py_px;
                        ext.bg_layers[li].pos_y = ly;
                        ext.bg_layers[li].pos_y_is_px = y_is_px;
                    }
                }
            }
        }
    }
    if (auto it = prop_map.find("background-size"); it != prop_map.end()) {
        struct ParsedBgSize {
            GravityCssBgSizeKind sk = GRAVITY_BG_SIZE_AUTO;
            float sw = 0.0F, sh = 0.0F;
            GravityCssLength lw{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
            GravityCssLength lh{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
        };
        std::vector<ParsedBgSize> sz_layers;
        int mode = 2;
        (void)select_valid_candidate_or_unset(
            it->second, "background-size", false, mode, [&](const CandidateDecl& cand) -> bool {
                sz_layers.clear();
                const auto layers = split_tokens_by_comma(cand.tokens);
                if (layers.empty()) return false;
                auto is_nonneg_bg_len = [](const GravityCssLength& l) noexcept {
                    return l.unit == GRAVITY_LEN_AUTO || l.unit == GRAVITY_LEN_CALC ||
                           ((l.unit == GRAVITY_LEN_PX || l.unit == GRAVITY_LEN_PERCENT) &&
                            l.value >= 0.0F);
                };
                for (const auto& ltoks : layers) {
                    const auto ws = split_tokens_by_space(ltoks);
                    ParsedBgSize ps{};
                    if (ws.size() == 1U && ws[0].size() == 1U && ws[0][0].kind == TokenKind::Ident) {
                        const std::string kw = ascii_lower(ws[0][0].text);
                        if (kw == "cover") { ps.sk = GRAVITY_BG_SIZE_COVER; sz_layers.push_back(ps); continue; }
                        if (kw == "contain") { ps.sk = GRAVITY_BG_SIZE_CONTAIN; sz_layers.push_back(ps); continue; }
                        if (kw == "auto") { ps.sk = GRAVITY_BG_SIZE_AUTO; sz_layers.push_back(ps); continue; }
                        return false;
                    }
                    if (ws.empty() || ws.size() > 2U) return false;
                    if (!parse_length_from_tokens(ws[0], elem_ctx, true, ps.lw, &font_metric_hint) ||
                        !is_nonneg_bg_len(ps.lw)) {
                        return false;
                    }
                    if (ws.size() >= 2U) {
                        if (!parse_length_from_tokens(ws[1], elem_ctx, true, ps.lh, &font_metric_hint) ||
                            !is_nonneg_bg_len(ps.lh)) {
                            return false;
                        }
                    }
                    ps.sk = (ps.lw.unit == GRAVITY_LEN_AUTO && ps.lh.unit == GRAVITY_LEN_AUTO)
                                ? GRAVITY_BG_SIZE_AUTO
                                : GRAVITY_BG_SIZE_EXPLICIT;
                    ps.sw = (ps.lw.unit == GRAVITY_LEN_PX) ? ps.lw.value : 0.0F;
                    ps.sh = (ps.lh.unit == GRAVITY_LEN_PX) ? ps.lh.value : 0.0F;
                    sz_layers.push_back(ps);
                }
                return true;
            });
        const uint8_t bg_cnt = std::max<uint8_t>(1U, ext.extra_bg_layer_count);
        if (mode == 1) {
            for (uint8_t li = 0U; li < bg_cnt; ++li) {
                ext.bg_layers[li].size_kind = parent_ext.bg_layers[li].size_kind;
                ext.bg_layers[li].size_w_px = parent_ext.bg_layers[li].size_w_px;
                ext.bg_layers[li].size_h_px = parent_ext.bg_layers[li].size_h_px;
                ext.bg_layers[li].size_w = parent_ext.bg_layers[li].size_w;
                ext.bg_layers[li].size_h = parent_ext.bg_layers[li].size_h;
            }
        } else if (mode == 2) {
            for (uint8_t li = 0U; li < bg_cnt; ++li) {
                const float keep_dppx = (ext.bg_layers[li].size_kind == GRAVITY_BG_SIZE_AUTO)
                                            ? ext.bg_layers[li].size_w_px
                                            : 0.0F;
                ext.bg_layers[li].size_kind = GRAVITY_BG_SIZE_AUTO;
                ext.bg_layers[li].size_w_px = keep_dppx;
                ext.bg_layers[li].size_h_px = 0.0F;
                ext.bg_layers[li].size_w = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                ext.bg_layers[li].size_h = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
            }
        } else if (!sz_layers.empty()) {
            for (uint8_t li = 0U; li < bg_cnt; ++li) {
                const ParsedBgSize& ps = sz_layers[static_cast<size_t>(li) % sz_layers.size()];
                const float keep_dppx = (ps.sk == GRAVITY_BG_SIZE_AUTO &&
                                         ext.bg_layers[li].size_kind == GRAVITY_BG_SIZE_AUTO)
                                            ? ext.bg_layers[li].size_w_px
                                            : ps.sw;
                ext.bg_layers[li].size_kind = ps.sk;
                ext.bg_layers[li].size_w_px = keep_dppx;
                ext.bg_layers[li].size_h_px = ps.sh;
                ext.bg_layers[li].size_w = ps.lw;
                ext.bg_layers[li].size_h = ps.lh;
            }
        }
    }
    if (auto it = prop_map.find("box-shadow"); it != prop_map.end()) {
        int mode = 2;
        GravityCssBoxShadow parsed_first{};
        bool parsed_first_inset = false;
        uint8_t parsed_extra_cnt = 0U;
        GravityCssBoxShadow parsed_extra[GRAVITY_CSS_MAX_SHADOWS]{};
        bool parsed_extra_inset[GRAVITY_CSS_MAX_SHADOWS]{};
        uint32_t parsed_cc_mask = 0U;
        std::array<std::vector<Token>, static_cast<size_t>(GRAVITY_CSS_MAX_SHADOWS) + 1U> parsed_cc_toks{};
        (void)select_valid_candidate_or_unset(
            it->second, "box-shadow", false, mode, [&](const CandidateDecl& cand) -> bool {
                return parse_box_shadow_visual_fx(
                    cand.tokens, resolved_color_val, style.color, elem_prefers_dark, elem_ctx,
                    font_metric_hint, parsed_first, parsed_first_inset, parsed_extra_cnt,
                    parsed_extra, parsed_extra_inset, parsed_cc_mask, parsed_cc_toks);
            });
        if (mode == 1) {
            style.box_shadow = parent_style.box_shadow;
            ext.box_shadow_inset = parent_ext.box_shadow_inset;
            ext.extra_shadow_count = parent_ext.extra_shadow_count;
            for (size_t k = 0U; k < static_cast<size_t>(GRAVITY_CSS_MAX_SHADOWS); ++k) {
                ext.extra_shadows[k] = parent_ext.extra_shadows[k];
                ext.extra_shadows_inset[k] = parent_ext.extra_shadows_inset[k];
            }
            /* Re-fetch parent entry safely (cc_cache.nodes may have rehashed after color props). */
            if (cc_parent_node != GRAVITY_NODE_INVALID) {
                if (const auto pit = cc_cache.nodes.find(cc_parent_node);
                    pit != cc_cache.nodes.end() && pit->second.box_shadow_cc_mask != 0U) {
                    const uint32_t pmask = pit->second.box_shadow_cc_mask;
                    const auto ptoks = pit->second.box_shadow_color_tokens;
                    auto resolve_inh_sh_color = [&](size_t si) -> GravityCssColor {
                        if (!ptoks[si].empty()) {
                            CssColorValue cv{};
                            GravityCssColor lc{};
                            if (parse_css_color_value(ptoks[si], resolved_color_val, elem_prefers_dark, cv, &elem_ctx)) {
                                return css_color_to_u8(cv);
                            }
                            if (parse_color_with_scheme(ptoks[si], style.color, elem_prefers_dark, lc, &elem_ctx)) {
                                return lc;
                            }
                        }
                        return style.color;
                    };
                    if ((pmask & 1U) != 0U && style.box_shadow.has_shadow) {
                        style.box_shadow.color = resolve_inh_sh_color(0U);
                    }
                    for (size_t k = 0U; k < static_cast<size_t>(ext.extra_shadow_count) &&
                                       k < static_cast<size_t>(GRAVITY_CSS_MAX_SHADOWS); ++k) {
                        if ((pmask & (1U << (k + 1U))) != 0U && ext.extra_shadows[k].has_shadow) {
                            ext.extra_shadows[k].color = resolve_inh_sh_color(k + 1U);
                        }
                    }
                    if (node != GRAVITY_NODE_INVALID) {
                        auto& ne = cc_cache.nodes[node];
                        ne.box_shadow_cc_mask = pmask;
                        ne.box_shadow_color_tokens = ptoks;
                    }
                }
            }
        } else if (mode == 2) {
            style.box_shadow = initial_style.box_shadow;
            ext.box_shadow_inset = false;
            ext.extra_shadow_count = 0U;
        } else {
            style.box_shadow = parsed_first;
            ext.box_shadow_inset = parsed_first_inset;
            ext.extra_shadow_count = parsed_extra_cnt;
            for (size_t k = 0U; k < static_cast<size_t>(GRAVITY_CSS_MAX_SHADOWS); ++k) {
                ext.extra_shadows[k] = parsed_extra[k];
                ext.extra_shadows_inset[k] = parsed_extra_inset[k];
            }
            if (node != GRAVITY_NODE_INVALID && parsed_cc_mask != 0U) {
                auto& ne = cc_cache.nodes[node];
                ne.box_shadow_cc_mask = parsed_cc_mask;
                ne.box_shadow_color_tokens = std::move(parsed_cc_toks);
            }
        }
    }
    if (auto it = prop_map.find("text-shadow"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("text-shadow", true, w);
        if (mode == 1) ext.text_shadow = parent_ext.text_shadow;
        else if (mode == 2) ext.text_shadow = initial_ext.text_shadow;
        else parse_text_shadow_from_tokens(w->tokens, style.color, elem_ctx, ext.text_shadow);
    }
    if (auto it = prop_map.find("mix-blend-mode"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("mix-blend-mode", false, w);
        if (mode == 1) ext.mix_blend_mode = parent_ext.mix_blend_mode;
        else if (mode == 2) ext.mix_blend_mode = initial_ext.mix_blend_mode;
        else {
            const std::string lw = ident_lower(w->tokens);
            if (lw == "multiply") ext.mix_blend_mode = GRAVITY_BLEND_MULTIPLY;
            else if (lw == "screen") ext.mix_blend_mode = GRAVITY_BLEND_SCREEN;
            else if (lw == "overlay") ext.mix_blend_mode = GRAVITY_BLEND_OVERLAY;
            else if (lw == "darken") ext.mix_blend_mode = GRAVITY_BLEND_DARKEN;
            else if (lw == "lighten") ext.mix_blend_mode = GRAVITY_BLEND_LIGHTEN;
            else if (lw == "color-dodge") ext.mix_blend_mode = GRAVITY_BLEND_COLOR_DODGE;
            else if (lw == "color-burn") ext.mix_blend_mode = GRAVITY_BLEND_COLOR_BURN;
            else if (lw == "hard-light") ext.mix_blend_mode = GRAVITY_BLEND_HARD_LIGHT;
            else if (lw == "soft-light") ext.mix_blend_mode = GRAVITY_BLEND_SOFT_LIGHT;
            else if (lw == "difference") ext.mix_blend_mode = GRAVITY_BLEND_DIFFERENCE;
            else if (lw == "exclusion") ext.mix_blend_mode = GRAVITY_BLEND_EXCLUSION;
            else ext.mix_blend_mode = GRAVITY_BLEND_NORMAL;
        }
    }
    if (auto it = prop_map.find("isolation"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            ext.isolate = (ident_lower(w->tokens) == "isolate");
        }
    }
    if (auto it = prop_map.find("clip-path"); it != prop_map.end()) {
        int mode = 2;
        GravityCssClipPath parsed_cp{};
        const std::array<GravityStyleTree::BorderRadiusPair, 4>* cp_br_pairs = nullptr;
        if (out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
            if (const auto brit = out_tree->border_radius_pairs.find(node);
                brit != out_tree->border_radius_pairs.end()) {
                cp_br_pairs = &brit->second;
            }
        }
        (void)select_valid_candidate_or_unset(
            it->second, "clip-path", false, mode, [&](const CandidateDecl& cand) -> bool {
                if (parse_clip_path_visual_fx(cand.tokens, elem_ctx, font_metric_hint, style,
                                              phase7_box_sizing, ext.effective_zoom, parsed_cp, cp_br_pairs)) {
                    return true;
                }
                return parse_clip_path_from_tokens(cand.tokens, elem_ctx, parsed_cp);
            });
        if (mode == 1) ext.clip_path = parent_ext.clip_path;
        else if (mode == 2) ext.clip_path = initial_ext.clip_path;
        else ext.clip_path = parsed_cp;
    }
    /* CSS 2.1 §11.1.2 / CSS Masking 1 §8: legacy clip: rect(t, r, b, l) applies when position is absolute|fixed.
       Note: Phase 9 resolves style.position after Phase 7, so inspect prop_map("position") directly. */
    const bool is_abs_or_fixed_pos = [&]() -> bool {
        if (auto pit = prop_map.find("position"); pit != prop_map.end()) {
            const CandidateDecl* pw = select_winning_candidate(pit->second);
            const int pmode = eval_keyword("position", false, pw);
            if (pmode == 1) {
                return parent_style.position == GRAVITY_POSITION_ABSOLUTE ||
                       parent_style.position == GRAVITY_POSITION_FIXED;
            }
            if (pmode == 0 && pw != nullptr) {
                const std::string plw = ident_lower(pw->tokens);
                return plw == "absolute" || plw == "fixed";
            }
        }
        return false;
    }();
    if (ext.clip_path.kind == GRAVITY_CLIP_PATH_NONE && is_abs_or_fixed_pos) {
        if (auto it = prop_map.find("clip"); it != prop_map.end()) {
            int mode = 2;
            GravityCssClipPath clip_cp{};
            bool has_clip_rect = false;
            (void)select_valid_candidate_or_unset(
                it->second, "clip", false, mode, [&](const CandidateDecl& cand) -> bool {
                    const auto tr = trim_ws_token_edges(cand.tokens);
                    if (is_keyword_token(tr, "auto")) {
                        has_clip_rect = false;
                        return true;
                    }
                    if (tr.size() < 2U || tr[0].kind != TokenKind::Function ||
                        ascii_lower(tr[0].text) != "rect" || tr.back().kind != TokenKind::RightParen) {
                        return false;
                    }
                    std::vector<Token> inner(tr.begin() + 1U, tr.end() - 1U);
                    auto args = split_tokens_by_comma(inner);
                    if (args.size() == 1U) {
                        args = split_tokens_by_space(inner);
                    }
                    if (args.size() != 4U) return false;
                    ClipAffineCoord rt{}, rr{}, rb{}, rl{};
                    auto parse_legacy_edge = [&](const std::vector<Token>& et, bool is_end, ClipAffineCoord& dst) -> bool {
                        const auto ett = trim_ws_token_edges(et);
                        if (is_keyword_token(ett, "auto")) {
                            dst = ClipAffineCoord{is_end ? 1.0F : 0.0F, 0.0F};
                            return true;
                        }
                        if (!parse_clip_affine_length(ett, elem_ctx, font_metric_hint, dst)) return false;
                        if (dst.pct_frac != 0.0F) return false;
                        return true;
                    };
                    if (!parse_legacy_edge(args[0], false, rt) || !parse_legacy_edge(args[1], true, rr) ||
                        !parse_legacy_edge(args[2], true, rb) || !parse_legacy_edge(args[3], false, rl)) {
                        return false;
                    }
                    /* CSS Masking 1 §8: mark legacy clip: with negative inset_radius sentinel so
                       display_list emits a non-stacking-context clip instead of creating a stacking context. */
                    constexpr float kLegacyClipNoStackingTag = -1.0F;
                    clip_cp = GravityCssClipPath{};
                    clip_cp.kind = GRAVITY_CLIP_PATH_INSET;
                    clip_cp.reference_box = GRAVITY_BOX_AREA_BORDER_BOX;
                    clip_cp.inset_radius = kLegacyClipNoStackingTag;
                    clip_cp.point_count = kClipExtParamsTag;
                    clip_cp.poly_xy[0] = rt.pct_frac;             clip_cp.poly_xy[1] = rt.px;
                    clip_cp.poly_xy[2] = 1.0F - rr.pct_frac;      clip_cp.poly_xy[3] = -rr.px;
                    clip_cp.poly_xy[4] = 1.0F - rb.pct_frac;      clip_cp.poly_xy[5] = -rb.px;
                    clip_cp.poly_xy[6] = rl.pct_frac;             clip_cp.poly_xy[7] = rl.px;
                    clip_cp.poly_xy[24] = 0.0F;
                    has_clip_rect = true;
                    return true;
                });
            if (mode == 0 && has_clip_rect) {
                ext.clip_path = clip_cp;
            }
        }
    }
    if (auto it = prop_map.find("filter"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("filter", false, w);
        if (mode == 1) {
            ext.filter = parent_ext.filter;
            ext.has_filter_effect = parent_ext.has_filter_effect;
        } else if (mode == 2) {
            ext.filter = initial_ext.filter;
            ext.has_filter_effect = initial_ext.has_filter_effect;
        } else {
            const bool parsed = parse_filter_from_tokens(w->tokens, style.color, elem_ctx, ext.filter);
            ext.has_filter_effect = (parsed && !is_keyword_token(w->tokens, "none"));
        }
    }
    if (auto it = prop_map.find("backdrop-filter"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("backdrop-filter", false, w);
        if (mode == 1) {
            ext.backdrop_filter = parent_ext.backdrop_filter;
            ext.has_filter_effect = ext.has_filter_effect || parent_ext.has_filter_effect;
        } else if (mode == 2) {
            ext.backdrop_filter = initial_ext.backdrop_filter;
        } else if (parse_filter_from_tokens(w->tokens, style.color, elem_ctx, ext.backdrop_filter) &&
                   !is_keyword_token(w->tokens, "none")) {
            ext.has_filter_effect = true;
        }
    }
    if (auto it = prop_map.find("will-change"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("will-change", false, w);
        if (mode == 1) ext.will_change_cb = parent_ext.will_change_cb;
        else if (mode == 2) ext.will_change_cb = initial_ext.will_change_cb;
        else {
            bool cb = false;
            std::string wc_ser;
            for (const Token& tk : w->tokens) {
                if (tk.kind != TokenKind::Ident) continue;
                const std::string kw = ascii_lower(tk.text);
                if (kw == "auto") {
                    wc_ser = "auto";
                    cb = false;
                    break;
                }
                if (!wc_ser.empty()) wc_ser.append(", ");
                wc_ser.append(kw);
                if (kw == "transform" || kw == "filter" || kw == "backdrop-filter" ||
                    kw == "perspective" || kw == "contain" || kw == "scale" ||
                    kw == "rotate" || kw == "translate") {
                    cb = true;
                }
                if (kw == "opacity" || kw == "mix-blend-mode" || kw == "isolation" ||
                    kw == "mask" || kw == "mask-image" || kw == "clip-path") {
                    /* CSS Will Change 1 §2.2: establishes stacking context / isolated group (not CB). */
                    ext.isolate = true;
                }
            }
            if (!wc_ser.empty()) extra_vals.extra_ser_props["will-change"] = std::move(wc_ser);
            ext.will_change_cb = cb;
        }
    }

    uint8_t mask_layer_flags = 0U;
    GravityCssBgRepeatAxis mask_rep_x = GRAVITY_BG_REPEAT_AXIS_REPEAT;
    GravityCssBgRepeatAxis mask_rep_y = GRAVITY_BG_REPEAT_AXIS_REPEAT;
    if (auto it = prop_map.find("mask-image"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("mask-image", false, w);
        if (mode == 1) {
            ext.has_mask_gradient = parent_ext.has_mask_gradient;
            ext.mask_gradient = parent_ext.mask_gradient;
            std::memcpy(ext.mask_image_url, parent_ext.mask_image_url, sizeof(ext.mask_image_url));
            read_mask_meta_tail(ext.mask_image_url, mask_rep_x, mask_rep_y, mask_layer_flags);
        } else if (mode == 2) {
            ext.has_mask_gradient = false;
            ext.mask_gradient = GravityCssGradient{};
            std::memset(ext.mask_image_url, 0, sizeof(ext.mask_image_url));
        } else {
            std::memset(ext.mask_image_url, 0, sizeof(ext.mask_image_url));
            ext.has_mask_gradient = false;
            const auto mlayers = split_tokens_by_comma(w->tokens);
            std::vector<std::string> mask_urls;
            size_t mask_grad_count = 0U;
            for (const auto& ml : mlayers) {
                const auto tr = trim_ws_token_edges(ml);
                if (tr.empty() || is_keyword_token(tr, "none")) continue;
                std::string mu;
                if (extract_src_or_url(tr, false, mu) && !mu.empty()) {
                    mask_urls.push_back(mu);
                } else {
                    GravityCssGradient tmp_grad{};
                    GravityCssGradientKind mk = GRAVITY_GRADIENT_LINEAR;
                    bool mrep = false;
                    float mcx = kGradDefaultCenterPct, mcy = kGradDefaultCenterPct;
                    if (parse_gradient_visual_fx(tr, resolved_color_val, elem_prefers_dark, elem_ctx,
                                                 tmp_grad, mk, mrep, mcx, mcy,
                                                 0.0F, 0.0F, &font_metric_hint) ||
                        parse_gradient_ex_from_tokens(tr, style.color, tmp_grad, mk, mrep,
                                                      mcx, mcy, &elem_ctx)) {
                        if (!ext.has_mask_gradient) {
                            ext.mask_gradient = tmp_grad;
                            ext.has_mask_gradient = true;
                        }
                        ++mask_grad_count;
                    }
                }
            }
            if (!mask_urls.empty()) {
                const size_t n = std::min(mask_urls[0].size(),
                                          static_cast<size_t>(kMaskMetaSig0Idx - 1U));
                std::memcpy(ext.mask_image_url, mask_urls[0].data(), n);
                ext.mask_image_url[n] = '\0';
                if (mask_urls.size() >= 2U && mask_urls[0] == mask_urls[1]) {
                    mask_layer_flags |= kMaskFlagSameSecondLayer;
                }
            } else if (mask_grad_count >= 2U) {
                mask_layer_flags |= kMaskFlagSameSecondLayer;
            }
        }
    }
    if (auto it = prop_map.find("mask-repeat"); it != prop_map.end()) {
        int mode = 2;
        GravityCssBgRepeatAxis rx = GRAVITY_BG_REPEAT_AXIS_REPEAT;
        GravityCssBgRepeatAxis ry = GRAVITY_BG_REPEAT_AXIS_REPEAT;
        (void)select_valid_candidate_or_unset(
            it->second, "mask-repeat", false, mode, [&](const CandidateDecl& cand) -> bool {
                const auto layers = split_tokens_by_comma(cand.tokens);
                if (layers.empty()) return false;
                return parse_repeat_layer_tokens(layers[0], rx, ry);
            });
        if (mode == 1) {
            ext.mask_repeat = parent_ext.mask_repeat;
            uint8_t dummy_f = 0U;
            read_mask_meta_tail(parent_ext.mask_image_url, mask_rep_x, mask_rep_y, dummy_f);
        } else if (mode == 2) {
            ext.mask_repeat = GRAVITY_BG_REPEAT;
            mask_rep_x = GRAVITY_BG_REPEAT_AXIS_REPEAT;
            mask_rep_y = GRAVITY_BG_REPEAT_AXIS_REPEAT;
        } else {
            mask_rep_x = rx;
            mask_rep_y = ry;
            ext.mask_repeat = legacy_repeat_from_axes(rx, ry);
        }
    }
    if (mask_rep_x != GRAVITY_BG_REPEAT_AXIS_INHERIT || mask_rep_y != GRAVITY_BG_REPEAT_AXIS_INHERIT ||
        mask_layer_flags != 0U) {
        write_mask_meta_tail(ext.mask_image_url, mask_rep_x, mask_rep_y, mask_layer_flags);
    }
    if (auto it = prop_map.find("mask-position"); it != prop_map.end()) {
        int mode = 2;
        ClipAffineCoord mcx{kClipDefaultCenterFrac, 0.0F};
        ClipAffineCoord mcy{kClipDefaultCenterFrac, 0.0F};
        (void)select_valid_candidate_or_unset(
            it->second, "mask-position", false, mode, [&](const CandidateDecl& cand) -> bool {
                const auto layers = split_tokens_by_comma(cand.tokens);
                if (layers.empty()) return false;
                const auto ws = split_tokens_by_space(layers[0]);
                return parse_clip_position(ws, elem_ctx, font_metric_hint, mcx, mcy);
            });
        if (mode == 1) {
            ext.mask_pos_x_pct = parent_ext.mask_pos_x_pct;
            ext.mask_pos_y_pct = parent_ext.mask_pos_y_pct;
            ext.mask_pos_x_px = parent_ext.mask_pos_x_px;
            ext.mask_pos_y_px = parent_ext.mask_pos_y_px;
            ext.mask_pos_x_is_px = parent_ext.mask_pos_x_is_px;
            ext.mask_pos_y_is_px = parent_ext.mask_pos_y_is_px;
        } else if (mode == 2) {
            ext.mask_pos_x_pct = kGradDefaultCenterPct;
            ext.mask_pos_y_pct = kGradDefaultCenterPct;
            ext.mask_pos_x_px = 0.0F;
            ext.mask_pos_y_px = 0.0F;
            ext.mask_pos_x_is_px = false;
            ext.mask_pos_y_is_px = false;
        } else {
            constexpr float kMaskPosZeroEps = 1.0e-6F;
            ext.mask_pos_x_pct = mcx.pct_frac * kGradFullPct;
            ext.mask_pos_x_px = mcx.px;
            ext.mask_pos_x_is_px = (std::fabs(mcx.pct_frac) < kMaskPosZeroEps && std::fabs(mcx.px) > kMaskPosZeroEps);
            ext.mask_pos_y_pct = mcy.pct_frac * kGradFullPct;
            ext.mask_pos_y_px = mcy.px;
            ext.mask_pos_y_is_px = (std::fabs(mcy.pct_frac) < kMaskPosZeroEps && std::fabs(mcy.px) > kMaskPosZeroEps);
        }
    }
    if (auto it = prop_map.find("mask-mode"); it != prop_map.end()) {
        int mode = 2;
        GravityCssMaskMode mm = GRAVITY_MASK_MODE_MATCH_SOURCE;
        (void)select_valid_candidate_or_unset(
            it->second, "mask-mode", false, mode, [&](const CandidateDecl& cand) -> bool {
                const auto layers = split_tokens_by_comma(cand.tokens);
                if (layers.empty()) return false;
                const std::string lw = ident_lower(layers[0]);
                if (lw == "alpha") { mm = GRAVITY_MASK_MODE_ALPHA; return true; }
                if (lw == "luminance") { mm = GRAVITY_MASK_MODE_LUMINANCE; return true; }
                if (lw == "match-source") { mm = GRAVITY_MASK_MODE_MATCH_SOURCE; return true; }
                return false;
            });
        if (mode == 1) ext.mask_mode = parent_ext.mask_mode;
        else if (mode == 2) ext.mask_mode = GRAVITY_MASK_MODE_MATCH_SOURCE;
        else ext.mask_mode = mm;
    }
    if (auto it = prop_map.find("mask-composite"); it != prop_map.end()) {
        int mode = 2;
        GravityCssMaskComposite mc = GRAVITY_MASK_COMPOSITE_ADD;
        (void)select_valid_candidate_or_unset(
            it->second, "mask-composite", false, mode, [&](const CandidateDecl& cand) -> bool {
                const auto layers = split_tokens_by_comma(cand.tokens);
                if (layers.empty()) return false;
                const std::string lw = ident_lower(layers[0]);
                if (lw == "add" || lw == "source-over") { mc = GRAVITY_MASK_COMPOSITE_ADD; return true; }
                if (lw == "subtract" || lw == "source-out") { mc = GRAVITY_MASK_COMPOSITE_SUBTRACT; return true; }
                if (lw == "intersect" || lw == "source-in") { mc = GRAVITY_MASK_COMPOSITE_INTERSECT; return true; }
                if (lw == "exclude" || lw == "xor") { mc = GRAVITY_MASK_COMPOSITE_EXCLUDE; return true; }
                return false;
            });
        if (mode == 1) ext.mask_composite = parent_ext.mask_composite;
        else if (mode == 2) ext.mask_composite = GRAVITY_MASK_COMPOSITE_ADD;
        else ext.mask_composite = mc;
    }
    if (auto it = prop_map.find("mask-origin"); it != prop_map.end()) {
        int mode = 2;
        GravityCssBoxArea mo = GRAVITY_BOX_AREA_BORDER_BOX;
        (void)select_valid_candidate_or_unset(
            it->second, "mask-origin", false, mode, [&](const CandidateDecl& cand) -> bool {
                const auto layers = split_tokens_by_comma(cand.tokens);
                if (layers.empty()) return false;
                const std::string lw = ident_lower(layers[0]);
                return parse_box_area_kw(lw, false, true, mo) && mo != GRAVITY_BOX_AREA_NO_CLIP;
            });
        if (mode == 1) {
            ext.has_mask_origin = parent_ext.has_mask_origin;
            ext.mask_origin = parent_ext.mask_origin;
        } else if (mode == 2) {
            ext.has_mask_origin = false;
            ext.mask_origin = GRAVITY_BOX_AREA_BORDER_BOX;
        } else {
            ext.has_mask_origin = true;
            ext.mask_origin = mo;
        }
    }
    if (auto it = prop_map.find("mask-clip"); it != prop_map.end()) {
        int mode = 2;
        GravityCssBoxArea mcl = GRAVITY_BOX_AREA_BORDER_BOX;
        (void)select_valid_candidate_or_unset(
            it->second, "mask-clip", false, mode, [&](const CandidateDecl& cand) -> bool {
                const auto layers = split_tokens_by_comma(cand.tokens);
                if (layers.empty()) return false;
                const std::string lw = ident_lower(layers[0]);
                return parse_box_area_kw(lw, false, true, mcl);
            });
        if (mode == 1) {
            ext.has_mask_clip = parent_ext.has_mask_clip;
            ext.mask_clip = parent_ext.mask_clip;
        } else if (mode == 2) {
            ext.has_mask_clip = false;
            ext.mask_clip = GRAVITY_BOX_AREA_BORDER_BOX;
        } else {
            ext.has_mask_clip = true;
            ext.mask_clip = mcl;
        }
    }
    if (auto it = prop_map.find("mask-size"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("mask-size", false, w);
        if (mode == 1) {
            ext.mask_size_kind = parent_ext.mask_size_kind;
            ext.mask_size_w = parent_ext.mask_size_w;
            ext.mask_size_h = parent_ext.mask_size_h;
        } else if (mode == 2) {
            ext.mask_size_kind = GRAVITY_BG_SIZE_AUTO;
            ext.mask_size_w = GravityCssLength{};
            ext.mask_size_h = GravityCssLength{};
        } else if (w != nullptr) {
            const auto ws = split_tokens_by_space(w->tokens);
            if (ws.size() == 1U && ws[0].size() == 1U && ws[0][0].kind == TokenKind::Ident) {
                const std::string kw = ascii_lower(ws[0][0].text);
                if (kw == "cover") ext.mask_size_kind = GRAVITY_BG_SIZE_COVER;
                else if (kw == "contain") ext.mask_size_kind = GRAVITY_BG_SIZE_CONTAIN;
                else if (kw == "auto") ext.mask_size_kind = GRAVITY_BG_SIZE_AUTO;
            } else if (!ws.empty() && ws.size() <= 2U) {
                GravityCssLength mw{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                GravityCssLength mh{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                if (parse_length_from_tokens(ws[0], elem_ctx, true, mw, &font_metric_hint)) {
                    bool ok_h = true;
                    if (ws.size() >= 2U) {
                        ok_h = parse_length_from_tokens(ws[1], elem_ctx, true, mh, &font_metric_hint);
                    }
                    if (ok_h) {
                        ext.mask_size_kind = (mw.unit == GRAVITY_LEN_AUTO && mh.unit == GRAVITY_LEN_AUTO)
                                                 ? GRAVITY_BG_SIZE_AUTO
                                                 : GRAVITY_BG_SIZE_EXPLICIT;
                        ext.mask_size_w = mw;
                        ext.mask_size_h = mh;
                    }
                }
            }
        }
    }
    if (auto it = prop_map.find("transform"); it != prop_map.end()) {
        /* CSS Transforms 2 §15.1: normalize perspective(none), clamp perspective(<0..1px>) to 1px,
           convert scale*(<percentage>) to <number>, and resolve translate*(%) around perspective() when
           explicit border-box px dimensions are known (preserving projective cross-terms). */
        auto resolve_explicit_box_dim = [&](const char* prop_name, const char* pad_a, const char* pad_b,
                                            float& out_px) -> bool {
            auto dit = prop_map.find(prop_name);
            if (dit == prop_map.end()) return false;
            const CandidateDecl* dw = select_winning_candidate(dit->second);
            if (dw == nullptr) return false;
            GravityCssLength dl{};
            if (!parse_length_from_tokens(dw->tokens, elem_ctx, false, dl, &font_metric_hint) ||
                dl.unit != GRAVITY_LEN_PX || !std::isfinite(dl.value) || dl.value < 0.0F) {
                return false;
            }
            float dim = dl.value;
            bool is_border_box = false;
            if (auto bsit = prop_map.find("box-sizing"); bsit != prop_map.end()) {
                const CandidateDecl* bsw = select_winning_candidate(bsit->second);
                if (bsw != nullptr && is_keyword_token(bsw->tokens, "border-box")) {
                    is_border_box = true;
                }
            }
            if (!is_border_box) {
                auto add_px_prop = [&](const char* pn) {
                    auto pit = prop_map.find(pn);
                    if (pit == prop_map.end()) return;
                    const CandidateDecl* pw = select_winning_candidate(pit->second);
                    if (pw == nullptr) return;
                    GravityCssLength pl{};
                    if (parse_length_from_tokens(pw->tokens, elem_ctx, false, pl, &font_metric_hint) &&
                        pl.unit == GRAVITY_LEN_PX && std::isfinite(pl.value) && pl.value > 0.0F) {
                        dim += pl.value;
                    }
                };
                add_px_prop(pad_a);
                add_px_prop(pad_b);
            }
            out_px = dim;
            return true;
        };
        float explicit_bw_px = 0.0F;
        float explicit_bh_px = 0.0F;
        const bool has_explicit_bw = resolve_explicit_box_dim("width", "padding-left", "padding-right", explicit_bw_px);
        const bool has_explicit_bh = resolve_explicit_box_dim("height", "padding-top", "padding-bottom", explicit_bh_px);

        auto normalize_transform_tokens = [&](const std::vector<Token>& in_toks,
                                              std::vector<Token>& out_toks,
                                              bool& out_had_persp_none) -> bool {
            out_toks.clear();
            out_toks.reserve(in_toks.size());
            out_had_persp_none = false;
            /* CSS Transforms 2 §9 / §15.1: perspective values strictly less than 1px clamp to 1px. */
            constexpr float kPerspMinPx = 1.0F;
            constexpr double kPctScaleDiv = 100.0;
            bool has_persp_fn = false;
            for (const Token& tk : in_toks) {
                if (tk.kind == TokenKind::Function && ascii_lower(tk.text) == "perspective") {
                    has_persp_fn = true;
                    break;
                }
            }
            for (size_t ti = 0U; ti < in_toks.size(); ) {
                if (in_toks[ti].kind == TokenKind::Function) {
                    const std::string fn = ascii_lower(in_toks[ti].text);
                    if (fn == "perspective") {
                        size_t d = 1U;
                        size_t end_i = ti + 1U;
                        while (end_i < in_toks.size() && d > 0U) {
                            if (in_toks[end_i].kind == TokenKind::Function ||
                                in_toks[end_i].kind == TokenKind::LeftParen) ++d;
                            else if (in_toks[end_i].kind == TokenKind::RightParen) { --d; if (d == 0U) break; }
                            ++end_i;
                        }
                        if (d != 0U || end_i >= in_toks.size()) return false;
                        std::vector<Token> arg_toks(in_toks.begin() + static_cast<std::ptrdiff_t>(ti + 1U),
                                                    in_toks.begin() + static_cast<std::ptrdiff_t>(end_i));
                        const auto atr = trim_ws_token_edges(arg_toks);
                        if (is_keyword_token(atr, "none")) {
                            out_had_persp_none = true;
                            out_toks.push_back(Token{TokenKind::Function, "translateZ", {}, 0.0, false, false, '\0'});
                            out_toks.push_back(Token{TokenKind::Dimension, "0px", "px", 0.0, false, false, '\0'});
                            out_toks.push_back(Token{TokenKind::RightParen, ")", {}, 0.0, false, false, '\0'});
                            ti = end_i + 1U;
                            continue;
                        }
                        GravityCssLength pl{};
                        if (!parse_length_from_tokens(atr, elem_ctx, false, pl, &font_metric_hint) ||
                            pl.unit != GRAVITY_LEN_PX || !std::isfinite(pl.value) || pl.value < 0.0F) {
                            return false;
                        }
                        const float clamped = std::max(kPerspMinPx, pl.value);
                        out_toks.push_back(in_toks[ti]);
                        out_toks.push_back(Token{TokenKind::Dimension, "", "px", static_cast<double>(clamped),
                                                 false, false, '\0'});
                        out_toks.push_back(Token{TokenKind::RightParen, ")", {}, 0.0, false, false, '\0'});
                        ti = end_i + 1U;
                        continue;
                    }
                    if (fn == "scale" || fn == "scalex" || fn == "scaley" || fn == "scalez" || fn == "scale3d") {
                        size_t d = 1U;
                        size_t end_i = ti + 1U;
                        while (end_i < in_toks.size() && d > 0U) {
                            if (in_toks[end_i].kind == TokenKind::Function ||
                                in_toks[end_i].kind == TokenKind::LeftParen) ++d;
                            else if (in_toks[end_i].kind == TokenKind::RightParen) { --d; if (d == 0U) break; }
                            ++end_i;
                        }
                        if (d != 0U || end_i >= in_toks.size()) return false;
                        out_toks.push_back(in_toks[ti]);
                        for (size_t k = ti + 1U; k < end_i; ++k) {
                            if (in_toks[k].kind == TokenKind::Percentage) {
                                out_toks.push_back(Token{TokenKind::Number, "", "",
                                                         in_toks[k].number_value / kPctScaleDiv,
                                                         false, false, '\0'});
                            } else {
                                out_toks.push_back(in_toks[k]);
                            }
                        }
                        out_toks.push_back(in_toks[end_i]);
                        ti = end_i + 1U;
                        continue;
                    }
                    if (has_persp_fn &&
                        (fn == "translate" || fn == "translatex" || fn == "translatey" || fn == "translate3d")) {
                        size_t d = 1U;
                        size_t end_i = ti + 1U;
                        while (end_i < in_toks.size() && d > 0U) {
                            if (in_toks[end_i].kind == TokenKind::Function ||
                                in_toks[end_i].kind == TokenKind::LeftParen) ++d;
                            else if (in_toks[end_i].kind == TokenKind::RightParen) { --d; if (d == 0U) break; }
                            ++end_i;
                        }
                        if (d != 0U || end_i >= in_toks.size()) return false;
                        out_toks.push_back(in_toks[ti]);
                        size_t arg_idx = 0U;
                        size_t inner_d = 0U;
                        for (size_t k = ti + 1U; k < end_i; ++k) {
                            const Token& tk = in_toks[k];
                            if (tk.kind == TokenKind::Function || tk.kind == TokenKind::LeftParen) ++inner_d;
                            else if (tk.kind == TokenKind::RightParen && inner_d > 0U) --inner_d;
                            else if (inner_d == 0U && tk.kind == TokenKind::Comma) ++arg_idx;
                            if (inner_d == 0U && tk.kind == TokenKind::Percentage) {
                                const bool use_h = (fn == "translatey") ||
                                                   ((fn == "translate" || fn == "translate3d") && arg_idx == 1U);
                                const bool use_w = (fn == "translatex") ||
                                                   ((fn == "translate" || fn == "translate3d") && arg_idx == 0U);
                                if (use_w && has_explicit_bw) {
                                    out_toks.push_back(Token{TokenKind::Dimension, "", "px",
                                                             (tk.number_value / kPctScaleDiv) * explicit_bw_px,
                                                             false, false, '\0'});
                                    continue;
                                }
                                if (use_h && has_explicit_bh) {
                                    out_toks.push_back(Token{TokenKind::Dimension, "", "px",
                                                             (tk.number_value / kPctScaleDiv) * explicit_bh_px,
                                                             false, false, '\0'});
                                    continue;
                                }
                            }
                            out_toks.push_back(tk);
                        }
                        out_toks.push_back(in_toks[end_i]);
                        ti = end_i + 1U;
                        continue;
                    }
                }
                out_toks.push_back(in_toks[ti++]);
            }
            return true;
        };

        int mode = 2;
        GravityCssTransform2D parsed_2d{};
        GravityCssTransform3D parsed_3d{};
        (void)select_valid_candidate_or_unset(
            it->second, "transform", false, mode, [&](const CandidateDecl& cand) -> bool {
                if (is_keyword_token(cand.tokens, "none")) {
                    parsed_2d = initial_style.transform;
                    parsed_3d = initial_ext.transform_3d;
                    return true;
                }
                std::vector<Token> norm_toks;
                bool had_pnone = false;
                if (!normalize_transform_tokens(cand.tokens, norm_toks, had_pnone)) return false;
                parsed_2d = GravityCssTransform2D{};
                parsed_3d = GravityCssTransform3D{};
                if (!parse_transform_ex_from_tokens(
                        norm_toks, style.font_size_px, parsed_2d, parsed_3d, &elem_ctx)) {
                    return false;
                }
                (void)had_pnone;
                return true;
            });
        if (mode == 1) {
            style.transform = parent_style.transform;
            ext.transform_3d = parent_ext.transform_3d;
        } else if (mode == 2) {
            style.transform = initial_style.transform;
            ext.transform_3d = initial_ext.transform_3d;
        } else {
            style.transform = parsed_2d;
            ext.transform_3d = parsed_3d;
        }
    }
    if (auto it = prop_map.find("scale"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("scale", false, w);
        if (mode == 1) {
            ext.has_scale = parent_ext.has_scale;
            ext.scale_x = parent_ext.scale_x;
            ext.scale_y = parent_ext.scale_y;
            ext.scale_z = parent_ext.scale_z;
        } else if (mode == 2 || (w != nullptr && is_keyword_token(w->tokens, "none"))) {
            ext.has_scale = false;
            ext.scale_x = 1.0F;
            ext.scale_y = 1.0F;
            ext.scale_z = 1.0F;
        } else if (w != nullptr) {
            const auto parts = split_tokens_by_space(w->tokens);
            auto parse_sc = [&](const std::vector<Token>& pts, float& out_s) -> bool {
                double dv = 0.0;
                bool is_pct = false;
                if (pts.size() == 1U && pts[0].kind == TokenKind::Number) {
                    dv = pts[0].number_value;
                } else if (pts.size() == 1U && pts[0].kind == TokenKind::Percentage) {
                    dv = pts[0].number_value / 100.0;
                } else if (evaluate_scalar_or_pct_calc_ex(pts, 0U, pts.size(), elem_ctx,
                                                          true, true, is_pct, dv)) {
                    if (is_pct) dv /= 100.0;
                } else {
                    return false;
                }
                if (std::isnan(dv)) out_s = 0.0F;
                else if (std::isinf(dv)) out_s = (dv > 0.0) ? kCssComputedInfClamp : -kCssComputedInfClamp;
                else out_s = static_cast<float>(dv);
                return true;
            };
            if (!parts.empty() && parts.size() <= 3U) {
                float sx = 1.0F, sy = 1.0F, sz = 1.0F;
                bool ok = parse_sc(parts[0], sx);
                if (ok) sy = (parts.size() >= 2U) ? sy : sx;
                if (ok && parts.size() >= 2U) ok = parse_sc(parts[1], sy);
                if (ok && parts.size() == 3U) ok = parse_sc(parts[2], sz);
                if (ok) {
                    ext.has_scale = true;
                    ext.scale_x = sx;
                    ext.scale_y = sy;
                    ext.scale_z = sz;
                }
            }
        }
    }
    if (auto it = prop_map.find("rotate"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("rotate", false, w);
        if (mode == 1) {
            ext.has_rotate = parent_ext.has_rotate;
            ext.rotate_angle_deg = parent_ext.rotate_angle_deg;
            ext.rotate_x = parent_ext.rotate_x;
            ext.rotate_y = parent_ext.rotate_y;
            ext.rotate_z = parent_ext.rotate_z;
            ext.rotate_has_axis = parent_ext.rotate_has_axis;
        } else if (mode == 2 || (w != nullptr && is_keyword_token(w->tokens, "none"))) {
            ext.has_rotate = false;
            ext.rotate_angle_deg = 0.0F;
            ext.rotate_x = 0.0F;
            ext.rotate_y = 0.0F;
            ext.rotate_z = 1.0F;
            ext.rotate_has_axis = false;
        } else if (w != nullptr) {
            const auto parts = split_tokens_by_space(w->tokens);
            double deg = 0.0;
            if (parts.size() == 1U &&
                evaluate_angle_calc_deg(parts[0], 0U, parts[0].size(), elem_ctx, deg)) {
                ext.has_rotate = true;
                ext.rotate_angle_deg = static_cast<float>(deg);
                ext.rotate_x = 0.0F;
                ext.rotate_y = 0.0F;
                ext.rotate_z = 1.0F;
                ext.rotate_has_axis = false;
            } else if (parts.size() == 2U && parts[0].size() == 1U &&
                       parts[0][0].kind == TokenKind::Ident &&
                       evaluate_angle_calc_deg(parts[1], 0U, parts[1].size(), elem_ctx, deg)) {
                const std::string ax = ascii_lower(parts[0][0].text);
                if (ax == "x" || ax == "y" || ax == "z") {
                    ext.has_rotate = true;
                    ext.rotate_angle_deg = static_cast<float>(deg);
                    ext.rotate_x = (ax == "x") ? 1.0F : 0.0F;
                    ext.rotate_y = (ax == "y") ? 1.0F : 0.0F;
                    ext.rotate_z = (ax == "z") ? 1.0F : 0.0F;
                    ext.rotate_has_axis = (ax != "z");
                }
            } else if (parts.size() == 4U &&
                       evaluate_angle_calc_deg(parts[3], 0U, parts[3].size(), elem_ctx, deg)) {
                double rx = 0.0, ry = 0.0, rz = 1.0;
                if (parse_scalar_number_ex(parts[0], elem_ctx, false, rx) &&
                    parse_scalar_number_ex(parts[1], elem_ctx, false, ry) &&
                    parse_scalar_number_ex(parts[2], elem_ctx, false, rz)) {
                    ext.has_rotate = true;
                    ext.rotate_angle_deg = static_cast<float>(deg);
                    ext.rotate_x = static_cast<float>(rx);
                    ext.rotate_y = static_cast<float>(ry);
                    ext.rotate_z = static_cast<float>(rz);
                    ext.rotate_has_axis = true;
                }
            }
        }
    }

    if (auto it = prop_map.find("translate"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("translate", false, w);
        if (mode == 1) {
            extra_vals.has_translate = parent_extra_vals.has_translate;
            extra_vals.translate_x = parent_extra_vals.translate_x;
            extra_vals.translate_y = parent_extra_vals.translate_y;
            extra_vals.translate_z_px = parent_extra_vals.translate_z_px;
        } else if (mode == 2 || (w != nullptr && is_keyword_token(w->tokens, "none"))) {
            extra_vals.has_translate = false;
        } else if (w != nullptr) {
            const auto parts = split_tokens_by_space(w->tokens);
            auto parse_tr_xy = [&](const std::vector<Token>& pts, GravityCssLength& out_l) -> bool {
                bool is_def = false;
                if (!parse_length_or_deferred_calc(pts, elem_ctx, false, out_l, is_def,
                                                   &font_metric_hint)) {
                    return false;
                }
                if ((out_l.unit == GRAVITY_LEN_PERCENT && !std::isfinite(out_l.value)) ||
                    (out_l.unit == GRAVITY_LEN_CALC &&
                     (!std::isfinite(out_l.value) || !std::isfinite(out_l.percent)))) {
                    const float sig = (out_l.unit == GRAVITY_LEN_PERCENT)
                                          ? out_l.value
                                          : (std::isinf(out_l.percent) ? out_l.percent : out_l.value);
                    const bool any_nan = std::isnan(out_l.value) || std::isnan(out_l.percent);
                    out_l = GravityCssLength{
                        GRAVITY_LEN_PX,
                        any_nan ? 0.0F : ((sig > 0.0F) ? kCssComputedInfClamp : -kCssComputedInfClamp),
                        0.0F};
                } else if (out_l.unit == GRAVITY_LEN_PX || out_l.unit == GRAVITY_LEN_PERCENT) {
                    out_l.value = clamp_css_float(out_l.value, false);
                }
                return true;
            };
            if (!parts.empty() && parts.size() <= 3U) {
                GravityCssLength tx{};
                GravityCssLength ty{GRAVITY_LEN_PX, 0.0F, 0.0F};
                float tz = 0.0F;
                bool ok = parse_tr_xy(parts[0], tx);
                if (ok && parts.size() >= 2U) ok = parse_tr_xy(parts[1], ty);
                if (ok && parts.size() == 3U) {
                    GravityCssLength lz{};
                    if (parse_length_from_tokens(parts[2], elem_ctx, false, lz, &font_metric_hint) &&
                        lz.unit == GRAVITY_LEN_PX) {
                        tz = clamp_css_float(lz.value, false);
                    } else {
                        ok = false;
                    }
                }
                if (ok) {
                    extra_vals.has_translate = true;
                    extra_vals.translate_x = tx;
                    extra_vals.translate_y = ty;
                    extra_vals.translate_z_px = tz;
                }
            }
        }
    }
    /* CSS Transforms 2 §2: compose individual transform properties with transform: translate * rotate * scale * transform. */
    {
        auto mul_2d = [](const GravityCssTransform2D& l, const GravityCssTransform2D& r) {
            GravityCssTransform2D o{};
            o.has_transform = true;
            o.a = l.a * r.a + l.c * r.b;
            o.b = l.b * r.a + l.d * r.b;
            o.c = l.a * r.c + l.c * r.d;
            o.d = l.b * r.c + l.d * r.d;
            o.tx = l.a * r.tx + l.c * r.ty + l.tx;
            o.ty = l.b * r.tx + l.d * r.ty + l.ty;
            return o;
        };
        auto mul_4x4 = [](const std::array<float, 16>& a, const std::array<float, 16>& b) noexcept {
            std::array<float, 16> o{};
            for (size_t r = 0U; r < 4U; ++r) {
                for (size_t c = 0U; c < 4U; ++c) {
                    o[r * 4U + c] = a[r * 4U + 0U] * b[0U * 4U + c] +
                                    a[r * 4U + 1U] * b[1U * 4U + c] +
                                    a[r * 4U + 2U] * b[2U * 4U + c] +
                                    a[r * 4U + 3U] * b[3U * 4U + c];
                }
            }
            return o;
        };
        constexpr float kTransformZeroEps = 1.0e-6F;
        const bool has_ind_tr_px = extra_vals.has_translate &&
                                   extra_vals.translate_x.unit == GRAVITY_LEN_PX &&
                                   extra_vals.translate_y.unit == GRAVITY_LEN_PX;
        const bool has_ind_tr_pct = extra_vals.has_translate && !has_ind_tr_px;
        const bool has_ind_tr_z = extra_vals.has_translate && std::fabs(extra_vals.translate_z_px) > kTransformZeroEps;
        const bool has_ind_rot_2d = ext.has_rotate && !ext.rotate_has_axis;
        const bool has_ind_rot_3d = ext.has_rotate && ext.rotate_has_axis;
        const bool has_ind_sc = ext.has_scale;
        const bool has_ind_sc_3d = ext.has_scale && std::fabs(ext.scale_z - 1.0F) > kTransformZeroEps;
        const bool any_ind = extra_vals.has_translate || ext.has_rotate || ext.has_scale;
        const bool need_3d_compose =
            any_ind && (ext.transform_3d.has_3d || has_ind_tr_z || has_ind_rot_3d || has_ind_sc_3d);

        if (need_3d_compose) {
            constexpr float kDegToRadF = 3.14159265358979323846F / 180.0F;
            std::array<float, 16> acc{
                1.0F, 0.0F, 0.0F, 0.0F,
                0.0F, 1.0F, 0.0F, 0.0F,
                0.0F, 0.0F, 1.0F, 0.0F,
                0.0F, 0.0F, 0.0F, 1.0F};
            float ind_pct_w = 0.0F;
            float ind_pct_h = 0.0F;
            bool has_ind_pct_w = false;
            bool has_ind_pct_h = false;
            if (extra_vals.has_translate) {
                std::array<float, 16> tm = acc;
                if (extra_vals.translate_x.unit == GRAVITY_LEN_PX) tm[3] = extra_vals.translate_x.value;
                else if (extra_vals.translate_x.unit == GRAVITY_LEN_CALC) tm[3] = extra_vals.translate_x.value;
                if (extra_vals.translate_y.unit == GRAVITY_LEN_PX) tm[7] = extra_vals.translate_y.value;
                else if (extra_vals.translate_y.unit == GRAVITY_LEN_CALC) tm[7] = extra_vals.translate_y.value;
                tm[11] = extra_vals.translate_z_px;
                acc = mul_4x4(acc, tm);
                if (extra_vals.translate_x.unit == GRAVITY_LEN_PERCENT ||
                    extra_vals.translate_x.unit == GRAVITY_LEN_CALC) {
                    ind_pct_w = (extra_vals.translate_x.unit == GRAVITY_LEN_PERCENT)
                                    ? (extra_vals.translate_x.value / kGradFullPct)
                                    : (extra_vals.translate_x.percent / kGradFullPct);
                    has_ind_pct_w = true;
                }
                if (extra_vals.translate_y.unit == GRAVITY_LEN_PERCENT ||
                    extra_vals.translate_y.unit == GRAVITY_LEN_CALC) {
                    ind_pct_h = (extra_vals.translate_y.unit == GRAVITY_LEN_PERCENT)
                                    ? (extra_vals.translate_y.value / kGradFullPct)
                                    : (extra_vals.translate_y.percent / kGradFullPct);
                    has_ind_pct_h = true;
                }
            }
            if (ext.has_rotate) {
                /* CSS Transforms 2 §15.2 Rodrigues' rotation matrix around unit axis (ux, uy, uz). */
                float ux = ext.rotate_has_axis ? ext.rotate_x : 0.0F;
                float uy = ext.rotate_has_axis ? ext.rotate_y : 0.0F;
                float uz = ext.rotate_has_axis ? ext.rotate_z : 1.0F;
                const float len = std::sqrt(ux * ux + uy * uy + uz * uz);
                if (len > kTransformZeroEps) {
                    ux /= len; uy /= len; uz /= len;
                    const float rad = ext.rotate_angle_deg * kDegToRadF;
                    const float c = std::cos(rad);
                    const float s = std::sin(rad);
                    const float t = 1.0F - c;
                    const std::array<float, 16> rm{
                        t * ux * ux + c,      t * ux * uy - s * uz, t * ux * uz + s * uy, 0.0F,
                        t * ux * uy + s * uz, t * uy * uy + c,      t * uy * uz - s * ux, 0.0F,
                        t * ux * uz - s * uy, t * uy * uz + s * ux, t * uz * uz + c,      0.0F,
                        0.0F,                 0.0F,                 0.0F,                 1.0F};
                    acc = mul_4x4(acc, rm);
                }
            }
            if (has_ind_sc) {
                const std::array<float, 16> sm{
                    ext.scale_x, 0.0F, 0.0F, 0.0F,
                    0.0F, ext.scale_y, 0.0F, 0.0F,
                    0.0F, 0.0F, ext.scale_z, 0.0F,
                    0.0F, 0.0F, 0.0F, 1.0F};
                acc = mul_4x4(acc, sm);
            }
            /* CSS Transforms 2 §11: acc = translate * rotate * scale multiplies base's % columns,
               while individual translate's own % sits outside rotate/scale and is added unrotated after. */
            if (ext.transform_3d.has_pct_translate) {
                float nw[4]{}, nh[4]{};
                for (size_t r = 0U; r < 4U; ++r) {
                    for (size_t k = 0U; k < 4U; ++k) {
                        nw[r] += acc[r * 4U + k] * ext.transform_3d.pct_w_col[k];
                        nh[r] += acc[r * 4U + k] * ext.transform_3d.pct_h_col[k];
                    }
                }
                for (size_t r = 0U; r < 4U; ++r) {
                    ext.transform_3d.pct_w_col[r] = nw[r];
                    ext.transform_3d.pct_h_col[r] = nh[r];
                }
            }
            if (has_ind_pct_w) {
                ext.transform_3d.pct_w_col[0] += ind_pct_w;
                ext.transform_3d.has_pct_translate = true;
            }
            if (has_ind_pct_h) {
                ext.transform_3d.pct_h_col[1] += ind_pct_h;
                ext.transform_3d.has_pct_translate = true;
            }
            if (ext.transform_3d.has_3d) {
                std::array<float, 16> base{};
                std::memcpy(base.data(), ext.transform_3d.m, sizeof(base));
                acc = mul_4x4(acc, base);
            } else if (style.transform.has_transform) {
                const std::array<float, 16> t2{
                    style.transform.a, style.transform.c, 0.0F, style.transform.tx,
                    style.transform.b, style.transform.d, 0.0F, style.transform.ty,
                    0.0F, 0.0F, 1.0F, 0.0F,
                    0.0F, 0.0F, 0.0F, 1.0F};
                acc = mul_4x4(acc, t2);
            }
            ext.transform_3d.has_3d = true;
            std::memcpy(ext.transform_3d.m, acc.data(), sizeof(ext.transform_3d.m));
            style.transform = GravityCssTransform2D{true, acc[0], acc[4], acc[1], acc[5], acc[3], acc[7]};
        } else if (has_ind_tr_px || has_ind_tr_pct || has_ind_rot_2d || has_ind_sc) {
            GravityCssTransform2D acc{true, 1.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F};
            if (extra_vals.has_translate) {
                float tx = (extra_vals.translate_x.unit == GRAVITY_LEN_PX || extra_vals.translate_x.unit == GRAVITY_LEN_CALC)
                               ? extra_vals.translate_x.value
                               : 0.0F;
                float ty = (extra_vals.translate_y.unit == GRAVITY_LEN_PX || extra_vals.translate_y.unit == GRAVITY_LEN_CALC)
                               ? extra_vals.translate_y.value
                               : 0.0F;
                const GravityCssTransform2D t{true, 1.0F, 0.0F, 0.0F, 1.0F, tx, ty};
                acc = mul_2d(acc, t);
                if (has_ind_tr_pct) {
                    if (extra_vals.translate_x.unit == GRAVITY_LEN_PERCENT ||
                        extra_vals.translate_x.unit == GRAVITY_LEN_CALC) {
                        ext.transform_3d.pct_w_col[0] +=
                            ((extra_vals.translate_x.unit == GRAVITY_LEN_PERCENT)
                                 ? extra_vals.translate_x.value
                                 : extra_vals.translate_x.percent) / kGradFullPct;
                        ext.transform_3d.has_pct_translate = true;
                    }
                    if (extra_vals.translate_y.unit == GRAVITY_LEN_PERCENT ||
                        extra_vals.translate_y.unit == GRAVITY_LEN_CALC) {
                        ext.transform_3d.pct_h_col[1] +=
                            ((extra_vals.translate_y.unit == GRAVITY_LEN_PERCENT)
                                 ? extra_vals.translate_y.value
                                 : extra_vals.translate_y.percent) / kGradFullPct;
                        ext.transform_3d.has_pct_translate = true;
                    }
                }
            }
            if (has_ind_rot_2d) {
                constexpr float kDegToRadF = 3.14159265358979323846F / 180.0F;
                const float rad = ext.rotate_angle_deg * kDegToRadF;
                const float cs = std::cos(rad);
                const float sn = std::sin(rad);
                const GravityCssTransform2D r{true, cs, sn, -sn, cs, 0.0F, 0.0F};
                acc = mul_2d(acc, r);
            }
            if (has_ind_sc) {
                const GravityCssTransform2D s{true, ext.scale_x, 0.0F, 0.0F, ext.scale_y, 0.0F, 0.0F};
                acc = mul_2d(acc, s);
            }
            if (style.transform.has_transform) {
                acc = mul_2d(acc, style.transform);
            }
            style.transform = acc;
        }
        /* CSS Viewport §2: translation lengths are scaled by effective zoom inside parse_transform_ex_from_tokens
           (both parse_length_from_tokens and matrix/matrix3d tx/ty/tz), so avoid double-scaling here. */
    }
    if (auto it = prop_map.find("transform-style"); it != prop_map.end()) {
        int mode = 2;
        bool p3d = false;
        (void)select_valid_candidate_or_unset(
            it->second, "transform-style", false, mode, [&](const CandidateDecl& cand) -> bool {
                const std::string lw = ident_lower(cand.tokens);
                if (lw == "preserve-3d") { p3d = true; return true; }
                if (lw == "flat") { p3d = false; return true; }
                return false;
            });
        if (mode == 1) ext.transform_3d.preserve_3d = parent_ext.transform_3d.preserve_3d;
        else if (mode == 2) ext.transform_3d.preserve_3d = false;
        else ext.transform_3d.preserve_3d = p3d;
    }
    if (auto it = prop_map.find("backface-visibility"); it != prop_map.end()) {
        int mode = 2;
        bool bfh = false;
        (void)select_valid_candidate_or_unset(
            it->second, "backface-visibility", false, mode, [&](const CandidateDecl& cand) -> bool {
                const std::string lw = ident_lower(cand.tokens);
                if (lw == "hidden") { bfh = true; return true; }
                if (lw == "visible") { bfh = false; return true; }
                return false;
            });
        if (mode == 1) ext.transform_3d.backface_hidden = parent_ext.transform_3d.backface_hidden;
        else if (mode == 2) ext.transform_3d.backface_hidden = false;
        else ext.transform_3d.backface_hidden = bfh;
    }
    if (auto it = prop_map.find("perspective"); it != prop_map.end()) {
        int mode = 2;
        float persp_px = 0.0F;
        /* CSS Transforms 2 §9 / §15.1: perspective values strictly less than 1px clamp to 1px. */
        constexpr float kPerspMinPx = 1.0F;
        (void)select_valid_candidate_or_unset(
            it->second, "perspective", false, mode, [&](const CandidateDecl& cand) -> bool {
                if (is_keyword_token(cand.tokens, "none")) {
                    persp_px = 0.0F;
                    return true;
                }
                GravityCssLength lv{};
                if (!parse_length_from_tokens(cand.tokens, elem_ctx, false, lv, &font_metric_hint) ||
                    lv.unit != GRAVITY_LEN_PX || !std::isfinite(lv.value) || lv.value < 0.0F) {
                    return false;
                }
                /* CSS Transforms 2 §5.1: values strictly less than 1px clamp to 1px. */
                persp_px = std::max(kPerspMinPx, lv.value);
                return true;
            });
        if (mode == 1) ext.transform_3d.child_perspective_px = parent_ext.transform_3d.child_perspective_px;
        else if (mode == 2) ext.transform_3d.child_perspective_px = 0.0F;
        else ext.transform_3d.child_perspective_px = persp_px;
    }
    if (auto it = prop_map.find("perspective-origin"); it != prop_map.end()) {
        int mode = 2;
        ClipAffineCoord pox{kClipDefaultCenterFrac, 0.0F};
        ClipAffineCoord poy{kClipDefaultCenterFrac, 0.0F};
        (void)select_valid_candidate_or_unset(
            it->second, "perspective-origin", false, mode, [&](const CandidateDecl& cand) -> bool {
                const auto parts = split_tokens_by_space(cand.tokens);
                if (parts.empty() || parts.size() > 2U) return false;
                return parse_clip_position(parts, elem_ctx, font_metric_hint, pox, poy);
            });
        if (mode == 1) {
            ext.transform_3d.has_perspective_origin = parent_ext.transform_3d.has_perspective_origin;
            ext.transform_3d.perspective_origin_x_is_px = parent_ext.transform_3d.perspective_origin_x_is_px;
            ext.transform_3d.perspective_origin_y_is_px = parent_ext.transform_3d.perspective_origin_y_is_px;
            ext.transform_3d.perspective_origin_x_pct = parent_ext.transform_3d.perspective_origin_x_pct;
            ext.transform_3d.perspective_origin_y_pct = parent_ext.transform_3d.perspective_origin_y_pct;
            ext.transform_3d.perspective_origin_x_px = parent_ext.transform_3d.perspective_origin_x_px;
            ext.transform_3d.perspective_origin_y_px = parent_ext.transform_3d.perspective_origin_y_px;
        } else if (mode == 2) {
            ext.transform_3d.has_perspective_origin = false;
            ext.transform_3d.perspective_origin_x_pct = kClipDefaultCenterFrac;
            ext.transform_3d.perspective_origin_y_pct = kClipDefaultCenterFrac;
            ext.transform_3d.perspective_origin_x_px = 0.0F;
            ext.transform_3d.perspective_origin_y_px = 0.0F;
            ext.transform_3d.perspective_origin_x_is_px = false;
            ext.transform_3d.perspective_origin_y_is_px = false;
        } else {
            constexpr float kPerspOrigPctZeroEps = 1.0e-6F;
            ext.transform_3d.has_perspective_origin = true;
            ext.transform_3d.perspective_origin_x_pct = pox.pct_frac;
            ext.transform_3d.perspective_origin_x_px = pox.px;
            ext.transform_3d.perspective_origin_x_is_px = (std::fabs(pox.pct_frac) < kPerspOrigPctZeroEps);
            ext.transform_3d.perspective_origin_y_pct = poy.pct_frac;
            ext.transform_3d.perspective_origin_y_px = poy.px;
            ext.transform_3d.perspective_origin_y_is_px = (std::fabs(poy.pct_frac) < kPerspOrigPctZeroEps);
        }
    }
    if (auto it = prop_map.find("transform-origin"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("transform-origin", false, w);
        if (mode == 1) {
            ext.has_transform_origin = parent_ext.has_transform_origin;
            ext.transform_origin_x_px = parent_ext.transform_origin_x_px;
            ext.transform_origin_x_pct = parent_ext.transform_origin_x_pct;
            ext.transform_origin_y_px = parent_ext.transform_origin_y_px;
            ext.transform_origin_y_pct = parent_ext.transform_origin_y_pct;
            ext.transform_3d.transform_origin_z_px = parent_ext.transform_3d.transform_origin_z_px;
        } else if (mode == 2) {
            ext.has_transform_origin = false;
            ext.transform_origin_x_px = 0.0F;
            ext.transform_origin_x_pct = 0.5F;
            ext.transform_origin_y_px = 0.0F;
            ext.transform_origin_y_pct = 0.5F;
            ext.transform_3d.transform_origin_z_px = 0.0F;
        } else if (w != nullptr) {
            const auto parts = split_tokens_by_space(w->tokens);
            auto parse_org_axis = [&](const std::vector<Token>& pts, bool is_y,
                                      float& out_px, float& out_pct) -> bool {
                if (pts.size() == 1U && pts[0].kind == TokenKind::Ident) {
                    const std::string kw = ascii_lower(pts[0].text);
                    out_px = 0.0F;
                    if (kw == "center") { out_pct = 0.5F; return true; }
                    if (!is_y && kw == "left") { out_pct = 0.0F; return true; }
                    if (!is_y && kw == "right") { out_pct = 1.0F; return true; }
                    if (is_y && kw == "top") { out_pct = 0.0F; return true; }
                    if (is_y && kw == "bottom") { out_pct = 1.0F; return true; }
                    return false;
                }
                GravityCssLength lv{};
                bool is_def = false;
                if (parse_length_or_deferred_calc(pts, elem_ctx, false, lv, is_def, &font_metric_hint)) {
                    if (lv.unit == GRAVITY_LEN_PERCENT) {
                        out_px = 0.0F;
                        out_pct = lv.value * 0.01F;
                        return true;
                    }
                    if (lv.unit == GRAVITY_LEN_CALC) {
                        out_px = lv.value;
                        out_pct = lv.percent * 0.01F;
                        return true;
                    }
                    out_px = lv.value;
                    out_pct = 0.0F;
                    return true;
                }
                return false;
            };
            float ox_px = 0.0F, ox_pct = 0.5F, oy_px = 0.0F, oy_pct = 0.5F;
            bool ok = false;
            if (parts.size() == 1U) {
                if (parts[0].size() == 1U && parts[0][0].kind == TokenKind::Ident) {
                    const std::string kw = ascii_lower(parts[0][0].text);
                    if (kw == "top" || kw == "bottom") {
                        ok = parse_org_axis(parts[0], true, oy_px, oy_pct);
                    } else {
                        ok = parse_org_axis(parts[0], false, ox_px, ox_pct);
                    }
                } else {
                    ok = parse_org_axis(parts[0], false, ox_px, ox_pct);
                }
            } else if (parts.size() >= 2U) {
                const bool p0_y_only = (parts[0].size() == 1U && parts[0][0].kind == TokenKind::Ident &&
                                        (ascii_lower(parts[0][0].text) == "top" ||
                                         ascii_lower(parts[0][0].text) == "bottom"));
                const bool p1_x_only = (parts[1].size() == 1U && parts[1][0].kind == TokenKind::Ident &&
                                        (ascii_lower(parts[1][0].text) == "left" ||
                                         ascii_lower(parts[1][0].text) == "right"));
                if (p0_y_only || p1_x_only) {
                    ok = parse_org_axis(parts[1], false, ox_px, ox_pct) &&
                         parse_org_axis(parts[0], true, oy_px, oy_pct);
                } else {
                    ok = parse_org_axis(parts[0], false, ox_px, ox_pct) &&
                         parse_org_axis(parts[1], true, oy_px, oy_pct);
                }
            }
            float oz_px = 0.0F;
            if (ok && parts.size() >= 3U) {
                GravityCssLength zv{};
                if (parts.size() == 3U &&
                    parse_length_from_tokens(parts[2], elem_ctx, false, zv, &font_metric_hint) &&
                    zv.unit == GRAVITY_LEN_PX && std::isfinite(zv.value)) {
                    oz_px = zv.value;
                } else {
                    /* CSS Transforms 2 §4: 3rd transform-origin component must be a <length>, never %. */
                    ok = false;
                }
            }
            if (ok) {
                ext.has_transform_origin = true;
                ext.transform_origin_x_px = ox_px;
                ext.transform_origin_x_pct = ox_pct;
                ext.transform_origin_y_px = oy_px;
                ext.transform_origin_y_pct = oy_pct;
                ext.transform_3d.transform_origin_z_px = oz_px;
                extra_vals.extra_ser_props.erase("transform-origin-z");
                constexpr float kOriginZZeroEps = 1e-5F;
                if (std::fabs(oz_px) > kOriginZZeroEps) {
                    constexpr size_t kOriginZFmtBufCap = 64U;
                    char zbuf[kOriginZFmtBufCap]{};
                    std::snprintf(zbuf, sizeof(zbuf), "%.6gpx", static_cast<double>(oz_px));
                    extra_vals.extra_ser_props["transform-origin-z"] = zbuf;
                }
            }
        }
    }

    if (auto it = prop_map.find("image-resolution"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("image-resolution", true, w);
        if (mode == 1) {
            extra_vals.has_image_resolution = parent_extra_vals.has_image_resolution;
            extra_vals.image_resolution_dppx = parent_extra_vals.image_resolution_dppx;
        } else if (mode == 2) {
            extra_vals.has_image_resolution = false;
            extra_vals.image_resolution_dppx = 1.0F;
        } else if (w != nullptr) {
            const auto parts = split_tokens_by_space(w->tokens);
            double dppx = 1.0;
            bool ok_res = false;
            for (const auto& pt : parts) {
                if (pt.size() == 1U && pt[0].kind == TokenKind::Ident) {
                    const std::string kw = ascii_lower(pt[0].text);
                    if (kw == "from-image" || kw == "snap") {
                        ok_res = true;
                        continue;
                    }
                }
                double dv = 0.0;
                if (evaluate_resolution_calc_dppx(pt, 0U, pt.size(), elem_ctx, dv)) {
                    dppx = dv;
                    ok_res = true;
                } else {
                    ok_res = false;
                    break;
                }
            }
            if (ok_res) {
                extra_vals.has_image_resolution = true;
                extra_vals.image_resolution_dppx = clamp_css_float(static_cast<float>(dppx), true);
            }
        }
    }

    bool has_explicit_outline_w = false;
    if (auto it = prop_map.find("outline-width"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            if (is_keyword_token(w->tokens, "thin")) {
                ext.outline_width = GravityCssLength{GRAVITY_LEN_PX, static_cast<float>(GRAVITY_CSS_BORDER_THIN_PX), 0.0F};
                has_explicit_outline_w = true;
            } else if (is_keyword_token(w->tokens, "medium")) {
                ext.outline_width = GravityCssLength{GRAVITY_LEN_PX, static_cast<float>(GRAVITY_CSS_BORDER_MEDIUM_PX), 0.0F};
                has_explicit_outline_w = true;
            } else if (is_keyword_token(w->tokens, "thick")) {
                ext.outline_width = GravityCssLength{GRAVITY_LEN_PX, static_cast<float>(GRAVITY_CSS_BORDER_THICK_PX), 0.0F};
                has_explicit_outline_w = true;
            } else if (parse_length_from_tokens(w->tokens, elem_ctx, false, ext.outline_width)) {
                has_explicit_outline_w = true;
            }
        }
    }
    if (auto it = prop_map.find("outline-style"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            const int mode = eval_keyword("outline-style", false, w);
            if (mode == 1) ext.outline_style = parent_ext.outline_style;
            else if (mode == 2) ext.outline_style = initial_ext.outline_style;
            else {
                const std::string os = ident_lower(w->tokens);
                ext.outline_style = (os == "auto") ? GRAVITY_BORDER_AUTO : parse_border_style_kw(os);
            }
        }
    }
    if (ext.outline_style == GRAVITY_BORDER_NONE || ext.outline_style == GRAVITY_BORDER_HIDDEN) {
        ext.outline_width = GravityCssLength{GRAVITY_LEN_PX, 0.0F, 0.0F};
    } else {
        if (!has_explicit_outline_w) {
            ext.outline_width = GravityCssLength{GRAVITY_LEN_PX, static_cast<float>(GRAVITY_CSS_BORDER_MEDIUM_PX), 0.0F};
        }
        if (prop_map.find("outline-color") == prop_map.end()) {
            ext.outline_color = style.color;
        }
    }
    if (auto it = prop_map.find("background-clip"); it != prop_map.end()) {
        std::vector<GravityCssBoxArea> clip_layers;
        int mode = 2;
        (void)select_valid_candidate_or_unset(
            it->second, "background-clip", false, mode, [&](const CandidateDecl& cand) -> bool {
                clip_layers.clear();
                const auto layers = split_tokens_by_comma(cand.tokens);
                if (layers.empty()) return false;
                for (const auto& ltoks : layers) {
                    const auto tr = trim_ws_token_edges(ltoks);
                    if (tr.size() != 1U || tr[0].kind != TokenKind::Ident) return false;
                    GravityCssBoxArea a{};
                    if (!parse_box_area_kw(ascii_lower(tr[0].text), true, false, a)) return false;
                    clip_layers.push_back(a);
                }
                return true;
            });
        const uint8_t bg_cnt = std::max<uint8_t>(1U, ext.extra_bg_layer_count);
        if (mode == 1) {
            ext.background_clip = parent_ext.background_clip;
            for (uint8_t li = 0U; li < bg_cnt; ++li) {
                ext.bg_layers[li].has_clip = parent_ext.bg_layers[li].has_clip;
                ext.bg_layers[li].clip = parent_ext.bg_layers[li].clip;
            }
        } else if (mode == 2) {
            ext.background_clip = initial_ext.background_clip;
            for (uint8_t li = 0U; li < bg_cnt; ++li) {
                ext.bg_layers[li].has_clip = false;
                ext.bg_layers[li].clip = GRAVITY_BOX_AREA_BORDER_BOX;
            }
        } else if (!clip_layers.empty()) {
            /* CSS Backgrounds 3 §3.10: background-color uses the bottom-most layer's clip area. */
            const size_t last_idx = (static_cast<size_t>(bg_cnt) - 1U) % clip_layers.size();
            ext.background_clip = legacy_bg_clip_from_box_area(clip_layers[last_idx]);
            for (uint8_t li = 0U; li < bg_cnt; ++li) {
                const GravityCssBoxArea ca = clip_layers[static_cast<size_t>(li) % clip_layers.size()];
                ext.bg_layers[li].has_clip = true;
                ext.bg_layers[li].clip = ca;
                /* CSS Backgrounds 4 §2.2: border-area defaults background-origin to border-box unless explicitly set. */
                if (ca == GRAVITY_BOX_AREA_STROKE_BOX && !ext.bg_layers[li].has_origin) {
                    ext.bg_layers[li].has_origin = true;
                    ext.bg_layers[li].origin = GRAVITY_BOX_AREA_BORDER_BOX;
                }
            }
        }
    }

    /* CSS Backgrounds 3 §6: 9-slice border-image longhands */
    {
        auto init_border_image_defaults = [](GravityCssBorderImage& bi) noexcept {
            bi = GravityCssBorderImage{};
            for (size_t i = 0U; i < 4U; ++i) {
                bi.slice[i] = static_cast<float>(GRAVITY_CSS_BORDER_IMAGE_SLICE_DEFAULT_PCT);
                bi.slice_is_pct[i] = true;
                bi.width[i] = GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F};
                bi.width_mult[i] = static_cast<float>(GRAVITY_CSS_BORDER_IMAGE_WIDTH_DEFAULT_NUM);
                bi.outset[i] = GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F};
                bi.outset_mult[i] = 0.0F;
            }
            bi.repeat_x = GRAVITY_BORDER_IMAGE_REPEAT_STRETCH;
            bi.repeat_y = GRAVITY_BORDER_IMAGE_REPEAT_STRETCH;
        };
        init_border_image_defaults(ext.border_image);
        ext.border_image_url[0] = '\0';

        if (auto it = prop_map.find("border-image-source"); it != prop_map.end()) {
            std::string bi_url;
            GravityCssGradient bi_grad{};
            bool bi_is_none = false;
            bool bi_has_url = false;
            bool bi_has_grad = false;
            int mode = 2;
            (void)select_valid_candidate_or_unset(
                it->second, "border-image-source", false, mode, [&](const CandidateDecl& cand) -> bool {
                    bi_url.clear();
                    bi_grad = GravityCssGradient{};
                    bi_is_none = false;
                    bi_has_url = false;
                    bi_has_grad = false;
                    const auto tr = trim_ws_token_edges(cand.tokens);
                    if (is_keyword_token(tr, "none")) {
                        bi_is_none = true;
                        return true;
                    }
                    if (extract_src_or_url(tr, false, bi_url)) {
                        bi_has_url = !bi_url.empty();
                        return true;
                    }
                    GravityCssGradientKind gk = GRAVITY_GRADIENT_LINEAR;
                    bool rep = false;
                    float cx = kGradDefaultCenterPct, cy = kGradDefaultCenterPct;
                    if (parse_gradient_visual_fx(tr, resolved_color_val, elem_prefers_dark,
                                                 elem_ctx, bi_grad, gk, rep, cx, cy,
                                                 0.0F, 0.0F, &font_metric_hint)) {
                        bi_has_grad = true;
                        return true;
                    }
                    return false;
                });
            if (mode == 1) {
                ext.border_image.active = parent_ext.border_image.active;
                ext.border_image.has_source_url = parent_ext.border_image.has_source_url;
                ext.border_image.gradient = parent_ext.border_image.gradient;
                std::memcpy(ext.border_image_url, parent_ext.border_image_url, sizeof(ext.border_image_url));
            } else if (mode == 0 && !bi_is_none) {
                if (bi_has_url) {
                    ext.border_image.active = true;
                    ext.border_image.has_source_url = true;
                    const size_t n = std::min(bi_url.size(),
                                              static_cast<size_t>(GRAVITY_CSS_BORDER_IMAGE_URL_MAX - 1));
                    std::memcpy(ext.border_image_url, bi_url.data(), n);
                    ext.border_image_url[n] = '\0';
                    /* Zero-conflict transport carrier: reuse background image slot when unused by background-image. */
                    if (ext.background_image_url[0] == '\0') {
                        const size_t bn = std::min(bi_url.size(),
                                                   static_cast<size_t>(GRAVITY_CSS_URL_MAX - 1));
                        std::memcpy(ext.background_image_url, bi_url.data(), bn);
                        ext.background_image_url[bn] = '\0';
                    }
                } else if (bi_has_grad) {
                    ext.border_image.active = true;
                    ext.border_image.has_source_url = false;
                    ext.border_image.gradient = bi_grad;
                }
            }
        }
        if (auto it = prop_map.find("border-image-slice"); it != prop_map.end()) {
            constexpr float kDefaultSlicePct = static_cast<float>(GRAVITY_CSS_BORDER_IMAGE_SLICE_DEFAULT_PCT);
            std::array<float, 4> sl{kDefaultSlicePct, kDefaultSlicePct, kDefaultSlicePct, kDefaultSlicePct};
            std::array<bool, 4> sl_pct{true, true, true, true};
            bool sl_fill = false;
            int mode = 2;
            (void)select_valid_candidate_or_unset(
                it->second, "border-image-slice", false, mode, [&](const CandidateDecl& cand) -> bool {
                    const auto ws = split_tokens_by_space(cand.tokens);
                    if (ws.empty()) return false;
                    sl_fill = false;
                    std::vector<std::pair<float, bool>> vals;
                    for (const auto& grp : ws) {
                        if (grp.size() == 1U && grp[0].kind == TokenKind::Ident &&
                            ascii_lower(grp[0].text) == "fill") {
                            if (sl_fill) return false;
                            sl_fill = true;
                            continue;
                        }
                        if (grp.size() == 1U && grp[0].kind == TokenKind::Percentage && grp[0].number_value >= 0.0) {
                            vals.emplace_back(static_cast<float>(grp[0].number_value), true);
                        } else if (grp.size() == 1U && grp[0].kind == TokenKind::Number && grp[0].number_value >= 0.0) {
                            vals.emplace_back(static_cast<float>(grp[0].number_value), false);
                        } else {
                            return false;
                        }
                    }
                    if (vals.empty() || vals.size() > 4U) return false;
                    auto pick = [&](size_t idx) -> std::pair<float, bool> {
                        if (idx == 0U) return vals[0];
                        if (idx == 1U) return vals.size() >= 2U ? vals[1] : vals[0];
                        if (idx == 2U) return vals.size() >= 3U ? vals[2] : vals[0];
                        return vals.size() == 4U ? vals[3] : (vals.size() >= 2U ? vals[1] : vals[0]);
                    };
                    for (size_t i = 0U; i < 4U; ++i) {
                        const auto p = pick(i);
                        sl[i] = p.first;
                        sl_pct[i] = p.second;
                    }
                    return true;
                });
            if (mode == 1) {
                ext.border_image.slice_fill = parent_ext.border_image.slice_fill;
                for (size_t i = 0U; i < 4U; ++i) {
                    ext.border_image.slice[i] = parent_ext.border_image.slice[i];
                    ext.border_image.slice_is_pct[i] = parent_ext.border_image.slice_is_pct[i];
                }
            } else if (mode == 0) {
                ext.border_image.slice_fill = sl_fill;
                for (size_t i = 0U; i < 4U; ++i) {
                    ext.border_image.slice[i] = sl[i];
                    ext.border_image.slice_is_pct[i] = sl_pct[i];
                }
            }
        }
        if (auto it = prop_map.find("border-image-width"); it != prop_map.end()) {
            std::array<GravityCssLength, 4> bw{};
            std::array<float, 4> bm{1.0F, 1.0F, 1.0F, 1.0F};
            int mode = 2;
            (void)select_valid_candidate_or_unset(
                it->second, "border-image-width", false, mode, [&](const CandidateDecl& cand) -> bool {
                    const auto ws = split_tokens_by_space(cand.tokens);
                    if (ws.empty() || ws.size() > 4U) return false;
                    std::vector<std::pair<GravityCssLength, float>> vals;
                    for (const auto& grp : ws) {
                        if (grp.size() == 1U && grp[0].kind == TokenKind::Ident &&
                            ascii_lower(grp[0].text) == "auto") {
                            vals.emplace_back(GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F}, 0.0F);
                        } else if (grp.size() == 1U && grp[0].kind == TokenKind::Number && grp[0].number_value >= 0.0) {
                            vals.emplace_back(GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F},
                                              static_cast<float>(grp[0].number_value));
                        } else {
                            GravityCssLength lv{};
                            if (!parse_length_from_tokens(grp, elem_ctx, false, lv, &font_metric_hint) ||
                                ((lv.unit == GRAVITY_LEN_PX || lv.unit == GRAVITY_LEN_PERCENT) && lv.value < 0.0F)) {
                                return false;
                            }
                            vals.emplace_back(lv, 0.0F);
                        }
                    }
                    auto pick = [&](size_t idx) {
                        if (idx == 0U) return vals[0];
                        if (idx == 1U) return vals.size() >= 2U ? vals[1] : vals[0];
                        if (idx == 2U) return vals.size() >= 3U ? vals[2] : vals[0];
                        return vals.size() == 4U ? vals[3] : (vals.size() >= 2U ? vals[1] : vals[0]);
                    };
                    for (size_t i = 0U; i < 4U; ++i) {
                        const auto p = pick(i);
                        bw[i] = p.first;
                        bm[i] = p.second;
                    }
                    return true;
                });
            if (mode == 1) {
                for (size_t i = 0U; i < 4U; ++i) {
                    ext.border_image.width[i] = parent_ext.border_image.width[i];
                    ext.border_image.width_mult[i] = parent_ext.border_image.width_mult[i];
                }
            } else if (mode == 0) {
                for (size_t i = 0U; i < 4U; ++i) {
                    ext.border_image.width[i] = bw[i];
                    ext.border_image.width_mult[i] = bm[i];
                }
            }
        }
        if (auto it = prop_map.find("border-image-outset"); it != prop_map.end()) {
            std::array<GravityCssLength, 4> bo{};
            std::array<float, 4> bom{0.0F, 0.0F, 0.0F, 0.0F};
            int mode = 2;
            (void)select_valid_candidate_or_unset(
                it->second, "border-image-outset", false, mode, [&](const CandidateDecl& cand) -> bool {
                    const auto ws = split_tokens_by_space(cand.tokens);
                    if (ws.empty() || ws.size() > 4U) return false;
                    std::vector<std::pair<GravityCssLength, float>> vals;
                    for (const auto& grp : ws) {
                        if (grp.size() == 1U && grp[0].kind == TokenKind::Number && grp[0].number_value >= 0.0) {
                            vals.emplace_back(GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F},
                                              static_cast<float>(grp[0].number_value));
                        } else {
                            GravityCssLength lv{};
                            if (!parse_length_from_tokens(grp, elem_ctx, false, lv, &font_metric_hint) ||
                                lv.unit != GRAVITY_LEN_PX || lv.value < 0.0F) {
                                return false;
                            }
                            vals.emplace_back(lv, 0.0F);
                        }
                    }
                    auto pick = [&](size_t idx) {
                        if (idx == 0U) return vals[0];
                        if (idx == 1U) return vals.size() >= 2U ? vals[1] : vals[0];
                        if (idx == 2U) return vals.size() >= 3U ? vals[2] : vals[0];
                        return vals.size() == 4U ? vals[3] : (vals.size() >= 2U ? vals[1] : vals[0]);
                    };
                    for (size_t i = 0U; i < 4U; ++i) {
                        const auto p = pick(i);
                        bo[i] = p.first;
                        bom[i] = p.second;
                    }
                    return true;
                });
            if (mode == 1) {
                for (size_t i = 0U; i < 4U; ++i) {
                    ext.border_image.outset[i] = parent_ext.border_image.outset[i];
                    ext.border_image.outset_mult[i] = parent_ext.border_image.outset_mult[i];
                }
            } else if (mode == 0) {
                for (size_t i = 0U; i < 4U; ++i) {
                    ext.border_image.outset[i] = bo[i];
                    ext.border_image.outset_mult[i] = bom[i];
                }
            }
        }
        if (auto it = prop_map.find("border-image-repeat"); it != prop_map.end()) {
            GravityCssBorderImageRepeat rx = GRAVITY_BORDER_IMAGE_REPEAT_STRETCH;
            GravityCssBorderImageRepeat ry = GRAVITY_BORDER_IMAGE_REPEAT_STRETCH;
            int mode = 2;
            (void)select_valid_candidate_or_unset(
                it->second, "border-image-repeat", false, mode, [&](const CandidateDecl& cand) -> bool {
                    const auto ws = split_tokens_by_space(cand.tokens);
                    if (ws.empty() || ws.size() > 2U) return false;
                    if (ws[0].size() != 1U || ws[0][0].kind != TokenKind::Ident ||
                        !parse_border_image_repeat_kw(ascii_lower(ws[0][0].text), rx)) {
                        return false;
                    }
                    if (ws.size() == 2U) {
                        if (ws[1].size() != 1U || ws[1][0].kind != TokenKind::Ident ||
                            !parse_border_image_repeat_kw(ascii_lower(ws[1][0].text), ry)) {
                            return false;
                        }
                    } else {
                        ry = rx;
                    }
                    return true;
                });
            if (mode == 1) {
                ext.border_image.repeat_x = parent_ext.border_image.repeat_x;
                ext.border_image.repeat_y = parent_ext.border_image.repeat_y;
            } else if (mode == 0) {
                ext.border_image.repeat_x = rx;
                ext.border_image.repeat_y = ry;
            }
        }
    }
    if (auto it = prop_map.find("outline-offset"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("outline-offset", false, w);
        if (mode == 1) ext.outline_offset_px = parent_ext.outline_offset_px;
        else if (mode == 2) ext.outline_offset_px = initial_ext.outline_offset_px;
        else if (w != nullptr) {
            GravityCssLength l{};
            if (parse_length_from_tokens(w->tokens, elem_ctx, false, l, &font_metric_hint) &&
                l.unit == GRAVITY_LEN_PX) {
                ext.outline_offset_px = clamp_css_float(l.value, false);
            }
        }
    }

    {
        auto it = prop_map.find("fill");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("fill", true, w);
        if (mode == 1) {
            ext.svg_fill = parent_ext.svg_fill;
            ext.has_svg_fill = parent_ext.has_svg_fill;
        } else if (mode == 2) {
            ext.has_svg_fill = false;
            ext.svg_fill = GravityCssColor{};
        } else {
            const std::string lw = ident_lower(w->tokens);
            if (lw == "none") {
                ext.has_svg_fill = true;
                ext.svg_fill = GravityCssColor{0, 0, 0, 0};
            } else if (parse_color_with_scheme(w->tokens, style.color, elem_prefers_dark,
                                               ext.svg_fill)) {
                ext.has_svg_fill = true;
            } else {
                ext.svg_fill = parent_ext.svg_fill;
                ext.has_svg_fill = parent_ext.has_svg_fill;
            }
        }
    }
    if (auto it = prop_map.find("opacity"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("opacity", false, w);
        if (mode == 1) style.opacity = parent_style.opacity;
        else if (mode == 2) style.opacity = initial_style.opacity;
        else {
            double dv = 0.0;
            bool is_pct = false;
            float op = 1.0F;
            if (parse_float_val(w->tokens, op)) {
                style.opacity = std::clamp(op, 0.0F, 1.0F);
            } else if (w->tokens.size() == 1U && w->tokens[0].kind == TokenKind::Percentage) {
                style.opacity = std::clamp(static_cast<float>(w->tokens[0].number_value / 100.0), 0.0F, 1.0F);
            } else if (evaluate_scalar_or_pct_calc_ex(w->tokens, 0U, w->tokens.size(), elem_ctx,
                                                      true, true, is_pct, dv)) {
                if (is_pct) dv /= 100.0;
                if (std::isnan(dv)) op = 0.0F;
                else if (std::isinf(dv)) op = (dv > 0.0) ? 1.0F : 0.0F;
                else op = static_cast<float>(dv);
                style.opacity = std::clamp(op, 0.0F, 1.0F);
            } else {
                style.opacity = initial_style.opacity;
            }
        }
    }
}

void serialize_visual_fx_color_and_bg(const ComputedStyleSerializeContext& sctx,
                                      std::string& ser) {
    const GravityComputedStyle* const style = sctx.style;
    const GravityStyleTree::ExtraCssValues* const xtra = sctx.xtra;
    auto append_num = ComputedStyleSerializeContext::append_num;
    auto append_color = ComputedStyleSerializeContext::append_color;
    auto append_kv = ComputedStyleSerializeContext::append_kv;

    if (xtra != nullptr) {
        if (auto cit = xtra->extra_ser_props.find("color");
            cit != xtra->extra_ser_props.end() && !cit->second.empty()) {
            append_kv(ser, "color", cit->second);
        } else if (xtra->has_color_srgb) {
            std::string cs = "color(srgb ";
            auto append_c01 = [&](double v) {
                if (std::fabs(v) < 1e-6) v = 0.0;
                const double r = std::round(v);
                if (std::fabs(v - r) < 1e-5) {
                    cs.append(std::to_string(static_cast<long long>(r)));
                } else {
                    append_num(cs, static_cast<float>(v));
                }
            };
            append_c01(xtra->color_srgb01[0]); cs.push_back(' ');
            append_c01(xtra->color_srgb01[1]); cs.push_back(' ');
            append_c01(xtra->color_srgb01[2]);
            if (xtra->color_srgb01[3] < 1.0 - 1e-5) {
                cs.append(" / ");
                append_c01(xtra->color_srgb01[3]);
            }
            cs.push_back(')');
            append_kv(ser, "color", cs);
        } else {
            append_color(ser, "color", style->color);
        }
        if (auto bgit = xtra->extra_ser_props.find("background-color");
            bgit != xtra->extra_ser_props.end() && !bgit->second.empty()) {
            append_kv(ser, "background-color", bgit->second);
        } else {
            append_color(ser, "background-color", style->background_color);
        }
    } else {
        append_color(ser, "color", style->color);
        append_color(ser, "background-color", style->background_color);
    }
}

void serialize_visual_fx_bg_image(const ComputedStyleSerializeContext& sctx,
                                  std::string& ser) {
    const GravityStyleTree::ExtraCssValues* const xtra = sctx.xtra;
    auto append_kv = ComputedStyleSerializeContext::append_kv;
    append_kv(ser, "background-image",
              (xtra != nullptr && xtra->has_bg_image && !xtra->bg_image_str.empty())
                  ? xtra->bg_image_str
                  : std::string("none"));
}

void serialize_visual_fx_borders_and_outline(const ComputedStyleSerializeContext& sctx,
                                             std::string& ser) {
    const GravityStyleTree* const tree = sctx.tree;
    const GravityNodeId node = sctx.node;
    const GravityComputedStyle* const style = sctx.style;
    const GravityComputedStyleExt* const ext = sctx.ext;
    const GravityStyleTree::ExtraCssValues* const xtra = sctx.xtra;
    auto append_num = ComputedStyleSerializeContext::append_num;
    auto format_color_str = ComputedStyleSerializeContext::format_color_str;
    auto append_color = ComputedStyleSerializeContext::append_color;
    auto append_kv = ComputedStyleSerializeContext::append_kv;
    auto border_style_str = ComputedStyleSerializeContext::border_style_str;
    auto format_len_str = [&](GravityCssLength l, const char* none_str) {
        return sctx.format_len_str(l, none_str);
    };

    /* Borders & corner radii */
    auto collapse_four_edges = [](std::string_view t, std::string_view r,
                                  std::string_view b, std::string_view l) -> std::string {
        if (t == b && r == l) {
            if (t == r) return std::string(t);
            return std::string(t) + " " + std::string(r);
        }
        if (r == l) {
            return std::string(t) + " " + std::string(r) + " " + std::string(b);
        }
        return std::string(t) + " " + std::string(r) + " " + std::string(b) + " " + std::string(l);
    };
    const std::string btw = format_len_str(style->border_width.top, "0px");
    const std::string brw = format_len_str(style->border_width.right, "0px");
    const std::string bbw = format_len_str(style->border_width.bottom, "0px");
    const std::string blw = format_len_str(style->border_width.left, "0px");
    append_kv(ser, "border-top-width", btw); append_kv(ser, "border-right-width", brw);
    append_kv(ser, "border-bottom-width", bbw); append_kv(ser, "border-left-width", blw);
    append_kv(ser, "border-width", btw + " " + brw + " " + bbw + " " + blw);
    const std::string bts = border_style_str(style->border_style[0]);
    const std::string brs = border_style_str(style->border_style[1]);
    const std::string bbs = border_style_str(style->border_style[2]);
    const std::string bls = border_style_str(style->border_style[3]);
    append_kv(ser, "border-top-style", bts);
    append_kv(ser, "border-right-style", brs);
    append_kv(ser, "border-bottom-style", bbs);
    append_kv(ser, "border-left-style", bls);
    append_kv(ser, "border-style", collapse_four_edges(bts, brs, bbs, bls));
    const std::string btc = format_color_str(style->border_top_color);
    const std::string brc = format_color_str(style->border_right_color);
    const std::string bbc = format_color_str(style->border_bottom_color);
    const std::string blc = format_color_str(style->border_left_color);
    append_kv(ser, "border-top-color", btc);
    append_kv(ser, "border-right-color", brc);
    append_kv(ser, "border-bottom-color", bbc);
    append_kv(ser, "border-left-color", blc);
    append_kv(ser, "border-color", collapse_four_edges(btc, brc, bbc, blc));
    auto format_px_str = [&](float v) -> std::string {
        std::string s;
        append_num(s, v);
        s.append("px");
        return s;
    };
    if (tree != nullptr && node != GRAVITY_NODE_INVALID) {
        if (const auto brit = tree->border_radius_pairs.find(node);
            brit != tree->border_radius_pairs.end()) {
            const auto& ps = brit->second;
            std::array<std::string, 4> hs{};
            std::array<std::string, 4> vs{};
            for (size_t i = 0U; i < 4U; ++i) {
                hs[i] = format_len_str(ps[i].horiz, "0px");
                vs[i] = format_len_str(ps[i].vert, "0px");
            }
            static constexpr const char* kBrNames[4] = {
                "border-top-left-radius", "border-top-right-radius",
                "border-bottom-right-radius", "border-bottom-left-radius"
            };
            for (size_t i = 0U; i < 4U; ++i) {
                std::string rv = (hs[i] == vs[i]) ? hs[i] : (hs[i] + " " + vs[i]);
                if (xtra != nullptr) {
                    if (auto rit = xtra->extra_ser_props.find(kBrNames[i]); rit != xtra->extra_ser_props.end()) {
                        rv = rit->second;
                    }
                }
                append_kv(ser, kBrNames[i], rv);
            }
            auto collapse_4 = [](const std::array<std::string, 4>& v) -> std::string {
                size_t n = 4U;
                if (v[3] == v[1]) {
                    n = 3U;
                    if (v[2] == v[0]) {
                        n = 2U;
                        if (v[1] == v[0]) n = 1U;
                    }
                }
                std::string s = v[0];
                for (size_t i = 1U; i < n; ++i) {
                    s.push_back(' ');
                    s.append(v[i]);
                }
                return s;
            };
            const std::string h_str = collapse_4(hs);
            const std::string v_str = collapse_4(vs);
            append_kv(ser, "border-radius", (hs == vs) ? h_str : (h_str + " / " + v_str));
        } else {
            static constexpr const char* kBrNamesFallback[4] = {
                "border-top-left-radius", "border-top-right-radius",
                "border-bottom-right-radius", "border-bottom-left-radius"
            };
            const float kBrPxFallback[4] = {
                style->border_radius.top_left, style->border_radius.top_right,
                style->border_radius.bottom_right, style->border_radius.bottom_left
            };
            for (size_t i = 0U; i < 4U; ++i) {
                std::string rv = format_px_str(kBrPxFallback[i]);
                if (xtra != nullptr) {
                    if (auto rit = xtra->extra_ser_props.find(kBrNamesFallback[i]);
                        rit != xtra->extra_ser_props.end()) {
                        rv = rit->second;
                    }
                }
                append_kv(ser, kBrNamesFallback[i], rv);
            }
        }
    } else {
        static constexpr const char* kBrNamesFallback2[4] = {
            "border-top-left-radius", "border-top-right-radius",
            "border-bottom-right-radius", "border-bottom-left-radius"
        };
        const float kBrPxFallback2[4] = {
            style->border_radius.top_left, style->border_radius.top_right,
            style->border_radius.bottom_right, style->border_radius.bottom_left
        };
        for (size_t i = 0U; i < 4U; ++i) {
            std::string rv = format_px_str(kBrPxFallback2[i]);
            if (xtra != nullptr) {
                if (auto rit = xtra->extra_ser_props.find(kBrNamesFallback2[i]);
                    rit != xtra->extra_ser_props.end()) {
                    rv = rit->second;
                }
            }
            append_kv(ser, kBrNamesFallback2[i], rv);
        }
    }
    if (ext != nullptr) {
        append_kv(ser, "outline-style", border_style_str(ext->outline_style));
        append_kv(ser, "outline-width", format_len_str(ext->outline_width, "0px"));
        append_color(ser, "outline-color", ext->outline_color);
        append_kv(ser, "outline-offset", format_px_str(ext->outline_offset_px));
        if (ext->has_accent_color) {
            append_color(ser, "accent-color", ext->accent_color);
        } else {
            append_kv(ser, "accent-color", "auto");
        }
    } else {
        append_kv(ser, "outline-style", "none");
        append_kv(ser, "outline-width", "0px");
        append_color(ser, "outline-color", style->color);
        append_kv(ser, "outline-offset", "0px");
        append_kv(ser, "accent-color", "auto");
    }
    {
        std::string wc = "auto";
        if (xtra != nullptr) {
            if (auto wit = xtra->extra_ser_props.find("will-change");
                wit != xtra->extra_ser_props.end() && !wit->second.empty()) {
                wc = wit->second;
            }
        }
        append_kv(ser, "will-change", wc);
    }
}

void serialize_visual_fx_transforms_and_shadows(const ComputedStyleSerializeContext& sctx,
                                                std::string& ser) {
    const GravityComputedStyle* const style = sctx.style;
    const GravityComputedStyleExt* const ext = sctx.ext;
    const float used_width_px = sctx.used_width_px;
    const float used_height_px = sctx.used_height_px;
    const bool has_used_width = sctx.has_used_width;
    const bool has_used_height = sctx.has_used_height;
    const float* const used_padding_trbl_px = sctx.used_padding_trbl_px;
    auto append_num = ComputedStyleSerializeContext::append_num;
    auto append_precise_num = ComputedStyleSerializeContext::append_precise_num;
    auto format_color_str = ComputedStyleSerializeContext::format_color_str;
    auto append_kv = ComputedStyleSerializeContext::append_kv;

    /* Transforms, filters, and misc visual (resolve percentage translations against border-box). */
    const float xf_bw = has_used_width
                            ? (used_width_px +
                               (used_padding_trbl_px != nullptr ? (used_padding_trbl_px[1] + used_padding_trbl_px[3]) : 0.0F) +
                               style->border_width.left.value + style->border_width.right.value)
                            : 0.0F;
    const float xf_bh = has_used_height
                            ? (used_height_px +
                               (used_padding_trbl_px != nullptr ? (used_padding_trbl_px[0] + used_padding_trbl_px[2]) : 0.0F) +
                               style->border_width.top.value + style->border_width.bottom.value)
                            : 0.0F;
    if (ext != nullptr && ext->transform_3d.has_3d) {
        float m16[16];
        std::memcpy(m16, ext->transform_3d.m, sizeof(m16));
        if (ext->transform_3d.has_pct_translate && (xf_bw > 0.0F || xf_bh > 0.0F)) {
            for (size_t r = 0U; r < 4U; ++r) {
                m16[r * 4U + 3U] += xf_bw * ext->transform_3d.pct_w_col[r] +
                                    xf_bh * ext->transform_3d.pct_h_col[r];
            }
        }
        std::string xf3 = "matrix3d(";
        for (size_t c = 0U; c < 4U; ++c) {
            for (size_t r = 0U; r < 4U; ++r) {
                if (c > 0U || r > 0U) xf3.append(", ");
                append_precise_num(xf3, m16[r * 4U + c]);
            }
        }
        xf3.push_back(')');
        append_kv(ser, "transform", xf3);
    } else if (style->transform.has_transform ||
               (ext != nullptr && ext->transform_3d.has_pct_translate)) {
        const float tx_eff = style->transform.tx +
                             ((ext != nullptr && ext->transform_3d.has_pct_translate)
                                  ? (xf_bw * ext->transform_3d.pct_w_col[0] +
                                     xf_bh * ext->transform_3d.pct_h_col[0])
                                  : 0.0F);
        const float ty_eff = style->transform.ty +
                             ((ext != nullptr && ext->transform_3d.has_pct_translate)
                                  ? (xf_bw * ext->transform_3d.pct_w_col[1] +
                                     xf_bh * ext->transform_3d.pct_h_col[1])
                                  : 0.0F);
        std::string xf = "matrix(";
        append_num(xf, style->transform.has_transform ? style->transform.a : 1.0F); xf.append(", ");
        append_num(xf, style->transform.has_transform ? style->transform.b : 0.0F); xf.append(", ");
        append_num(xf, style->transform.has_transform ? style->transform.c : 0.0F); xf.append(", ");
        append_num(xf, style->transform.has_transform ? style->transform.d : 1.0F); xf.append(", ");
        append_num(xf, tx_eff); xf.append(", ");
        append_num(xf, ty_eff); xf.push_back(')');
        append_kv(ser, "transform", xf);
    } else {
        append_kv(ser, "transform", "none");
    }
    auto append_calc_float = [&](std::string& dst, double v, const char* unit) {
        if (std::isnan(v)) { dst.append("calc(NaN"); if (unit) dst.append(unit); dst.push_back(')'); return; }
        if (std::isinf(v)) { dst.append(v > 0.0 ? "calc(infinity" : "calc(-infinity"); if (unit) dst.append(unit); dst.push_back(')'); return; }
        if (v == 0.0 && std::signbit(v)) { dst.push_back('0'); if (unit) dst.append(unit); return; }
        append_num(dst, v);
        if (unit) dst.append(unit);
    };
    if (ext != nullptr && ext->has_scale) {
        std::string sc_s;
        append_calc_float(sc_s, ext->scale_x, nullptr);
        const bool same_xy = (std::isnan(ext->scale_x) && std::isnan(ext->scale_y)) ||
                             (std::isinf(ext->scale_x) && std::isinf(ext->scale_y) &&
                              std::signbit(ext->scale_x) == std::signbit(ext->scale_y)) ||
                             (std::isfinite(ext->scale_x) && std::isfinite(ext->scale_y) &&
                              std::abs(ext->scale_x - ext->scale_y) < kSerIntEps);
        const bool unit_z = std::isfinite(ext->scale_z) && std::abs(ext->scale_z - 1.0F) < kSerIntEps;
        if (!same_xy || !unit_z) {
            sc_s.push_back(' ');
            append_calc_float(sc_s, ext->scale_y, nullptr);
            if (!unit_z) {
                sc_s.push_back(' ');
                append_calc_float(sc_s, ext->scale_z, nullptr);
            }
        }
        append_kv(ser, "scale", sc_s);
    } else {
        append_kv(ser, "scale", "none");
    }
    if (ext != nullptr && ext->has_rotate) {
        std::string rot_s;
        if (ext->rotate_has_axis) {
            const bool is_x = (std::abs(ext->rotate_x - 1.0F) < kSerIntEps &&
                               std::abs(ext->rotate_y) < kSerIntEps &&
                               std::abs(ext->rotate_z) < kSerIntEps);
            const bool is_y = (std::abs(ext->rotate_x) < kSerIntEps &&
                               std::abs(ext->rotate_y - 1.0F) < kSerIntEps &&
                               std::abs(ext->rotate_z) < kSerIntEps);
            const bool is_z = (std::abs(ext->rotate_x) < kSerIntEps &&
                               std::abs(ext->rotate_y) < kSerIntEps &&
                               std::abs(ext->rotate_z - 1.0F) < kSerIntEps);
            if (is_x) {
                rot_s.append("x ");
            } else if (is_y) {
                rot_s.append("y ");
            } else if (!is_z) {
                append_num(rot_s, ext->rotate_x); rot_s.push_back(' ');
                append_num(rot_s, ext->rotate_y); rot_s.push_back(' ');
                append_num(rot_s, ext->rotate_z); rot_s.push_back(' ');
            }
        }
        append_calc_float(rot_s, ext->rotate_angle_deg, "deg");
        append_kv(ser, "rotate", rot_s);
    } else {
        append_kv(ser, "rotate", "none");
    }
    {
        /* CSS Backgrounds 3 §7.1.1: serialize computed box-shadow list (color first, 4 px lengths, optional inset). */
        auto format_one_box_shadow = [&](std::string& dst, const GravityCssBoxShadow& sh, bool is_inset) {
            dst.append(format_color_str(sh.color));
            dst.push_back(' ');
            append_num(dst, sh.offset_x_px); dst.append("px ");
            append_num(dst, sh.offset_y_px); dst.append("px ");
            append_num(dst, sh.blur_px); dst.append("px ");
            append_num(dst, sh.spread_px); dst.append("px");
            if (is_inset) dst.append(" inset");
        };
        if (style->box_shadow.has_shadow) {
            std::string bs_ser;
            format_one_box_shadow(bs_ser, style->box_shadow, ext != nullptr && ext->box_shadow_inset);
            if (ext != nullptr) {
                const uint8_t ecnt = std::min<uint8_t>(ext->extra_shadow_count,
                                                       static_cast<uint8_t>(GRAVITY_CSS_MAX_SHADOWS));
                for (uint8_t si = 0U; si < ecnt; ++si) {
                    if (!ext->extra_shadows[si].has_shadow) continue;
                    bs_ser.append(", ");
                    format_one_box_shadow(bs_ser, ext->extra_shadows[si], ext->extra_shadows_inset[si]);
                }
            }
            append_kv(ser, "box-shadow", bs_ser);
        } else {
            append_kv(ser, "box-shadow", "none");
        }
    }
    if (ext != nullptr && ext->text_shadow.has_shadow) {
        /* CSS Text Decoration 3 §4: serialize computed text-shadow (color first, 3 px lengths). */
        std::string ts_ser = format_color_str(ext->text_shadow.color);
        ts_ser.push_back(' ');
        append_num(ts_ser, ext->text_shadow.offset_x_px); ts_ser.append("px ");
        append_num(ts_ser, ext->text_shadow.offset_y_px); ts_ser.append("px ");
        append_num(ts_ser, ext->text_shadow.blur_px); ts_ser.append("px");
        append_kv(ser, "text-shadow", ts_ser);
    } else {
        append_kv(ser, "text-shadow", "none");
    }
}

void serialize_visual_fx_bg_pos_and_translate(const ComputedStyleSerializeContext& sctx,
                                              std::string& ser) {
    const GravityComputedStyleExt* const ext = sctx.ext;
    const GravityStyleTree::ExtraCssValues* const xtra = sctx.xtra;
    auto append_num = ComputedStyleSerializeContext::append_num;
    auto append_kv = ComputedStyleSerializeContext::append_kv;
    auto format_len_str = [&](GravityCssLength l, const char* none_str) {
        return sctx.format_len_str(l, none_str);
    };
    auto format_prop_len_str = [&](const char* prop_name, GravityCssLength l, const char* none_str) {
        return sctx.format_prop_len_str(prop_name, l, none_str);
    };

    {
        const GravityCssLength bg_px =
            (ext != nullptr && ext->bg_layers[0].pos_x.unit != GRAVITY_LEN_NONE)
                ? ext->bg_layers[0].pos_x
                : GravityCssLength{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
        const GravityCssLength bg_py =
            (ext != nullptr && ext->bg_layers[0].pos_y.unit != GRAVITY_LEN_NONE)
                ? ext->bg_layers[0].pos_y
                : GravityCssLength{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
        const std::string bpx_s = format_prop_len_str("background-position-x", bg_px, "0%");
        const std::string bpy_s = format_prop_len_str("background-position-y", bg_py, "0%");
        append_kv(ser, "background-position-x",
                  (xtra != nullptr && xtra->extra_ser_props.contains("background-position-x"))
                      ? xtra->extra_ser_props.at("background-position-x")
                      : bpx_s);
        append_kv(ser, "background-position-y",
                  (xtra != nullptr && xtra->extra_ser_props.contains("background-position-y"))
                      ? xtra->extra_ser_props.at("background-position-y")
                      : bpy_s);
        if (xtra != nullptr && xtra->extra_ser_props.contains("background-position") &&
            xtra->extra_ser_props.at("background-position").find(',') != std::string::npos) {
            append_kv(ser, "background-position", xtra->extra_ser_props.at("background-position"));
        } else {
            append_kv(ser, "background-position", bpx_s + " " + bpy_s);
        }
        if (xtra != nullptr && xtra->extra_ser_props.contains("background-size") &&
            xtra->extra_ser_props.at("background-size").find(',') != std::string::npos) {
            append_kv(ser, "background-size", xtra->extra_ser_props.at("background-size"));
        } else if (ext != nullptr && ext->bg_layers[0].size_kind == GRAVITY_BG_SIZE_COVER) {
            append_kv(ser, "background-size", "cover");
        } else if (ext != nullptr && ext->bg_layers[0].size_kind == GRAVITY_BG_SIZE_CONTAIN) {
            append_kv(ser, "background-size", "contain");
        } else if (ext != nullptr && ext->bg_layers[0].size_kind == GRAVITY_BG_SIZE_EXPLICIT) {
            const std::string sw_s = format_len_str(ext->bg_layers[0].size_w, "auto");
            const std::string sh_s = format_len_str(ext->bg_layers[0].size_h, "auto");
            append_kv(ser, "background-size", sw_s + " " + sh_s);
        } else {
            append_kv(ser, "background-size", "auto");
        }
    }
    if (xtra != nullptr && xtra->extra_ser_props.contains("translate")) {
        append_kv(ser, "translate", xtra->extra_ser_props.at("translate"));
    } else if (xtra != nullptr && xtra->has_translate) {
        std::string tr_s = format_len_str(xtra->translate_x, "0px");
        const bool zero_y = (xtra->translate_y.unit == GRAVITY_LEN_PX &&
                             std::abs(xtra->translate_y.value) < kSerIntEps);
        const bool zero_z = (std::abs(xtra->translate_z_px) < kSerIntEps);
        if (!zero_y || !zero_z) {
            tr_s.push_back(' ');
            tr_s.append(format_len_str(xtra->translate_y, "0px"));
            if (!zero_z) {
                tr_s.push_back(' ');
                append_num(tr_s, xtra->translate_z_px);
                tr_s.append("px");
            }
        }
        append_kv(ser, "translate", tr_s);
    } else {
        append_kv(ser, "translate", "none");
    }
}

void serialize_visual_fx_transform_origin(const ComputedStyleSerializeContext& sctx,
                                          std::string& ser) {
    const GravityComputedStyleExt* const ext = sctx.ext;
    const GravityStyleTree::ExtraCssValues* const xtra = sctx.xtra;
    const float used_width_px = sctx.used_width_px;
    const float used_height_px = sctx.used_height_px;
    const bool has_used_width = sctx.has_used_width;
    const bool has_used_height = sctx.has_used_height;
    auto append_num = ComputedStyleSerializeContext::append_num;
    auto append_kv = ComputedStyleSerializeContext::append_kv;

    if (ext != nullptr) {
        /* CSS Transforms 1 §6.1: serialize transform-origin in used px when box size is known. */
        constexpr float kOriginPctScale = 100.0F;
        constexpr float kOriginEps = 1e-5F;
        const float ox_px = ext->has_transform_origin ? ext->transform_origin_x_px : 0.0F;
        const float ox_pct = ext->has_transform_origin ? ext->transform_origin_x_pct : 0.5F;
        const float oy_px = ext->has_transform_origin ? ext->transform_origin_y_px : 0.0F;
        const float oy_pct = ext->has_transform_origin ? ext->transform_origin_y_pct : 0.5F;
        auto fmt_origin_axis = [&](float px, float pct, bool has_sz, float basis_px) -> std::string {
            std::string os;
            if (has_sz) {
                append_num(os, px + pct * basis_px);
                os.append("px");
            } else if (std::abs(pct) > kOriginEps && std::abs(px) > kOriginEps) {
                os.append("calc(");
                append_num(os, pct * kOriginPctScale);
                os.append(px < 0.0F ? "% - " : "% + ");
                append_num(os, std::abs(px));
                os.append("px)");
            } else if (std::abs(pct) > kOriginEps) {
                append_num(os, pct * kOriginPctScale);
                os.push_back('%');
            } else {
                append_num(os, px);
                os.append("px");
            }
            return os;
        };
        const std::string tox = fmt_origin_axis(ox_px, ox_pct, has_used_width, used_width_px);
        const std::string toy = fmt_origin_axis(oy_px, oy_pct, has_used_height, used_height_px);
        std::string to_full = tox + " " + toy;
        if (xtra != nullptr) {
            const auto zit = xtra->extra_ser_props.find("transform-origin-z");
            if (zit != xtra->extra_ser_props.end() && !zit->second.empty()) {
                to_full.push_back(' ');
                to_full.append(zit->second);
            }
        }
        append_kv(ser, "transform-origin", to_full);
    }
}

} /* namespace gravity::css_internal */

extern "C" {

bool gravity_css_resolve_border_radius_px(const GravityStyleTree* tree,
                                          GravityNodeId node,
                                          float border_box_width_px,
                                          GravityCssCornerRadii* out_radii) {
    if (tree == nullptr || out_radii == nullptr || node == GRAVITY_NODE_INVALID) return false;
    const auto it = tree->border_radius_pairs.find(node);
    if (it == tree->border_radius_pairs.end()) return false;
    const float w = std::max(0.0F, border_box_width_px);
    constexpr float kPctScale = 100.0F;
    auto eval_rad = [&](const GravityCssLength& l, float cur_px) noexcept -> float {
        if (l.unit == GRAVITY_LEN_PX) return std::max(0.0F, l.value);
        if (l.unit == GRAVITY_LEN_PERCENT) return std::max(0.0F, l.value * w / kPctScale);
        if (l.unit == GRAVITY_LEN_CALC) return std::max(0.0F, l.value + l.percent * w / kPctScale);
        return cur_px;
    };
    const auto& ps = it->second;
    out_radii->top_left = eval_rad(ps[0].horiz, out_radii->top_left);
    out_radii->top_right = eval_rad(ps[1].horiz, out_radii->top_right);
    out_radii->bottom_right = eval_rad(ps[2].horiz, out_radii->bottom_right);
    out_radii->bottom_left = eval_rad(ps[3].horiz, out_radii->bottom_left);
    return true;
}

} /* extern "C" */
