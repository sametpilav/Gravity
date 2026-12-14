#include "css_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <new>

namespace gravity::css_internal {
namespace {

std::string serialize_tokens(const std::vector<Token>& tokens, size_t start, size_t end) {
    std::string out;
    for (size_t i = start; i < end; ++i) {
        const Token& t = tokens[i];
        switch (t.kind) {
            case TokenKind::Function:
                out.append(t.text);
                out.push_back('(');
                break;
            case TokenKind::Hash:
                out.push_back('#');
                out.append(t.text);
                break;
            case TokenKind::AtKeyword:
                out.push_back('@');
                out.append(t.text);
                break;
            case TokenKind::String:
                out.push_back('"');
                out.append(t.text);
                out.push_back('"');
                break;
            case TokenKind::Percentage:
                out.append(t.text);
                out.push_back('%');
                break;
            case TokenKind::Dimension:
                out.append(t.text);
                out.append(t.unit);
                break;
            case TokenKind::RightParen:
                if (!out.empty() && out.back() == ' ' &&
                    (out.size() < 2U || out[out.size() - 2U] != ',')) {
                    out.pop_back();
                }
                out.append(t.text);
                break;
            case TokenKind::RightSquare:
            case TokenKind::Comma:
                if (!out.empty() && out.back() == ' ') out.pop_back();
                out.append(t.text);
                break;
            case TokenKind::Whitespace:
                if (!out.empty() && out.back() != ' ' && out.back() != '(' && out.back() != '[') {
                    out.push_back(' ');
                }
                break;
            default:
                out.append(t.text);
                break;
        }
    }
    return trim_ascii_ws(out);
}

size_t find_matching_curly(const std::vector<Token>& tokens, size_t open_curly_idx) {
    size_t depth = 0U;
    for (size_t i = open_curly_idx; i < tokens.size(); ++i) {
        if (tokens[i].kind == TokenKind::LeftCurly) {
            ++depth;
        } else if (tokens[i].kind == TokenKind::RightCurly) {
            if (depth <= 1U) {
                return i;
            }
            --depth;
        } else if (tokens[i].kind == TokenKind::Eof) {
            return i;
        }
    }
    return tokens.size();
}

uint32_t find_or_register_layer(std::vector<std::string>& layer_order, std::string_view name) {
    if (name.empty()) {
        return UINT32_MAX;
    }
    for (size_t i = 0U; i < layer_order.size(); ++i) {
        if (layer_order[i] == name) {
            return static_cast<uint32_t>(i);
        }
    }
    layer_order.emplace_back(name);
    return static_cast<uint32_t>(layer_order.size() - 1U);
}

void parse_keyframes_block(const std::vector<Token>& tokens,
                           size_t start,
                           size_t end,
                           std::string_view anim_name,
                           std::vector<KeyframeRule>& out_keyframes) {
    if (anim_name.empty()) return;
    KeyframeRule rule;
    rule.name = std::string(anim_name);
    size_t i = start;
    while (i < end && rule.stops.size() < GRAVITY_CSS_MAX_ANIM_KEYFRAMES) {
        while (i < end &&
               (tokens[i].kind == TokenKind::Whitespace || tokens[i].kind == TokenKind::Semicolon)) {
            ++i;
        }
        if (i >= end) break;
        size_t lcurly = i;
        while (lcurly < end && tokens[lcurly].kind != TokenKind::LeftCurly) ++lcurly;
        if (lcurly >= end) break;
        const size_t rcurly = find_matching_curly(tokens, lcurly);

        std::vector<float> offsets;
        for (size_t k = i; k < lcurly; ++k) {
            if (tokens[k].kind == TokenKind::Ident) {
                const std::string kw = ascii_lower(tokens[k].text);
                if (kw == "from") offsets.push_back(0.0F);
                else if (kw == "to") offsets.push_back(1.0F);
            } else if (tokens[k].kind == TokenKind::Percentage) {
                const float p = static_cast<float>(tokens[k].number_value / 100.0);
                offsets.push_back(p < 0.0F ? 0.0F : (p > 1.0F ? 1.0F : p));
            }
        }
        if (!offsets.empty()) {
            std::vector<Token> decl_tokens(tokens.begin() + static_cast<ptrdiff_t>(lcurly + 1U),
                                           tokens.begin() + static_cast<ptrdiff_t>(rcurly));
            decl_tokens.push_back(Token{TokenKind::Eof, {}, {}, 0.0, false, false, '\0'});
            std::vector<Declaration> decls;
            parse_declaration_tokens(decl_tokens, decls);
            /* CSS Animations L1 §3.2: !important declarations inside @keyframes are ignored */
            decls.erase(std::remove_if(decls.begin(), decls.end(),
                                       [](const Declaration& d) { return d.important; }),
                        decls.end());
            for (const float off : offsets) {
                KeyframeStop ks;
                ks.offset = off;
                ks.declarations = decls;
                rule.stops.push_back(std::move(ks));
            }
        }
        i = (rcurly < end) ? (rcurly + 1U) : end;
    }
    if (!rule.stops.empty()) {
        out_keyframes.push_back(std::move(rule));
    }
}

struct SheetParseSink {
    std::vector<std::string>& layer_order;
    std::vector<LayerOp>& layer_ops;
    std::vector<StyleRule>& rules;
    std::vector<KeyframeRule>& keyframes;
    std::vector<std::string>& imports;
    std::vector<ImportEntry>& import_metas;
    std::vector<PropertyRule>& property_rules;
    std::vector<FontFaceEntry>& font_faces;
    std::vector<PageRule>& page_rules;
    uint32_t anon_seq = 0U;
};

struct ParseRuleState {
    std::string active_media;
    std::string active_layer;
    std::vector<ContainerConditionClause> active_containers;
    std::vector<ScopeRuleBound> active_scopes;
    bool in_starting_style = false;
};

bool is_supported_css_property(std::string_view prop) noexcept {
    if (prop.starts_with("--")) return true;
    static constexpr auto kProps = std::to_array<std::string_view>({
        "align-content", "align-items", "align-self", "all", "anchor-name", "animation",
        "animation-delay", "animation-duration", "animation-iteration-count",
        "animation-name", "animation-timing-function", "aspect-ratio",
        "backdrop-filter", "background",
        "background-color", "background-image", "background-position",
        "background-repeat", "background-size", "border", "border-bottom",
        "border-bottom-color", "border-bottom-left-radius",
        "border-bottom-right-radius", "border-bottom-style", "border-bottom-width",
        "border-collapse", "border-color", "border-left", "border-left-color",
        "border-left-style", "border-left-width", "border-radius", "border-right",
        "border-right-color", "border-right-style", "border-right-width",
        "border-spacing", "border-style", "border-top", "border-top-color",
        "border-top-left-radius", "border-top-right-radius", "border-top-style",
        "border-top-width", "border-width", "bottom", "box-shadow", "box-sizing",
        "caption-side", "clear", "color", "column-count", "column-fill", "column-gap", "column-rule",
        "column-rule-color", "column-rule-style", "column-rule-width", "column-width",
        "columns", "container", "container-name", "container-type", "content",
        "counter-increment", "counter-reset", "counter-set", "direction", "display", "empty-cells", "flex",
        "flex-basis", "flex-direction", "flex-flow", "flex-grow", "flex-line-count", "flex-shrink",
        "flex-wrap", "float", "fit-tolerance", "font", "font-family", "font-size", "font-style",
        "font-weight", "gap", "grid", "grid-area", "grid-auto-columns",
        "grid-auto-flow", "grid-auto-rows", "grid-column", "grid-column-end", "grid-column-gap",
        "grid-column-start", "grid-row", "grid-row-end", "grid-row-gap", "grid-row-start",
        "grid-template", "grid-template-areas", "grid-template-columns",
        "grid-template-rows", "height", "inline-size", "inset", "interpolate-size",
        "justify-content", "justify-items", "justify-self", "left", "letter-spacing",
        "line-height", "list-style", "list-style-position", "list-style-type",
        "block-size", "min-inline-size", "max-inline-size", "min-block-size", "max-block-size"
    });
    static constexpr auto kProps2 = std::to_array<std::string_view>({
        "margin", "margin-bottom", "margin-left", "margin-right", "margin-top",
        "max-height", "max-width", "min-height", "min-width", "opacity", "order",
        "outline", "outline-color", "outline-offset", "outline-style",
        "outline-width", "overflow", "overflow-x", "overflow-y", "padding",
        "padding-bottom", "padding-left", "padding-right", "padding-top",
        "place-content", "place-items", "place-self", "position", "position-anchor", "right"
    });
    static constexpr auto kProps3 = std::to_array<std::string_view>({
        "row-gap", "rotate", "scale", "scroll-snap-align", "scroll-snap-type",
        "table-layout", "text-align", "text-decoration",
        "text-decoration-color", "text-decoration-line", "text-orientation", "text-overflow",
        "text-size-adjust", "text-wrap",
        "text-wrap-mode", "top", "transform", "transition", "transition-behavior", "transition-delay",
        "transition-duration", "transition-property", "transition-timing-function", "translate",
        "vertical-align", "visibility", "white-space", "word-spacing", "writing-mode",
        "-webkit-box-align", "-webkit-box-direction", "-webkit-box-orient", "-webkit-box-pack"
    });
    static constexpr auto kPropsAnim = std::to_array<std::string_view>({
        "animation-composition", "animation-direction", "animation-fill-mode", "animation-play-state"
    });
    for (std::string_view p : kProps) {
        if (p == prop) return true;
    }
    for (std::string_view p : kProps2) {
        if (p == prop) return true;
    }
    for (std::string_view p : kProps3) {
        if (p == prop) return true;
    }
    for (std::string_view p : kPropsAnim) {
        if (p == prop) return true;
    }
    return prop == "width" || prop == "z-index" || prop == "unicode-bidi";
}

bool contains_var_or_env(const std::vector<Token>& toks) noexcept {
    for (const Token& t : toks) {
        if (t.kind == TokenKind::Function) {
            const std::string lf = ascii_lower(t.text);
            if (lf == "var" || lf == "env") return true;
        }
    }
    return false;
}

bool has_bad_css_tokens(const std::vector<Token>& toks) noexcept {
    for (const Token& t : toks) {
        if (t.kind == TokenKind::BadString || t.kind == TokenKind::BadUrl) return true;
    }
    return false;
}

bool is_css_wide_kw(const std::vector<Token>& toks, std::string* out_kw = nullptr) {
    size_t cnt = 0U;
    std::string kw;
    for (const Token& t : toks) {
        if (t.kind == TokenKind::Whitespace) continue;
        if (t.kind != TokenKind::Ident) return false;
        kw = ascii_lower(t.text);
        ++cnt;
    }
    if (cnt != 1U) return false;
    if (kw == "inherit" || kw == "initial" || kw == "unset" ||
        kw == "revert" || kw == "revert-layer") {
        if (out_kw != nullptr) *out_kw = std::move(kw);
        return true;
    }
    return false;
}

bool token_slice_is_calc(const std::vector<Token>& toks) noexcept {
    if (toks.empty() || toks[0].kind != TokenKind::Function) return false;
    return is_css_math_function_name(ascii_lower(toks[0].text));
}

bool validate_scalar_or_math(const std::vector<Token>& toks,
                             bool require_angle,
                             std::string* out_canon) {
    if (!token_slice_is_calc(toks)) return false;
    double cval = 0.0;
    bool c_scalar = false;
    bool c_angle = false;
    if (evaluate_calc_specified_canonical(toks, cval, c_scalar, c_angle)) {
        if (require_angle ? !c_angle : !c_scalar) return false;
        if (out_canon != nullptr) {
            std::string s = "calc(";
            if (std::isnan(cval)) s.append("NaN");
            else if (std::isinf(cval)) s.append(cval > 0.0 ? "infinity" : "-infinity");
            else {
                const double rv = std::round(cval * 100000.0) / 100000.0;
                if (std::abs(rv - std::round(rv)) < 1e-6 && std::abs(rv) < 1e15) {
                    const long long iv = std::llround(rv);
                    s.append((iv == 0 && std::signbit(cval)) ? "-0" : std::to_string(iv));
                } else {
                    char buf[48];
                    const int n = std::snprintf(buf, sizeof(buf), "%.6g", rv);
                    if (n > 0) s.append(buf, static_cast<size_t>(n));
                }
            }
            if (require_angle) s.append("deg");
            s.push_back(')');
            *out_canon = std::move(s);
        }
        return true;
    }
    GravityCssCalcContext ctx{};
    ctx.viewport_width_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_WIDTH);
    ctx.viewport_height_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT);
    ctx.root_font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    ctx.font_px = ctx.root_font_px;
    ctx.percentage_basis_px = 100.0F;
    ctx.sibling_index = 1U;
    ctx.sibling_count = 1U;
    if (require_angle) {
        double deg = 0.0;
        if (!evaluate_angle_calc_deg(toks, 0U, toks.size(), ctx, deg)) return false;
    } else {
        double dv = 0.0;
        if (!parse_scalar_number_ex(toks, ctx, true, dv)) return false;
    }
    if (out_canon != nullptr) *out_canon = serialize_token_slice(toks, 0U, toks.size());
    return true;
}

bool parse_nonneg_length_or_pct_tok(const std::vector<Token>& toks,
                                    bool allow_pct,
                                    bool allow_neg,
                                    bool allow_auto) {
    if (toks.empty()) return false;
    if (toks.size() == 1U) {
        const Token& t = toks[0];
        if (t.kind == TokenKind::Ident) {
            const std::string lw = ascii_lower(t.text);
            if (allow_auto && lw == "auto") return true;
            return false;
        }
        if (t.kind == TokenKind::Number) {
            return t.number_value == 0.0;
        }
        if (t.kind == TokenKind::Percentage) {
            if (!allow_pct) return false;
            return allow_neg || t.number_value >= 0.0;
        }
        if (t.kind == TokenKind::Dimension) {
            if (!allow_neg && t.number_value < 0.0) return false;
            const std::string u = ascii_lower(t.unit);
            return u == "px" || u == "em" || u == "rem" || u == "vw" || u == "vh" ||
                   u == "vmin" || u == "vmax" || u == "vi" || u == "vb" || u == "ch" ||
                   u == "ex" || u == "ic" || u == "cap" || u == "lh" || u == "rlh" ||
                   u == "cm" || u == "mm" ||
                   u == "in" || u == "pt" || u == "pc" || u == "q" ||
                   u == "cqw" || u == "cqh" || u == "cqi" || u == "cqb" ||
                   u == "dvw" || u == "dvh" || u == "svw" || u == "svh" || u == "lvw" || u == "lvh";
        }
        return false;
    }
    GravityCssCalcContext ctx{};
    ctx.viewport_width_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_WIDTH);
    ctx.viewport_height_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT);
    ctx.root_font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    ctx.font_px = ctx.root_font_px;
    GravityCssLength dummy{};
    if (!parse_length_from_tokens(toks, ctx, allow_auto, dummy)) return false;
    if (!allow_pct && dummy.unit == GRAVITY_LEN_PERCENT) return false;
    if (!allow_neg && !token_slice_is_calc(toks) && dummy.value < 0.0F) return false;
    return true;
}

bool validate_grid_breadth_tokens(const std::vector<Token>& raw_toks, bool allow_flex) {
    size_t s = 0U, e = raw_toks.size();
    while (s < e && raw_toks[s].kind == TokenKind::Whitespace) ++s;
    while (e > s && raw_toks[e - 1U].kind == TokenKind::Whitespace) --e;
    if (s >= e) return false;
    std::vector<Token> toks(raw_toks.begin() + static_cast<ptrdiff_t>(s),
                            raw_toks.begin() + static_cast<ptrdiff_t>(e));
    if (toks.size() == 1U) {
        const Token& t = toks[0];
        if (t.kind == TokenKind::Ident) {
            const std::string lw = ascii_lower(t.text);
            return lw == "auto" || lw == "min-content" || lw == "max-content";
        }
        if (t.kind == TokenKind::Dimension && allow_flex && ascii_lower(t.unit) == "fr") {
            return t.number_value >= 0.0;
        }
    }
    return parse_nonneg_length_or_pct_tok(toks, true, false, false);
}

bool validate_grid_track_item(const std::vector<Token>& grp, bool allow_flex_top) {
    if (grp.empty()) return false;
    if (grp[0].kind == TokenKind::Function && grp.back().kind == TokenKind::RightParen) {
        const std::string fn = ascii_lower(grp[0].text);
        if (fn == "minmax" || fn == "fit-content") {
            size_t s = 1U, e = grp.size() - 1U;
            while (s < e && grp[s].kind == TokenKind::Whitespace) ++s;
            while (e > s && grp[e - 1U].kind == TokenKind::Whitespace) --e;
            std::vector<Token> inner(grp.begin() + static_cast<ptrdiff_t>(s),
                                     grp.begin() + static_cast<ptrdiff_t>(e));
            if (fn == "fit-content") {
                return parse_nonneg_length_or_pct_tok(inner, true, false, false);
            }
            const auto comma_args = split_tokens_by_comma(inner);
            if (comma_args.size() != 2U) return false;
            return validate_grid_breadth_tokens(comma_args[0], false) &&
                   validate_grid_breadth_tokens(comma_args[1], true);
        }
    }
    return validate_grid_breadth_tokens(grp, allow_flex_top);
}

bool validate_grid_line_side(const std::vector<Token>& toks, std::string* out_canon) {
    if (toks.empty()) return false;
    std::vector<Token> clean;
    for (const Token& t : toks) {
        if (t.kind != TokenKind::Whitespace) clean.push_back(t);
    }
    if (clean.empty()) return false;
    if (clean.size() == 1U && clean[0].kind == TokenKind::Ident &&
        ascii_lower(clean[0].text) == "auto") {
        if (out_canon != nullptr) *out_canon = "auto";
        return true;
    }
    bool saw_span = false;
    bool saw_int = false;
    int64_t iv = 0;
    bool has_calc_int = false;
    std::string ident;
    std::string calc_canon;
    int span_pos = -1, int_pos = -1, ident_pos = -1;
    int item_ord = 0;
    for (size_t i = 0U; i < clean.size(); ++i) {
        const Token& t = clean[i];
        if (t.kind == TokenKind::Ident) {
            const std::string lw = ascii_lower(t.text);
            if (lw == "span") {
                if (saw_span) return false;
                saw_span = true;
                span_pos = item_ord++;
            } else if (lw == "auto" || lw == "inherit" || lw == "initial" ||
                       lw == "unset" || lw == "revert" || lw == "revert-layer" ||
                       lw == "default") {
                return false;
            } else {
                if (!ident.empty()) return false;
                ident = t.text;
                ident_pos = item_ord++;
            }
        } else if (t.kind == TokenKind::Number) {
            if (saw_int || !t.number_is_int) return false;
            iv = static_cast<int64_t>(std::llround(t.number_value));
            if (iv == 0) return false;
            saw_int = true;
            int_pos = item_ord++;
        } else if (t.kind == TokenKind::Function && ascii_lower(t.text) == "calc") {
            if (saw_int) return false;
            size_t depth = 1U;
            size_t cp = i + 1U;
            while (cp < clean.size() && depth > 0U) {
                if (clean[cp].kind == TokenKind::Function || clean[cp].kind == TokenKind::LeftParen) ++depth;
                else if (clean[cp].kind == TokenKind::RightParen) --depth;
                if (depth == 0U) break;
                ++cp;
            }
            if (cp >= clean.size() || depth != 0U) return false;
            calc_canon = serialize_token_slice(clean, i, cp + 1U);
            saw_int = true;
            has_calc_int = true;
            int_pos = item_ord++;
            i = cp;
        } else {
            return false;
        }
    }
    if (saw_span && saw_int && !ident.empty() && span_pos == 1) {
        /* span cannot sit between <integer> and <custom-ident> */
        return false;
    }
    (void)int_pos;
    (void)ident_pos;
    if (saw_span) {
        if (saw_int && !has_calc_int && iv <= 0) return false;
        if (!saw_int && ident.empty()) return false;
    } else {
        if (!saw_int && ident.empty()) return false;
    }
    if (out_canon != nullptr) {
        std::string s;
        if (saw_span) s.append("span ");
        if (saw_int && !(saw_span && !ident.empty() && !has_calc_int && iv == 1)) {
            if (has_calc_int) s.append(calc_canon);
            else s.append(std::to_string(iv));
            if (!ident.empty()) s.push_back(' ');
        }
        for (size_t k = 0U; k < ident.size(); ++k) {
            const unsigned char ch = static_cast<unsigned char>(ident[k]);
            if (k == 0U && ch >= '0' && ch <= '9') {
                char esc[8];
                const int n = std::snprintf(esc, sizeof(esc), "\\%x ", static_cast<unsigned int>(ch));
                if (n > 0) s.append(esc, static_cast<size_t>(n));
            } else {
                s.push_back(static_cast<char>(ch));
            }
        }
        *out_canon = std::move(s);
    }
    return true;
}

bool validate_align_clause(const std::vector<Token>& grp, bool is_content, bool allow_auto) {
    if (grp.empty()) return false;
    std::vector<std::string> idents;
    for (const Token& t : grp) {
        if (t.kind == TokenKind::Whitespace) continue;
        if (t.kind != TokenKind::Ident) return false;
        idents.push_back(ascii_lower(t.text));
    }
    if (idents.empty() || idents.size() > 2U) return false;
    if (idents.size() == 1U) {
        const std::string& w = idents[0];
        if (w == "normal" || w == "center" || w == "start" || w == "end" ||
            w == "flex-start" || w == "flex-end" || w == "flow-start" || w == "flow-end" ||
            w == "left" || w == "right" || w == "baseline" || w == "stretch") {
            return true;
        }
        if (allow_auto && w == "auto") return true;
        if (is_content) return w == "space-between" || w == "space-around" || w == "space-evenly";
        return w == "self-start" || w == "self-end";
    }
    if ((idents[0] == "first" || idents[0] == "last") && idents[1] == "baseline") return true;
    if (idents[0] == "safe" || idents[0] == "unsafe") {
        const std::string& w = idents[1];
        if (w == "center" || w == "start" || w == "end" ||
            w == "flex-start" || w == "flex-end" || w == "left" || w == "right") {
            return true;
        }
        if (!is_content && (w == "self-start" || w == "self-end")) return true;
    }
    return false;
}

bool validate_property_value_tokens(std::string_view prop,
                                    const std::vector<Token>& raw_tokens,
                                    std::string* out_canonical) {
    if (!is_supported_css_property(prop) || has_bad_css_tokens(raw_tokens)) return false;
    if (prop.starts_with("--")) {
        if (out_canonical != nullptr) *out_canonical = serialize_token_slice(raw_tokens, 0U, raw_tokens.size());
        return true;
    }
    /* Trim leading/trailing whitespace & reject !important in property value API */
    size_t vs = 0U, ve = raw_tokens.size();
    while (vs < ve && raw_tokens[vs].kind == TokenKind::Whitespace) ++vs;
    while (ve > vs && raw_tokens[ve - 1U].kind == TokenKind::Whitespace) --ve;
    if (vs >= ve) return false;
    std::vector<Token> toks(raw_tokens.begin() + static_cast<ptrdiff_t>(vs),
                            raw_tokens.begin() + static_cast<ptrdiff_t>(ve));
    if (contains_var_or_env(toks)) {
        if (out_canonical != nullptr) *out_canonical = serialize_token_slice(toks, 0U, toks.size());
        return true;
    }
    std::string wide_kw;
    if (is_css_wide_kw(toks, &wide_kw)) {
        if (out_canonical != nullptr) *out_canonical = std::move(wide_kw);
        return true;
    }

    auto set_canon_default = [&]() {
        if (out_canonical != nullptr) *out_canonical = serialize_token_slice(toks, 0U, toks.size());
    };
    auto check_single_kw = [&](std::initializer_list<std::string_view> kws) -> bool {
        if (toks.size() != 1U || toks[0].kind != TokenKind::Ident) return false;
        const std::string lw = ascii_lower(toks[0].text);
        for (std::string_view k : kws) {
            if (lw == k) {
                if (out_canonical != nullptr) *out_canonical = lw;
                return true;
            }
        }
        return false;
    };

    if (prop == "display") {
        if (check_single_kw({"none", "block", "inline", "inline-block", "flex", "inline-flex",
                             "grid", "inline-grid", "grid-lanes", "inline-grid-lanes",
                             "list-item", "table", "inline-table",
                             "table-row", "table-cell", "table-header-group", "table-row-group",
                             "table-footer-group", "table-caption", "flow-root", "contents",
                             "table-column", "table-column-group"})) {
            return true;
        }
        const auto parts = split_tokens_by_space(toks);
        if (parts.size() == 2U && parts[0].size() == 1U && parts[1].size() == 1U &&
            parts[0][0].kind == TokenKind::Ident && parts[1][0].kind == TokenKind::Ident) {
            std::string a = ascii_lower(parts[0][0].text);
            std::string b = ascii_lower(parts[1][0].text);
            auto is_out = [](const std::string& w) { return w == "block" || w == "inline"; };
            auto is_in = [](const std::string& w) {
                return w == "flow" || w == "flow-root" || w == "flex" || w == "grid" ||
                       w == "grid-lanes" || w == "table";
            };
            if ((is_out(a) && is_in(b)) || (is_in(a) && is_out(b))) {
                set_canon_default();
                return true;
            }
        }
        return false;
    }
    if (prop == "fit-tolerance") {
        if (check_single_kw({"normal", "infinite"})) return true;
        if (!parse_nonneg_length_or_pct_tok(toks, true, false, false)) return false;
        if (out_canonical != nullptr) {
            if (toks.size() == 1U && toks[0].kind == TokenKind::Number &&
                toks[0].number_value == 0.0) {
                *out_canonical = "0px";
            } else {
                set_canon_default();
            }
        }
        return true;
    }
    if (prop == "position") {
        return check_single_kw({"static", "relative", "absolute", "fixed", "sticky"});
    }
    if (prop == "float") return check_single_kw({"none", "left", "right", "inline-start", "inline-end"});
    if (prop == "clear") return check_single_kw({"none", "left", "right", "both", "inline-start", "inline-end"});
    if (prop == "visibility") return check_single_kw({"visible", "hidden", "collapse"});
    if (prop == "box-sizing") return check_single_kw({"content-box", "border-box"});
    if (prop == "direction") return check_single_kw({"ltr", "rtl"});
    if (prop == "writing-mode") return check_single_kw({"horizontal-tb", "vertical-rl", "vertical-lr", "sideways-rl", "sideways-lr"});
    if (prop == "table-layout") return check_single_kw({"auto", "fixed"});
    if (prop == "border-collapse") return check_single_kw({"separate", "collapse"});
    if (prop == "flex-direction") return check_single_kw({"row", "row-reverse", "column", "column-reverse"});
    if (prop == "font-style") {
        if (check_single_kw({"normal", "italic", "oblique"})) return true;
        const auto parts = split_tokens_by_space(toks);
        if (parts.size() == 2U && parts[0].size() == 1U && parts[0][0].kind == TokenKind::Ident &&
            ascii_lower(parts[0][0].text) == "oblique") {
            std::string ang_c;
            if (parts[1].size() == 1U && parts[1][0].kind == TokenKind::Dimension) {
                const std::string u = ascii_lower(parts[1][0].unit);
                if (u == "deg" || u == "rad" || u == "grad" || u == "turn") {
                    double deg = parts[1][0].number_value;
                    if (u == "rad") deg *= 180.0 / 3.14159265358979323846;
                    else if (u == "grad") deg *= 0.9;
                    else if (u == "turn") deg *= 360.0;
                    if (deg >= -90.0 && deg <= 90.0) {
                        if (out_canonical != nullptr) {
                            *out_canonical = "oblique " + serialize_token_slice(parts[1], 0U, parts[1].size());
                        }
                        return true;
                    }
                }
                return false;
            }
            if (validate_scalar_or_math(parts[1], true, &ang_c)) {
                if (out_canonical != nullptr) *out_canonical = "oblique " + ang_c;
                return true;
            }
        }
        return false;
    }
    if (prop == "text-size-adjust") {
        if (check_single_kw({"auto", "none"})) return true;
        if (toks.size() == 1U && toks[0].kind == TokenKind::Percentage && toks[0].number_value >= 0.0) {
            set_canon_default();
            return true;
        }
        if (token_slice_is_calc(toks)) {
            GravityCssCalcContext cctx{};
            cctx.root_font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
            cctx.font_px = cctx.root_font_px;
            cctx.percentage_basis_px = 0.0F;
            cctx.sibling_index = 1U;
            cctx.sibling_count = 1U;
            GravityCssLength out_len{};
            if (evaluate_calc_token_range(toks, 0U, toks.size() - 1U, cctx, out_len)) {
                if ((out_len.unit == GRAVITY_LEN_PERCENT && out_len.value >= 0.0F) ||
                    (out_len.unit == GRAVITY_LEN_CALC && std::fabs(out_len.value) < 1e-4F &&
                     out_len.percent >= 0.0F)) {
                    set_canon_default();
                    return true;
                }
            }
        }
        return false;
    }
    if (prop == "text-align") return check_single_kw({"left", "right", "center", "justify", "start", "end"});
    if (prop == "white-space") return check_single_kw({"normal", "nowrap", "pre", "pre-wrap", "pre-line", "break-spaces"});
    if (prop == "overflow-x" || prop == "overflow-y") {
        return check_single_kw({"visible", "hidden", "clip", "scroll", "auto"});
    }
    if (prop == "overflow") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 2U) return false;
        std::string s;
        for (size_t i = 0U; i < parts.size(); ++i) {
            if (parts[i].size() != 1U || parts[i][0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(parts[i][0].text);
            if (lw != "visible" && lw != "hidden" && lw != "clip" && lw != "scroll" && lw != "auto") return false;
            if (i > 0U) s.push_back(' ');
            s.append(lw);
        }
        if (out_canonical != nullptr) *out_canonical = std::move(s);
        return true;
    }
    if (prop == "flex-wrap") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.size() == 1U) return check_single_kw({"nowrap", "wrap", "wrap-reverse", "balance"});
        if (parts.size() == 2U && parts[0].size() == 1U && parts[1].size() == 1U &&
            parts[0][0].kind == TokenKind::Ident && parts[1][0].kind == TokenKind::Ident) {
            const std::string a = ascii_lower(parts[0][0].text);
            const std::string b = ascii_lower(parts[1][0].text);
            const bool valid = ((a == "wrap" || a == "wrap-reverse") && b == "balance") ||
                               ((b == "wrap" || b == "wrap-reverse") && a == "balance");
            if (valid && out_canonical != nullptr) *out_canonical = a + " " + b;
            return valid;
        }
        return false;
    }
    if (prop == "flex-flow") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 2U) return false;
        bool has_dir = false, has_wrap = false;
        std::string s;
        for (size_t i = 0U; i < parts.size(); ++i) {
            if (parts[i].size() != 1U || parts[i][0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(parts[i][0].text);
            const bool is_dir = (lw == "row" || lw == "row-reverse" || lw == "column" || lw == "column-reverse");
            const bool is_wrap = (lw == "nowrap" || lw == "wrap" || lw == "wrap-reverse");
            if (is_dir && !has_dir) has_dir = true;
            else if (is_wrap && !has_wrap) has_wrap = true;
            else return false;
            if (i > 0U) s.push_back(' ');
            s.append(lw);
        }
        if (out_canonical != nullptr) *out_canonical = std::move(s);
        return true;
    }
    if (prop == "flex-grow" || prop == "flex-shrink") {
        if (toks.size() == 1U && toks[0].kind == TokenKind::Number && toks[0].number_value >= 0.0) {
            if (out_canonical != nullptr) {
                const double dv = toks[0].number_value;
                if (std::abs(dv - std::round(dv)) < 1e-6 && std::abs(dv) < 1e15) {
                    *out_canonical = std::to_string(static_cast<long long>(std::llround(dv)));
                } else {
                    char buf[48];
                    const int n = std::snprintf(buf, sizeof(buf), "%.6g", dv);
                    if (n > 0) out_canonical->assign(buf, static_cast<size_t>(n));
                }
            }
            return true;
        }
        if (token_slice_is_calc(toks)) { set_canon_default(); return true; }
        return false;
    }
    if (prop == "flex-basis") {
        if (toks.size() == 1U && toks[0].kind == TokenKind::Ident) {
            const std::string lw = ascii_lower(toks[0].text);
            if (lw == "auto" || lw == "content" || lw == "min-content" ||
                lw == "max-content" || lw == "fit-content") {
                if (out_canonical != nullptr) *out_canonical = lw;
                return true;
            }
        }
        if (toks.size() >= 4U && toks[0].kind == TokenKind::Function &&
            ascii_lower(toks[0].text) == "calc-size" && toks.back().kind == TokenKind::RightParen) {
            if (!validate_calc_size_tokens(toks, true, true, true)) return false;
            set_canon_default();
            return true;
        }
        if (parse_nonneg_length_or_pct_tok(toks, true, false, false)) {
            set_canon_default();
            return true;
        }
        return false;
    }
    if (prop == "order") {
        if (toks.size() == 1U && toks[0].kind == TokenKind::Number && toks[0].number_is_int) {
            set_canon_default();
            return true;
        }
        return validate_scalar_or_math(toks, false, out_canonical);
    }
    if (prop == "z-index") {
        if (check_single_kw({"auto"})) return true;
        if (toks.size() == 1U && toks[0].kind == TokenKind::Number && toks[0].number_is_int) {
            set_canon_default();
            return true;
        }
        return validate_scalar_or_math(toks, false, out_canonical);
    }
    if (prop == "opacity") {
        if (toks.size() == 1U && (toks[0].kind == TokenKind::Number || toks[0].kind == TokenKind::Percentage)) {
            set_canon_default();
            return true;
        }
        return validate_scalar_or_math(toks, false, out_canonical);
    }
    if (prop == "scale") {
        if (check_single_kw({"none"})) return true;
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 3U) return false;
        std::string canon;
        for (size_t i = 0U; i < parts.size(); ++i) {
            const auto& p = parts[i];
            std::string item_c;
            if (p.size() == 1U && (p[0].kind == TokenKind::Number || p[0].kind == TokenKind::Percentage)) {
                item_c = serialize_token_slice(p, 0U, p.size());
            } else if (!validate_scalar_or_math(p, false, &item_c)) {
                return false;
            }
            if (i > 0U) canon.push_back(' ');
            canon.append(item_c);
        }
        if (out_canonical != nullptr) *out_canonical = std::move(canon);
        return true;
    }
    if (prop == "rotate") {
        if (check_single_kw({"none"})) return true;
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 4U) return false;
        auto is_axis_kw = [](const std::vector<Token>& p) noexcept -> bool {
            if (p.size() != 1U || p[0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(p[0].text);
            return lw == "x" || lw == "y" || lw == "z";
        };
        auto check_angle_part = [&](const std::vector<Token>& p, std::string& out_c) -> bool {
            if (p.size() == 1U && p[0].kind == TokenKind::Dimension) {
                const std::string u = ascii_lower(p[0].unit);
                if (u == "deg" || u == "rad" || u == "grad" || u == "turn") {
                    out_c = serialize_token_slice(p, 0U, p.size());
                    return true;
                }
                return false;
            }
            return validate_scalar_or_math(p, true, &out_c);
        };
        std::string ang_c;
        if (parts.size() == 1U) {
            if (!check_angle_part(parts[0], ang_c)) return false;
            if (out_canonical != nullptr) *out_canonical = std::move(ang_c);
            return true;
        }
        if (parts.size() == 2U && is_axis_kw(parts[0])) {
            if (!check_angle_part(parts[1], ang_c)) return false;
            if (out_canonical != nullptr) {
                *out_canonical = ascii_lower(parts[0][0].text) + " " + ang_c;
            }
            return true;
        }
        if (parts.size() == 4U) {
            std::string ax_c;
            for (size_t i = 0U; i < 3U; ++i) {
                std::string nc;
                if (parts[i].size() == 1U && parts[i][0].kind == TokenKind::Number) {
                    nc = serialize_token_slice(parts[i], 0U, parts[i].size());
                } else if (!validate_scalar_or_math(parts[i], false, &nc)) {
                    return false;
                }
                if (i > 0U) ax_c.push_back(' ');
                ax_c.append(nc);
            }
            if (!check_angle_part(parts[3], ang_c)) return false;
            if (out_canonical != nullptr) *out_canonical = ax_c + " " + ang_c;
            return true;
        }
        return false;
    }
    if (prop == "transform") {
        if (check_single_kw({"none"})) return true;
        GravityCssTransform2D xf2{};
        GravityCssTransform3D xf3{};
        if (!parse_transform_ex_from_tokens(
                toks, static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX), xf2, xf3, nullptr)) {
            return false;
        }
        set_canon_default();
        return true;
    }
    if (prop == "aspect-ratio") {
        float dummy_ratio = 0.0F;
        if (!parse_aspect_ratio_tokens(toks, dummy_ratio)) return false;
        set_canon_default();
        return true;
    }
    if (prop == "align-items" || prop == "justify-items" || prop == "align-self" || prop == "justify-self") {
        const bool allow_auto = (prop == "align-self" || prop == "justify-self");
        if (!validate_align_clause(toks, false, allow_auto)) return false;
        set_canon_default();
        return true;
    }
    if (prop == "align-content" || prop == "justify-content") {
        if (!validate_align_clause(toks, true, false)) return false;
        set_canon_default();
        return true;
    }
    if (prop == "grid-auto-flow") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 2U) return false;
        bool has_axis = false, is_col = false, has_dense = false;
        for (const auto& g : parts) {
            if (g.size() != 1U || g[0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(g[0].text);
            if ((lw == "row" || lw == "column") && !has_axis) { has_axis = true; is_col = (lw == "column"); }
            else if (lw == "dense" && !has_dense) has_dense = true;
            else return false;
        }
        if (!has_axis && !has_dense) return false;
        if (out_canonical != nullptr) {
            if (has_dense) {
                *out_canonical = is_col ? "column dense" : "dense";
            } else {
                *out_canonical = is_col ? "column" : "row";
            }
        }
        return true;
    }
    if (prop == "grid-column-start" || prop == "grid-column-end" ||
        prop == "grid-row-start" || prop == "grid-row-end") {
        return validate_grid_line_side(toks, out_canonical);
    }
    if (prop == "grid-column" || prop == "grid-row" || prop == "grid-area") {
        const size_t max_parts = (prop == "grid-area") ? 4U : 2U;
        std::vector<std::vector<Token>> parts(1U);
        for (const Token& t : toks) {
            if (t.kind == TokenKind::Delim && t.delim == '/') {
                parts.emplace_back();
            } else {
                parts.back().push_back(t);
            }
        }
        if (parts.empty() || parts.size() > max_parts) return false;
        std::string s;
        for (size_t i = 0U; i < parts.size(); ++i) {
            std::string ps;
            if (!validate_grid_line_side(parts[i], &ps)) return false;
            if (i > 0U) s.append(" / ");
            s.append(ps);
        }
        if (out_canonical != nullptr) *out_canonical = std::move(s);
        return true;
    }
    if (prop == "grid-auto-columns" || prop == "grid-auto-rows") {
        const auto groups = split_tokens_by_space(toks);
        if (groups.empty()) return false;
        for (const auto& g : groups) {
            if (!validate_grid_track_item(g, true)) return false;
        }
        set_canon_default();
        return true;
    }
    if (prop == "grid-template-columns" || prop == "grid-template-rows") {
        if (check_single_kw({"none"})) return true;
        const auto groups = split_tokens_by_space(toks);
        if (groups.empty()) return false;
        bool is_subgrid = false;
        size_t start_i = 0U;
        if (groups[0].size() == 1U && groups[0][0].kind == TokenKind::Ident &&
            ascii_lower(groups[0][0].text) == "subgrid") {
            is_subgrid = true;
            start_i = 1U;
        }
        bool saw_track = false;
        for (size_t i = start_i; i < groups.size(); ++i) {
            const auto& g = groups[i];
            if (g.empty()) return false;
            if (g[0].kind == TokenKind::LeftSquare && g.back().kind == TokenKind::RightSquare) {
                for (size_t k = 1U; k + 1U < g.size(); ++k) {
                    if (g[k].kind != TokenKind::Whitespace && g[k].kind != TokenKind::Ident) {
                        return false;
                    }
                }
                continue;
            }
            if (!is_subgrid && g[0].kind == TokenKind::Function &&
                ascii_lower(g[0].text) == "repeat" && g.back().kind == TokenKind::RightParen) {
                if (g.size() < 4U) return false;
                size_t comma = 1U;
                while (comma + 1U < g.size() && g[comma].kind != TokenKind::Comma) ++comma;
                if (comma + 1U >= g.size() || g[comma].kind != TokenKind::Comma) return false;
                bool rep_ok = false;
                for (size_t k = 1U; k < comma; ++k) {
                    if (g[k].kind == TokenKind::Whitespace) continue;
                    if (rep_ok) return false;
                    if (g[k].kind == TokenKind::Number && g[k].number_is_int && g[k].number_value >= 1.0) {
                        rep_ok = true;
                    } else if (g[k].kind == TokenKind::Ident) {
                        const std::string rk = ascii_lower(g[k].text);
                        if (rk == "auto-fill" || rk == "auto-fit") rep_ok = true;
                        else return false;
                    } else if (g[k].kind == TokenKind::Function) {
                        size_t rp = k + 1U;
                        size_t pd = 1U;
                        while (rp < comma && pd > 0U) {
                            if (g[rp].kind == TokenKind::Function || g[rp].kind == TokenKind::LeftParen) ++pd;
                            else if (g[rp].kind == TokenKind::RightParen) --pd;
                            ++rp;
                        }
                        if (pd != 0U) return false;
                        std::vector<Token> fn_toks(g.begin() + static_cast<ptrdiff_t>(k),
                                                   g.begin() + static_cast<ptrdiff_t>(rp));
                        if (!validate_scalar_or_math(fn_toks, false, nullptr)) return false;
                        GravityCssCalcContext cctx{};
                        cctx.root_font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
                        cctx.font_px = cctx.root_font_px;
                        cctx.sibling_index = 1U;
                        cctx.sibling_count = 1U;
                        double cv = 0.0;
                        if (parse_scalar_number_ex(fn_toks, cctx, false, cv) && std::isfinite(cv) && cv < 0.5) {
                            return false;
                        }
                        rep_ok = true;
                        k = rp - 1U;
                    } else {
                        return false;
                    }
                }
                if (!rep_ok) return false;
                std::vector<Token> rep_body(g.begin() + static_cast<ptrdiff_t>(comma + 1U),
                                            g.begin() + static_cast<ptrdiff_t>(g.size() - 1U));
                const auto rep_groups = split_tokens_by_space(rep_body);
                bool saw_rep_track = false;
                for (const auto& rg : rep_groups) {
                    if (rg.empty()) return false;
                    if (rg[0].kind == TokenKind::LeftSquare && rg.back().kind == TokenKind::RightSquare) {
                        for (size_t k = 1U; k + 1U < rg.size(); ++k) {
                            if (rg[k].kind != TokenKind::Whitespace && rg[k].kind != TokenKind::Ident) {
                                return false;
                            }
                        }
                        continue;
                    }
                    if (!validate_grid_track_item(rg, true)) return false;
                    saw_rep_track = true;
                }
                if (!saw_rep_track) return false;
                saw_track = true;
                continue;
            }
            if (is_subgrid) {
                if (g[0].kind != TokenKind::Function || ascii_lower(g[0].text) != "repeat" ||
                    g.back().kind != TokenKind::RightParen || g.size() < 4U) {
                    return false;
                }
                size_t comma = 1U;
                while (comma + 1U < g.size() && g[comma].kind != TokenKind::Comma) ++comma;
                if (comma + 1U >= g.size() || g[comma].kind != TokenKind::Comma) return false;
                bool rep_ok = false;
                for (size_t k = 1U; k < comma; ++k) {
                    if (g[k].kind == TokenKind::Whitespace) continue;
                    if (rep_ok) return false;
                    if (g[k].kind == TokenKind::Ident && ascii_lower(g[k].text) == "auto-fill") {
                        rep_ok = true;
                    } else if (g[k].kind == TokenKind::Number && g[k].number_is_int && g[k].number_value >= 1.0) {
                        rep_ok = true;
                    } else if (g[k].kind == TokenKind::Function) {
                        size_t rp = k + 1U;
                        size_t pd = 1U;
                        while (rp < comma && pd > 0U) {
                            if (g[rp].kind == TokenKind::Function || g[rp].kind == TokenKind::LeftParen) ++pd;
                            else if (g[rp].kind == TokenKind::RightParen) --pd;
                            ++rp;
                        }
                        if (pd != 0U) return false;
                        std::vector<Token> fn_toks(g.begin() + static_cast<ptrdiff_t>(k),
                                                   g.begin() + static_cast<ptrdiff_t>(rp));
                        if (!validate_scalar_or_math(fn_toks, false, nullptr)) return false;
                        rep_ok = true;
                        k = rp - 1U;
                    } else {
                        return false;
                    }
                }
                if (!rep_ok) return false;
                bool in_bracket = false;
                bool saw_bracket = false;
                for (size_t k = comma + 1U; k + 1U < g.size(); ++k) {
                    const Token& tk = g[k];
                    if (in_bracket) {
                        if (tk.kind == TokenKind::RightSquare) {
                            in_bracket = false;
                        } else if (tk.kind != TokenKind::Whitespace && tk.kind != TokenKind::Ident) {
                            return false;
                        }
                    } else if (tk.kind == TokenKind::Whitespace) {
                        continue;
                    } else if (tk.kind == TokenKind::LeftSquare) {
                        in_bracket = true;
                        saw_bracket = true;
                    } else {
                        return false;
                    }
                }
                if (in_bracket || !saw_bracket) return false;
                continue;
            }
            if (!validate_grid_track_item(g, true)) return false;
            saw_track = true;
        }
        if (!is_subgrid && !saw_track) return false;
        if (out_canonical != nullptr) {
            std::vector<Token> cleaned;
            cleaned.reserve(toks.size());
            for (size_t ti = 0U; ti < toks.size(); ++ti) {
                if (!is_subgrid && toks[ti].kind == TokenKind::LeftSquare) {
                    size_t tk = ti + 1U;
                    bool only_ws = true;
                    while (tk < toks.size() && toks[tk].kind != TokenKind::RightSquare) {
                        if (toks[tk].kind != TokenKind::Whitespace) { only_ws = false; break; }
                        ++tk;
                    }
                    if (only_ws && tk < toks.size() && toks[tk].kind == TokenKind::RightSquare) {
                        ti = tk;
                        while (ti + 1U < toks.size() && toks[ti + 1U].kind == TokenKind::Whitespace) ++ti;
                        continue;
                    }
                }
                cleaned.push_back(toks[ti]);
            }
            *out_canonical = serialize_token_slice(cleaned, 0U, cleaned.size());
        }
        return true;
    }
    if (prop == "grid-template" || prop == "grid") {
        if (check_single_kw({"none"})) return true;
        std::vector<Token> left_toks;
        std::vector<Token> right_toks;
        bool saw_slash = false;
        for (const Token& tk : toks) {
            if (tk.kind == TokenKind::Delim && tk.delim == '/') {
                if (saw_slash) return false;
                saw_slash = true;
            } else if (saw_slash) {
                right_toks.push_back(tk);
            } else {
                left_toks.push_back(tk);
            }
        }
        auto trim_toks = [](std::vector<Token>& v) {
            size_t s = 0U, e = v.size();
            while (s < e && v[s].kind == TokenKind::Whitespace) ++s;
            while (e > s && v[e - 1U].kind == TokenKind::Whitespace) --e;
            v = std::vector<Token>(v.begin() + static_cast<ptrdiff_t>(s),
                                   v.begin() + static_cast<ptrdiff_t>(e));
        };
        trim_toks(left_toks);
        trim_toks(right_toks);
        if (left_toks.empty()) return false;
        if (!saw_slash) {
            if (prop == "grid-template") {
                bool has_str = false;
                for (const Token& tk : left_toks) {
                    if (tk.kind == TokenKind::String) { has_str = true; break; }
                }
                if (!has_str) return false;
            } else {
                const auto parts = split_tokens_by_space(left_toks);
                for (const auto& p : parts) {
                    if (p.size() == 1U && p[0].kind == TokenKind::Ident && ascii_lower(p[0].text) == "none") {
                        return false;
                    }
                }
            }
            set_canon_default();
            return true;
        }
        if (right_toks.empty()) return false;
        if (prop == "grid-template") {
            const bool l_none = (left_toks.size() == 1U && left_toks[0].kind == TokenKind::Ident &&
                                 ascii_lower(left_toks[0].text) == "none");
            const bool r_none = (right_toks.size() == 1U && right_toks[0].kind == TokenKind::Ident &&
                                 ascii_lower(right_toks[0].text) == "none");
            if ((l_none || validate_property_value_tokens("grid-template-rows", left_toks, nullptr) ||
                 [&]() {
                     bool any_str = false;
                     for (const Token& tk : left_toks) {
                         if (tk.kind == TokenKind::String) any_str = true;
                     }
                     return any_str;
                 }()) &&
                (r_none || validate_property_value_tokens("grid-template-columns", right_toks, nullptr))) {
                if (l_none && r_none) {
                    if (out_canonical != nullptr) *out_canonical = "none";
                } else {
                    set_canon_default();
                }
                return true;
            }
            return false;
        }
        set_canon_default();
        return true;
    }
    if (prop == "grid-template-areas") {
        if (check_single_kw({"none"})) return true;
        int32_t expected_cols = -1;
        for (const Token& t : toks) {
            if (t.kind == TokenKind::Whitespace) continue;
            if (t.kind != TokenKind::String || t.text.empty()) return false;
            int32_t cols = 0;
            size_t i = 0U;
            while (i < t.text.size()) {
                while (i < t.text.size() && (t.text[i] == ' ' || t.text[i] == '\t')) ++i;
                const size_t s = i;
                while (i < t.text.size() && t.text[i] != ' ' && t.text[i] != '\t') ++i;
                if (i > s) {
                    const std::string_view cell(t.text.data() + s, i - s);
                    bool all_dots = true;
                    for (const unsigned char ch : cell) {
                        if (ch != '.') { all_dots = false; break; }
                    }
                    if (!all_dots) {
                        for (const unsigned char ch : cell) {
                            const bool ok_ch = (ch >= 0x80U) ||
                                               (ch >= 'a' && ch <= 'z') ||
                                               (ch >= 'A' && ch <= 'Z') ||
                                               (ch == '_') || (ch == '-') ||
                                               (ch >= '0' && ch <= '9');
                            if (!ok_ch) return false;
                        }
                    }
                    ++cols;
                }
            }
            if (cols <= 0) return false;
            if (expected_cols < 0) expected_cols = cols;
            else if (cols != expected_cols) return false;
        }
        if (expected_cols <= 0) return false;
        if (out_canonical != nullptr) {
            std::string s;
            for (const Token& t : toks) {
                if (t.kind != TokenKind::String) continue;
                std::string norm_row;
                size_t p = 0U;
                while (p < t.text.size()) {
                    while (p < t.text.size() && (t.text[p] == ' ' || t.text[p] == '\t')) ++p;
                    const size_t st = p;
                    while (p < t.text.size() && t.text[p] != ' ' && t.text[p] != '\t') ++p;
                    if (p > st) {
                        if (!norm_row.empty()) norm_row.push_back(' ');
                        bool is_dots = true;
                        for (size_t di = st; di < p; ++di) {
                            if (t.text[di] != '.') { is_dots = false; break; }
                        }
                        if (is_dots) norm_row.push_back('.');
                        else norm_row.append(t.text.data() + st, p - st);
                    }
                }
                if (!s.empty()) s.push_back(' ');
                s.push_back('"');
                s.append(norm_row);
                s.push_back('"');
            }
            *out_canonical = std::move(s);
        }
        return true;
    }
    if (prop == "color" || prop == "background-color" || prop == "outline-color" ||
        prop == "border-top-color" || prop == "border-right-color" ||
        prop == "border-bottom-color" || prop == "border-left-color") {
        GravityCssColor dummy{};
        if (!parse_color_from_tokens(toks, GravityCssColor{0, 0, 0, 255}, dummy)) return false;
        set_canon_default();
        return true;
    }
    if (prop == "interpolate-size") {
        return check_single_kw({"numeric-only", "allow-keywords"});
    }
    if (prop == "scroll-snap-type") {
        std::vector<std::string> kws;
        for (const Token& t : toks) {
            if (t.kind == TokenKind::Whitespace || t.kind == TokenKind::Eof) continue;
            if (t.kind != TokenKind::Ident) return false;
            kws.push_back(ascii_lower(t.text));
        }
        if (kws.empty() || kws.size() > 2U) return false;
        if (kws[0] == "none") return kws.size() == 1U;
        if (kws[0] != "x" && kws[0] != "y" && kws[0] != "block" &&
            kws[0] != "inline" && kws[0] != "both") {
            return false;
        }
        if (kws.size() == 2U && kws[1] != "mandatory" && kws[1] != "proximity") return false;
        set_canon_default();
        return true;
    }
    if (prop == "scroll-snap-align") {
        std::vector<std::string> kws;
        for (const Token& t : toks) {
            if (t.kind == TokenKind::Whitespace || t.kind == TokenKind::Eof) continue;
            if (t.kind != TokenKind::Ident) return false;
            kws.push_back(ascii_lower(t.text));
        }
        if (kws.empty() || kws.size() > 2U) return false;
        for (const std::string& kw : kws) {
            if (kw != "none" && kw != "start" && kw != "center" && kw != "end") return false;
        }
        set_canon_default();
        return true;
    }
    if (prop == "transition-delay" || prop == "transition-duration" ||
        prop == "animation-delay" || prop == "animation-duration") {
        const auto items = split_tokens_by_comma(toks);
        if (items.empty()) return false;
        const bool nonneg = (prop == "transition-duration" || prop == "animation-duration");
        GravityCssCalcContext ctx{};
        ctx.viewport_width_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_WIDTH);
        ctx.viewport_height_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT);
        ctx.root_font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
        ctx.font_px = ctx.root_font_px;
        for (const auto& item : items) {
            std::vector<Token> trimmed;
            for (const Token& t : item) {
                if (t.kind != TokenKind::Whitespace && t.kind != TokenKind::Eof) trimmed.push_back(t);
            }
            if (trimmed.empty()) return false;
            double sec = 0.0;
            if (!evaluate_time_calc_sec(item, 0U, item.size(), ctx, sec)) return false;
            if (nonneg && !std::isnan(sec) && sec < 0.0) return false;
        }
        set_canon_default();
        return true;
    }
    if (prop == "overlay") {
        return check_single_kw({"none", "auto"});
    }
    if (prop == "transition-behavior") {
        const auto items = split_tokens_by_comma(toks);
        if (items.empty()) return false;
        for (const auto& item : items) {
            const auto parts = split_tokens_by_space(item);
            if (parts.size() != 1U || parts[0].size() != 1U || parts[0][0].kind != TokenKind::Ident) {
                return false;
            }
            const std::string lw = ascii_lower(parts[0][0].text);
            if (lw != "normal" && lw != "allow-discrete") return false;
        }
        set_canon_default();
        return true;
    }
    if (prop == "transition-property") {
        const auto items = split_tokens_by_comma(toks);
        if (items.empty()) return false;
        for (const auto& item : items) {
            const auto parts = split_tokens_by_space(item);
            if (parts.size() != 1U || parts[0].size() != 1U || parts[0][0].kind != TokenKind::Ident) {
                return false;
            }
        }
        set_canon_default();
        return true;
    }
    if (prop == "width" || prop == "height" || prop == "min-width" || prop == "max-width" ||
        prop == "min-height" || prop == "max-height" || prop == "inline-size" || prop == "block-size" ||
        prop == "min-inline-size" || prop == "max-inline-size" ||
        prop == "min-block-size" || prop == "max-block-size") {
        if (toks.size() == 1U && toks[0].kind == TokenKind::Ident) {
            const std::string lw = ascii_lower(toks[0].text);
            const bool is_max = (prop == "max-width" || prop == "max-height" ||
                                 prop == "max-inline-size" || prop == "max-block-size");
            if ((!is_max && lw == "auto") || (is_max && lw == "none") ||
                lw == "min-content" || lw == "max-content" || lw == "fit-content" || lw == "stretch") {
                if (out_canonical != nullptr) *out_canonical = lw;
                return true;
            }
        }
        if (toks.size() >= 4U && toks[0].kind == TokenKind::Function &&
            ascii_lower(toks[0].text) == "calc-size" && toks.back().kind == TokenKind::RightParen) {
            const bool is_max = (prop == "max-width" || prop == "max-height" ||
                                 prop == "max-inline-size" || prop == "max-block-size");
            if (!validate_calc_size_tokens(toks, true, false, !is_max)) return false;
            set_canon_default();
            return true;
        }
        if (toks.size() >= 2U && toks[0].kind == TokenKind::Function &&
            ascii_lower(toks[0].text) == "fit-content" && toks.back().kind == TokenKind::RightParen) {
            std::vector<Token> inner(toks.begin() + 1U, toks.end() - 1U);
            if (!parse_nonneg_length_or_pct_tok(inner, true, false, false)) return false;
            set_canon_default();
            return true;
        }
        if (!parse_nonneg_length_or_pct_tok(toks, true, false, false)) return false;
        set_canon_default();
        return true;
    }
    if (prop == "margin-top" || prop == "margin-right" || prop == "margin-bottom" || prop == "margin-left" ||
        prop == "top" || prop == "right" || prop == "bottom" || prop == "left") {
        if (!parse_nonneg_length_or_pct_tok(toks, true, true, true)) return false;
        set_canon_default();
        return true;
    }
    if (prop == "padding-top" || prop == "padding-right" || prop == "padding-bottom" || prop == "padding-left") {
        if (!parse_nonneg_length_or_pct_tok(toks, true, false, false)) return false;
        set_canon_default();
        return true;
    }
    if (prop == "margin" || prop == "padding" || prop == "inset") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 4U) return false;
        const bool allow_neg = (prop != "padding");
        const bool allow_auto = (prop != "padding");
        for (const auto& p : parts) {
            if (!parse_nonneg_length_or_pct_tok(p, true, allow_neg, allow_auto)) return false;
        }
        set_canon_default();
        return true;
    }
    if (prop == "row-gap" || prop == "column-gap") {
        if (check_single_kw({"normal"})) return true;
        if (!parse_nonneg_length_or_pct_tok(toks, true, false, false)) return false;
        set_canon_default();
        return true;
    }
    if (prop == "gap") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 2U) return false;
        for (const auto& p : parts) {
            if (!(p.size() == 1U && p[0].kind == TokenKind::Ident && ascii_lower(p[0].text) == "normal") &&
                !parse_nonneg_length_or_pct_tok(p, true, false, false)) {
                return false;
            }
        }
        set_canon_default();
        return true;
    }
    if (prop == "border-top-style" || prop == "border-right-style" ||
        prop == "border-bottom-style" || prop == "border-left-style") {
        return check_single_kw({"none", "hidden", "dotted", "dashed", "solid",
                                "double", "groove", "ridge", "inset", "outset"});
    }
    if (prop == "outline-style") {
        return check_single_kw({"none", "hidden", "dotted", "dashed", "solid",
                                "double", "groove", "ridge", "inset", "outset", "auto"});
    }
    if (prop == "border-top-width" || prop == "border-right-width" ||
        prop == "border-bottom-width" || prop == "border-left-width" || prop == "outline-width") {
        if (check_single_kw({"thin", "medium", "thick"})) return true;
        if (!parse_nonneg_length_or_pct_tok(toks, false, false, false)) return false;
        set_canon_default();
        return true;
    }
    if (prop == "caption-side") {
        return check_single_kw({"top", "bottom", "block-start", "block-end",
                                "inline-start", "inline-end"});
    }
    if (prop == "empty-cells") {
        return check_single_kw({"show", "hide"});
    }
    if (prop == "border-spacing") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 2U) return false;
        for (const auto& p : parts) {
            if (!parse_nonneg_length_or_pct_tok(p, false, false, false)) return false;
        }
        set_canon_default();
        return true;
    }
    if (prop == "flex-line-count") {
        if (check_single_kw({"none"})) return true;
        if (toks.size() == 1U && toks[0].kind == TokenKind::Number &&
            toks[0].number_is_int && toks[0].number_value >= 1.0) {
            set_canon_default();
            return true;
        }
        return validate_scalar_or_math(toks, false, out_canonical);
    }
    if (prop == "animation-timing-function" || prop == "transition-timing-function") {
        const auto items = split_tokens_by_comma(toks);
        if (items.empty()) return false;
        for (const auto& it : items) {
            const auto parts = split_tokens_by_space(it);
            if (parts.size() != 1U || parts[0].empty()) return false;
            const auto& p = parts[0];
            if (p.size() == 1U && p[0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(p[0].text);
                if (lw == "ease" || lw == "linear" || lw == "ease-in" || lw == "ease-out" ||
                    lw == "ease-in-out" || lw == "step-start" || lw == "step-end") {
                    continue;
                }
                return false;
            }
            if (p.size() >= 3U && p[0].kind == TokenKind::Function && p.back().kind == TokenKind::RightParen) {
                const std::string fn = ascii_lower(p[0].text);
                std::vector<Token> inner(p.begin() + 1U, p.begin() + static_cast<ptrdiff_t>(p.size() - 1U));
                const auto args = split_tokens_by_comma(inner);
                if (fn == "steps") {
                    if (args.empty() || args.size() > 2U) return false;
                    const auto a0 = split_tokens_by_space(args[0]);
                    if (a0.size() != 1U || a0[0].empty()) return false;
                    const auto& step_toks = a0[0];
                    if (step_toks.size() == 1U && step_toks[0].kind == TokenKind::Number) {
                        if (!step_toks[0].number_is_int || step_toks[0].number_value < 1.0) return false;
                    } else if (!validate_scalar_or_math(step_toks, false, nullptr)) {
                        return false;
                    }
                    if (args.size() == 2U) {
                        const auto a1 = split_tokens_by_space(args[1]);
                        if (a1.size() != 1U || a1[0].size() != 1U || a1[0][0].kind != TokenKind::Ident) {
                            return false;
                        }
                        const std::string jp = ascii_lower(a1[0][0].text);
                        if (jp != "jump-start" && jp != "jump-end" && jp != "jump-none" &&
                            jp != "jump-both" && jp != "start" && jp != "end") {
                            return false;
                        }
                    }
                    continue;
                }
                if (fn == "cubic-bezier") {
                    if (args.size() != 4U) return false;
                    bool ok = true;
                    for (size_t ai = 0U; ai < 4U; ++ai) {
                        const auto ap = split_tokens_by_space(args[ai]);
                        if (ap.size() != 1U || ap[0].empty()) { ok = false; break; }
                        double v = 0.0;
                        if (ap[0].size() == 1U && ap[0][0].kind == TokenKind::Number) {
                            v = ap[0][0].number_value;
                        } else if (!validate_scalar_or_math(ap[0], false, nullptr)) {
                            ok = false; break;
                        }
                        if ((ai == 0U || ai == 2U) && (v < 0.0 || v > 1.0)) { ok = false; break; }
                    }
                    if (!ok) return false;
                    continue;
                }
                if (fn == "linear" && !args.empty()) continue;
            }
            return false;
        }
        set_canon_default();
        return true;
    }
    if (prop == "counter-increment" || prop == "counter-reset" || prop == "counter-set") {
        if (check_single_kw({"none"})) return true;
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty()) return false;
        size_t pi = 0U;
        while (pi < parts.size()) {
            const auto& nm_p = parts[pi];
            if (nm_p.size() != 1U || nm_p[0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(nm_p[0].text);
            if (lw == "none" || lw == "inherit" || lw == "initial" || lw == "unset" ||
                lw == "revert" || lw == "revert-layer") {
                return false;
            }
            ++pi;
            if (pi < parts.size() && !parts[pi].empty()) {
                const auto& val_p = parts[pi];
                if (val_p.size() == 1U && val_p[0].kind == TokenKind::Number) {
                    if (!val_p[0].number_is_int) return false;
                    ++pi;
                } else if (val_p.size() >= 1U && val_p[0].kind == TokenKind::Function &&
                           token_slice_is_calc(val_p)) {
                    if (!validate_scalar_or_math(val_p, false, nullptr)) return false;
                    ++pi;
                }
            }
        }
        set_canon_default();
        return true;
    }
    if (prop == "all") {
        return false;
    }
    set_canon_default();
    return true;
}

bool validate_supports_declaration(const std::vector<Token>& toks,
                                   size_t start,
                                   size_t end) {
    size_t colon = start;
    while (colon < end && toks[colon].kind != TokenKind::Colon) ++colon;
    if (colon == start || colon >= end) return false;
    size_t pi = start;
    while (pi < colon && toks[pi].kind == TokenKind::Whitespace) ++pi;
    if (pi >= colon || toks[pi].kind != TokenKind::Ident) return false;
    size_t after_p = pi + 1U;
    while (after_p < colon && toks[after_p].kind == TokenKind::Whitespace) ++after_p;
    if (after_p != colon) return false;

    const std::string prop =
        toks[pi].text.starts_with("--") ? toks[pi].text : ascii_lower(toks[pi].text);
    if (!is_supported_css_property(prop)) return false;

    size_t vs = colon + 1U;
    while (vs < end && toks[vs].kind == TokenKind::Whitespace) ++vs;
    size_t ve = end;
    while (ve > vs && toks[ve - 1U].kind == TokenKind::Whitespace) --ve;
    if (prop.starts_with("--")) return true;
    if (vs >= ve) return false;

    /* Strip trailing !important if present */
    if (ve >= vs + 2U && toks[ve - 1U].kind == TokenKind::Ident &&
        ascii_lower(toks[ve - 1U].text) == "important") {
        size_t bang = ve - 2U;
        while (bang > vs && toks[bang].kind == TokenKind::Whitespace) --bang;
        if (toks[bang].kind == TokenKind::Delim && toks[bang].delim == '!') {
            ve = bang;
            while (ve > vs && toks[ve - 1U].kind == TokenKind::Whitespace) --ve;
            if (vs >= ve) return false;
        }
    }

    std::vector<Token> val_toks(toks.begin() + static_cast<ptrdiff_t>(vs),
                                toks.begin() + static_cast<ptrdiff_t>(ve));
    return validate_property_value_tokens(prop, val_toks, nullptr);
}

bool eval_supports_expr(const std::vector<Token>& tokens,
                        size_t start,
                        size_t end,
                        size_t depth) {
    if (depth > static_cast<size_t>(GRAVITY_CSS_MAX_SUPPORTS_DEPTH)) return false;
    while (start < end && tokens[start].kind == TokenKind::Whitespace) ++start;
    while (end > start &&
           (tokens[end - 1U].kind == TokenKind::Whitespace ||
            tokens[end - 1U].kind == TokenKind::Eof)) {
        --end;
    }
    if (start >= end) return false;

    auto find_close_paren = [&](size_t open_idx) -> size_t {
        size_t p_depth = 1U;
        for (size_t k = open_idx + 1U; k < end; ++k) {
            if (tokens[k].kind == TokenKind::Function || tokens[k].kind == TokenKind::LeftParen) {
                ++p_depth;
            } else if (tokens[k].kind == TokenKind::RightParen) {
                --p_depth;
                if (p_depth == 0U) return k;
            }
        }
        return end;
    };

    auto eval_in_parens = [&](size_t& cur, bool& out_ok) -> bool {
        while (cur < end && tokens[cur].kind == TokenKind::Whitespace) ++cur;
        if (cur >= end) return false;
        if (tokens[cur].kind == TokenKind::Function &&
            ascii_lower(tokens[cur].text) == "selector") {
            const size_t cp = find_close_paren(cur);
            if (cp >= end) return false;
            std::vector<Token> arg_toks(tokens.begin() + static_cast<ptrdiff_t>(cur + 1U),
                                        tokens.begin() + static_cast<ptrdiff_t>(cp));
            arg_toks.push_back(Token{TokenKind::Eof, {}, {}, 0.0, false, false, '\0'});
            std::vector<ComplexSelector> sels;
            out_ok = parse_selector_list_from_tokens(arg_toks,
                                                     GRAVITY_DEFAULT_CSS_MAX_SELECTOR_DEPTH,
                                                     sels) &&
                     sels.size() == 1U;
            cur = cp + 1U;
            return true;
        }
        if (tokens[cur].kind == TokenKind::Function &&
            ascii_lower(tokens[cur].text) == "named-feature") {
            const size_t cp = find_close_paren(cur);
            if (cp >= end) return false;
            size_t s = cur + 1U;
            while (s < cp && tokens[s].kind == TokenKind::Whitespace) ++s;
            size_t e = cp;
            while (e > s && tokens[e - 1U].kind == TokenKind::Whitespace) --e;
            out_ok = (e - s == 1U && tokens[s].kind == TokenKind::Ident &&
                      ascii_lower(tokens[s].text) == "single-axis-scroll-container");
            cur = cp + 1U;
            return true;
        }
        if (tokens[cur].kind == TokenKind::Function) {
            /* Unknown supports function -> general-enclosed -> false */
            const size_t cp = find_close_paren(cur);
            if (cp >= end) return false;
            out_ok = false;
            cur = cp + 1U;
            return true;
        }
        if (tokens[cur].kind == TokenKind::LeftParen) {
            const size_t cp = find_close_paren(cur);
            if (cp >= end) return false;
            const size_t inner_s = cur + 1U;
            const size_t inner_e = cp;
            /* Determine whether inner is declaration (ident ':' ...) or nested condition */
            size_t t0 = inner_s;
            while (t0 < inner_e && tokens[t0].kind == TokenKind::Whitespace) ++t0;
            bool is_decl = false;
            if (t0 < inner_e && tokens[t0].kind == TokenKind::Ident) {
                size_t t1 = t0 + 1U;
                while (t1 < inner_e && tokens[t1].kind == TokenKind::Whitespace) ++t1;
                if (t1 < inner_e && tokens[t1].kind == TokenKind::Colon) is_decl = true;
            }
            if (is_decl) {
                out_ok = validate_supports_declaration(tokens, inner_s, inner_e);
            } else {
                /* Wait: also check if inner starts with 'not' or parens/selector() */
                out_ok = eval_supports_expr(tokens, inner_s, inner_e, depth + 1U);
            }
            cur = cp + 1U;
            return true;
        }
        return false;
    };

    size_t p = start;
    if (tokens[p].kind == TokenKind::Ident && ascii_lower(tokens[p].text) == "not") {
        ++p;
        bool val = false;
        if (!eval_in_parens(p, val)) return false;
        while (p < end && tokens[p].kind == TokenKind::Whitespace) ++p;
        return (p == end) ? !val : false;
    }

    bool lhs = false;
    if (!eval_in_parens(p, lhs)) return false;
    std::string combiner;
    while (p < end) {
        while (p < end && tokens[p].kind == TokenKind::Whitespace) ++p;
        if (p >= end) break;
        if (tokens[p].kind != TokenKind::Ident) return false;
        const std::string op = ascii_lower(tokens[p].text);
        if (op != "and" && op != "or") return false;
        if (combiner.empty()) combiner = op;
        else if (combiner != op) return false; /* CSS Conditional L3 forbids mixing and/or without parens */
        ++p;
        bool rhs = false;
        if (!eval_in_parens(p, rhs)) return false;
        if (op == "and") lhs = lhs && rhs;
        else lhs = lhs || rhs;
    }
    return lhs;
}

std::vector<std::string> parse_comma_layer_names(const std::vector<Token>& tokens,
                                                 size_t start,
                                                 size_t end) {
    std::vector<std::string> out;
    std::string cur;
    bool expect_ident = true;
    bool need_dot_or_comma = false;
    for (size_t i = start; i < end && tokens[i].kind != TokenKind::Eof; ++i) {
        const Token& t = tokens[i];
        if (t.kind == TokenKind::Whitespace) {
            if (!cur.empty() && expect_ident) return {};
            if (!cur.empty() && !expect_ident) need_dot_or_comma = true;
            continue;
        }
        if (t.kind == TokenKind::Ident) {
            if (!expect_ident || need_dot_or_comma) return {};
            cur.append(t.text);
            expect_ident = false;
            need_dot_or_comma = false;
        } else if (t.kind == TokenKind::Delim && t.delim == '.') {
            if (expect_ident) return {};
            cur.push_back('.');
            expect_ident = true;
            need_dot_or_comma = false;
        } else if (t.kind == TokenKind::Comma) {
            if (expect_ident || cur.empty()) return {};
            out.push_back(cur);
            cur.clear();
            expect_ident = true;
            need_dot_or_comma = false;
        } else {
            return {};
        }
    }
    if (expect_ident && !cur.empty()) return {};
    if (!cur.empty()) out.push_back(cur);
    return out;
}

std::string join_layer_path(std::string_view parent, std::string_view sub) {
    if (parent.empty()) return std::string(sub);
    if (sub.empty()) return std::string(parent);
    std::string full(parent);
    full.push_back('.');
    full.append(sub);
    return full;
}

void parse_font_face_block(const std::vector<Token>& tokens,
                           size_t start,
                           size_t end,
                           std::vector<FontFaceEntry>& out_faces) {
    std::vector<Token> sub(tokens.begin() + static_cast<ptrdiff_t>(start),
                           tokens.begin() + static_cast<ptrdiff_t>(end));
    sub.push_back(Token{TokenKind::Eof, {}, {}, 0.0, false, false, '\0'});
    std::vector<Declaration> decls;
    parse_declaration_tokens(sub, decls);
    FontFaceEntry entry{};
    for (const Declaration& d : decls) {
        if (d.name_lower == "font-family") {
            parse_font_family_tokens(d.value_tokens, entry.font_family);
        } else if (d.name_lower == "src") {
            for (const Token& t : d.value_tokens) {
                if ((t.kind == TokenKind::Url || t.kind == TokenKind::String) && !t.text.empty()) {
                    entry.src_url = t.text;
                    entry.has_src = true;
                    break;
                }
            }
        } else if (d.name_lower == "font-weight" && !d.value_tokens.empty()) {
            const Token& wt = d.value_tokens[0];
            if (wt.kind == TokenKind::Ident) {
                const std::string kw = ascii_lower(wt.text);
                if (kw == "bold") entry.font_weight = GRAVITY_CSS_FONT_WEIGHT_BOLD;
                else if (kw == "normal") entry.font_weight = GRAVITY_CSS_FONT_WEIGHT_NORMAL;
            } else if (wt.kind == TokenKind::Number) {
                entry.font_weight = static_cast<uint16_t>(std::clamp<long>(
                    static_cast<long>(std::lround(wt.number_value)), 1L, 1000L));
            }
        } else if (d.name_lower == "font-style" && !d.value_tokens.empty() &&
                   d.value_tokens[0].kind == TokenKind::Ident) {
            const std::string kw = ascii_lower(d.value_tokens[0].text);
            if (kw == "italic" || kw == "oblique") entry.italic = true;
        }
    }
    if (!entry.font_family.empty()) {
        out_faces.push_back(std::move(entry));
    }
}

void parse_property_rule_block(const std::vector<Token>& tokens,
                               size_t prelude_s,
                               size_t prelude_e,
                               size_t body_s,
                               size_t body_e,
                               std::string_view active_layer,
                               std::vector<PropertyRule>& out_props) {
    std::string name;
    for (size_t k = prelude_s; k < prelude_e; ++k) {
        if (tokens[k].kind == TokenKind::Ident) {
            name = tokens[k].text;
            break;
        }
    }
    if (!name.starts_with("--")) return;
    std::vector<Token> sub(tokens.begin() + static_cast<ptrdiff_t>(body_s),
                           tokens.begin() + static_cast<ptrdiff_t>(body_e));
    sub.push_back(Token{TokenKind::Eof, {}, {}, 0.0, false, false, '\0'});
    std::vector<Declaration> decls;
    parse_declaration_tokens(sub, decls);
    PropertyRule pr;
    pr.name = std::move(name);
    pr.layer = std::string(active_layer);
    bool has_inherits = false;
    bool has_syntax = false;
    for (const Declaration& d : decls) {
        if (d.name_lower == "syntax" && !d.value_tokens.empty() &&
            d.value_tokens[0].kind == TokenKind::String) {
            pr.syntax = d.value_tokens[0].text;
            has_syntax = true;
        } else if (d.name_lower == "inherits" && !d.value_tokens.empty() &&
                   d.value_tokens[0].kind == TokenKind::Ident) {
            const std::string iv = ascii_lower(d.value_tokens[0].text);
            if (iv == "true") { pr.inherits = true; has_inherits = true; }
            else if (iv == "false") { pr.inherits = false; has_inherits = true; }
        } else if (d.name_lower == "initial-value") {
            pr.initial_value = d.value_tokens;
        }
    }
    if (has_syntax && has_inherits) {
        out_props.push_back(std::move(pr));
    }
}

std::vector<Token> build_nested_selector_tokens(const std::vector<Token>& parent_tokens,
                                                const std::vector<Token>& tokens,
                                                size_t start,
                                                size_t end) {
    auto append_parent_is = [&](std::vector<Token>& dst) {
        dst.push_back(Token{TokenKind::Colon, ":", {}, 0.0, false, false, '\0'});
        dst.push_back(Token{TokenKind::Function, "is", {}, 0.0, false, false, '\0'});
        dst.insert(dst.end(), parent_tokens.begin(), parent_tokens.end());
        dst.push_back(Token{TokenKind::RightParen, ")", {}, 0.0, false, false, '\0'});
    };
    std::vector<Token> out;
    size_t seg_start = start;
    size_t p_depth = 0U;
    size_t sq_depth = 0U;
    bool first_seg = true;
    for (size_t k = start; k <= end; ++k) {
        const bool at_comma =
            (k < end && p_depth == 0U && sq_depth == 0U && tokens[k].kind == TokenKind::Comma);
        if (k < end && !at_comma) {
            const TokenKind tk = tokens[k].kind;
            if (tk == TokenKind::Function || tk == TokenKind::LeftParen) ++p_depth;
            else if (tk == TokenKind::RightParen && p_depth > 0U) --p_depth;
            else if (tk == TokenKind::LeftSquare) ++sq_depth;
            else if (tk == TokenKind::RightSquare && sq_depth > 0U) --sq_depth;
            continue;
        }
        size_t s = seg_start;
        size_t e = k;
        while (s < e && tokens[s].kind == TokenKind::Whitespace) ++s;
        while (e > s && tokens[e - 1U].kind == TokenKind::Whitespace) --e;
        if (s < e) {
            if (!first_seg) {
                out.push_back(Token{TokenKind::Comma, ",", {}, 0.0, false, false, '\0'});
            }
            first_seg = false;
            bool has_amp = false;
            for (size_t m = s; m < e; ++m) {
                if (tokens[m].kind == TokenKind::Delim && tokens[m].delim == '&') {
                    has_amp = true;
                    break;
                }
            }
            if (has_amp) {
                for (size_t m = s; m < e; ++m) {
                    if (tokens[m].kind == TokenKind::Delim && tokens[m].delim == '&') {
                        append_parent_is(out);
                    } else {
                        out.push_back(tokens[m]);
                    }
                }
            } else {
                append_parent_is(out);
                const bool starts_rel =
                    (tokens[s].kind == TokenKind::Delim &&
                     (tokens[s].delim == '>' || tokens[s].delim == '+' || tokens[s].delim == '~'));
                if (!starts_rel) {
                    out.push_back(Token{TokenKind::Whitespace, " ", {}, 0.0, false, false, '\0'});
                }
                out.insert(out.end(), tokens.begin() + static_cast<ptrdiff_t>(s),
                           tokens.begin() + static_cast<ptrdiff_t>(e));
            }
        }
        seg_start = k + 1U;
    }
    return out;
}

void parse_style_block_tokens(const std::vector<Token>& tokens,
                              size_t start,
                              size_t end,
                              const std::vector<Token>& parent_sel_tokens,
                              const std::vector<ComplexSelector>& parent_sels,
                              GravityCssOrigin origin,
                              const ParseRuleState& rule_state,
                              size_t nest_depth,
                              SheetParseSink& sink);

void flush_pending_declarations(const std::vector<Token>& pending_decl_tokens,
                                const std::vector<ComplexSelector>& parent_sels,
                                GravityCssOrigin origin,
                                const ParseRuleState& rule_state,
                                SheetParseSink& sink) {
    if (pending_decl_tokens.empty() || parent_sels.empty()) return;
    std::vector<Token> buf = pending_decl_tokens;
    buf.push_back(Token{TokenKind::Eof, {}, {}, 0.0, false, false, '\0'});
    std::vector<Declaration> decls;
    parse_declaration_tokens(buf, decls);
    if (decls.empty()) return;
    StyleRule rule;
    rule.selectors = parent_sels;
    rule.declarations = std::move(decls);
    rule.media_query = rule_state.active_media;
    rule.layer_name = rule_state.active_layer;
    rule.container_queries = rule_state.active_containers;
    rule.scopes = rule_state.active_scopes;
    rule.layer_rank = rule_state.active_layer.empty()
                          ? UINT32_MAX
                          : find_or_register_layer(sink.layer_order, rule_state.active_layer);
    rule.source_order = static_cast<uint32_t>(sink.rules.size());
    rule.origin = origin;
    rule.is_anon_layer = rule_state.active_layer.find("__anon_") != std::string::npos;
    rule.is_starting_style = rule_state.in_starting_style;
    sink.rules.push_back(std::move(rule));
}

bool parse_container_prelude(const std::vector<Token>& tokens,
                             size_t start,
                             size_t end,
                             ContainerConditionClause& out_clause) {
    out_clause = ContainerConditionClause{};
    size_t p = start;
    while (p < end && tokens[p].kind == TokenKind::Whitespace) ++p;
    if (p >= end) return false;
    if (tokens[p].kind == TokenKind::Ident) {
        const std::string lw = ascii_lower(tokens[p].text);
        if (lw != "not" && lw != "and" && lw != "or") {
            size_t next = p + 1U;
            while (next < end && tokens[next].kind == TokenKind::Whitespace) ++next;
            if (next < end &&
                (tokens[next].kind == TokenKind::LeftParen || tokens[next].kind == TokenKind::Function)) {
                out_clause.name_lower = lw;
                p = next;
            }
        }
    }
    out_clause.query_text = serialize_tokens(tokens, p, end);
    return !out_clause.query_text.empty();
}

bool parse_scope_prelude(const std::vector<Token>& tokens,
                         size_t start,
                         size_t end,
                         ScopeRuleBound& out_bound) {
    out_bound = ScopeRuleBound{};
    size_t p = start;
    while (p < end && tokens[p].kind == TokenKind::Whitespace) ++p;
    if (p >= end) {
        out_bound.implicit_parent = true;
        return true;
    }

    auto read_paren_selectors = [&](bool allow_rel, std::vector<ComplexSelector>& out_sels) -> bool {
        if (p >= end || tokens[p].kind != TokenKind::LeftParen) return false;
        size_t pd = 1U;
        size_t q = p + 1U;
        while (q < end && pd > 0U) {
            if (tokens[q].kind == TokenKind::LeftParen || tokens[q].kind == TokenKind::Function) ++pd;
            else if (tokens[q].kind == TokenKind::RightParen) --pd;
            ++q;
        }
        if (pd != 0U || q <= p + 1U) return false;
        std::vector<Token> sub(tokens.begin() + static_cast<ptrdiff_t>(p + 1U),
                               tokens.begin() + static_cast<ptrdiff_t>(q - 1U));
        sub.push_back(Token{TokenKind::Eof, {}, {}, 0.0, false, false, '\0'});
        p = q;
        return parse_selector_list_from_tokens(
                   sub, GRAVITY_DEFAULT_CSS_MAX_SELECTOR_DEPTH, out_sels, allow_rel) &&
               !out_sels.empty();
    };

    if (tokens[p].kind == TokenKind::LeftParen) {
        if (!read_paren_selectors(false, out_bound.start_selectors)) return false;
    } else {
        out_bound.implicit_parent = true;
    }
    while (p < end && tokens[p].kind == TokenKind::Whitespace) ++p;
    if (p < end) {
        if (tokens[p].kind == TokenKind::Ident && ascii_lower(tokens[p].text) == "to") {
            ++p;
            while (p < end && tokens[p].kind == TokenKind::Whitespace) ++p;
            if (!read_paren_selectors(true, out_bound.limit_selectors)) return false;
        } else {
            return false;
        }
    }
    return true;
}

void parse_page_rule_block(const std::vector<Token>& tokens,
                           size_t start,
                           size_t end,
                           std::vector<PageRule>& out_pages) {
    constexpr float kPageMmToPx = static_cast<float>(GRAVITY_CSS_DPI_BASE) *
                                  static_cast<float>(GRAVITY_CSS_MM_PER_INCH_DEN) /
                                  static_cast<float>(GRAVITY_CSS_MM_PER_INCH_NUM);
    constexpr float kPageInToPx = static_cast<float>(GRAVITY_CSS_DPI_BASE);
    constexpr float kPageA3WMm = 297.0F;
    constexpr float kPageA3HMm = 420.0F;
    constexpr float kPageA4WMm = 210.0F;
    constexpr float kPageA4HMm = 297.0F;
    constexpr float kPageA5WMm = 148.0F;
    constexpr float kPageA5HMm = 210.0F;
    constexpr float kPageLetterWIn = 8.5F;
    constexpr float kPageLetterHIn = 11.0F;
    constexpr float kPageLegalWIn = 8.5F;
    constexpr float kPageLegalHIn = 14.0F;

    std::vector<Token> buf(tokens.begin() + static_cast<ptrdiff_t>(start),
                           tokens.begin() + static_cast<ptrdiff_t>(end));
    buf.push_back(Token{TokenKind::Eof, {}, {}, 0.0, false, false, '\0'});
    std::vector<Declaration> decls;
    parse_declaration_tokens(buf, decls);
    if (decls.empty()) return;

    PageRule page{};
    GravityCssCalcContext ctx{};
    ctx.viewport_width_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_WIDTH);
    ctx.viewport_height_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT);
    ctx.root_font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    ctx.font_px = ctx.root_font_px;

    for (const Declaration& d : decls) {
        if (d.name_lower == "size") {
            const auto parts = split_tokens_by_space(d.value_tokens);
            float w = 0.0F;
            float h = 0.0F;
            bool ok_dim = false;
            bool landscape = false;
            for (const auto& pt : parts) {
                if (pt.size() == 1U && pt[0].kind == TokenKind::Ident) {
                    const std::string kw = ascii_lower(pt[0].text);
                    if (kw == "landscape") { landscape = true; continue; }
                    if (kw == "portrait") { landscape = false; continue; }
                    if (kw == "a4") { w = kPageA4WMm * kPageMmToPx; h = kPageA4HMm * kPageMmToPx; ok_dim = true; continue; }
                    if (kw == "a3") { w = kPageA3WMm * kPageMmToPx; h = kPageA3HMm * kPageMmToPx; ok_dim = true; continue; }
                    if (kw == "a5") { w = kPageA5WMm * kPageMmToPx; h = kPageA5HMm * kPageMmToPx; ok_dim = true; continue; }
                    if (kw == "letter") { w = kPageLetterWIn * kPageInToPx; h = kPageLetterHIn * kPageInToPx; ok_dim = true; continue; }
                    if (kw == "legal") { w = kPageLegalWIn * kPageInToPx; h = kPageLegalHIn * kPageInToPx; ok_dim = true; continue; }
                }
                GravityCssLength len{};
                if (parse_length_from_tokens(pt, ctx, false, len) && len.unit == GRAVITY_LEN_PX &&
                    len.value >= 0.0F) {
                    if (!ok_dim) {
                        w = len.value;
                        h = len.value;
                        ok_dim = true;
                    } else {
                        h = len.value;
                    }
                }
            }
            if (ok_dim) {
                if (landscape && h > w) std::swap(w, h);
                page.width_px = w;
                page.height_px = h;
                page.has_size = true;
            }
        } else if (d.name_lower == "margin") {
            const auto parts = split_tokens_by_space(d.value_tokens);
            float vals[4] = {};
            size_t cnt = 0U;
            for (const auto& pt : parts) {
                GravityCssLength len{};
                if (cnt < 4U && parse_length_from_tokens(pt, ctx, false, len) &&
                    len.unit == GRAVITY_LEN_PX) {
                    vals[cnt++] = len.value;
                }
            }
            if (cnt == 1U) {
                page.margin_top_px = page.margin_right_px = page.margin_bottom_px = page.margin_left_px = vals[0];
                page.has_margins = true;
            } else if (cnt == 2U) {
                page.margin_top_px = page.margin_bottom_px = vals[0];
                page.margin_right_px = page.margin_left_px = vals[1];
                page.has_margins = true;
            } else if (cnt == 3U) {
                page.margin_top_px = vals[0];
                page.margin_right_px = page.margin_left_px = vals[1];
                page.margin_bottom_px = vals[2];
                page.has_margins = true;
            } else if (cnt == 4U) {
                page.margin_top_px = vals[0];
                page.margin_right_px = vals[1];
                page.margin_bottom_px = vals[2];
                page.margin_left_px = vals[3];
                page.has_margins = true;
            }
        } else if (d.name_lower == "margin-top" || d.name_lower == "margin-right" ||
                   d.name_lower == "margin-bottom" || d.name_lower == "margin-left") {
            GravityCssLength len{};
            if (parse_length_from_tokens(d.value_tokens, ctx, false, len) && len.unit == GRAVITY_LEN_PX) {
                if (d.name_lower == "margin-top") page.margin_top_px = len.value;
                else if (d.name_lower == "margin-right") page.margin_right_px = len.value;
                else if (d.name_lower == "margin-bottom") page.margin_bottom_px = len.value;
                else page.margin_left_px = len.value;
                page.has_margins = true;
            }
        }
    }
    if (page.has_size || page.has_margins) {
        out_pages.push_back(page);
    }
}

void parse_stylesheet_range(const std::vector<Token>& tokens,
                            size_t start,
                            size_t end,
                            GravityCssOrigin origin,
                            const ParseRuleState& rule_state,
                            SheetParseSink& sink,
                            size_t nest_depth = 0U,
                            const std::vector<Token>* nested_parent_tokens = nullptr,
                            const std::vector<ComplexSelector>* nested_parent_sels = nullptr) {
    std::vector<Token> pending_decl_tokens;
    const bool in_scope_direct = (!rule_state.active_scopes.empty() && nested_parent_sels == nullptr);
    auto flush_if_nested = [&]() {
        if (nested_parent_sels != nullptr) {
            flush_pending_declarations(pending_decl_tokens, *nested_parent_sels, origin,
                                       rule_state, sink);
            pending_decl_tokens.clear();
        } else if (in_scope_direct && !pending_decl_tokens.empty()) {
            std::vector<Token> ws_toks;
            tokenize_css(":where(:scope)", ws_toks);
            std::vector<ComplexSelector> scope_sels;
            if (parse_selector_list_from_tokens(ws_toks, GRAVITY_DEFAULT_CSS_MAX_SELECTOR_DEPTH,
                                                scope_sels, true) &&
                !scope_sels.empty()) {
                flush_pending_declarations(pending_decl_tokens, scope_sels, origin,
                                           rule_state, sink);
            }
            pending_decl_tokens.clear();
        }
    };
    size_t i = start;
    while (i < end) {
        const Token& t = tokens[i];
        if (t.kind == TokenKind::Whitespace || t.kind == TokenKind::Cdo ||
            t.kind == TokenKind::Cdc || t.kind == TokenKind::Semicolon) {
            ++i;
            continue;
        }
        if (t.kind == TokenKind::Eof) {
            break;
        }
        if (t.kind == TokenKind::AtKeyword) {
            const std::string kw = ascii_lower(t.text);
            size_t j = i + 1U;
            size_t brace_depth = 0U;
            while (j < end && tokens[j].kind != TokenKind::Eof) {
                if (tokens[j].kind == TokenKind::LeftParen || tokens[j].kind == TokenKind::Function) ++brace_depth;
                else if (tokens[j].kind == TokenKind::RightParen && brace_depth > 0U) --brace_depth;
                else if (brace_depth == 0U &&
                         (tokens[j].kind == TokenKind::LeftCurly || tokens[j].kind == TokenKind::Semicolon)) {
                    break;
                }
                ++j;
            }
            if (j < end && tokens[j].kind == TokenKind::LeftCurly) {
                const size_t close_idx = find_matching_curly(tokens, j);
                const std::string prelude = serialize_tokens(tokens, i + 1U, j);
                flush_if_nested();
                if (kw == "media") {
                    ParseRuleState next_state = rule_state;
                    next_state.active_media =
                        rule_state.active_media.empty()
                            ? prelude
                            : ("(" + rule_state.active_media + ") and (" + prelude + ")");
                    parse_stylesheet_range(tokens, j + 1U, close_idx, origin, next_state, sink,
                                           nest_depth, nested_parent_tokens, nested_parent_sels);
                } else if (kw == "layer") {
                    std::vector<std::string> names = parse_comma_layer_names(tokens, i + 1U, j);
                    std::string seg = names.empty()
                                          ? ("__anon_" + std::to_string(sink.anon_seq++))
                                          : names[0];
                    const std::string full_layer = join_layer_path(rule_state.active_layer, seg);
                    find_or_register_layer(sink.layer_order, full_layer);
                    sink.layer_ops.push_back(LayerOp{LayerOp::Kind::EnterBlock, seg});
                    ParseRuleState next_state = rule_state;
                    next_state.active_layer = full_layer;
                    parse_stylesheet_range(tokens, j + 1U, close_idx, origin, next_state, sink,
                                           nest_depth, nested_parent_tokens, nested_parent_sels);
                    sink.layer_ops.push_back(LayerOp{LayerOp::Kind::ExitBlock, seg});
                } else if (kw == "supports") {
                    if (eval_supports_expr(tokens, i + 1U, j, 0U)) {
                        parse_stylesheet_range(tokens, j + 1U, close_idx, origin, rule_state, sink,
                                               nest_depth, nested_parent_tokens, nested_parent_sels);
                    }
                } else if (kw == "container") {
                    ContainerConditionClause cq;
                    if (parse_container_prelude(tokens, i + 1U, j, cq) &&
                        rule_state.active_containers.size() <
                            static_cast<size_t>(GRAVITY_CSS_MAX_CONTAINERS_DEPTH)) {
                        ParseRuleState next_state = rule_state;
                        next_state.active_containers.push_back(std::move(cq));
                        parse_stylesheet_range(tokens, j + 1U, close_idx, origin, next_state, sink,
                                               nest_depth, nested_parent_tokens, nested_parent_sels);
                    }
                } else if (kw == "scope") {
                    ScopeRuleBound sb;
                    if (parse_scope_prelude(tokens, i + 1U, j, sb) &&
                        rule_state.active_scopes.size() <
                            static_cast<size_t>(GRAVITY_CSS_MAX_SCOPES_DEPTH)) {
                        ParseRuleState next_state = rule_state;
                        next_state.active_scopes.push_back(std::move(sb));
                        parse_stylesheet_range(tokens, j + 1U, close_idx, origin, next_state, sink,
                                               nest_depth, nested_parent_tokens, nested_parent_sels);
                    }
                } else if (kw == "starting-style") {
                    ParseRuleState next_state = rule_state;
                    next_state.in_starting_style = true;
                    parse_stylesheet_range(tokens, j + 1U, close_idx, origin, next_state, sink,
                                           nest_depth, nested_parent_tokens, nested_parent_sels);
                } else if (kw == "page") {
                    parse_page_rule_block(tokens, j + 1U, close_idx, sink.page_rules);
                } else if (kw == "keyframes" || kw == "webkit-keyframes" || kw == "-webkit-keyframes") {
                    parse_keyframes_block(tokens, j + 1U, close_idx, prelude, sink.keyframes);
                } else if (kw == "font-face") {
                    parse_font_face_block(tokens, j + 1U, close_idx, sink.font_faces);
                } else if (kw == "property") {
                    parse_property_rule_block(tokens, i + 1U, j, j + 1U, close_idx,
                                              rule_state.active_layer, sink.property_rules);
                }
                i = (close_idx < end) ? (close_idx + 1U) : end;
            } else {
                if (kw == "layer") {
                    const auto names = parse_comma_layer_names(tokens, i + 1U, j);
                    for (const std::string& nm : names) {
                        const std::string full_layer = join_layer_path(rule_state.active_layer, nm);
                        find_or_register_layer(sink.layer_order, full_layer);
                        sink.layer_ops.push_back(LayerOp{LayerOp::Kind::DeclareName, nm});
                    }
                } else if (kw == "import") {
                    for (size_t k = i + 1U; k < j; ++k) {
                        std::string imp_url;
                        size_t pos = j;
                        if (tokens[k].kind == TokenKind::Function &&
                            ascii_lower(tokens[k].text) == "url") {
                            size_t pd = 1U;
                            size_t cp = k + 1U;
                            while (cp < j && pd > 0U) {
                                if (tokens[cp].kind == TokenKind::Function ||
                                    tokens[cp].kind == TokenKind::LeftParen) {
                                    ++pd;
                                } else if (tokens[cp].kind == TokenKind::RightParen) {
                                    --pd;
                                } else if (pd == 1U && tokens[cp].kind == TokenKind::String &&
                                           imp_url.empty()) {
                                    imp_url = tokens[cp].text;
                                }
                                ++cp;
                            }
                            if (pd != 0U || imp_url.empty()) continue;
                            pos = cp;
                        } else if ((tokens[k].kind == TokenKind::String ||
                                    tokens[k].kind == TokenKind::Url) &&
                                   !tokens[k].text.empty()) {
                            imp_url = tokens[k].text;
                            pos = k + 1U;
                        } else {
                            continue;
                        }
                        {
                            bool supports_ok = true;
                            bool scope_ok = true;
                            bool has_imp_scope = false;
                            ScopeRuleBound imp_scope{};
                            while (pos < j && tokens[pos].kind == TokenKind::Whitespace) ++pos;
                            auto consume_paren_fn_end = [&](size_t fn_pos) noexcept -> size_t {
                                size_t pd = 1U;
                                size_t cp = fn_pos + 1U;
                                while (cp < j && pd > 0U) {
                                    if (tokens[cp].kind == TokenKind::Function ||
                                        tokens[cp].kind == TokenKind::LeftParen) {
                                        ++pd;
                                    } else if (tokens[cp].kind == TokenKind::RightParen) {
                                        --pd;
                                    }
                                    ++cp;
                                }
                                return (pd == 0U) ? cp : j + 1U;
                            };
                            for (int mod_pass = 0; mod_pass < 2; ++mod_pass) {
                                if (pos < j && tokens[pos].kind == TokenKind::Ident &&
                                    ascii_lower(tokens[pos].text) == "layer") {
                                    ++pos;
                                    while (pos < j && tokens[pos].kind == TokenKind::Whitespace) ++pos;
                                    continue;
                                }
                                if (pos < j && tokens[pos].kind == TokenKind::Function &&
                                    ascii_lower(tokens[pos].text) == "layer") {
                                    const size_t next_pos = consume_paren_fn_end(pos);
                                    pos = std::min(next_pos, j);
                                    while (pos < j && tokens[pos].kind == TokenKind::Whitespace) ++pos;
                                    continue;
                                }
                                if (!has_imp_scope && pos < j && tokens[pos].kind == TokenKind::Function &&
                                    ascii_lower(tokens[pos].text) == "scope") {
                                    const size_t open_p = pos;
                                    const size_t close_p = consume_paren_fn_end(open_p);
                                    if (close_p <= j && close_p > open_p + 1U) {
                                        has_imp_scope = true;
                                        scope_ok = parse_scope_prelude(tokens, open_p + 1U, close_p - 1U,
                                                                       imp_scope);
                                    } else {
                                        scope_ok = false;
                                    }
                                    pos = std::min(close_p, j);
                                    while (pos < j && tokens[pos].kind == TokenKind::Whitespace) ++pos;
                                    continue;
                                }
                                break;
                            }
                            if (!scope_ok) break;
                            if (pos < j && tokens[pos].kind == TokenKind::Function &&
                                ascii_lower(tokens[pos].text) == "supports") {
                                const size_t open_p = pos;
                                const size_t close_p = consume_paren_fn_end(open_p);
                                if (close_p <= j && close_p > open_p + 1U) {
                                    const size_t end_inner = close_p - 1U;
                                    std::vector<Token> sup_toks(
                                        tokens.begin() + static_cast<ptrdiff_t>(open_p + 1U),
                                        tokens.begin() + static_cast<ptrdiff_t>(end_inner));
                                    size_t t0 = 0U;
                                    while (t0 < sup_toks.size() &&
                                           sup_toks[t0].kind == TokenKind::Whitespace) {
                                        ++t0;
                                    }
                                    bool starts_decl = false;
                                    if (t0 < sup_toks.size() &&
                                        sup_toks[t0].kind == TokenKind::Ident &&
                                        ascii_lower(sup_toks[t0].text) != "not") {
                                        size_t t1 = t0 + 1U;
                                        while (t1 < sup_toks.size() &&
                                               sup_toks[t1].kind == TokenKind::Whitespace) {
                                            ++t1;
                                        }
                                        if (t1 < sup_toks.size() && sup_toks[t1].kind == TokenKind::Colon) {
                                            starts_decl = true;
                                        }
                                    }
                                    if (starts_decl) {
                                        sup_toks.insert(sup_toks.begin(),
                                                        Token{TokenKind::LeftParen, "(", {}, 0.0, false, false, '\0'});
                                        sup_toks.push_back(
                                            Token{TokenKind::RightParen, ")", {}, 0.0, false, false, '\0'});
                                    }
                                    supports_ok = eval_supports_expr(sup_toks, 0U, sup_toks.size(), 0U);
                                } else {
                                    supports_ok = false;
                                }
                                pos = close_p;
                                while (pos < j && tokens[pos].kind == TokenKind::Whitespace) ++pos;
                            }
                            const std::string mq = (pos < j) ? serialize_tokens(tokens, pos, j) : std::string{};
                            sink.imports.push_back(imp_url);
                            sink.import_metas.push_back(
                                ImportEntry{imp_url, mq, supports_ok, has_imp_scope, imp_scope});
                            break;
                        }
                    }
                }
                i = (j < end) ? (j + 1U) : end;
            }
            continue;
        }

        /* Scan item inside stylesheet or nested style block: either declaration (.. ';'/end) or rule (.. '{') */
        size_t j = i;
        size_t p_depth = 0U;
        size_t sq_depth = 0U;
        while (j < end && tokens[j].kind != TokenKind::Eof) {
            const TokenKind tk = tokens[j].kind;
            if (tk == TokenKind::Function || tk == TokenKind::LeftParen) ++p_depth;
            else if (tk == TokenKind::RightParen && p_depth > 0U) --p_depth;
            else if (tk == TokenKind::LeftSquare) ++sq_depth;
            else if (tk == TokenKind::RightSquare && sq_depth > 0U) --sq_depth;
            else if (p_depth == 0U && sq_depth == 0U &&
                     (tk == TokenKind::LeftCurly ||
                      ((nested_parent_sels != nullptr || in_scope_direct) && tk == TokenKind::Semicolon))) {
                break;
            }
            ++j;
        }
        if ((nested_parent_sels != nullptr || in_scope_direct) &&
            (j >= end || tokens[j].kind != TokenKind::LeftCurly)) {
            const size_t copy_end = (j < end && tokens[j].kind == TokenKind::Semicolon) ? (j + 1U) : j;
            pending_decl_tokens.insert(pending_decl_tokens.end(),
                                       tokens.begin() + static_cast<ptrdiff_t>(i),
                                       tokens.begin() + static_cast<ptrdiff_t>(copy_end));
            i = copy_end;
            continue;
        }
        if (j >= end || tokens[j].kind != TokenKind::LeftCurly) {
            break;
        }
        const size_t close_idx = find_matching_curly(tokens, j);

        std::vector<Token> sel_tokens =
            (nested_parent_tokens != nullptr)
                ? build_nested_selector_tokens(*nested_parent_tokens, tokens, i, j)
                : std::vector<Token>(tokens.begin() + static_cast<ptrdiff_t>(i),
                                     tokens.begin() + static_cast<ptrdiff_t>(j));
        if (nested_parent_tokens == nullptr && !rule_state.active_scopes.empty()) {
            /* CSS Cascade 6 §2.5.2: a top-level `&` inside @scope stands for `:where(:scope)`. */
            std::vector<Token> scope_ref;
            tokenize_css(":where(:scope)", scope_ref);
            while (!scope_ref.empty() && scope_ref.back().kind == TokenKind::Eof) scope_ref.pop_back();
            std::vector<Token> replaced;
            replaced.reserve(sel_tokens.size());
            for (const Token& st : sel_tokens) {
                if (st.kind == TokenKind::Delim && st.delim == '&') {
                    replaced.insert(replaced.end(), scope_ref.begin(), scope_ref.end());
                } else {
                    replaced.push_back(st);
                }
            }
            sel_tokens = std::move(replaced);
        }
        std::vector<Token> raw_sel_no_eof = sel_tokens;
        sel_tokens.push_back(Token{TokenKind::Eof, {}, {}, 0.0, false, false, '\0'});

        std::vector<ComplexSelector> sels;
        const bool allow_rel = (!rule_state.active_scopes.empty() && nested_parent_tokens == nullptr);
        if (parse_selector_list_from_tokens(
                sel_tokens, GRAVITY_DEFAULT_CSS_MAX_SELECTOR_DEPTH, sels, allow_rel) &&
            !sels.empty() && nest_depth < GRAVITY_CSS_MAX_NESTING_DEPTH) {
            flush_if_nested();
            parse_style_block_tokens(tokens, j + 1U, close_idx, raw_sel_no_eof, sels, origin,
                                     rule_state, nest_depth + 1U, sink);
        }
        i = (close_idx < end) ? (close_idx + 1U) : end;
    }
    flush_if_nested();
}

void parse_style_block_tokens(const std::vector<Token>& tokens,
                              size_t start,
                              size_t end,
                              const std::vector<Token>& parent_sel_tokens,
                              const std::vector<ComplexSelector>& parent_sels,
                              GravityCssOrigin origin,
                              const ParseRuleState& rule_state,
                              size_t nest_depth,
                              SheetParseSink& sink) {
    parse_stylesheet_range(tokens, start, end, origin, rule_state, sink,
                           nest_depth, &parent_sel_tokens, &parent_sels);
}

bool parse_length_condition_px(std::string_view val,
                               const GravityCssResolveOptions& opts,
                               float& out_px) noexcept {
    const std::string trimmed = ascii_lower(trim_ascii_ws(val));
    if (trimmed.empty()) {
        return false;
    }
    const double root_font = opts.root_font_px > 0.0F
                                 ? static_cast<double>(opts.root_font_px)
                                 : static_cast<double>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    if (trimmed.find('(') != std::string::npos) {
        std::vector<Token> toks;
        tokenize_css(trimmed, toks);
        if (!toks.empty()) {
            GravityCssCalcContext ctx{};
            ctx.viewport_width_px = opts.viewport_width_px;
            ctx.viewport_height_px = opts.viewport_height_px;
            ctx.root_font_px = static_cast<float>(root_font);
            ctx.font_px = ctx.root_font_px;
            GravityCssLength len{};
            if (parse_length_from_tokens(toks, ctx, false, len) && len.unit == GRAVITY_LEN_PX) {
                /* CSS Values 4 §10.6: math functions clamp negative values to MQ feature minimum 0 */
                out_px = len.value < 0.0F ? 0.0F : len.value;
                return true;
            }
        }
        return false;
    }
    char* endptr = nullptr;
    const double v = std::strtod(trimmed.c_str(), &endptr);
    if (endptr == trimmed.c_str() || v < 0.0) {
        return false;
    }
    const std::string_view unit(endptr);
    if (unit == "px" || (unit.empty() && v == 0.0)) {
        out_px = static_cast<float>(v);
        return true;
    }
    if (unit == "em" || unit == "rem") {
        out_px = static_cast<float>(v * root_font);
        return true;
    }
    if (unit == "in") {
        out_px = static_cast<float>(v * static_cast<double>(GRAVITY_CSS_DPI_BASE));
        return true;
    }
    if (unit == "pt") {
        out_px = static_cast<float>(v * static_cast<double>(GRAVITY_CSS_DPI_BASE) /
                                    static_cast<double>(GRAVITY_CSS_POINTS_PER_INCH));
        return true;
    }
    if (unit == "pc") {
        out_px = static_cast<float>(v * static_cast<double>(GRAVITY_CSS_DPI_BASE) /
                                    static_cast<double>(GRAVITY_CSS_PICAS_PER_INCH));
        return true;
    }
    if (unit == "cm") {
        out_px = static_cast<float>(v * static_cast<double>(GRAVITY_CSS_DPI_BASE) *
                                    static_cast<double>(GRAVITY_CSS_CM_PER_INCH_DEN) /
                                    static_cast<double>(GRAVITY_CSS_CM_PER_INCH_NUM));
        return true;
    }
    if (unit == "mm") {
        out_px = static_cast<float>(v * static_cast<double>(GRAVITY_CSS_DPI_BASE) *
                                    static_cast<double>(GRAVITY_CSS_MM_PER_INCH_DEN) /
                                    static_cast<double>(GRAVITY_CSS_MM_PER_INCH_NUM));
        return true;
    }
    if (unit == "q") {
        out_px = static_cast<float>(v * static_cast<double>(GRAVITY_CSS_DPI_BASE) *
                                    static_cast<double>(GRAVITY_CSS_Q_PER_INCH_DEN) /
                                    static_cast<double>(GRAVITY_CSS_Q_PER_INCH_NUM));
        return true;
    }
    return false;
}

enum class MediaKleene { False = 0, True = 1, Unknown = 2 };

MediaKleene kleene_not(MediaKleene a) noexcept {
    if (a == MediaKleene::True) return MediaKleene::False;
    if (a == MediaKleene::False) return MediaKleene::True;
    return MediaKleene::Unknown;
}

MediaKleene kleene_and(MediaKleene a, MediaKleene b) noexcept {
    if (a == MediaKleene::False || b == MediaKleene::False) return MediaKleene::False;
    if (a == MediaKleene::True && b == MediaKleene::True) return MediaKleene::True;
    return MediaKleene::Unknown;
}

MediaKleene kleene_or(MediaKleene a, MediaKleene b) noexcept {
    if (a == MediaKleene::True || b == MediaKleene::True) return MediaKleene::True;
    if (a == MediaKleene::False && b == MediaKleene::False) return MediaKleene::False;
    return MediaKleene::Unknown;
}

bool parse_media_ratio_val(std::string_view s, double& out_val) noexcept {
    const std::string t = trim_ascii_ws(s);
    const size_t slash = t.find('/');
    if (slash == std::string::npos) {
        char* ep = nullptr;
        const double v = std::strtod(t.c_str(), &ep);
        if (ep == t.c_str() || *ep != '\0') return false;
        out_val = v;
        return true;
    }
    const std::string num_s = trim_ascii_ws(std::string_view(t).substr(0U, slash));
    const std::string den_s = trim_ascii_ws(std::string_view(t).substr(slash + 1U));
    char* ep1 = nullptr;
    char* ep2 = nullptr;
    const double num = std::strtod(num_s.c_str(), &ep1);
    const double den = std::strtod(den_s.c_str(), &ep2);
    if (ep1 == num_s.c_str() || *ep1 != '\0' || ep2 == den_s.c_str() || *ep2 != '\0' ||
        den == 0.0) {
        return false;
    }
    out_val = num / den;
    return true;
}

bool parse_media_resolution_dppx(std::string_view val, double& out_dppx) noexcept {
    const std::string s = ascii_lower(trim_ascii_ws(val));
    if (s.empty()) return false;
    char* ep = nullptr;
    const double v = std::strtod(s.c_str(), &ep);
    if (ep == s.c_str()) return false;
    const std::string_view u(ep);
    if (u == "dppx" || u == "x") { out_dppx = v; return true; }
    if (u == "dpi") {
        out_dppx = v / static_cast<double>(GRAVITY_CSS_DPI_BASE);
        return true;
    }
    if (u == "dpcm") {
        out_dppx = (v * static_cast<double>(GRAVITY_CSS_CM_PER_INCH_NUM) /
                    static_cast<double>(GRAVITY_CSS_CM_PER_INCH_DEN)) /
                   static_cast<double>(GRAVITY_CSS_DPI_BASE);
        return true;
    }
    return false;
}

struct ContainerBoxMetrics {
    float width_px = 0.0F;
    float height_px = 0.0F;
    float inline_px = 0.0F;
    float block_px = 0.0F;
};

bool media_feature_actual_numeric(std::string_view feat,
                                  std::string_view rhs,
                                  const GravityCssResolveOptions& opts,
                                  const ContainerBoxMetrics* container,
                                  double& out_actual,
                                  double& out_target) noexcept {
    const float vw = (container != nullptr) ? container->width_px : opts.viewport_width_px;
    const float vh = (container != nullptr) ? container->height_px : opts.viewport_height_px;
    float px = 0.0F;
    if (feat == "width" && parse_length_condition_px(rhs, opts, px)) {
        out_actual = vw;
        out_target = px;
        return true;
    }
    if (feat == "height" && parse_length_condition_px(rhs, opts, px)) {
        out_actual = vh;
        out_target = px;
        return true;
    }
    if (container != nullptr && feat == "inline-size" && parse_length_condition_px(rhs, opts, px)) {
        out_actual = container->inline_px;
        out_target = px;
        return true;
    }
    if (container != nullptr && feat == "block-size" && parse_length_condition_px(rhs, opts, px)) {
        out_actual = container->block_px;
        out_target = px;
        return true;
    }
    if (feat == "aspect-ratio" || feat == "device-aspect-ratio") {
        double tgt = 0.0;
        if (vh > 0.0F && parse_media_ratio_val(rhs, tgt)) {
            out_actual = static_cast<double>(vw) / static_cast<double>(vh);
            out_target = tgt;
            return true;
        }
        return false;
    }
    if (container == nullptr && feat == "resolution") {
        double dppx = 0.0;
        if (parse_media_resolution_dppx(rhs, dppx)) {
            out_actual = 1.0;
            out_target = dppx;
            return true;
        }
        return false;
    }
    return false;
}

bool eval_cmp_op(double lhs, std::string_view op, double rhs) noexcept {
    constexpr double kEps = 1e-4;
    if (op == "<=") return lhs <= rhs + kEps;
    if (op == ">=") return lhs >= rhs - kEps;
    if (op == "<") return lhs < rhs - kEps;
    if (op == ">") return lhs > rhs + kEps;
    if (op == "=") return std::fabs(lhs - rhs) <= kEps;
    return false;
}

std::string flip_cmp_op(std::string_view op) noexcept {
    if (op == "<") return ">";
    if (op == "<=") return ">=";
    if (op == ">") return "<";
    if (op == ">=") return "<=";
    return "=";
}

MediaKleene eval_media_feature(std::string_view feat_in,
                               const GravityCssResolveOptions& opts,
                               const ContainerBoxMetrics* container) noexcept {
    const std::string feat = ascii_lower(trim_ascii_ws(feat_in));
    if (feat.empty()) return MediaKleene::False;
    const float vw = (container != nullptr) ? container->width_px : opts.viewport_width_px;
    const float vh = (container != nullptr) ? container->height_px : opts.viewport_height_px;
    const float il = (container != nullptr) ? container->inline_px : opts.viewport_width_px;
    const float bl = (container != nullptr) ? container->block_px : opts.viewport_height_px;

    const size_t colon = feat.find(':');
    if (colon != std::string::npos) {
        const std::string key = trim_ascii_ws(std::string_view(feat).substr(0U, colon));
        const std::string val = trim_ascii_ws(std::string_view(feat).substr(colon + 1U));
        float px = 0.0F;
        if (key == "min-width") {
            return parse_length_condition_px(val, opts, px)
                       ? (vw >= px ? MediaKleene::True : MediaKleene::False)
                       : MediaKleene::Unknown;
        }
        if (key == "max-width") {
            return parse_length_condition_px(val, opts, px)
                       ? (vw <= px ? MediaKleene::True : MediaKleene::False)
                       : MediaKleene::Unknown;
        }
        if (key == "width") {
            return parse_length_condition_px(val, opts, px)
                       ? (std::fabs(vw - px) <= 1e-4F ? MediaKleene::True : MediaKleene::False)
                       : MediaKleene::Unknown;
        }
        if (key == "min-height") {
            return parse_length_condition_px(val, opts, px)
                       ? (vh >= px ? MediaKleene::True : MediaKleene::False)
                       : MediaKleene::Unknown;
        }
        if (key == "max-height") {
            return parse_length_condition_px(val, opts, px)
                       ? (vh <= px ? MediaKleene::True : MediaKleene::False)
                       : MediaKleene::Unknown;
        }
        if (key == "height") {
            return parse_length_condition_px(val, opts, px)
                       ? (std::fabs(vh - px) <= 1e-4F ? MediaKleene::True : MediaKleene::False)
                       : MediaKleene::Unknown;
        }
        if (container != nullptr &&
            (key == "min-inline-size" || key == "max-inline-size" || key == "inline-size")) {
            if (!parse_length_condition_px(val, opts, px)) return MediaKleene::Unknown;
            if (key == "min-inline-size") return il >= px ? MediaKleene::True : MediaKleene::False;
            if (key == "max-inline-size") return il <= px ? MediaKleene::True : MediaKleene::False;
            return std::fabs(il - px) <= 1e-4F ? MediaKleene::True : MediaKleene::False;
        }
        if (container != nullptr &&
            (key == "min-block-size" || key == "max-block-size" || key == "block-size")) {
            if (!parse_length_condition_px(val, opts, px)) return MediaKleene::Unknown;
            if (key == "min-block-size") return bl >= px ? MediaKleene::True : MediaKleene::False;
            if (key == "max-block-size") return bl <= px ? MediaKleene::True : MediaKleene::False;
            return std::fabs(bl - px) <= 1e-4F ? MediaKleene::True : MediaKleene::False;
        }
        if (key == "min-aspect-ratio" || key == "max-aspect-ratio" || key == "aspect-ratio") {
            double r = 0.0;
            if (vh <= 0.0F || !parse_media_ratio_val(val, r)) {
                return MediaKleene::Unknown;
            }
            const double actual = static_cast<double>(vw) / static_cast<double>(vh);
            if (key == "min-aspect-ratio") return actual >= r - 1e-4 ? MediaKleene::True : MediaKleene::False;
            if (key == "max-aspect-ratio") return actual <= r + 1e-4 ? MediaKleene::True : MediaKleene::False;
            return std::fabs(actual - r) <= 1e-4 ? MediaKleene::True : MediaKleene::False;
        }
        if (container == nullptr &&
            (key == "min-resolution" || key == "max-resolution" || key == "resolution")) {
            double dppx = 0.0;
            if (!parse_media_resolution_dppx(val, dppx)) return MediaKleene::Unknown;
            if (key == "min-resolution") return 1.0 >= dppx - 1e-4 ? MediaKleene::True : MediaKleene::False;
            if (key == "max-resolution") return 1.0 <= dppx + 1e-4 ? MediaKleene::True : MediaKleene::False;
            return std::fabs(1.0 - dppx) <= 1e-4 ? MediaKleene::True : MediaKleene::False;
        }
        if (key == "orientation") {
            if (val == "portrait") {
                return vh >= vw ? MediaKleene::True : MediaKleene::False;
            }
            if (val == "landscape") {
                return vw > vh ? MediaKleene::True : MediaKleene::False;
            }
            return MediaKleene::Unknown;
        }
        if (container != nullptr) {
            return MediaKleene::Unknown;
        }
        if (key == "prefers-color-scheme") {
            if (val == "dark") return opts.prefers_dark_color_scheme ? MediaKleene::True : MediaKleene::False;
            if (val == "light") return !opts.prefers_dark_color_scheme ? MediaKleene::True : MediaKleene::False;
            return MediaKleene::Unknown;
        }
        if (key == "prefers-reduced-motion") {
            if (val == "reduce") return opts.prefers_reduced_motion ? MediaKleene::True : MediaKleene::False;
            if (val == "no-preference") {
                return !opts.prefers_reduced_motion ? MediaKleene::True : MediaKleene::False;
            }
            return MediaKleene::Unknown;
        }
        if (key == "hover" || key == "any-hover") {
            if (val == "hover") return MediaKleene::True;
            if (val == "none") return MediaKleene::False;
            return MediaKleene::Unknown;
        }
        if (key == "pointer" || key == "any-pointer") {
            if (val == "fine") return MediaKleene::True;
            if (val == "coarse" || val == "none") return MediaKleene::False;
            return MediaKleene::Unknown;
        }
        if (key == "color" || key == "min-color") {
            char* ep = nullptr;
            const long bits = std::strtol(val.c_str(), &ep, GRAVITY_RADIX_DECIMAL);
            if (ep != val.c_str() && *ep == '\0') {
                return (key == "color" ? (8L == bits) : (8L >= bits)) ? MediaKleene::True
                                                                      : MediaKleene::False;
            }
            return MediaKleene::Unknown;
        }
        return MediaKleene::Unknown;
    }

    /* Check range comparisons: e.g. width >= 600px or 400px <= width <= 800px */
    std::vector<std::string> ops;
    std::vector<std::string> parts;
    size_t pos = 0U;
    size_t cur_s = 0U;
    while (pos < feat.size()) {
        if (feat[pos] == '<' || feat[pos] == '>' || feat[pos] == '=') {
            parts.push_back(trim_ascii_ws(std::string_view(feat).substr(cur_s, pos - cur_s)));
            if (pos + 1U < feat.size() && feat[pos + 1U] == '=' &&
                (feat[pos] == '<' || feat[pos] == '>')) {
                ops.push_back(feat.substr(pos, 2U));
                pos += 2U;
            } else {
                ops.push_back(feat.substr(pos, 1U));
                ++pos;
            }
            cur_s = pos;
        } else {
            ++pos;
        }
    }
    if (!ops.empty()) {
        parts.push_back(trim_ascii_ws(std::string_view(feat).substr(cur_s)));
        if (ops.size() == 1U && parts.size() == 2U) {
            double act = 0.0, tgt = 0.0;
            if (media_feature_actual_numeric(parts[0], parts[1], opts, container, act, tgt)) {
                return eval_cmp_op(act, ops[0], tgt) ? MediaKleene::True : MediaKleene::False;
            }
            if (media_feature_actual_numeric(parts[1], parts[0], opts, container, act, tgt)) {
                return eval_cmp_op(act, flip_cmp_op(ops[0]), tgt) ? MediaKleene::True
                                                                   : MediaKleene::False;
            }
            return MediaKleene::Unknown;
        }
        if (ops.size() == 2U && parts.size() == 3U) {
            const bool both_lt = (ops[0] == "<" || ops[0] == "<=") && (ops[1] == "<" || ops[1] == "<=");
            const bool both_gt = (ops[0] == ">" || ops[0] == ">=") && (ops[1] == ">" || ops[1] == ">=");
            if (!both_lt && !both_gt) return MediaKleene::False;
            double act1 = 0.0, tgt1 = 0.0;
            double act2 = 0.0, tgt2 = 0.0;
            if (media_feature_actual_numeric(parts[1], parts[0], opts, container, act1, tgt1) &&
                media_feature_actual_numeric(parts[1], parts[2], opts, container, act2, tgt2)) {
                const bool ok1 = eval_cmp_op(act1, flip_cmp_op(ops[0]), tgt1);
                const bool ok2 = eval_cmp_op(act2, ops[1], tgt2);
                return (ok1 && ok2) ? MediaKleene::True : MediaKleene::False;
            }
            return MediaKleene::Unknown;
        }
        return MediaKleene::False;
    }

    if (container != nullptr) {
        if (feat == "width") return vw > 0.0F ? MediaKleene::True : MediaKleene::False;
        if (feat == "height") return vh > 0.0F ? MediaKleene::True : MediaKleene::False;
        if (feat == "inline-size") return il > 0.0F ? MediaKleene::True : MediaKleene::False;
        if (feat == "block-size") return bl > 0.0F ? MediaKleene::True : MediaKleene::False;
        return MediaKleene::Unknown;
    }

    /* Boolean feature context: (color), (hover), (grid), etc. */
    if (feat == "color" || feat == "hover" || feat == "any-hover" ||
        feat == "pointer" || feat == "any-pointer") {
        return MediaKleene::True;
    }
    return MediaKleene::Unknown;
}

MediaKleene eval_media_condition(std::string_view expr_in,
                                 const GravityCssResolveOptions& opts,
                                 size_t depth,
                                 const ContainerBoxMetrics* container = nullptr) noexcept {
    if (depth > static_cast<size_t>(GRAVITY_CSS_MAX_SUPPORTS_DEPTH)) return MediaKleene::False;
    const std::string expr = ascii_lower(trim_ascii_ws(expr_in));
    if (expr.empty()) return MediaKleene::False;

    /* Split top-level terms respecting parentheses */
    struct Term {
        bool is_paren = false;
        std::string text;
    };
    std::vector<Term> terms;
    size_t i = 0U;
    while (i < expr.size()) {
        while (i < expr.size() && (expr[i] == ' ' || expr[i] == '\t' || expr[i] == '\n')) ++i;
        if (i >= expr.size()) break;
        if (expr[i] == '(') {
            size_t pd = 1U;
            size_t j = i + 1U;
            while (j < expr.size() && pd > 0U) {
                if (expr[j] == '(') ++pd;
                else if (expr[j] == ')') --pd;
                ++j;
            }
            if (pd != 0U) return MediaKleene::False;
            terms.push_back(Term{true, trim_ascii_ws(std::string_view(expr).substr(i + 1U, j - i - 2U))});
            i = j;
        } else {
            const size_t s = i;
            while (i < expr.size() && expr[i] != ' ' && expr[i] != '\t' &&
                   expr[i] != '\n' && expr[i] != '(') {
                ++i;
            }
            terms.push_back(Term{false, expr.substr(s, i - s)});
        }
    }
    if (terms.empty()) return MediaKleene::False;

    auto has_top_level_feature_op = [](std::string_view s) noexcept -> bool {
        size_t depth = 0U;
        for (char c : s) {
            if (c == '(') ++depth;
            else if (c == ')' && depth > 0U) --depth;
            else if (depth == 0U && (c == ':' || c == '<' || c == '>' || c == '=')) return true;
        }
        return false;
    };
    auto eval_paren_inner = [&](const std::string& inner) -> MediaKleene {
        /* Top-level feature operator (`:` or range `<`/`>`/`=`) -> media feature, even with `calc(...)` */
        if (!inner.starts_with("not ") && has_top_level_feature_op(inner)) {
            return eval_media_feature(inner, opts, container);
        }
        if (inner.find('(') != std::string::npos || inner.starts_with("not ")) {
            return eval_media_condition(inner, opts, depth + 1U, container);
        }
        return eval_media_feature(inner, opts, container);
    };

    size_t ti = 0U;
    bool invert_all = false;
    bool has_type = false;
    MediaKleene type_val = MediaKleene::True;

    if (!terms[ti].is_paren) {
        if (terms[ti].text == "not") {
            invert_all = true;
            ++ti;
        } else if (terms[ti].text == "only") {
            ++ti;
        }
    }
    if (ti < terms.size() && container == nullptr && !terms[ti].is_paren &&
        terms[ti].text != "and" && terms[ti].text != "or") {
        has_type = true;
        const std::string& mtype = terms[ti].text;
        if (mtype == "all" || mtype == "screen") type_val = MediaKleene::True;
        else type_val = MediaKleene::False;
        ++ti;
        if (ti < terms.size()) {
            if (terms[ti].is_paren || terms[ti].text != "and") return MediaKleene::False;
            ++ti;
        }
    }
    if (ti >= terms.size()) {
        if (!has_type) return MediaKleene::False;
        return invert_all ? kleene_not(type_val) : type_val;
    }

    auto read_unit = [&](MediaKleene& out) -> bool {
        if (ti >= terms.size()) return false;
        if (terms[ti].is_paren) {
            out = eval_paren_inner(terms[ti].text);
            ++ti;
            return true;
        }
        return false;
    };

    MediaKleene cond = MediaKleene::True;
    if (invert_all && !has_type) {
        if (!read_unit(cond)) return MediaKleene::False;
        if (ti != terms.size()) return MediaKleene::False;
        return kleene_not(cond);
    }

    if (!read_unit(cond)) return MediaKleene::False;
    std::string combiner;
    while (ti < terms.size()) {
        if (terms[ti].is_paren) return MediaKleene::False;
        const std::string& op = terms[ti].text;
        if (op != "and" && op != "or") return MediaKleene::False;
        if (combiner.empty()) combiner = op;
        else if (combiner != op) return MediaKleene::False;
        ++ti;
        MediaKleene rhs = MediaKleene::False;
        if (!read_unit(rhs)) return MediaKleene::False;
        cond = (op == "and") ? kleene_and(cond, rhs) : kleene_or(cond, rhs);
    }
    MediaKleene res = has_type ? kleene_and(type_val, cond) : cond;
    return invert_all ? kleene_not(res) : res;
}

} /* namespace */

void parse_declaration_tokens(const std::vector<Token>& tokens,
                              std::vector<Declaration>& out_decls) {
    out_decls.clear();
    size_t i = 0U;
    while (i < tokens.size() && tokens[i].kind != TokenKind::Eof) {
        while (i < tokens.size() &&
               (tokens[i].kind == TokenKind::Whitespace || tokens[i].kind == TokenKind::Semicolon)) {
            ++i;
        }
        if (i >= tokens.size() || tokens[i].kind == TokenKind::Eof) {
            break;
        }
        size_t semi = i;
        size_t paren_depth = 0U;
        while (semi < tokens.size() && tokens[semi].kind != TokenKind::Eof) {
            if (tokens[semi].kind == TokenKind::LeftParen ||
                tokens[semi].kind == TokenKind::Function) {
                ++paren_depth;
            } else if (tokens[semi].kind == TokenKind::RightParen && paren_depth > 0U) {
                --paren_depth;
            } else if (paren_depth == 0U && tokens[semi].kind == TokenKind::Semicolon) {
                break;
            }
            ++semi;
        }

        if (tokens[i].kind == TokenKind::Ident) {
            const std::string prop_name =
                tokens[i].text.starts_with("--") ? tokens[i].text : ascii_lower(tokens[i].text);
            size_t k = i + 1U;
            while (k < semi && tokens[k].kind == TokenKind::Whitespace) {
                ++k;
            }
            if (k < semi && tokens[k].kind == TokenKind::Colon) {
                size_t val_start = k + 1U;
                while (val_start < semi && tokens[val_start].kind == TokenKind::Whitespace) {
                    ++val_start;
                }
                size_t val_end = semi;
                while (val_end > val_start && tokens[val_end - 1U].kind == TokenKind::Whitespace) {
                    --val_end;
                }
                bool is_important = false;
                if (val_end >= val_start + 2U &&
                    tokens[val_end - 1U].kind == TokenKind::Ident &&
                    ascii_lower(tokens[val_end - 1U].text) == "important") {
                    size_t bang_idx = val_end - 2U;
                    while (bang_idx > val_start && tokens[bang_idx].kind == TokenKind::Whitespace) {
                        --bang_idx;
                    }
                    if (tokens[bang_idx].kind == TokenKind::Delim && tokens[bang_idx].delim == '!') {
                        is_important = true;
                        val_end = bang_idx;
                        while (val_end > val_start &&
                               tokens[val_end - 1U].kind == TokenKind::Whitespace) {
                            --val_end;
                        }
                    }
                }
                if (val_start < val_end || ascii_lower(prop_name).starts_with("--")) {
                    Declaration decl;
                    decl.name_lower = prop_name;
                    decl.value_tokens.assign(tokens.begin() + static_cast<ptrdiff_t>(val_start),
                                             tokens.begin() + static_cast<ptrdiff_t>(val_end));
                    decl.raw_value = serialize_tokens(tokens, val_start, val_end);
                    decl.important = is_important;
                    out_decls.push_back(std::move(decl));
                }
            }
        }
        i = (semi < tokens.size()) ? (semi + 1U) : semi;
    }
}

bool eval_supports_tokens(const std::vector<Token>& tokens, size_t depth) {
    return eval_supports_expr(tokens, 0U, tokens.size(), depth);
}

bool eval_media_tokens(const std::vector<Token>& tokens, const GravityCssResolveOptions& opts) noexcept {
    return eval_media_query(serialize_tokens(tokens, 0U, tokens.size()), opts);
}

bool eval_media_query(std::string_view media, const GravityCssResolveOptions& opts) noexcept {
    const std::string trimmed = trim_ascii_ws(media);
    if (trimmed.empty()) return true;
    /* Split comma-separated media query list outside parentheses */
    size_t pos = 0U;
    size_t start = 0U;
    size_t pd = 0U;
    while (pos <= trimmed.size()) {
        if (pos == trimmed.size() || (pd == 0U && trimmed[pos] == ',')) {
            const std::string_view item(trimmed.data() + start, pos - start);
            if (eval_media_condition(item, opts, 0U) == MediaKleene::True) {
                return true;
            }
            start = pos + 1U;
        } else if (trimmed[pos] == '(') {
            ++pd;
        } else if (trimmed[pos] == ')' && pd > 0U) {
            --pd;
        }
        ++pos;
    }
    return false;
}

bool eval_container_query(std::string_view query,
                          float width_px,
                          float height_px,
                          bool vertical_writing_mode,
                          const GravityCssResolveOptions& opts) noexcept {
    const std::string trimmed = trim_ascii_ws(query);
    if (trimmed.empty()) return false;
    ContainerBoxMetrics metrics{};
    metrics.width_px = width_px;
    metrics.height_px = height_px;
    metrics.inline_px = vertical_writing_mode ? height_px : width_px;
    metrics.block_px = vertical_writing_mode ? width_px : height_px;
    return eval_media_condition(trimmed, opts, 0U, &metrics) == MediaKleene::True;
}

} /* namespace gravity::css_internal */

extern "C" {

GravityStatus gravity_css_parse_stylesheet(const char* css,
                                           size_t len,
                                           GravityCssOrigin origin,
                                           const GravityAllocator* allocator,
                                           GravityCssStylesheet** out_sheet) {
    if (out_sheet == nullptr || (css == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    *out_sheet = nullptr;
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityCssStylesheet), alignof(GravityCssStylesheet));
    if (mem == nullptr) {
        return GRAVITY_ERR_OOM;
    }
    GravityCssStylesheet* sheet = new (mem) GravityCssStylesheet();
    sheet->allocator = alloc;
    sheet->origin = origin;

    if (len > 0U) {
        std::vector<gravity::css_internal::Token> tokens;
        gravity::css_internal::tokenize_css(std::string_view(css, len), tokens);
        gravity::css_internal::SheetParseSink sink{
            sheet->layer_order, sheet->layer_ops, sheet->rules, sheet->keyframes,
            sheet->imports, sheet->import_metas, sheet->property_rules, sheet->font_faces,
            sheet->page_rules, 0U};
        gravity::css_internal::ParseRuleState init_state{};
        gravity::css_internal::parse_stylesheet_range(tokens, 0U, tokens.size(), origin,
                                                      init_state, sink);
    }

    *out_sheet = sheet;
    return GRAVITY_OK;
}

void gravity_css_stylesheet_destroy(GravityCssStylesheet* sheet) {
    if (sheet == nullptr) {
        return;
    }
    const GravityAllocator* alloc = sheet->allocator;
    sheet->~GravityCssStylesheet();
    gravity_free_aligned(alloc, sheet, sizeof(GravityCssStylesheet), alignof(GravityCssStylesheet));
}

size_t gravity_css_stylesheet_rule_count(const GravityCssStylesheet* sheet) {
    return sheet != nullptr ? sheet->rules.size() : 0U;
}

size_t gravity_css_stylesheet_import_count(const GravityCssStylesheet* sheet) {
    return sheet != nullptr ? sheet->imports.size() : 0U;
}

GravityStrSpan gravity_css_stylesheet_import_at(const GravityCssStylesheet* sheet, size_t index) {
    if (sheet == nullptr || index >= sheet->imports.size()) {
        return GravityStrSpan{nullptr, 0U};
    }
    return GravityStrSpan{sheet->imports[index].data(), sheet->imports[index].size()};
}

bool gravity_css_stylesheet_import_matches(const GravityCssStylesheet* sheet,
                                           size_t index,
                                           const GravityCssResolveOptions* options) {
    if (sheet == nullptr || index >= sheet->imports.size()) return false;
    if (index >= sheet->import_metas.size()) return true;
    const gravity::css_internal::ImportEntry& meta = sheet->import_metas[index];
    if (!meta.supports_ok) return false;
    if (meta.media_query.empty()) return true;
    const GravityCssResolveOptions opts =
        options != nullptr ? *options : gravity_css_default_resolve_options();
    return gravity::css_internal::eval_media_query(meta.media_query, opts);
}

bool gravity_css_eval_media_query(const char* media,
                                  size_t len,
                                  const GravityCssResolveOptions* options) {
    if (media == nullptr || len == 0U) return true;
    const GravityCssResolveOptions opts =
        options != nullptr ? *options : gravity_css_default_resolve_options();
    return gravity::css_internal::eval_media_query(std::string_view(media, len), opts);
}

size_t gravity_css_stylesheet_font_face_count(const GravityCssStylesheet* sheet) {
    return sheet != nullptr ? sheet->font_faces.size() : 0U;
}

bool gravity_css_stylesheet_font_face_at(const GravityCssStylesheet* sheet,
                                         size_t index,
                                         GravityCssFontFaceRule* out_rule) {
    if (sheet == nullptr || out_rule == nullptr || index >= sheet->font_faces.size()) {
        return false;
    }
    *out_rule = GravityCssFontFaceRule{};
    const auto& src = sheet->font_faces[index];
    const size_t fn = std::min(src.font_family.size(), static_cast<size_t>(GRAVITY_CSS_FONT_FAMILY_MAX - 1));
    std::memcpy(out_rule->font_family, src.font_family.data(), fn);
    out_rule->font_family[fn] = '\0';
    const size_t un = std::min(src.src_url.size(), static_cast<size_t>(GRAVITY_CSS_URL_MAX - 1));
    std::memcpy(out_rule->src_url, src.src_url.data(), un);
    out_rule->src_url[un] = '\0';
    out_rule->font_weight = src.font_weight;
    out_rule->italic = src.italic;
    out_rule->has_src = src.has_src;
    return true;
}

bool gravity_css_supports_property_value(const char* prop_utf8,
                                         size_t prop_len,
                                         const char* val_utf8,
                                         size_t val_len) {
    if (prop_utf8 == nullptr || prop_len == 0U || val_utf8 == nullptr || val_len == 0U) {
        return false;
    }
    const std::string prop_str =
        std::string_view(prop_utf8, prop_len).starts_with("--")
            ? std::string(prop_utf8, prop_len)
            : gravity::css_internal::ascii_lower(std::string_view(prop_utf8, prop_len));
    std::vector<gravity::css_internal::Token> val_toks;
    gravity::css_internal::tokenize_css(std::string_view(val_utf8, val_len), val_toks);
    if (!val_toks.empty() && val_toks.back().kind == gravity::css_internal::TokenKind::Eof) {
        val_toks.pop_back();
    }
    return gravity::css_internal::validate_property_value_tokens(prop_str, val_toks, nullptr);
}

bool gravity_css_supports_condition(const char* cond_utf8, size_t cond_len) {
    if (cond_utf8 == nullptr || cond_len == 0U) return false;
    std::vector<gravity::css_internal::Token> toks;
    gravity::css_internal::tokenize_css(std::string_view(cond_utf8, cond_len), toks);
    if (toks.empty() || toks.back().kind != gravity::css_internal::TokenKind::Eof) {
        toks.push_back(gravity::css_internal::Token{
            gravity::css_internal::TokenKind::Eof, {}, {}, 0.0, false, false, '\0'});
    }
    if (gravity::css_internal::eval_supports_tokens(toks, 0U)) return true;
    /* CSS Conditional 3 CSS.supports(conditionText): support bare declarations `prop: val` */
    std::string wrapped;
    wrapped.reserve(cond_len + 2U);
    wrapped.push_back('(');
    wrapped.append(cond_utf8, cond_len);
    wrapped.push_back(')');
    std::vector<gravity::css_internal::Token> wtoks;
    gravity::css_internal::tokenize_css(wrapped, wtoks);
    if (wtoks.empty() || wtoks.back().kind != gravity::css_internal::TokenKind::Eof) {
        wtoks.push_back(gravity::css_internal::Token{
            gravity::css_internal::TokenKind::Eof, {}, {}, 0.0, false, false, '\0'});
    }
    return gravity::css_internal::eval_supports_tokens(wtoks, 0U);
}

bool gravity_css_validate_inline_property(const char* prop_utf8,
                                          size_t prop_len,
                                          const char* val_utf8,
                                          size_t val_len,
                                          char* out_buf,
                                          size_t out_cap,
                                          size_t* out_len) {
    if (out_len != nullptr) *out_len = 0U;
    if (prop_utf8 == nullptr || prop_len == 0U || val_utf8 == nullptr || val_len == 0U) {
        return false;
    }
    const std::string prop_str =
        std::string_view(prop_utf8, prop_len).starts_with("--")
            ? std::string(prop_utf8, prop_len)
            : gravity::css_internal::ascii_lower(std::string_view(prop_utf8, prop_len));
    std::vector<gravity::css_internal::Token> val_toks;
    gravity::css_internal::tokenize_css(std::string_view(val_utf8, val_len), val_toks);
    if (!val_toks.empty() && val_toks.back().kind == gravity::css_internal::TokenKind::Eof) {
        val_toks.pop_back();
    }
    std::string canon;
    if (!gravity::css_internal::validate_property_value_tokens(prop_str, val_toks, &canon)) {
        return false;
    }
    if (out_len != nullptr) *out_len = canon.size();
    if (out_buf != nullptr && out_cap > 0U) {
        const size_t n = std::min(canon.size(), out_cap - 1U);
        std::memcpy(out_buf, canon.data(), n);
        out_buf[n] = '\0';
    }
    return true;
}

bool gravity_css_is_supported_property(const char* prop_utf8, size_t prop_len) {
    if (prop_utf8 == nullptr || prop_len == 0U) return false;
    const std::string_view raw(prop_utf8, prop_len);
    if (raw.starts_with("--")) return true;
    const std::string lower = gravity::css_internal::ascii_lower(raw);
    return gravity::css_internal::is_supported_css_property(lower);
}

} /* extern "C" */
