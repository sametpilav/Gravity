#include "css_cascade_internal.hpp"
#include "css_color.hpp"
#include "../dom/dom_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gravity::css_internal {

bool is_keyword_token(const std::vector<Token>& tokens, std::string_view expected_lower) {
    const auto trimmed = trim_ws_token_edges(tokens);
    return trimmed.size() == 1U && trimmed[0].kind == TokenKind::Ident &&
           ascii_lower(trimmed[0].text) == expected_lower;
}

std::string ident_lower(const std::vector<Token>& tokens) {
    const auto trimmed = trim_ws_token_edges(tokens);
    if (trimmed.size() == 1U && trimmed[0].kind == TokenKind::Ident) {
        return ascii_lower(trimmed[0].text);
    }
    return {};
}

bool parse_int_val(const std::vector<Token>& tokens, int32_t& out) {
    const auto trimmed = trim_ws_token_edges(tokens);
    if (trimmed.size() == 1U && trimmed[0].kind == TokenKind::Number && trimmed[0].number_is_int) {
        out = static_cast<int32_t>(trimmed[0].number_value);
        return true;
    }
    return false;
}

bool parse_float_val(const std::vector<Token>& tokens, float& out) {
    const auto trimmed = trim_ws_token_edges(tokens);
    if (trimmed.size() == 1U && trimmed[0].kind == TokenKind::Number) {
        out = static_cast<float>(trimmed[0].number_value);
        return true;
    }
    return false;
}

std::vector<Token> trim_ws_token_edges(const std::vector<Token>& toks) {
    size_t s = 0U;
    size_t e = toks.size();
    while (s < e && toks[s].kind == TokenKind::Whitespace) ++s;
    while (e > s && (toks[e - 1U].kind == TokenKind::Whitespace || toks[e - 1U].kind == TokenKind::Eof)) {
        --e;
    }
    return std::vector<Token>(toks.begin() + static_cast<ptrdiff_t>(s),
                              toks.begin() + static_cast<ptrdiff_t>(e));
}

void extract_line_box_parts(const std::vector<Token>& toks,
                            std::vector<Token>& width_toks,
                            std::vector<Token>& style_toks,
                            std::vector<Token>& color_toks,
                            bool allow_auto_style) {
        const auto parts = split_tokens_by_space(toks);
        for (const auto& grp : parts) {
            if (grp.empty()) continue;
            GravityCssColor dummy{};
            const std::string lw = (grp[0].kind == TokenKind::Ident) ? ascii_lower(grp[0].text) : std::string{};
            if (grp[0].kind == TokenKind::Dimension || grp[0].kind == TokenKind::Number ||
                lw == "thin" || lw == "medium" || lw == "thick") {
                width_toks = grp;
            } else if (!lw.empty() &&
                       (lw == "none" || lw == "hidden" || (allow_auto_style && lw == "auto") ||
                        parse_border_style_kw(lw) != GRAVITY_BORDER_NONE)) {
                style_toks = grp;
            } else if (parse_color_from_tokens(grp, GravityCssColor{0, 0, 0, 255}, dummy)) {
                color_toks = grp;
            }
        }
}

bool is_css_wide_kw_toks(const std::vector<Token>& toks) {
        if (toks.size() != 1U || toks[0].kind != TokenKind::Ident) return false;
        const std::string lw = ascii_lower(toks[0].text);
        return lw == "initial" || lw == "inherit" || lw == "unset" ||
               lw == "revert" || lw == "revert-layer" || lw == "revert-rule";
}

std::vector<Token> make_ident_toks(std::string kw) {
    return std::vector<Token>{Token{TokenKind::Ident, std::move(kw), {}, 0.0, false, false, '\0'}};
}

void compute_elem_sibling_pos(const GravityDocument* doc,
                              GravityNodeId node,
                              uint32_t& out_idx,
                              uint32_t& out_cnt) {
    out_idx = 1U;
    out_cnt = 1U;
    if (doc == nullptr || node == GRAVITY_NODE_INVALID ||
        gravity_dom_node_kind(doc, node) != GRAVITY_NODE_ELEMENT) {
        return;
    }
    const GravityNodeId par_id = gravity_dom_node_parent(doc, node);
    if (par_id == GRAVITY_NODE_INVALID) return;
    uint32_t cnt = 0U;
    uint32_t me = 1U;
    for (GravityNodeId ch = gravity_dom_node_first_child(doc, par_id);
         ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_next_sibling(doc, ch)) {
        if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_ELEMENT) {
            ++cnt;
            if (ch == node) me = cnt;
        }
    }
    if (cnt > 0U) {
        out_idx = me;
        out_cnt = cnt;
    }
}

bool CascadeApplyContext::parse_float_ctx(const std::vector<Token>& tokens,
                                          float& out,
                                          const GravityCssCalcContext* custom_ctx) const {
    if (parse_float_val(tokens, out)) return true;
    double dv = 0.0;
    const bool is_math = token_slice_is_calc(tokens);
    if (parse_scalar_number_ex(tokens, custom_ctx != nullptr ? *custom_ctx : elem_ctx,
                               is_math, dv)) {
        if (std::isnan(dv)) out = 0.0F;
        else out = static_cast<float>(dv);
        return true;
    }
    return false;
}

bool CascadeApplyContext::parse_int_ctx(const std::vector<Token>& tokens,
                                        int32_t& out,
                                        const GravityCssCalcContext* custom_ctx) const {
    if (parse_int_val(tokens, out)) return true;
    bool starts_fn = false;
    for (const Token& tk : tokens) {
        if (tk.kind == TokenKind::Whitespace) continue;
        starts_fn = (tk.kind == TokenKind::Function);
        break;
    }
    if (!starts_fn) return false;
    double dv = 0.0;
    if (parse_scalar_number_ex(tokens, custom_ctx != nullptr ? *custom_ctx : elem_ctx, true, dv)) {
        if (std::isnan(dv)) { out = 0; return true; }
        if (std::isinf(dv)) {
            out = (dv > 0.0) ? std::numeric_limits<int32_t>::max()
                             : std::numeric_limits<int32_t>::min();
            return true;
        }
        const double clamped = std::clamp(
            std::floor(dv + 0.5),
            static_cast<double>(std::numeric_limits<int32_t>::min()),
            static_cast<double>(std::numeric_limits<int32_t>::max()));
        out = static_cast<int32_t>(clamped);
        return true;
    }
    return false;
}

void ComputedStyleSerializeContext::append_num(std::string& dst, double v) {
    if (std::isnan(v)) { dst.push_back('0'); return; }
    if (std::isinf(v)) {
        dst.append((v > 0.0) ? "10000000" : "-10000000");
        return;
    }
    if (v == 0.0) { dst.push_back('0'); return; }
    const double rv = std::round(v * kSerRoundScale) / kSerRoundScale;
    if (std::abs(rv - std::round(rv)) < kSerIntEps) {
        dst.append(std::to_string(static_cast<long long>(std::llround(rv))));
    } else {
        char buf[kNumFmtBufCap];
        const int n = std::snprintf(buf, sizeof(buf), "%.6g", rv);
        if (n > 0) dst.append(buf, static_cast<size_t>(n));
    }
}

void ComputedStyleSerializeContext::append_precise_num(std::string& dst, double v) {
    if (std::isnan(v)) { dst.push_back('0'); return; }
    if (std::isinf(v)) {
        dst.append((v > 0.0) ? "10000000" : "-10000000");
        return;
    }
    if (std::abs(v) < kSerPreciseZeroEps) { dst.push_back('0'); return; }
    char buf[kNumFmtBufCap];
    const int n = std::snprintf(buf, sizeof(buf), "%.12g", v);
    if (n > 0) dst.append(buf, static_cast<size_t>(n));
}

std::string ComputedStyleSerializeContext::format_color_str(GravityCssColor c) {
    return format_css_color_srgb(c);
}

void ComputedStyleSerializeContext::append_color(std::string& dst, const char* name, GravityCssColor c) {
    dst.append(name);
    dst.append(": ");
    dst.append(format_color_str(c));
    dst.append("; ");
}

void ComputedStyleSerializeContext::append_kv(std::string& dst, const char* k, std::string_view v) {
    dst.append(k);
    dst.append(": ");
    dst.append(v);
    dst.append("; ");
}

const char* ComputedStyleSerializeContext::border_style_str(GravityCssBorderStyle bs) noexcept {
    switch (bs) {
        case GRAVITY_BORDER_SOLID: return "solid";
        case GRAVITY_BORDER_DASHED: return "dashed";
        case GRAVITY_BORDER_DOTTED: return "dotted";
        case GRAVITY_BORDER_DOUBLE: return "double";
        case GRAVITY_BORDER_HIDDEN: return "hidden";
        case GRAVITY_BORDER_GROOVE: return "groove";
        case GRAVITY_BORDER_RIDGE: return "ridge";
        case GRAVITY_BORDER_INSET: return "inset";
        case GRAVITY_BORDER_OUTSET: return "outset";
        case GRAVITY_BORDER_AUTO: return "auto";
        default: return "none";
    }
}

std::string ComputedStyleSerializeContext::format_len_str(GravityCssLength l, const char* none_str) const {
    std::string s;
    switch (l.unit) {
        case GRAVITY_LEN_PX: append_num(s, l.value); s.append("px"); break;
        case GRAVITY_LEN_PERCENT: append_num(s, l.value); s.push_back('%'); break;
        case GRAVITY_LEN_EM: append_num(s, l.value * style->font_size_px); s.append("px"); break;
        case GRAVITY_LEN_REM: append_num(s, l.value * static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX)); s.append("px"); break;
        case GRAVITY_LEN_FR: append_num(s, l.value); s.append("fr"); break;
        case GRAVITY_LEN_MIN_CONTENT: s.append("min-content"); break;
        case GRAVITY_LEN_MAX_CONTENT: s.append("max-content"); break;
        case GRAVITY_LEN_FIT_CONTENT: s.append("fit-content"); break;
        case GRAVITY_LEN_STRETCH: s.append("stretch"); break;
        case GRAVITY_LEN_CALC:
            s.append("calc(");
            append_num(s, l.percent);
            s.append("% ");
            if (l.value < 0.0F) { s.append("- "); append_num(s, -l.value); }
            else { s.append("+ "); append_num(s, l.value); }
            s.append("px)");
            break;
        case GRAVITY_LEN_AUTO: s.append("auto"); break;
        case GRAVITY_LEN_NONE: s.append(none_str); break;
        default: s.append("0px"); break;
    }
    return s;
}

std::string ComputedStyleSerializeContext::format_prop_len_str(const char* prop_name,
                                                               GravityCssLength l,
                                                               const char* none_str) const {
        if (tree != nullptr && node != GRAVITY_NODE_INVALID && ext != nullptr && ext->calc_size_mask != 0U) {
            const std::string_view pn(prop_name);
            int cs_slot = -1;
            if (pn == "width") cs_slot = GRAVITY_CALCSIZE_SLOT_WIDTH;
            else if (pn == "height") cs_slot = GRAVITY_CALCSIZE_SLOT_HEIGHT;
            else if (pn == "min-width") cs_slot = GRAVITY_CALCSIZE_SLOT_MIN_WIDTH;
            else if (pn == "max-width") cs_slot = GRAVITY_CALCSIZE_SLOT_MAX_WIDTH;
            else if (pn == "min-height") cs_slot = GRAVITY_CALCSIZE_SLOT_MIN_HEIGHT;
            else if (pn == "max-height") cs_slot = GRAVITY_CALCSIZE_SLOT_MAX_HEIGHT;
            else if (pn == "flex-basis") cs_slot = GRAVITY_CALCSIZE_SLOT_FLEX_BASIS;
            if (cs_slot >= 0 && (ext->calc_size_mask & static_cast<uint8_t>(1U << cs_slot)) != 0U) {
                const auto cs_it = tree->calc_size_extras.find(node);
                if (cs_it != tree->calc_size_extras.end()) {
                    const auto& sd = cs_it->second.slots[cs_slot];
                    if (sd.active && !sd.is_fit_content) {
                        std::string basis_s = sd.is_any ? std::string("any")
                                              : (sd.is_content ? std::string("content")
                                                               : format_len_str(sd.basis, "auto"));
                        double y0 = 0.0, y1 = 0.0;
                        bool pct0 = false, pct1 = false;
                        if (sd.steps.size() <= 1U &&
                            gravity::css_internal::evaluate_calc_size_expr(
                                sd.expr_tokens, sd.calc_ctx, true, 0.0, y0, &pct0) &&
                            gravity::css_internal::evaluate_calc_size_expr(
                                sd.expr_tokens, sd.calc_ctx, true, 1.0, y1, &pct1) &&
                            !pct0 && !pct1) {
                            const double slope = y1 - y0;
                            std::string out = "calc-size(";
                            out.append(basis_s);
                            out.append(", ");
                            append_num(out, y0);
                            out.append("px + ");
                            append_num(out, slope);
                            out.append(" * size)");
                            return out;
                        }
                    }
                }
            }
        }
        if (l.unit == GRAVITY_LEN_CALC && tree != nullptr && node != GRAVITY_NODE_INVALID) {
            const auto dnit = tree->deferred_calcs.find(node);
            if (dnit != tree->deferred_calcs.end()) {
                const auto dpit = dnit->second.find(prop_name);
                if (dpit != dnit->second.end() && !dpit->second.tokens.empty()) {
                    std::string def_s;
                    if (gravity::css_internal::format_deferred_calc_computed(
                            dpit->second.tokens, dpit->second.ctx, &dpit->second.metric_hint,
                            def_s)) {
                        return def_s;
                    }
                }
            }
        }
        return format_len_str(l, none_str);
}

namespace {


constexpr const char* kUserAgentCss = R"CSS(
html, body, div, p, section, article, header, footer, main, nav, aside, center,
h1, h2, h3, h4, h5, h6, ul, ol, li, dl, dt, dd, blockquote, pre, form, fieldset, figure, figcaption, hr {
    display: block;
}
center { text-align: center; }
center > table { text-align: left; }
button, marquee {
    display: inline-block;
}
button, input[type="submit"], input[type="reset"], input[type="color"] {
    background-color: ButtonFace;
    color: ButtonText;
    border-color: ButtonBorder;
}
input, textarea {
    background-color: Field;
    color: FieldText;
}
mark {
    background-color: Mark;
    color: MarkText;
}
[hidden], head, style, script, meta, link, title, template, noscript {
    display: none;
}
details { display: block; }
summary { display: list-item; }
details:not([open]) > :not(summary) { display: none; }
dialog:not([open]) { display: none; }
dialog[open] { display: block; }
[popover]:not(:popover-open) { display: none; }
table { display: table; box-sizing: border-box; border-spacing: 2px; border-color: gray; }
slot { display: contents; }
colgroup { display: table-column-group; }
col { display: table-column; }
thead { display: table-header-group; vertical-align: middle; }
tbody { display: table-row-group; vertical-align: middle; }
tfoot { display: table-footer-group; vertical-align: middle; }
caption { display: table-caption; }
tr { display: table-row; vertical-align: inherit; }
td, th { display: table-cell; padding: 1px; vertical-align: inherit; }
li { display: list-item; }
caption { text-align: center; }
strong, b, th, h1, h2, h3, h4, h5, h6 { font-weight: 700; }
em, i, cite, var, dfn, address { font-style: italic; }
bdo { unicode-bidi: bidi-override; }
u, ins { text-decoration-line: underline; }
s, strike, del { text-decoration-line: line-through; }
pre, code, kbd, samp { font-family: monospace; }
pre { white-space: pre; }
h1 { font-size: 2em; margin-top: 0.67em; margin-bottom: 0.67em; }
h2 { font-size: 1.5em; margin-top: 0.83em; margin-bottom: 0.83em; }
h3 { font-size: 1.17em; margin-top: 1em; margin-bottom: 1em; }
h4 { font-size: 1em; margin-top: 1.33em; margin-bottom: 1.33em; }
p, ul, ol, pre, blockquote { margin-top: 1em; margin-bottom: 1em; }
ul ul, ol ul, ul ol, ol ol { margin-top: 0; margin-bottom: 0; }
ul, ol { padding-left: 40px; }
ul { list-style-type: disc; }
ul ul, ol ul { list-style-type: circle; }
ul ul ul, ol ul ul, ul ol ul, ol ol ul { list-style-type: square; }
ol { list-style-type: decimal; }
blockquote { margin-left: 40px; margin-right: 40px; }
dd { margin-left: 40px; }
a[href] { color: #0000EE; text-decoration-line: underline; }
hr { border-top-width: 1px; border-top-style: solid; }
body { margin: 8px; }
:focus-visible { outline-style: auto; }
* { overlay: none !important; }
)CSS";


int compare_cascade_key(const CascadeKey& a, const CascadeKey& b) noexcept {
    if (a.tier != b.tier) return (a.tier < b.tier) ? -1 : 1;
    if (a.is_pres_hint != b.is_pres_hint) {
        return a.is_pres_hint ? -1 : 1; /* Author CSS (layered or unlayered) beats pres hints */
    }
    if (a.is_layered != b.is_layered) {
        if (!a.important) {
            return a.is_layered ? -1 : 1; /* Unlayered beats layered for normal */
        }
        return a.is_layered ? 1 : -1; /* Layered beats unlayered for !important */
    }
    if (a.is_layered && b.is_layered && a.layer_rank != b.layer_rank) {
        if (!a.important) {
            return (a.layer_rank < b.layer_rank) ? -1 : 1;
        }
        return (a.layer_rank > b.layer_rank) ? -1 : 1; /* Inverted for !important */
    }
    if (a.specificity != b.specificity) return (a.specificity < b.specificity) ? -1 : 1;
    if (a.scope_proximity != b.scope_proximity) {
        return (a.scope_proximity > b.scope_proximity) ? -1 : 1;
    }
    if (a.sheet_index != b.sheet_index) return (a.sheet_index < b.sheet_index) ? -1 : 1;
    if (a.source_order != b.source_order) return (a.source_order < b.source_order) ? -1 : 1;
    if (a.decl_index != b.decl_index) return (a.decl_index < b.decl_index) ? -1 : 1;
    return 0;
}

uint8_t compute_tier(GravityCssOrigin origin, bool important, bool is_inline) noexcept {
    if (is_inline) {
        return important ? static_cast<uint8_t>(GRAVITY_CSS_TIER_INLINE_IMPORTANT)
                         : static_cast<uint8_t>(GRAVITY_CSS_TIER_INLINE_NORMAL);
    }
    switch (origin) {
        case GRAVITY_CSS_ORIGIN_USER_AGENT:
            return important ? static_cast<uint8_t>(GRAVITY_CSS_TIER_UA_IMPORTANT)
                             : static_cast<uint8_t>(GRAVITY_CSS_TIER_UA_NORMAL);
        case GRAVITY_CSS_ORIGIN_USER:
            return important ? static_cast<uint8_t>(GRAVITY_CSS_TIER_USER_IMPORTANT)
                             : static_cast<uint8_t>(GRAVITY_CSS_TIER_USER_NORMAL);
        case GRAVITY_CSS_ORIGIN_AUTHOR:
            return important ? static_cast<uint8_t>(GRAVITY_CSS_TIER_AUTHOR_IMPORTANT)
                             : static_cast<uint8_t>(GRAVITY_CSS_TIER_AUTHOR_NORMAL);
    }
    return static_cast<uint8_t>(GRAVITY_CSS_TIER_AUTHOR_NORMAL);
}


static std::string reconstruct_attr_syntax_str(const std::vector<Token>& inner) {
    /* CSS Values 5 / Properties & Values: <syntax> tokens disallow spaces inside <...> and before +/# */
    for (size_t k = 0U; k < inner.size(); ++k) {
        if (inner[k].kind != TokenKind::Whitespace) continue;
        if (k > 0U && k + 1U < inner.size()) {
            const Token& prev = inner[k - 1U];
            const Token& next = inner[k + 1U];
            if ((prev.kind == TokenKind::Delim && prev.delim == '<') ||
                (next.kind == TokenKind::Delim && next.delim == '>') ||
                (next.kind == TokenKind::Delim && (next.delim == '+' || next.delim == '#'))) {
                return std::string{};
            }
        }
    }
    std::string out;
    for (size_t k = 0U; k < inner.size(); ++k) {
        const Token& tk = inner[k];
        if (tk.kind == TokenKind::Whitespace || tk.kind == TokenKind::Eof) continue;
        if (tk.kind == TokenKind::Delim) {
            out.push_back(tk.delim);
        } else if (tk.kind == TokenKind::Function) {
            out.append(tk.text);
            out.push_back('(');
        } else if (tk.kind == TokenKind::RightParen) {
            out.push_back(')');
        } else if (tk.kind == TokenKind::Comma) {
            out.push_back(',');
        } else {
            out.append(tk.text);
        }
    }
    return out;
}

static bool is_attr_unit_keyword(std::string_view kw) noexcept {
    static constexpr std::array<std::string_view, 38> kAttrUnits = {{
        "raw-string", "number", "integer", "color", "length",
        "%", "em", "ex", "cap", "ch", "ic", "rem", "lh", "rlh",
        "vw", "vh", "vi", "vb", "vmin", "vmax",
        "svw", "svh", "lvw", "lvh", "dvw", "dvh",
        "cqw", "cqh", "cqi", "cqb",
        "px", "cm", "mm", "q", "in", "pc", "pt",
        "deg"
    }};
    static constexpr std::array<std::string_view, 7> kAttrAngleTimeFreq = {{
        "grad", "rad", "turn", "s", "ms", "hz", "khz"
    }};
    for (std::string_view u : kAttrUnits) {
        if (kw == u) return true;
    }
    for (std::string_view u : kAttrAngleTimeFreq) {
        if (kw == u) return true;
    }
    return false;
}


bool validate_property_value_syntax(std::string_view syntax_in,
                                    const std::vector<Token>& tokens,
                                    bool prefers_dark);

struct RandomEvalContext {
    const std::string* property_name = nullptr;
    uint32_t auto_index = 0U;
    uint32_t early_index = 0U;
    uint32_t ri_index = 0U;
    bool in_early_subst = false;
    bool in_ident_fn = false;
    const CustomFunctionMap* custom_functions = nullptr;
    bool defer_random_eval = false;
    bool in_custom_function = false;
    bool in_unresolvable_pct_fn = false;
    bool has_rel_rgb = false;
    std::array<double, 3> rel_rgb{};
    uint64_t synthetic_elem_seed = 0ULL;
    uint32_t* fn_call_seq = nullptr;
};

inline bool is_unresolvable_pct_prop(std::string_view prop) noexcept {
    return prop == "translate" || prop == "text-indent" || prop == "flex-basis" ||
           prop == "offset-distance" || prop == "shape-margin" ||
           prop == "stroke-dasharray" || prop == "stroke-dashoffset" ||
           prop == "stroke-width" || prop == "background-position-x" ||
           prop == "background-position-y" || prop == "border-top-left-radius" ||
           prop == "border-top-right-radius" || prop == "border-bottom-left-radius" ||
           prop == "border-bottom-right-radius" || prop == "scroll-padding-top" ||
           prop == "scroll-padding-bottom" || prop == "scroll-padding-left" ||
           prop == "scroll-padding-right" || prop == "cx" || prop == "cy" ||
           prop == "rx" || prop == "ry" || prop == "x" || prop == "y";
}

inline bool is_unresolvable_pct_fn_name(std::string_view fn) noexcept {
    return fn == "translate" || fn == "translatex" || fn == "translatey" ||
           fn == "radial-gradient" || fn == "linear-gradient" || fn == "conic-gradient" ||
           fn == "repeating-radial-gradient" || fn == "repeating-linear-gradient" ||
           fn == "repeating-conic-gradient";
}



inline bool is_canonical_fixed_pct_random(const std::vector<Token>& toks, size_t fn_idx) noexcept {
    if (fn_idx >= toks.size() || toks[fn_idx].kind != TokenKind::Function ||
        ascii_lower(toks[fn_idx].text) != "random") {
        return false;
    }
    size_t k = fn_idx + 1U;
    while (k < toks.size() && toks[k].kind == TokenKind::Whitespace) ++k;
    if (k >= toks.size() || toks[k].kind != TokenKind::Ident ||
        ascii_lower(toks[k].text) != "fixed") {
        return false;
    }
    ++k;
    while (k < toks.size() && toks[k].kind == TokenKind::Whitespace) ++k;
    if (k >= toks.size() || toks[k].kind != TokenKind::Number) return false;
    ++k;
    int pct_cnt = 0;
    while (k < toks.size()) {
        while (k < toks.size() && toks[k].kind == TokenKind::Whitespace) ++k;
        if (k >= toks.size()) return false;
        if (toks[k].kind == TokenKind::RightParen) {
            return pct_cnt == 2 || pct_cnt == 3;
        }
        if (toks[k].kind != TokenKind::Comma) return false;
        ++k;
        while (k < toks.size() && toks[k].kind == TokenKind::Whitespace) ++k;
        if (k >= toks.size() || toks[k].kind != TokenKind::Percentage) return false;
        ++pct_cnt;
        ++k;
    }
    return false;
}

constexpr uint64_t kFnv1a64OffsetBasis = 14695981039346656037ULL;
constexpr uint64_t kFnv1a64Prime = 1099511628211ULL;
constexpr uint64_t kSplitMix64Inc = 0x9E3779B97F4A7C15ULL;
constexpr uint64_t kSplitMix64Mul1 = 0xBF58476D1CE4E5B9ULL;
constexpr uint64_t kSplitMix64Mul2 = 0x94D049BB133111EBULL;
constexpr double kUnitScaleInv53 = 1.0 / 9007199254740992.0;

inline bool is_arbitrary_subst_fn_name(std::string_view fn) noexcept {
    return fn == "var" || fn == "attr" || fn == "if" || fn == "inherit" ||
           fn == "ident" || fn == "random-item" || fn == "random";
}

inline uint64_t random_fnv1a_bytes(uint64_t h, std::string_view s) noexcept {
    for (unsigned char c : s) {
        h ^= static_cast<uint64_t>(c);
        h *= kFnv1a64Prime;
    }
    h ^= 0xFFULL;
    h *= kFnv1a64Prime;
    return h;
}

inline uint64_t random_fnv1a_u64(uint64_t h, uint64_t v) noexcept {
    for (unsigned s = 0U; s < 8U; ++s) {
        h ^= (v >> (s * 8U)) & 0xFFULL;
        h *= kFnv1a64Prime;
    }
    return h;
}

inline double random_splitmix64_unit(uint64_t seed) noexcept {
    uint64_t z = seed + kSplitMix64Inc;
    z = (z ^ (z >> 30U)) * kSplitMix64Mul1;
    z = (z ^ (z >> 27U)) * kSplitMix64Mul2;
    z = z ^ (z >> 31U);
    return static_cast<double>(z >> 11U) * kUnitScaleInv53;
}

bool substitute_vars_and_attr(const std::vector<Token>& in_tokens,
                              const VarMap& vars,
                              const GravityDocument* doc,
                              GravityNodeId elem,
                              bool prefers_dark,
                              size_t depth,
                              size_t max_expansions,
                              size_t& expansion_count,
                              std::unordered_set<std::string>& visiting,
                              std::vector<Token>& out_tokens,
                              const VarMap* parent_vars = nullptr,
                              const std::unordered_set<std::string>* inherited_flag_vars = nullptr,
                              const GravityCssResolveOptions* resolve_opts = nullptr,
                              std::unordered_set<std::string>* active_attrs = nullptr,
                              const GravityCssCalcContext* ident_ctx = nullptr,
                              bool* out_cycle = nullptr,
                              bool* out_attr_cycle = nullptr,
                              std::unordered_set<std::string>* out_used_vars = nullptr,
                              const PropertyRuleMap* prop_rules = nullptr,
                              RandomEvalContext* random_ctx = nullptr);


namespace {

bool tokens_have_attr_taint(const std::vector<Token>& toks) noexcept {
    for (const Token& t : toks) {
        if (t.attr_tainted) return true;
    }
    return false;
}

bool tokens_have_anim_taint(const std::vector<Token>& toks) noexcept {
    for (const Token& t : toks) {
        if (t.animation_tainted) return true;
    }
    return false;
}




std::string css_escape_ident_string(std::string_view raw) {
    if (raw.empty()) return {};
    std::string out;
    out.reserve(raw.size() + 4U);
    auto append_hex_byte = [&](unsigned char b) {
        constexpr char kHex[] = "0123456789abcdef";
        out.push_back('\\');
        if (b >= 16U) out.push_back(kHex[(b >> 4U) & 0x0FU]);
        out.push_back(kHex[b & 0x0FU]);
        out.push_back(' ');
    };
    const bool neg_start = (raw[0] == '-' && raw.size() >= 2U &&
                            ((raw[1] >= '0' && raw[1] <= '9') || raw[1] == '-'));
    for (size_t idx = 0U; idx < raw.size(); ++idx) {
        const unsigned char c = static_cast<unsigned char>(raw[idx]);
        if (c == 0U) {
            out.append("\xEF\xBF\xBD");
        } else if (c <= 0x1FU || c == 0x7FU ||
                   (idx == 0U && c >= '0' && c <= '9') ||
                   (idx == 1U && neg_start && c >= '0' && c <= '9')) {
            append_hex_byte(c);
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

std::vector<Token> strip_ws_tokens(const std::vector<Token>& toks) {
    std::vector<Token> out;
    for (const Token& t : toks) {
        if (t.kind != TokenKind::Whitespace && t.kind != TokenKind::Eof) out.push_back(t);
    }
    return out;
}


bool var_tokens_reach_cycle(const std::vector<Token>& toks,
                            const VarMap& vars,
                            std::unordered_set<std::string>& visiting,
                            std::unordered_set<std::string>& seen_check,
                            const GravityDocument* doc = nullptr,
                            GravityNodeId elem = GRAVITY_NODE_INVALID,
                            std::unordered_set<std::string>* seen_attrs = nullptr) {
    std::unordered_set<std::string> local_attrs;
    std::unordered_set<std::string>* attr_guard =
        (seen_attrs != nullptr) ? seen_attrs : &local_attrs;
    for (size_t i = 0U; i < toks.size(); ++i) {
        if (toks[i].kind != TokenKind::Function) continue;
        const std::string fn = ascii_lower(toks[i].text);
        if (fn == "var") {
            for (size_t j = i + 1U; j < toks.size(); ++j) {
                if (toks[j].kind == TokenKind::RightParen || toks[j].kind == TokenKind::Comma) break;
                if (toks[j].kind == TokenKind::Ident && toks[j].text.starts_with("--")) {
                    if (visiting.contains(toks[j].text)) return true;
                    if (seen_check.insert(toks[j].text).second) {
                        auto vit = vars.find(toks[j].text);
                        if (vit != vars.end() &&
                            var_tokens_reach_cycle(vit->second, vars, visiting, seen_check,
                                                   doc, elem, attr_guard)) {
                            return true;
                        }
                    }
                    break;
                }
            }
        } else if (fn == "attr" && doc != nullptr && elem != GRAVITY_NODE_INVALID) {
            std::string aname;
            for (size_t j = i + 1U; j < toks.size(); ++j) {
                if (toks[j].kind == TokenKind::RightParen || toks[j].kind == TokenKind::Comma) break;
                if (toks[j].kind == TokenKind::Ident) {
                    aname = toks[j].text;
                    break;
                }
            }
            if (!aname.empty() && attr_guard->insert(ascii_lower(aname)).second) {
                const size_t nattrs = gravity_dom_element_attr_count(doc, elem);
                for (size_t ai = 0U; ai < nattrs; ++ai) {
                    GravityAttrView av{};
                    if (gravity_dom_element_attr_at(doc, elem, ai, &av) &&
                        gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{aname.data(), aname.size()}) &&
                        av.value.data != nullptr && av.value.length > 0U) {
                        std::vector<Token> atoks;
                        tokenize_css(std::string_view(av.value.data, av.value.length), atoks);
                        if (var_tokens_reach_cycle(atoks, vars, visiting, seen_check,
                                                   doc, elem, attr_guard)) {
                            return true;
                        }
                        break;
                    }
                }
            }
        }
    }
    return false;
}

enum class StyleRangeKind : uint8_t {
    ZeroNum,
    Num,
    Len,
    Pct,
    Angle,
    Time,
    Res
};

struct StyleRangeVal {
    StyleRangeKind kind = StyleRangeKind::Num;
    double value = 0.0;
};

bool eval_style_range_operand(const std::vector<Token>& op_toks,
                              const VarMap& vars,
                              const GravityDocument* doc,
                              GravityNodeId elem,
                              bool prefers_dark,
                              size_t depth,
                              size_t max_expansions,
                              size_t& expansion_count,
                              std::unordered_set<std::string>& visiting,
                              const VarMap* parent_vars,
                              const std::unordered_set<std::string>* inherited_flag_vars,
                              const GravityCssResolveOptions* resolve_opts,
                              const GravityCssCalcContext* ident_ctx,
                              const GravityCssCalcContext& cctx,
                              const PropertyRuleMap* prop_rules,
                              bool* out_tainted,
                              bool* out_cycle,
                              StyleRangeVal& out_val,
                              RandomEvalContext* random_ctx = nullptr) {
    const auto trimmed = trim_ws_token_edges(op_toks);
    if (trimmed.empty()) return false;
    std::vector<Token> eval_toks;
    if (trimmed.size() == 1U && trimmed[0].kind == TokenKind::Ident && trimmed[0].text.starts_with("--")) {
        const std::string& pname = trimmed[0].text;
        if (visiting.contains(pname)) {
            if (out_cycle != nullptr) *out_cycle = true;
            return false;
        }
        auto vit = vars.find(pname);
        if (vit == vars.end()) return false;
        std::unordered_set<std::string> seen;
        seen.insert(pname);
        if (var_tokens_reach_cycle(vit->second, vars, visiting, seen, doc, elem)) {
            if (out_cycle != nullptr) *out_cycle = true;
            return false;
        }
        if (tokens_have_attr_taint(vit->second) && out_tainted != nullptr) *out_tainted = true;
        bool has_sub = false;
        for (const Token& vt : vit->second) {
            if (vt.kind == TokenKind::Function) {
                const std::string fn = ascii_lower(vt.text);
                if (is_arbitrary_subst_fn_name(fn)) {
                    has_sub = true;
                    break;
                }
            }
        }
        if (has_sub) {
            visiting.insert(pname);
            size_t exp_sub = expansion_count;
            bool sub_cyc = false;
            const bool ok = substitute_vars_and_attr(
                vit->second, vars, doc, elem, prefers_dark, depth + 1U, max_expansions, exp_sub,
                visiting, eval_toks, parent_vars, inherited_flag_vars, resolve_opts, nullptr,
                ident_ctx, &sub_cyc, nullptr, nullptr, prop_rules, random_ctx);
            visiting.erase(pname);
            if (!ok) return false;
            if (tokens_have_attr_taint(eval_toks) && out_tainted != nullptr) *out_tainted = true;
        } else {
            eval_toks = vit->second;
        }
    } else {
        std::unordered_set<std::string> seen;
        if (var_tokens_reach_cycle(trimmed, vars, visiting, seen, doc, elem)) {
            if (out_cycle != nullptr) *out_cycle = true;
            return false;
        }
        bool sub_cyc = false;
        if (!substitute_vars_and_attr(trimmed, vars, doc, elem, prefers_dark, depth + 1U,
                                      max_expansions, expansion_count, visiting, eval_toks,
                                      parent_vars, inherited_flag_vars, resolve_opts, nullptr,
                                      ident_ctx, &sub_cyc, nullptr, nullptr, prop_rules,
                                      random_ctx)) {
            return false;
        }
        if (tokens_have_attr_taint(eval_toks) && out_tainted != nullptr) *out_tainted = true;
    }
    double dv = 0.0;
    if (parse_scalar_number_ex(eval_toks, cctx, false, dv) && std::isfinite(dv)) {
        out_val = StyleRangeVal{(std::fabs(dv) < 1e-12) ? StyleRangeKind::ZeroNum : StyleRangeKind::Num, dv};
        return true;
    }
    if (evaluate_resolution_calc_dppx(eval_toks, 0U, eval_toks.size(), cctx, dv) && std::isfinite(dv)) {
        out_val = StyleRangeVal{StyleRangeKind::Res, dv};
        return true;
    }
    if (evaluate_angle_calc_deg(eval_toks, 0U, eval_toks.size(), cctx, dv) && std::isfinite(dv)) {
        out_val = StyleRangeVal{StyleRangeKind::Angle, dv};
        return true;
    }
    if (evaluate_time_calc_sec(eval_toks, 0U, eval_toks.size(), cctx, dv) && std::isfinite(dv)) {
        out_val = StyleRangeVal{StyleRangeKind::Time, dv};
        return true;
    }
    bool is_pct = false;
    if (evaluate_scalar_or_pct_calc_ex(eval_toks, 0U, eval_toks.size(), cctx, true, true, is_pct, dv) &&
        is_pct && std::isfinite(dv)) {
        out_val = StyleRangeVal{StyleRangeKind::Pct, dv};
        return true;
    }
    GravityCssLength ll{};
    if (parse_length_from_tokens(eval_toks, cctx, false, ll) && ll.unit == GRAVITY_LEN_PX &&
        std::isfinite(ll.value)) {
        out_val = StyleRangeVal{StyleRangeKind::Len, static_cast<double>(ll.value)};
        return true;
    }
    return false;
}

bool style_range_values_match(StyleRangeVal lhs, StyleRangeVal rhs, std::string_view op) noexcept {
    auto is_scalar = [](StyleRangeKind k) {
        return k == StyleRangeKind::ZeroNum || k == StyleRangeKind::Num;
    };
    auto is_zero_dim_compat = [](StyleRangeKind k) {
        return k == StyleRangeKind::Len || k == StyleRangeKind::Angle ||
               k == StyleRangeKind::Time || k == StyleRangeKind::Res;
    };
    bool compat = false;
    if (lhs.kind == rhs.kind) compat = true;
    else if (is_scalar(lhs.kind) && is_scalar(rhs.kind)) compat = true;
    else if (lhs.kind == StyleRangeKind::ZeroNum && is_zero_dim_compat(rhs.kind)) compat = true;
    else if (rhs.kind == StyleRangeKind::ZeroNum && is_zero_dim_compat(lhs.kind)) compat = true;
    if (!compat) return false;
    if (op == ">=") return lhs.value >= rhs.value;
    if (op == "<=") return lhs.value <= rhs.value;
    if (op == ">") return lhs.value > rhs.value;
    if (op == "<") return lhs.value < rhs.value;
    if (op == "=") return std::fabs(lhs.value - rhs.value) < 1e-6;
    return false;
}

bool eval_style_query_atom(const std::vector<Token>& toks,
                           const VarMap& vars,
                           const GravityDocument* doc,
                           GravityNodeId elem,
                           bool prefers_dark,
                           size_t depth,
                           size_t max_expansions,
                           size_t& expansion_count,
                           std::unordered_set<std::string>& visiting,
                           const VarMap* parent_vars,
                           const std::unordered_set<std::string>* inherited_flag_vars,
                           const GravityCssResolveOptions* resolve_opts = nullptr,
                           bool* out_tainted = nullptr,
                           bool* out_cycle = nullptr,
                           const GravityCssCalcContext* ident_ctx = nullptr,
                           const PropertyRuleMap* prop_rules = nullptr,
                           RandomEvalContext* random_ctx = nullptr) {
    const auto trimmed = trim_ws_token_edges(toks);
    if (trimmed.empty()) return false;
    for (const Token& qt : trimmed) {
        if (qt.kind == TokenKind::Delim && qt.delim == '!') return false;
    }
    /* Split on top-level ':' or range operator(s) (<, <=, >, >=, =) */
    size_t colon_pos = SIZE_MAX;
    struct RangeOpSpan {
        size_t start_idx = 0U;
        size_t end_idx = 0U;
        std::string op;
    };
    std::vector<RangeOpSpan> range_ops;
    size_t pdepth = 0U;
    for (size_t i = 0U; i < trimmed.size(); ++i) {
        if (trimmed[i].kind == TokenKind::Function || trimmed[i].kind == TokenKind::LeftParen) {
            ++pdepth;
        } else if (trimmed[i].kind == TokenKind::RightParen && pdepth > 0U) {
            --pdepth;
        } else if (trimmed[i].kind == TokenKind::Colon && pdepth == 0U) {
            colon_pos = i;
            break;
        } else if (pdepth == 0U && trimmed[i].kind == TokenKind::Delim &&
                   (trimmed[i].delim == '<' || trimmed[i].delim == '>' || trimmed[i].delim == '=')) {
            RangeOpSpan ros;
            ros.start_idx = i;
            ros.op.push_back(trimmed[i].delim);
            if ((trimmed[i].delim == '<' || trimmed[i].delim == '>') &&
                i + 1U < trimmed.size() && trimmed[i + 1U].kind == TokenKind::Delim &&
                trimmed[i + 1U].delim == '=') {
                ros.op.push_back('=');
                ros.end_idx = i + 2U;
                ++i;
            } else {
                ros.end_idx = i + 1U;
            }
            range_ops.push_back(std::move(ros));
        }
    }
    auto make_query_cctx = [&]() {
        GravityCssCalcContext cctx{};
        if (resolve_opts != nullptr) {
            cctx.viewport_width_px = resolve_opts->viewport_width_px;
            cctx.viewport_height_px = resolve_opts->viewport_height_px;
            cctx.root_font_px = resolve_opts->root_font_px;
            cctx.font_px = (ident_ctx != nullptr && ident_ctx->font_px > 0.0F)
                               ? ident_ctx->font_px
                               : resolve_opts->root_font_px;
        }
        if (doc != nullptr && elem != GRAVITY_NODE_INVALID) {
            uint32_t si = 1U, sc = 1U;
            compute_elem_sibling_pos(doc, elem, si, sc);
            cctx.sibling_index = si;
            cctx.sibling_count = sc;
        }
        return cctx;
    };
    auto resolve_custom_var_in_query = [&](const std::string& pname, std::vector<Token>& out_v,
                                           bool& out_present, bool& out_taint) -> bool {
        out_present = false;
        out_taint = false;
        if (visiting.contains(pname)) {
            if (out_cycle != nullptr) *out_cycle = true;
            return false;
        }
        auto vit = vars.find(pname);
        if (vit == vars.end()) return true;
        std::unordered_set<std::string> seen;
        seen.insert(pname);
        if (var_tokens_reach_cycle(vit->second, vars, visiting, seen, doc, elem)) {
            if (out_cycle != nullptr) *out_cycle = true;
            return false;
        }
        bool has_sub = false;
        for (const Token& vt : vit->second) {
            if (vt.kind == TokenKind::Function) {
                const std::string fn = ascii_lower(vt.text);
                if (is_arbitrary_subst_fn_name(fn)) {
                    has_sub = true;
                    break;
                }
            }
        }
        if (has_sub) {
            visiting.insert(pname);
            size_t exp_sub = expansion_count;
            bool sub_cyc = false;
            const bool ok = substitute_vars_and_attr(
                vit->second, vars, doc, elem, prefers_dark, depth + 1U, max_expansions, exp_sub,
                visiting, out_v, parent_vars, inherited_flag_vars, resolve_opts, nullptr,
                ident_ctx, &sub_cyc, nullptr, nullptr, prop_rules, random_ctx);
            visiting.erase(pname);
            if (!ok) return true;
            out_present = true;
            out_taint = tokens_have_attr_taint(out_v);
            return true;
        }
        out_v = vit->second;
        out_present = true;
        out_taint = tokens_have_attr_taint(vit->second);
        return true;
    };
    if (colon_pos == SIZE_MAX && !range_ops.empty()) {
        const GravityCssCalcContext cctx = make_query_cctx();
        std::vector<StyleRangeVal> op_vals;
        op_vals.reserve(range_ops.size() + 1U);
        size_t seg_start = 0U;
        for (size_t oi = 0U; oi <= range_ops.size(); ++oi) {
            const size_t seg_end = (oi < range_ops.size()) ? range_ops[oi].start_idx : trimmed.size();
            if (seg_end <= seg_start) return false;
            std::vector<Token> seg(trimmed.begin() + static_cast<ptrdiff_t>(seg_start),
                                   trimmed.begin() + static_cast<ptrdiff_t>(seg_end));
            StyleRangeVal rv{};
            if (!eval_style_range_operand(seg, vars, doc, elem, prefers_dark, depth, max_expansions,
                                          expansion_count, visiting, parent_vars, inherited_flag_vars,
                                          resolve_opts, ident_ctx, cctx, prop_rules, out_tainted,
                                          out_cycle, rv, random_ctx)) {
                return false;
            }
            op_vals.push_back(rv);
            if (oi < range_ops.size()) seg_start = range_ops[oi].end_idx;
        }
        for (size_t oi = 0U; oi < range_ops.size(); ++oi) {
            if (!style_range_values_match(op_vals[oi], op_vals[oi + 1U], range_ops[oi].op)) {
                return false;
            }
        }
        return true;
    }
    if (colon_pos == SIZE_MAX) {
        /* style(--var) */
        if (trimmed.size() != 1U || trimmed[0].kind != TokenKind::Ident ||
            !trimmed[0].text.starts_with("--")) {
            return false;
        }
        std::vector<Token> vtoks;
        bool present = false;
        bool vtaint = false;
        if (!resolve_custom_var_in_query(trimmed[0].text, vtoks, present, vtaint)) return false;
        if (vtaint && out_tainted != nullptr) *out_tainted = true;
        return present && !trim_ws_token_edges(vtoks).empty();
    }
    if (colon_pos == 0U) return false;
    std::vector<Token> lhs(trimmed.begin(), trimmed.begin() + static_cast<ptrdiff_t>(colon_pos));
    lhs = strip_ws_tokens(lhs);
    if (lhs.size() != 1U || lhs[0].kind != TokenKind::Ident || !lhs[0].text.starts_with("--")) {
        return false;
    }
    const std::string& prop_name = lhs[0].text;
    std::vector<Token> var_resolved;
    bool has_var = false;
    bool lhs_taint = false;
    if (!resolve_custom_var_in_query(prop_name, var_resolved, has_var, lhs_taint)) return false;
    if (lhs_taint && out_tainted != nullptr) *out_tainted = true;

    std::vector<Token> rhs(trimmed.begin() + static_cast<ptrdiff_t>(colon_pos + 1U), trimmed.end());
    rhs = trim_ws_token_edges(rhs);
    if (rhs.empty()) {
        return has_var && trim_ws_token_edges(var_resolved).empty();
    }
    std::unordered_set<std::string> rseen;
    if (var_tokens_reach_cycle(rhs, vars, visiting, rseen, doc, elem)) {
        if (out_cycle != nullptr) *out_cycle = true;
        return false;
    }
    /* Expand var()/attr()/if() in query RHS cleanly */
    std::vector<Token> rhs_exp;
    bool rhs_cyc = false;
    if (!substitute_vars_and_attr(rhs, vars, doc, elem, prefers_dark, depth + 1U, max_expansions,
                                  expansion_count, visiting, rhs_exp, parent_vars,
                                  inherited_flag_vars, resolve_opts, nullptr, ident_ctx,
                                  &rhs_cyc, nullptr, nullptr, prop_rules, random_ctx)) {
        return false;
    }
    if (out_tainted != nullptr && tokens_have_attr_taint(rhs_exp)) *out_tainted = true;
    const PropertyRule* reg_rule = nullptr;
    if (prop_rules != nullptr) {
        auto prit = prop_rules->find(prop_name);
        if (prit != prop_rules->end()) reg_rule = &prit->second;
    }
    const std::vector<Token> rhs_clean = trim_ws_token_edges(rhs_exp);
    if (rhs_clean.size() == 1U && rhs_clean[0].kind == TokenKind::Ident) {
        const std::string rkw = ascii_lower(rhs_clean[0].text);
        if (rkw == "revert" || rkw == "revert-layer" || rkw == "revert-rule") {
            return false;
        }
        if (rkw == "initial") {
            if (!has_var) return true;
            if (reg_rule != nullptr && !reg_rule->initial_value.empty()) {
                const auto ac = trim_ws_token_edges(var_resolved);
                const auto ic = trim_ws_token_edges(reg_rule->initial_value);
                return serialize_token_slice(ac, 0U, ac.size()) ==
                       serialize_token_slice(ic, 0U, ic.size());
            }
            return false;
        }
        if (rkw == "inherit") {
            if (inherited_flag_vars != nullptr && inherited_flag_vars->contains(prop_name)) {
                return true;
            }
            if (parent_vars == nullptr) return !has_var;
            auto pit = parent_vars->find(prop_name);
            if (pit == parent_vars->end()) return !has_var;
            if (!has_var) return false;
            const auto ac = trim_ws_token_edges(var_resolved);
            const auto pc = trim_ws_token_edges(pit->second);
            return serialize_token_slice(ac, 0U, ac.size()) ==
                   serialize_token_slice(pc, 0U, pc.size());
        }
        if (rkw == "unset") {
            if (inherited_flag_vars != nullptr && inherited_flag_vars->contains(prop_name)) {
                return true;
            }
            const bool is_inh = (reg_rule == nullptr || reg_rule->inherits);
            if (is_inh && parent_vars != nullptr) {
                auto pit = parent_vars->find(prop_name);
                if (pit != parent_vars->end() && has_var) {
                    const auto ac = trim_ws_token_edges(var_resolved);
                    const auto pc = trim_ws_token_edges(pit->second);
                    if (serialize_token_slice(ac, 0U, ac.size()) ==
                        serialize_token_slice(pc, 0U, pc.size())) {
                        return true;
                    }
                }
            }
            if (!has_var) return true;
            if (!is_inh && reg_rule != nullptr && !reg_rule->initial_value.empty()) {
                const auto ac = trim_ws_token_edges(var_resolved);
                const auto ic = trim_ws_token_edges(reg_rule->initial_value);
                return serialize_token_slice(ac, 0U, ac.size()) ==
                       serialize_token_slice(ic, 0U, ic.size());
            }
            return false;
        }
    }
    if (!has_var) return false;
    const auto ac = trim_ws_token_edges(var_resolved);
    if (serialize_token_slice(ac, 0U, ac.size()) ==
        serialize_token_slice(rhs_clean, 0U, rhs_clean.size())) {
        return true;
    }
    if (reg_rule == nullptr) return false;
    const std::string syn = ascii_lower(trim_ascii_ws(reg_rule->syntax));
    const GravityCssCalcContext cctx = make_query_cctx();
    if (syn == "<number>" || syn == "<integer>") {
        double lv = 0.0, rv = 0.0;
        return parse_scalar_number_ex(ac, cctx, false, lv) &&
               parse_scalar_number_ex(rhs_clean, cctx, false, rv) &&
               std::fabs(lv - rv) < 1e-6;
    }
    if (syn == "<length>" || syn == "<length-percentage>") {
        GravityCssLength ll{}, rl{};
        if (parse_length_from_tokens(ac, cctx, false, ll) && ll.unit == GRAVITY_LEN_PX &&
            parse_length_from_tokens(rhs_clean, cctx, false, rl) && rl.unit == GRAVITY_LEN_PX) {
            return std::fabs(static_cast<double>(ll.value) - static_cast<double>(rl.value)) < 1e-4;
        }
        return false;
    }
    if (syn == "<percentage>") {
        double lv = 0.0, rv = 0.0;
        bool lp = false, rp = false;
        return evaluate_scalar_or_pct_calc_ex(ac, 0U, ac.size(), cctx, true, true, lp, lv) && lp &&
               evaluate_scalar_or_pct_calc_ex(rhs_clean, 0U, rhs_clean.size(), cctx, true, true, rp, rv) &&
               rp && std::fabs(lv - rv) < 1e-6;
    }
    if (syn == "<color>") {
        GravityCssColor lc{}, rc{};
        return parse_color_with_scheme(ac, GravityCssColor{0, 0, 0, 255}, prefers_dark, lc, &cctx) &&
               parse_color_with_scheme(rhs_clean, GravityCssColor{0, 0, 0, 255}, prefers_dark, rc, &cctx) &&
               lc.r == rc.r && lc.g == rc.g && lc.b == rc.b && lc.a == rc.a;
    }
    if (syn == "<angle>") {
        double lv = 0.0, rv = 0.0;
        return evaluate_angle_calc_deg(ac, 0U, ac.size(), cctx, lv) &&
               evaluate_angle_calc_deg(rhs_clean, 0U, rhs_clean.size(), cctx, rv) &&
               std::fabs(lv - rv) < 1e-6;
    }
    if (syn == "<time>") {
        double lv = 0.0, rv = 0.0;
        return evaluate_time_calc_sec(ac, 0U, ac.size(), cctx, lv) &&
               evaluate_time_calc_sec(rhs_clean, 0U, rhs_clean.size(), cctx, rv) &&
               std::fabs(lv - rv) < 1e-6;
    }
    if (syn == "<resolution>") {
        double lv = 0.0, rv = 0.0;
        return evaluate_resolution_calc_dppx(ac, 0U, ac.size(), cctx, lv) &&
               evaluate_resolution_calc_dppx(rhs_clean, 0U, rhs_clean.size(), cctx, rv) &&
               std::fabs(lv - rv) < 1e-6;
    }
    return false;
}

bool eval_style_boolean_expr(const std::vector<Token>& toks,
                             const VarMap& vars,
                             const GravityDocument* doc,
                             GravityNodeId elem,
                             bool prefers_dark,
                             size_t depth,
                             size_t max_expansions,
                             size_t& expansion_count,
                             std::unordered_set<std::string>& visiting,
                             const VarMap* parent_vars,
                             const std::unordered_set<std::string>* inherited_flag_vars,
                             const GravityCssResolveOptions* resolve_opts = nullptr,
                             bool* out_tainted = nullptr,
                             bool* out_cycle = nullptr,
                             const GravityCssCalcContext* ident_ctx = nullptr,
                             const PropertyRuleMap* prop_rules = nullptr,
                             RandomEvalContext* random_ctx = nullptr) {
    const auto t = trim_ws_token_edges(toks);
    if (t.empty()) return false;
    std::vector<std::vector<Token>> clauses;
    std::vector<std::string> ops;
    std::vector<Token> cur;
    size_t d = 0U;
    for (size_t i = 0U; i < t.size(); ++i) {
        if (t[i].kind == TokenKind::Function || t[i].kind == TokenKind::LeftParen) {
            ++d;
            cur.push_back(t[i]);
            continue;
        }
        if (t[i].kind == TokenKind::RightParen && d > 0U) {
            --d;
            cur.push_back(t[i]);
            continue;
        }
        if (d == 0U && t[i].kind == TokenKind::Ident) {
            const std::string lw = ascii_lower(t[i].text);
            if ((lw == "and" || lw == "or") && !cur.empty()) {
                clauses.push_back(cur);
                ops.push_back(lw);
                cur.clear();
                continue;
            }
        }
        cur.push_back(t[i]);
    }
    if (!cur.empty()) clauses.push_back(cur);
    if (clauses.size() == 1U && ops.empty()) {
        const auto c = trim_ws_token_edges(clauses[0]);
        if (c.size() >= 3U && c[0].kind == TokenKind::Ident && ascii_lower(c[0].text) == "not") {
            size_t nxt = 1U;
            while (nxt < c.size() && c[nxt].kind == TokenKind::Whitespace) ++nxt;
            if (nxt < c.size() && c[nxt].kind == TokenKind::LeftParen && c.back().kind == TokenKind::RightParen) {
                std::vector<Token> inner(c.begin() + static_cast<ptrdiff_t>(nxt + 1U), c.end() - 1U);
                const bool b = eval_style_boolean_expr(inner, vars, doc, elem, prefers_dark, depth,
                                                       max_expansions, expansion_count, visiting,
                                                       parent_vars, inherited_flag_vars,
                                                       resolve_opts, out_tainted, out_cycle,
                                                       ident_ctx, prop_rules, random_ctx);
                return (out_cycle != nullptr && *out_cycle) ? false : !b;
            }
            return false;
        }
        if (c.size() >= 2U && c[0].kind == TokenKind::LeftParen && c.back().kind == TokenKind::RightParen) {
            std::vector<Token> inner(c.begin() + 1U, c.end() - 1U);
            return eval_style_boolean_expr(inner, vars, doc, elem, prefers_dark, depth,
                                           max_expansions, expansion_count, visiting,
                                           parent_vars, inherited_flag_vars,
                                           resolve_opts, out_tainted, out_cycle,
                                           ident_ctx, prop_rules, random_ctx);
        }
        return eval_style_query_atom(c, vars, doc, elem, prefers_dark, depth, max_expansions,
                                     expansion_count, visiting, parent_vars, inherited_flag_vars,
                                     resolve_opts, out_tainted, out_cycle, ident_ctx, prop_rules,
                                     random_ctx);
    }
    if (clauses.size() != ops.size() + 1U) return false;
    /* CSS Conditional / Values 5 boolean grammar: cannot mix 'and'/'or' or unparenthesized 'not'. */
    for (size_t oi = 1U; oi < ops.size(); ++oi) {
        if (ops[oi] != ops[0]) return false;
    }
    for (const auto& cl : clauses) {
        const auto ct = trim_ws_token_edges(cl);
        if (!ct.empty() && ct[0].kind == TokenKind::Ident && ascii_lower(ct[0].text) == "not") {
            return false;
        }
    }
    bool res = eval_style_boolean_expr(clauses[0], vars, doc, elem, prefers_dark, depth,
                                       max_expansions, expansion_count, visiting,
                                       parent_vars, inherited_flag_vars, resolve_opts, out_tainted,
                                       out_cycle, ident_ctx, prop_rules, random_ctx);
    if (out_cycle != nullptr && *out_cycle) return false;
    for (size_t oi = 0U; oi < ops.size(); ++oi) {
        const bool rhs_v = eval_style_boolean_expr(clauses[oi + 1U], vars, doc, elem, prefers_dark,
                                                   depth, max_expansions, expansion_count,
                                                   visiting, parent_vars, inherited_flag_vars,
                                                   resolve_opts, out_tainted, out_cycle,
                                                   ident_ctx, prop_rules, random_ctx);
        if (out_cycle != nullptr && *out_cycle) return false;
        if (ops[oi] == "and") res = res && rhs_v;
        else res = res || rhs_v;
    }
    return res;
}

bool eval_if_condition(const std::vector<Token>& cond_toks,
                       const VarMap& vars,
                       const GravityDocument* doc,
                       GravityNodeId elem,
                       bool prefers_dark,
                       size_t depth,
                       size_t max_expansions,
                       size_t& expansion_count,
                       std::unordered_set<std::string>& visiting,
                       const VarMap* parent_vars,
                       const std::unordered_set<std::string>* inherited_flag_vars,
                       const GravityCssResolveOptions* resolve_opts = nullptr,
                       bool* out_tainted = nullptr,
                       bool* out_cycle = nullptr,
                       const GravityCssCalcContext* ident_ctx = nullptr,
                       const PropertyRuleMap* prop_rules = nullptr,
                       RandomEvalContext* random_ctx = nullptr) {
    const auto c = trim_ws_token_edges(cond_toks);
    if (c.empty()) return false;
    if (c.size() == 1U && c[0].kind == TokenKind::Ident && ascii_lower(c[0].text) == "else") {
        return true;
    }
    std::vector<std::vector<Token>> clauses;
    std::vector<std::string> ops;
    std::vector<Token> cur;
    size_t d = 0U;
    for (size_t i = 0U; i < c.size(); ++i) {
        if (c[i].kind == TokenKind::Function || c[i].kind == TokenKind::LeftParen) {
            ++d;
            cur.push_back(c[i]);
            continue;
        }
        if (c[i].kind == TokenKind::RightParen && d > 0U) {
            --d;
            cur.push_back(c[i]);
            continue;
        }
        if (d == 0U && c[i].kind == TokenKind::Ident) {
            const std::string lw = ascii_lower(c[i].text);
            if ((lw == "and" || lw == "or") && !cur.empty()) {
                clauses.push_back(cur);
                ops.push_back(lw);
                cur.clear();
                continue;
            }
        }
        cur.push_back(c[i]);
    }
    if (!cur.empty()) clauses.push_back(cur);
    if (clauses.size() == 1U && ops.empty()) {
        const auto s = trim_ws_token_edges(clauses[0]);
        if (s.size() >= 3U && s[0].kind == TokenKind::Ident && ascii_lower(s[0].text) == "not") {
            size_t nxt = 1U;
            while (nxt < s.size() && s[nxt].kind == TokenKind::Whitespace) ++nxt;
            std::vector<Token> sub(s.begin() + static_cast<ptrdiff_t>(nxt), s.end());
            const bool b = eval_if_condition(sub, vars, doc, elem, prefers_dark, depth, max_expansions,
                                             expansion_count, visiting, parent_vars, inherited_flag_vars,
                                             resolve_opts, out_tainted, out_cycle, ident_ctx, prop_rules,
                                             random_ctx);
            return (out_cycle != nullptr && *out_cycle) ? false : !b;
        }
        if (s.size() >= 2U && s[0].kind == TokenKind::LeftParen && s.back().kind == TokenKind::RightParen) {
            std::vector<Token> inner(s.begin() + 1U, s.end() - 1U);
            return eval_if_condition(inner, vars, doc, elem, prefers_dark, depth, max_expansions,
                                     expansion_count, visiting, parent_vars, inherited_flag_vars,
                                     resolve_opts, out_tainted, out_cycle, ident_ctx, prop_rules,
                                     random_ctx);
        }
        if (s.size() >= 2U && s[0].kind == TokenKind::Function && s.back().kind == TokenKind::RightParen) {
            const std::string fn = ascii_lower(s[0].text);
            std::vector<Token> inner(s.begin() + 1U, s.end() - 1U);
            if (fn == "style") {
                RandomEvalContext if_rctx_storage{};
                RandomEvalContext* if_rctx = random_ctx;
                if (random_ctx != nullptr && random_ctx->defer_random_eval) {
                    if_rctx_storage = *random_ctx;
                    if_rctx_storage.defer_random_eval = false;
                    if_rctx = &if_rctx_storage;
                }
                const bool res_s = eval_style_boolean_expr(inner, vars, doc, elem, prefers_dark, depth,
                                                           max_expansions, expansion_count, visiting,
                                                           parent_vars, inherited_flag_vars, resolve_opts,
                                                           out_tainted, out_cycle, ident_ctx, prop_rules,
                                                           if_rctx);
                if (random_ctx != nullptr && if_rctx == &if_rctx_storage) {
                    random_ctx->auto_index = if_rctx_storage.auto_index;
                    random_ctx->early_index = if_rctx_storage.early_index;
                    random_ctx->ri_index = if_rctx_storage.ri_index;
                }
                return res_s;
            }
            if (fn == "supports") {
                const bool is_q = (doc != nullptr && gravity_document_quirks_mode(doc) == GRAVITY_QUIRKS_YES);
                inner.push_back(Token{TokenKind::Eof, {}, {}, 0.0, false, false, '\0'});
                return eval_supports_tokens(inner, 0U, is_q);
            }
            if (fn == "media") {
                GravityCssResolveOptions mopts =
                    (resolve_opts != nullptr) ? *resolve_opts : gravity_css_default_resolve_options();
                mopts.prefers_dark_color_scheme = prefers_dark ? 1U : 0U;
                std::string mq = trim_ascii_ws(serialize_token_slice(inner, 0U, inner.size()));
                const bool has_feat_op = std::any_of(mq.begin(), mq.end(), [](char ch) {
                    return ch == ':' || ch == '<' || ch == '>' || ch == '=';
                });
                if (has_feat_op && !mq.empty() && mq.front() != '(' &&
                    !ascii_lower(mq).starts_with("not ") &&
                    mq.find(" and ") == std::string::npos &&
                    mq.find(" or ") == std::string::npos) {
                    mq = "(" + mq + ")";
                }
                return gravity_css_eval_media_query(mq.data(), mq.size(), &mopts);
            }
        }
        return false;
    }
    if (clauses.size() != ops.size() + 1U) return false;
    bool cond_valid = true;
    auto clause_syntactically_ok = [](const std::vector<Token>& ct) -> bool {
        const auto st = trim_ws_token_edges(ct);
        if (st.empty()) return false;
        if (st.size() == 1U && st[0].kind == TokenKind::Ident && ascii_lower(st[0].text) == "invalid") {
            return false;
        }
        return true;
    };
    for (const auto& cl : clauses) {
        if (!clause_syntactically_ok(cl)) cond_valid = false;
    }
    if (!cond_valid) return false;
    bool res = eval_if_condition(clauses[0], vars, doc, elem, prefers_dark, depth, max_expansions,
                                 expansion_count, visiting, parent_vars, inherited_flag_vars,
                                 resolve_opts, out_tainted, out_cycle, ident_ctx, prop_rules,
                                 random_ctx);
    if (out_cycle != nullptr && *out_cycle) return false;
    for (size_t oi = 0U; oi < ops.size(); ++oi) {
        const bool rhs_v = eval_if_condition(clauses[oi + 1U], vars, doc, elem, prefers_dark, depth,
                                             max_expansions, expansion_count, visiting,
                                             parent_vars, inherited_flag_vars,
                                             resolve_opts, out_tainted, out_cycle, ident_ctx, prop_rules,
                                             random_ctx);
        if (out_cycle != nullptr && *out_cycle) return false;
        if (ops[oi] == "and") res = res && rhs_v;
        else res = res || rhs_v;
    }
    return res;
}


bool tokens_have_font_relative_dim(const std::vector<Token>& toks) noexcept {
    for (const Token& tk : toks) {
        if (tk.kind == TokenKind::Dimension) {
            const std::string u = ascii_lower(tk.unit);
            if (u == "em" || u == "ex" || u == "cap" || u == "ch" || u == "ic" || u == "lh") {
                return true;
            }
        }
    }
    return false;
}

bool tokens_have_viewport_relative_dim(const std::vector<Token>& toks) noexcept {
    static constexpr std::array<std::string_view, 24> kVpUnits = {{
        "vw", "vh", "vi", "vb", "vmin", "vmax",
        "svw", "svh", "svi", "svb", "svmin", "svmax",
        "lvw", "lvh", "lvi", "lvb", "lvmin", "lvmax",
        "dvw", "dvh", "dvi", "dvb", "dvmin", "dvmax"
    }};
    for (const Token& tk : toks) {
        if (tk.kind == TokenKind::Dimension) {
            const std::string u = ascii_lower(tk.unit);
            for (const std::string_view vu : kVpUnits) {
                if (u == vu) return true;
            }
        }
    }
    return false;
}

} /* namespace */


bool substitute_vars_and_attr(const std::vector<Token>& in_tokens,
                              const VarMap& vars,
                              const GravityDocument* doc,
                              GravityNodeId elem,
                              bool prefers_dark,
                              size_t depth,
                              size_t max_expansions,
                              size_t& expansion_count,
                              std::unordered_set<std::string>& visiting,
                              std::vector<Token>& out_tokens,
                              const VarMap* parent_vars,
                              const std::unordered_set<std::string>* inherited_flag_vars,
                              const GravityCssResolveOptions* resolve_opts,
                              std::unordered_set<std::string>* active_attrs,
                              const GravityCssCalcContext* ident_ctx,
                              bool* out_cycle,
                              bool* out_attr_cycle,
                              std::unordered_set<std::string>* out_used_vars,
                              const PropertyRuleMap* prop_rules,
                              RandomEvalContext* random_ctx) {
    if (depth > GRAVITY_CSS_VAR_DEPTH_LIMIT) return false;
    out_tokens.clear();
    if (out_cycle != nullptr) *out_cycle = false;
    if (out_attr_cycle != nullptr) *out_attr_cycle = false;
    std::unordered_set<std::string> local_active_attrs;
    std::unordered_set<std::string>* attrs_guard =
        (active_attrs != nullptr) ? active_attrs : &local_active_attrs;

    auto unwrap_curly_arg = [](std::vector<Token> arg) -> std::vector<Token> {
        auto trimmed = trim_ws_token_edges(arg);
        if (trimmed.size() >= 2U && trimmed.front().kind == TokenKind::LeftCurly &&
            trimmed.back().kind == TokenKind::RightCurly) {
            size_t cd = 1U;
            size_t k = 1U;
            for (; k < trimmed.size(); ++k) {
                if (trimmed[k].kind == TokenKind::LeftCurly) ++cd;
                else if (trimmed[k].kind == TokenKind::RightCurly) {
                    --cd;
                    if (cd == 0U) break;
                }
            }
            if (cd == 0U && k == trimmed.size() - 1U) {
                std::vector<Token> inner_c(trimmed.begin() + 1U, trimmed.end() - 1U);
                return trim_ws_token_edges(inner_c);
            }
        }
        return arg;
    };

    size_t cur_paren_lvl = 0U;
    std::vector<size_t> unres_fn_stack;
    for (size_t i = 0U; i < in_tokens.size(); ++i) {
        const Token& t = in_tokens[i];
        if (t.kind == TokenKind::LeftParen) {
            ++cur_paren_lvl;
            out_tokens.push_back(t);
            continue;
        }
        if (t.kind == TokenKind::RightParen) {
            if (!unres_fn_stack.empty() && unres_fn_stack.back() == cur_paren_lvl) {
                unres_fn_stack.pop_back();
            }
            if (cur_paren_lvl > 0U) --cur_paren_lvl;
            out_tokens.push_back(t);
            continue;
        }
        if (t.kind == TokenKind::Function) {
            const std::string fn = ascii_lower(t.text);
            const bool is_custom_fn =
                t.text.starts_with("--") && random_ctx != nullptr &&
                random_ctx->custom_functions != nullptr &&
                random_ctx->custom_functions->contains(t.text);
            if (!is_arbitrary_subst_fn_name(fn) && !is_custom_fn) {
                ++cur_paren_lvl;
                if (is_unresolvable_pct_fn_name(fn)) {
                    unres_fn_stack.push_back(cur_paren_lvl);
                }
                if ((fn == "rgb" || fn == "rgba") && i + 1U < in_tokens.size()) {
                    size_t pf = i + 1U;
                    while (pf < in_tokens.size() && in_tokens[pf].kind == TokenKind::Whitespace) ++pf;
                    if (pf < in_tokens.size() && in_tokens[pf].kind == TokenKind::Ident &&
                        ascii_lower(in_tokens[pf].text) == "from") {
                        size_t po = pf + 1U;
                        while (po < in_tokens.size() && in_tokens[po].kind == TokenKind::Whitespace) ++po;
                        if (po < in_tokens.size()) {
                            std::vector<Token> orig_toks;
                            if (in_tokens[po].kind == TokenKind::Function) {
                                size_t fe = po + 1U, fd = 1U;
                                while (fe < in_tokens.size() && fd > 0U) {
                                    if (in_tokens[fe].kind == TokenKind::Function ||
                                        in_tokens[fe].kind == TokenKind::LeftParen) ++fd;
                                    else if (in_tokens[fe].kind == TokenKind::RightParen) --fd;
                                    ++fe;
                                }
                                orig_toks.assign(in_tokens.begin() + static_cast<ptrdiff_t>(po),
                                                 in_tokens.begin() + static_cast<ptrdiff_t>(fe));
                            } else {
                                orig_toks.push_back(in_tokens[po]);
                            }
                            GravityCssColor oc{};
                            if (parse_color_with_scheme(orig_toks, GravityCssColor{0, 0, 0, 255},
                                                        prefers_dark, oc)) {
                                size_t fend = i + 1U, fd2 = 1U;
                                while (fend < in_tokens.size() && fd2 > 0U) {
                                    if (in_tokens[fend].kind == TokenKind::Function ||
                                        in_tokens[fend].kind == TokenKind::LeftParen) ++fd2;
                                    else if (in_tokens[fend].kind == TokenKind::RightParen) {
                                        --fd2;
                                        if (fd2 == 0U) break;
                                    }
                                    ++fend;
                                }
                                std::vector<Token> sub_in(
                                    in_tokens.begin() + static_cast<ptrdiff_t>(i + 1U),
                                    in_tokens.begin() + static_cast<ptrdiff_t>(fend));
                                RandomEvalContext rel_rctx =
                                    (random_ctx != nullptr) ? *random_ctx : RandomEvalContext{};
                                rel_rctx.has_rel_rgb = true;
                                rel_rctx.rel_rgb = {
                                    static_cast<double>(oc.r),
                                    static_cast<double>(oc.g),
                                    static_cast<double>(oc.b)
                                };
                                std::vector<Token> rel_out;
                                bool rc = false;
                                if (!substitute_vars_and_attr(
                                        sub_in, vars, doc, elem, prefers_dark, depth + 1U,
                                        max_expansions, expansion_count, visiting, rel_out,
                                        parent_vars, inherited_flag_vars, resolve_opts,
                                        attrs_guard, ident_ctx, &rc, nullptr, out_used_vars,
                                        prop_rules, &rel_rctx)) {
                                    if (rc && out_cycle != nullptr) *out_cycle = true;
                                    return false;
                                }
                                if (random_ctx != nullptr) {
                                    random_ctx->auto_index = rel_rctx.auto_index;
                                    random_ctx->early_index = rel_rctx.early_index;
                                    random_ctx->ri_index = rel_rctx.ri_index;
                                }
                                out_tokens.push_back(t);
                                for (Token& rt : rel_out) out_tokens.push_back(std::move(rt));
                                if (fend < in_tokens.size()) out_tokens.push_back(in_tokens[fend]);
                                if (cur_paren_lvl > 0U) --cur_paren_lvl;
                                i = fend;
                                continue;
                            }
                        }
                    }
                }
                out_tokens.push_back(t);
                continue;
            }
            if (++expansion_count > max_expansions) return false;
            size_t j = i + 1U;
            size_t paren_depth = 1U;
            while (j < in_tokens.size() && paren_depth > 0U) {
                if (in_tokens[j].kind == TokenKind::Function ||
                    in_tokens[j].kind == TokenKind::LeftParen) {
                    ++paren_depth;
                } else if (in_tokens[j].kind == TokenKind::RightParen) {
                    --paren_depth;
                    if (paren_depth == 0U) break;
                }
                ++j;
            }
            if (paren_depth != 0U && !(depth == 0U && attrs_guard->empty())) return false;

            std::vector<Token> inner(in_tokens.begin() + static_cast<ptrdiff_t>(i + 1U),
                                     in_tokens.begin() + static_cast<ptrdiff_t>(j));
            if (is_custom_fn) {
                const auto fit = random_ctx->custom_functions->find(t.text);
                if (fit == random_ctx->custom_functions->end()) return false;
                const CustomFunctionRule& fn_rule = fit->second;
                const std::string fn_visit_key = std::string("@fn:") + fn_rule.name;
                if (visiting.contains(fn_visit_key)) {
                    if (out_cycle != nullptr) *out_cycle = true;
                    return false;
                }
                std::vector<std::vector<Token>> call_args;
                std::vector<Token> cur_arg;
                size_t bd_c = 0U;
                for (const Token& ct : inner) {
                    if (ct.kind == TokenKind::Function || ct.kind == TokenKind::LeftParen ||
                        ct.kind == TokenKind::LeftSquare || ct.kind == TokenKind::LeftCurly) {
                        ++bd_c;
                    } else if ((ct.kind == TokenKind::RightParen ||
                                ct.kind == TokenKind::RightSquare ||
                                ct.kind == TokenKind::RightCurly) && bd_c > 0U) {
                        --bd_c;
                    } else if (bd_c == 0U && ct.kind == TokenKind::Comma) {
                        call_args.push_back(std::move(cur_arg));
                        cur_arg.clear();
                        continue;
                    }
                    cur_arg.push_back(ct);
                }
                call_args.push_back(std::move(cur_arg));

                uint32_t local_seq_fallback = 0U;
                uint32_t* seq_ptr = (random_ctx->fn_call_seq != nullptr)
                                        ? random_ctx->fn_call_seq
                                        : &local_seq_fallback;
                const uint32_t inv_seq = ++(*seq_ptr);
                uint64_t inv_seed = kFnv1a64OffsetBasis;
                inv_seed = random_fnv1a_bytes(inv_seed, "fninv");
                inv_seed = random_fnv1a_u64(
                    inv_seed, (random_ctx->synthetic_elem_seed != 0ULL)
                                  ? random_ctx->synthetic_elem_seed
                                  : static_cast<uint64_t>(elem));
                if (random_ctx->property_name != nullptr) {
                    inv_seed = random_fnv1a_bytes(inv_seed, *random_ctx->property_name);
                }
                inv_seed = random_fnv1a_bytes(inv_seed, fn_rule.name);
                inv_seed = random_fnv1a_u64(inv_seed, static_cast<uint64_t>(inv_seq));
                if (inv_seed == 0ULL) inv_seed = 1ULL;

                VarMap fn_vars = vars;
                std::unordered_map<std::string, bool> typed_params;
                std::unordered_set<std::string> fn_visiting;
                fn_visiting.insert(fn_visit_key);
                for (const std::string& vk : visiting) {
                    if (vk.starts_with("@fn:")) fn_visiting.insert(vk);
                }

                RandomEvalContext defer_rctx{};
                defer_rctx.property_name = random_ctx->property_name;
                defer_rctx.custom_functions = random_ctx->custom_functions;
                defer_rctx.defer_random_eval = true;
                defer_rctx.in_custom_function = true;
                defer_rctx.synthetic_elem_seed = random_ctx->synthetic_elem_seed;
                defer_rctx.fn_call_seq = seq_ptr;

                for (size_t pi = 0U; pi < fn_rule.params.size(); ++pi) {
                    const CustomFunctionParam& param = fn_rule.params[pi];
                    typed_params[param.name] = param.is_typed;
                    const bool has_passed =
                        (pi < call_args.size() && !trim_ws_token_edges(call_args[pi]).empty());
                    if (has_passed) {
                        std::vector<Token> arg_exp;
                        bool arg_cyc = false;
                        if (!substitute_vars_and_attr(call_args[pi], vars, doc, elem, prefers_dark,
                                                      depth + 1U, max_expansions, expansion_count,
                                                      visiting, arg_exp, parent_vars,
                                                      inherited_flag_vars, resolve_opts, attrs_guard,
                                                      ident_ctx, &arg_cyc, nullptr, out_used_vars,
                                                      prop_rules, random_ctx)) {
                            if (arg_cyc && out_cycle != nullptr) *out_cycle = true;
                            return false;
                        }
                        fn_vars[param.name] = trim_ws_token_edges(std::move(arg_exp));
                    } else if (!param.default_tokens.empty()) {
                        std::vector<Token> def_exp;
                        bool def_cyc = false;
                        if (param.is_typed) {
                            const std::string p_scope_name = fn_rule.name + ":" + param.name;
                            RandomEvalContext p_rctx{};
                            p_rctx.property_name = &p_scope_name;
                            p_rctx.custom_functions = random_ctx->custom_functions;
                            p_rctx.defer_random_eval = false;
                            p_rctx.in_custom_function = true;
                            p_rctx.synthetic_elem_seed = inv_seed;
                            p_rctx.fn_call_seq = seq_ptr;
                            if (!substitute_vars_and_attr(
                                    param.default_tokens, fn_vars, doc, elem, prefers_dark,
                                    depth + 1U, max_expansions, expansion_count, fn_visiting,
                                    def_exp, parent_vars, inherited_flag_vars, resolve_opts,
                                    attrs_guard, ident_ctx, &def_cyc, nullptr, out_used_vars,
                                    prop_rules, &p_rctx)) {
                                if (def_cyc && out_cycle != nullptr) *out_cycle = true;
                                return false;
                            }
                        } else {
                            if (!substitute_vars_and_attr(
                                    param.default_tokens, fn_vars, doc, elem, prefers_dark,
                                    depth + 1U, max_expansions, expansion_count, fn_visiting,
                                    def_exp, parent_vars, inherited_flag_vars, resolve_opts,
                                    attrs_guard, ident_ctx, &def_cyc, nullptr, out_used_vars,
                                    prop_rules, &defer_rctx)) {
                                if (def_cyc && out_cycle != nullptr) *out_cycle = true;
                                return false;
                            }
                        }
                        fn_vars[param.name] = trim_ws_token_edges(std::move(def_exp));
                    } else {
                        return false;
                    }
                }

                for (const auto& [loc_name, loc_tokens] : fn_rule.locals) {
                    const auto tpit = typed_params.find(loc_name);
                    const bool is_typed_override = (tpit != typed_params.end() && tpit->second);
                    std::vector<Token> loc_exp;
                    bool loc_cyc = false;
                    if (is_typed_override) {
                        const std::string l_scope_name = fn_rule.name + ":" + loc_name;
                        RandomEvalContext l_rctx{};
                        l_rctx.property_name = &l_scope_name;
                        l_rctx.custom_functions = random_ctx->custom_functions;
                        l_rctx.defer_random_eval = false;
                        l_rctx.in_custom_function = true;
                        l_rctx.synthetic_elem_seed = inv_seed;
                        l_rctx.fn_call_seq = seq_ptr;
                        if (!substitute_vars_and_attr(
                                loc_tokens, fn_vars, doc, elem, prefers_dark, depth + 1U,
                                max_expansions, expansion_count, fn_visiting, loc_exp, parent_vars,
                                inherited_flag_vars, resolve_opts, attrs_guard, ident_ctx, &loc_cyc,
                                nullptr, out_used_vars, prop_rules, &l_rctx)) {
                            if (loc_cyc && out_cycle != nullptr) *out_cycle = true;
                            return false;
                        }
                    } else {
                        if (!substitute_vars_and_attr(
                                loc_tokens, fn_vars, doc, elem, prefers_dark, depth + 1U,
                                max_expansions, expansion_count, fn_visiting, loc_exp, parent_vars,
                                inherited_flag_vars, resolve_opts, attrs_guard, ident_ctx, &loc_cyc,
                                nullptr, out_used_vars, prop_rules, &defer_rctx)) {
                            if (loc_cyc && out_cycle != nullptr) *out_cycle = true;
                            return false;
                        }
                    }
                    fn_vars[loc_name] = trim_ws_token_edges(std::move(loc_exp));
                }

                std::vector<Token> phase1_out;
                bool p1_cyc = false;
                if (!substitute_vars_and_attr(fn_rule.result_tokens, fn_vars, doc, elem,
                                              prefers_dark, depth + 1U, max_expansions,
                                              expansion_count, fn_visiting, phase1_out, parent_vars,
                                              inherited_flag_vars, resolve_opts, attrs_guard,
                                              ident_ctx, &p1_cyc, nullptr, out_used_vars,
                                              prop_rules, &defer_rctx)) {
                    if (p1_cyc && out_cycle != nullptr) *out_cycle = true;
                    return false;
                }

                std::vector<Token> final_out;
                if (fn_rule.has_return_type) {
                    const std::string res_scope_name = fn_rule.name + ":result";
                    RandomEvalContext res_rctx{};
                    res_rctx.property_name = &res_scope_name;
                    res_rctx.custom_functions = random_ctx->custom_functions;
                    res_rctx.defer_random_eval = false;
                    res_rctx.in_custom_function = true;
                    res_rctx.synthetic_elem_seed = inv_seed;
                    res_rctx.fn_call_seq = seq_ptr;
                    bool p2_cyc = false;
                    if (!substitute_vars_and_attr(phase1_out, fn_vars, doc, elem, prefers_dark,
                                                  depth + 1U, max_expansions, expansion_count,
                                                  fn_visiting, final_out, parent_vars,
                                                  inherited_flag_vars, resolve_opts, attrs_guard,
                                                  ident_ctx, &p2_cyc, nullptr, out_used_vars,
                                                  prop_rules, &res_rctx)) {
                        if (p2_cyc && out_cycle != nullptr) *out_cycle = true;
                        return false;
                    }
                } else if (random_ctx->defer_random_eval) {
                    final_out = std::move(phase1_out);
                } else {
                    bool p2_cyc = false;
                    if (!substitute_vars_and_attr(phase1_out, fn_vars, doc, elem, prefers_dark,
                                                  depth + 1U, max_expansions, expansion_count,
                                                  fn_visiting, final_out, parent_vars,
                                                  inherited_flag_vars, resolve_opts, attrs_guard,
                                                  ident_ctx, &p2_cyc, nullptr, out_used_vars,
                                                  prop_rules, random_ctx)) {
                        if (p2_cyc && out_cycle != nullptr) *out_cycle = true;
                        return false;
                    }
                }
                final_out = trim_ws_token_edges(std::move(final_out));
                for (Token& ft : final_out) out_tokens.push_back(std::move(ft));
                i = j;
                continue;
            }
            if (fn == "ident") {
                std::vector<Token> exp_inner;
                bool sub_cyc = false;
                RandomEvalContext id_rctx = (random_ctx != nullptr) ? *random_ctx : RandomEvalContext{};
                id_rctx.in_early_subst = true;
                id_rctx.in_ident_fn = true;
                if (!substitute_vars_and_attr(inner, vars, doc, elem, prefers_dark, depth + 1U,
                                              max_expansions, expansion_count, visiting, exp_inner,
                                              parent_vars, inherited_flag_vars, resolve_opts,
                                              attrs_guard, ident_ctx, &sub_cyc, nullptr,
                                              out_used_vars, prop_rules, &id_rctx)) {
                    if (sub_cyc && out_cycle != nullptr) *out_cycle = true;
                    return false;
                }
                if (random_ctx != nullptr) {
                    random_ctx->auto_index = id_rctx.auto_index;
                    random_ctx->early_index = id_rctx.early_index;
                    random_ctx->ri_index = id_rctx.ri_index;
                }
                const bool any_attr = tokens_have_attr_taint(exp_inner);
                const bool any_anim = tokens_have_anim_taint(exp_inner);
                GravityCssCalcContext icctx{};
                if (ident_ctx != nullptr) {
                    icctx = *ident_ctx;
                } else {
                    if (resolve_opts != nullptr) {
                        icctx.viewport_width_px = resolve_opts->viewport_width_px;
                        icctx.viewport_height_px = resolve_opts->viewport_height_px;
                        icctx.root_font_px = resolve_opts->root_font_px;
                        icctx.font_px = resolve_opts->root_font_px;
                    }
                    if (doc != nullptr && elem != GRAVITY_NODE_INVALID) {
                        uint32_t s_idx = 1U, s_cnt = 1U;
                        compute_elem_sibling_pos(doc, elem, s_idx, s_cnt);
                        icctx.sibling_index = s_idx;
                        icctx.sibling_count = s_cnt;
                    }
                }
                std::string combined;
                bool valid_ident_args = false;
                for (size_t k = 0U; k < exp_inner.size(); ++k) {
                    const Token& tk = exp_inner[k];
                    if (tk.kind == TokenKind::Whitespace || tk.kind == TokenKind::Eof) continue;
                    if (tk.kind == TokenKind::String || tk.kind == TokenKind::Ident) {
                        combined.append(tk.text);
                        valid_ident_args = true;
                    } else if (tk.kind == TokenKind::Number && tk.number_is_int) {
                        combined.append(std::to_string(static_cast<long long>(std::llround(tk.number_value))));
                        valid_ident_args = true;
                    } else if (tk.kind == TokenKind::Function &&
                               is_css_math_function_name(ascii_lower(tk.text))) {
                        size_t mp = 1U;
                        size_t m_end = k + 1U;
                        while (m_end < exp_inner.size() && mp > 0U) {
                            if (exp_inner[m_end].kind == TokenKind::Function ||
                                exp_inner[m_end].kind == TokenKind::LeftParen) {
                                ++mp;
                            } else if (exp_inner[m_end].kind == TokenKind::RightParen) {
                                --mp;
                                if (mp == 0U) break;
                            }
                            ++m_end;
                        }
                        if (mp != 0U) return false;
                        std::vector<Token> mslice(exp_inner.begin() + static_cast<ptrdiff_t>(k),
                                                  exp_inner.begin() + static_cast<ptrdiff_t>(m_end + 1U));
                        double mv = 0.0;
                        if (!parse_scalar_number_ex(mslice, icctx, false, mv) ||
                            !std::isfinite(mv) ||
                            std::abs(mv - std::round(mv)) > kCssIntTolerance) {
                            return false;
                        }
                        combined.append(std::to_string(static_cast<long long>(std::llround(mv))));
                        valid_ident_args = true;
                        k = m_end;
                    } else {
                        return false;
                    }
                }
                if (!valid_ident_args || combined.empty()) return false;
                const std::string escaped = css_escape_ident_string(combined);
                Token itok{TokenKind::Ident, escaped, {}, 0.0, false, false, '\0', any_attr, any_anim};
                out_tokens.push_back(std::move(itok));
                i = j;
                continue;
            }
            if (fn == "random-item" || fn == "random") {
                if (random_ctx != nullptr && random_ctx->defer_random_eval &&
                    (fn == "random" || random_ctx->in_custom_function)) {
                    std::vector<Token> exp_inner;
                    bool r_cyc = false;
                    if (!substitute_vars_and_attr(inner, vars, doc, elem, prefers_dark,
                                                  depth + 1U, max_expansions, expansion_count,
                                                  visiting, exp_inner, parent_vars,
                                                  inherited_flag_vars, resolve_opts, attrs_guard,
                                                  ident_ctx, &r_cyc, nullptr, out_used_vars,
                                                  prop_rules, random_ctx)) {
                        if (r_cyc && out_cycle != nullptr) *out_cycle = true;
                        return false;
                    }
                    out_tokens.push_back(t);
                    for (Token& et : exp_inner) out_tokens.push_back(std::move(et));
                    if (j < in_tokens.size()) out_tokens.push_back(in_tokens[j]);
                    i = j;
                    continue;
                }
                /* CSS Values 5 #funcdef-random-item & #random: shared <random-key> evaluation. */
                std::vector<std::vector<Token>> r_args;
                std::vector<Token> cur_a;
                size_t bd_r = 0U;
                for (const Token& rt : inner) {
                    if (rt.kind == TokenKind::Function || rt.kind == TokenKind::LeftParen ||
                        rt.kind == TokenKind::LeftSquare || rt.kind == TokenKind::LeftCurly) {
                        ++bd_r;
                    } else if ((rt.kind == TokenKind::RightParen ||
                                rt.kind == TokenKind::RightSquare ||
                                rt.kind == TokenKind::RightCurly) && bd_r > 0U) {
                        --bd_r;
                    } else if (bd_r == 0U && rt.kind == TokenKind::Comma) {
                        r_args.push_back(std::move(cur_a));
                        cur_a.clear();
                        continue;
                    }
                    cur_a.push_back(rt);
                }
                r_args.push_back(std::move(cur_a));
                if (r_args.size() < 2U) return false;

                auto eval_random_key_toks = [&](const std::vector<Token>& ktoks,
                                                std::string_view auto_tag,
                                                double& out_unit) -> bool {
                    if (ktoks.empty()) return false;
                    if (ktoks[0].kind == TokenKind::Ident && ascii_lower(ktoks[0].text) == "fixed") {
                        std::vector<Token> num_toks(ktoks.begin() + 1U, ktoks.end());
                        num_toks = trim_ws_token_edges(num_toks);
                        if (num_toks.empty()) return false;
                        GravityCssCalcContext rcctx = (ident_ctx != nullptr)
                                                          ? *ident_ctx
                                                          : GravityCssCalcContext{};
                        double fv = 0.0;
                        if (!parse_scalar_number_ex(num_toks, rcctx, false, fv) ||
                            !std::isfinite(fv)) {
                            return false;
                        }
        if (std::isfinite(fv)) {
            constexpr double kRandomBaseMaxExclusive = 0.9999;
            out_unit = std::clamp(fv, 0.0, kRandomBaseMaxExclusive);
            return true;
        }
        return false;
                    }
                    bool has_auto = false;
                    bool has_elem_scoped = false;
                    bool has_prop_scoped = false;
                    bool has_idx_scoped = false;
                    bool has_dashed = false;
                    bool has_ua_ident = false;
                    std::string dashed_name;
                    std::string ua_ident_name;
                    for (const Token& kt : ktoks) {
                        if (kt.kind == TokenKind::Whitespace) continue;
                        if (kt.kind != TokenKind::Ident) return false;
                        if (kt.text.starts_with("--")) {
                            if (has_dashed) return false;
                            has_dashed = true;
                            dashed_name = kt.text;
                        } else if (kt.text.starts_with("ua-")) {
                            if (has_ua_ident) return false;
                            has_ua_ident = true;
                            ua_ident_name = kt.text;
                        } else {
                            const std::string kw = ascii_lower(kt.text);
                            if (kw == "auto") {
                                if (has_auto) return false;
                                has_auto = true;
                            } else if (kw == "element-scoped") {
                                if (has_elem_scoped) return false;
                                has_elem_scoped = true;
                            } else if (kw == "property-scoped") {
                                if (has_prop_scoped) return false;
                                has_prop_scoped = true;
                            } else if (kw == "property-index-scoped") {
                                if (has_idx_scoped) return false;
                                has_idx_scoped = true;
                            } else {
                                return false;
                            }
                        }
                    }
                    if (has_auto &&
                        (has_dashed || has_ua_ident || has_elem_scoped || has_prop_scoped || has_idx_scoped)) {
                        return false;
                    }
                    const bool use_elem = has_auto || has_elem_scoped ||
                                          (!has_dashed && !has_ua_ident && !has_prop_scoped && !has_idx_scoped);
                    const bool is_early = (random_ctx != nullptr && random_ctx->in_early_subst);
                    const bool is_ri = (auto_tag == "ri");
                    const bool has_prop_ref =
                        random_ctx != nullptr && random_ctx->property_name != nullptr;
                    std::string resolved_ua_name;
                    if (has_ua_ident) {
                        resolved_ua_name = ua_ident_name;
                    } else if ((has_auto || has_idx_scoped) && has_prop_ref) {
                        uint32_t next_idx = 1U;
                        resolved_ua_name = "ua-";
                        if (is_ri) {
                            next_idx = ++random_ctx->ri_index;
                            resolved_ua_name.append("ri-");
                        } else if (is_early) {
                            next_idx = ++random_ctx->early_index;
                            ++random_ctx->auto_index;
                            resolved_ua_name.append("early-");
                        } else {
                            next_idx = ++random_ctx->auto_index;
                        }
                        resolved_ua_name.append(*random_ctx->property_name);
                        resolved_ua_name.push_back('-');
                        resolved_ua_name.append(std::to_string(next_idx));
                    } else if (has_prop_scoped && has_prop_ref) {
                        resolved_ua_name = is_early ? "ua-early-" : "ua-";
                        resolved_ua_name.append(*random_ctx->property_name);
                    }
                    uint64_t seed = kFnv1a64OffsetBasis;
                    if (has_dashed) {
                        seed = random_fnv1a_bytes(seed, "id");
                        seed = random_fnv1a_bytes(seed, dashed_name);
                        if (!resolved_ua_name.empty()) {
                            seed = random_fnv1a_bytes(seed, "ua");
                            seed = random_fnv1a_bytes(seed, resolved_ua_name);
                        }
                    } else if (!resolved_ua_name.empty()) {
                        seed = random_fnv1a_bytes(seed, "id");
                        seed = random_fnv1a_bytes(seed, resolved_ua_name);
                    } else if (has_auto) {
                        seed = random_fnv1a_bytes(seed, auto_tag);
                    }
                    if (use_elem) {
                        seed = random_fnv1a_bytes(seed, "el");
                        const uint64_t el_seed =
                            (random_ctx != nullptr && random_ctx->synthetic_elem_seed != 0ULL)
                                ? random_ctx->synthetic_elem_seed
                                : static_cast<uint64_t>(elem);
                        seed = random_fnv1a_u64(seed, el_seed);
                    }
                    out_unit = random_splitmix64_unit(seed);
                    return true;
                };

                if (fn == "random-item") {
                    std::vector<Token> exp_key;
                    bool key_cyc = false;
                    if (!substitute_vars_and_attr(r_args[0], vars, doc, elem, prefers_dark,
                                                  depth + 1U, max_expansions, expansion_count,
                                                  visiting, exp_key, parent_vars,
                                                  inherited_flag_vars, resolve_opts, attrs_guard,
                                                  ident_ctx, &key_cyc, nullptr, out_used_vars,
                                                  prop_rules, random_ctx)) {
                        if (key_cyc && out_cycle != nullptr) *out_cycle = true;
                        return false;
                    }
                    double unit_val = 0.0;
                    if (!eval_random_key_toks(trim_ws_token_edges(exp_key), "ri", unit_val)) {
                        return false;
                    }
                    const size_t item_count = r_args.size() - 1U;
                    size_t pick =
                        static_cast<size_t>(std::floor(unit_val * static_cast<double>(item_count)));
                    if (pick >= item_count) pick = item_count - 1U;
                    std::vector<Token> chosen =
                        trim_ws_token_edges(unwrap_curly_arg(std::move(r_args[1U + pick])));
                    if (chosen.empty()) return false;

                    std::vector<Token> exp_chosen;
                    bool ch_cyc = false;
                    bool ch_attr_cyc = false;
                    if (!substitute_vars_and_attr(chosen, vars, doc, elem, prefers_dark,
                                                  depth + 1U, max_expansions, expansion_count,
                                                  visiting, exp_chosen, parent_vars,
                                                  inherited_flag_vars, resolve_opts, attrs_guard,
                                                  ident_ctx, &ch_cyc, &ch_attr_cyc, out_used_vars,
                                                  prop_rules, random_ctx)) {
                        if (ch_cyc && out_cycle != nullptr) *out_cycle = true;
                        if (ch_attr_cyc && out_attr_cycle != nullptr) *out_attr_cycle = true;
                        return false;
                    }
                    exp_chosen = trim_ws_token_edges(std::move(exp_chosen));
                    for (Token& et : exp_chosen) out_tokens.push_back(std::move(et));
                    i = j;
                    continue;
                }

                /* fn == "random": random( <random-key>? , <min>, <max> [, <step>] ) */
                std::vector<Token> exp_a0;
                bool a0_cyc = false;
                if (!substitute_vars_and_attr(r_args[0], vars, doc, elem, prefers_dark,
                                              depth + 1U, max_expansions, expansion_count,
                                              visiting, exp_a0, parent_vars,
                                              inherited_flag_vars, resolve_opts, attrs_guard,
                                              ident_ctx, &a0_cyc, nullptr, out_used_vars,
                                              prop_rules, random_ctx)) {
                    if (a0_cyc && out_cycle != nullptr) *out_cycle = true;
                    return false;
                }
                const auto a0_trim = trim_ws_token_edges(exp_a0);
                size_t val_start = 0U;
                double unit_val = 0.0;
                bool has_explicit_key = false;
                if (!a0_trim.empty() && a0_trim[0].kind == TokenKind::Ident) {
                    const std::string lw0 = ascii_lower(a0_trim[0].text);
                    if (lw0 == "fixed" || lw0 == "auto" || lw0 == "element-scoped" ||
                        lw0 == "property-scoped" || lw0 == "property-index-scoped" ||
                        a0_trim[0].text.starts_with("--") || a0_trim[0].text.starts_with("ua-")) {
                        has_explicit_key = true;
                        val_start = 1U;
                    }
                }
                if (has_explicit_key) {
                    if (r_args.size() < 3U || r_args.size() > 4U) return false;
                    if (!eval_random_key_toks(a0_trim, "rn", unit_val)) return false;
                } else {
                    if (r_args.size() < 2U || r_args.size() > 3U) return false;
                    const std::vector<Token> auto_key = {Token{TokenKind::Ident, "auto"}};
                    if (!eval_random_key_toks(auto_key, "rn", unit_val)) return false;
                }

                auto subst_arg = [&](size_t idx, std::vector<Token>& out_t) -> bool {
                    if (idx == 0U && !has_explicit_key) {
                        out_t = a0_trim;
                    } else {
                        bool sc = false;
                        if (!substitute_vars_and_attr(r_args[idx], vars, doc, elem, prefers_dark,
                                                      depth + 1U, max_expansions, expansion_count,
                                                      visiting, out_t, parent_vars,
                                                      inherited_flag_vars, resolve_opts, attrs_guard,
                                                      ident_ctx, &sc, nullptr, out_used_vars,
                                                      prop_rules, random_ctx)) {
                            if (sc && out_cycle != nullptr) *out_cycle = true;
                            return false;
                        }
                        out_t = trim_ws_token_edges(std::move(out_t));
                    }
                    if (random_ctx != nullptr && random_ctx->has_rel_rgb) {
                        for (Token& tk : out_t) {
                            if (tk.kind == TokenKind::Ident) {
                                const std::string lw = ascii_lower(tk.text);
                                double ch_v = 0.0;
                                bool hit = true;
                                if (lw == "r") ch_v = random_ctx->rel_rgb[0];
                                else if (lw == "g") ch_v = random_ctx->rel_rgb[1];
                                else if (lw == "b") ch_v = random_ctx->rel_rgb[2];
                                else hit = false;
                                if (hit) {
                                    tk = Token{TokenKind::Number,
                                               std::to_string(static_cast<long long>(std::llround(ch_v))),
                                               {}, ch_v, true, false, '\0'};
                                }
                            }
                        }
                    }
                    return !out_t.empty();
                };
                std::vector<Token> min_t, max_t, step_t;
                if (!subst_arg(val_start, min_t) || !subst_arg(val_start + 1U, max_t)) {
                    return false;
                }
                const bool has_step = (val_start + 2U < r_args.size());
                if (has_step && !subst_arg(val_start + 2U, step_t)) return false;

                GravityCssCalcContext rcctx = (ident_ctx != nullptr)
                                                  ? *ident_ctx
                                                  : GravityCssCalcContext{};
                auto eval_rand_range = [](double mn, double mx, double st, bool use_st,
                                          double u) -> double {
                    if (std::isnan(mn) || std::isnan(mx) || (use_st && std::isnan(st))) {
                        return std::numeric_limits<double>::quiet_NaN();
                    }
                    if (std::isinf(mn) && mn > 0.0) return mn;
                    if (std::isinf(mx) && mx > 0.0) {
                        return std::numeric_limits<double>::quiet_NaN();
                    }
                    if (mx <= mn) return mn;
                    if (use_st && std::isinf(st) && st > 0.0) return mn;
                    const double span = mx - mn;
                    if (use_st && st > 0.0 && std::isfinite(st)) {
                        const double nsteps = std::floor(span / st);
                        double k = std::floor(u * (nsteps + 1.0));
                        if (k > nsteps) k = nsteps;
                        return mn + k * st;
                    }
                    return mn + u * span;
                };
                auto fmt_rand_num = [](double v) -> std::string {
                    if (std::isnan(v)) return "NaN";
                    if (std::isinf(v)) return (v > 0.0) ? "infinity" : "-infinity";
                    if (std::abs(v - std::round(v)) < 1e-9 && std::abs(v) < 1e15) {
                        return std::to_string(static_cast<long long>(std::llround(v)));
                    }
                    char buf[64];
                    std::snprintf(buf, sizeof(buf), "%.6g", v);
                    return std::string(buf);
                };

                double mn_n = 0.0, mx_n = 0.0, st_n = 0.0;
                if (parse_scalar_number_ex(min_t, rcctx, true, mn_n) &&
                    parse_scalar_number_ex(max_t, rcctx, true, mx_n) &&
                    (!has_step || parse_scalar_number_ex(step_t, rcctx, true, st_n))) {
                    double rv = eval_rand_range(mn_n, mx_n, st_n, has_step, unit_val);
                    if (std::isfinite(rv) && random_ctx != nullptr && random_ctx->in_ident_fn) {
                        rv = std::round(rv);
                    }
                    if (!std::isfinite(rv)) {
                        out_tokens.push_back(Token{TokenKind::Function, "calc", {}, 0.0, false, false, '\0'});
                        out_tokens.push_back(Token{TokenKind::Ident, fmt_rand_num(rv), {}, rv, false, false, '\0'});
                        out_tokens.push_back(Token{TokenKind::RightParen, ")", {}, 0.0, false, false, '\0'});
                    } else {
                        out_tokens.push_back(
                            Token{TokenKind::Number, fmt_rand_num(rv), {}, rv,
                                  std::abs(rv - std::round(rv)) < 1e-9, false, '\0'});
                    }
                    i = j;
                    continue;
                }
                GravityCssLength mn_l{}, mx_l{}, st_l{};
                const bool ok_mn_l = parse_length_from_tokens(min_t, rcctx, false, mn_l);
                const bool ok_mx_l = parse_length_from_tokens(max_t, rcctx, false, mx_l);
                const bool ok_st_l = !has_step || parse_length_from_tokens(step_t, rcctx, false, st_l);
                if (ok_mn_l && ok_mx_l && ok_st_l &&
                    random_ctx != nullptr && random_ctx->property_name != nullptr &&
                    *random_ctx->property_name == "font-size" &&
                    mn_l.unit != mx_l.unit && rcctx.font_px > 0.0F) {
                    auto to_px = [&](GravityCssLength& l) {
                        if (l.unit == GRAVITY_LEN_PERCENT) {
                            l.value = (l.value / 100.0F) * rcctx.font_px;
                            l.unit = GRAVITY_LEN_PX;
                        }
                    };
                    to_px(mn_l);
                    to_px(mx_l);
                    if (has_step) to_px(st_l);
                }
                if (ok_mn_l && ok_mx_l && ok_st_l &&
                    mn_l.unit == mx_l.unit &&
                    (!has_step || st_l.unit == mn_l.unit)) {
                    const bool preserve_fixed_pct =
                        (mn_l.unit == GRAVITY_LEN_PERCENT) &&
                        (!unres_fn_stack.empty() ||
                         (random_ctx != nullptr &&
                          (random_ctx->in_unresolvable_pct_fn ||
                           (random_ctx->property_name != nullptr &&
                            is_unresolvable_pct_prop(*random_ctx->property_name)))));
                    if (preserve_fixed_pct) {
                        auto fmt_fixed_unit = [](double u) -> std::string {
                            if (u <= 0.0) return "0";
                            if (u >= 1.0) return "1";
                            char buf[64];
                            std::snprintf(buf, sizeof(buf), "%.6f", u);
                            std::string s(buf);
                            while (s.size() > 3U && s.back() == '0') s.pop_back();
                            return s;
                        };
                        const std::string u_str = fmt_fixed_unit(unit_val);
                        const std::string mn_s = fmt_rand_num(static_cast<double>(mn_l.value));
                        const std::string mx_s = fmt_rand_num(static_cast<double>(mx_l.value));
                        out_tokens.push_back(Token{TokenKind::Function, "random", {}, 0.0, false, false, '\0'});
                        out_tokens.push_back(Token{TokenKind::Ident, "fixed", {}, 0.0, false, false, '\0'});
                        out_tokens.push_back(Token{TokenKind::Whitespace, " ", {}, 0.0, false, false, '\0'});
                        out_tokens.push_back(Token{TokenKind::Number, u_str, {}, unit_val, false, false, '\0'});
                        out_tokens.push_back(Token{TokenKind::Comma, ",", {}, 0.0, false, false, '\0'});
                        out_tokens.push_back(Token{TokenKind::Whitespace, " ", {}, 0.0, false, false, '\0'});
                        out_tokens.push_back(Token{TokenKind::Percentage, mn_s, "%", static_cast<double>(mn_l.value), false, false, '\0'});
                        out_tokens.push_back(Token{TokenKind::Comma, ",", {}, 0.0, false, false, '\0'});
                        out_tokens.push_back(Token{TokenKind::Whitespace, " ", {}, 0.0, false, false, '\0'});
                        out_tokens.push_back(Token{TokenKind::Percentage, mx_s, "%", static_cast<double>(mx_l.value), false, false, '\0'});
                        if (has_step) {
                            const std::string st_s = fmt_rand_num(static_cast<double>(st_l.value));
                            out_tokens.push_back(Token{TokenKind::Comma, ",", {}, 0.0, false, false, '\0'});
                            out_tokens.push_back(Token{TokenKind::Whitespace, " ", {}, 0.0, false, false, '\0'});
                            out_tokens.push_back(Token{TokenKind::Percentage, st_s, "%", static_cast<double>(st_l.value), false, false, '\0'});
                        }
                        out_tokens.push_back(Token{TokenKind::RightParen, ")", {}, 0.0, false, false, '\0'});
                        i = j;
                        continue;
                    }
                    const double rv = eval_rand_range(
                        static_cast<double>(mn_l.value), static_cast<double>(mx_l.value),
                        has_step ? static_cast<double>(st_l.value) : 0.0, has_step, unit_val);
                    const std::string unit_s =
                        (mn_l.unit == GRAVITY_LEN_PERCENT) ? "%" : "px";
                    if (mn_l.unit == GRAVITY_LEN_PERCENT) {
                        out_tokens.push_back(Token{TokenKind::Percentage, fmt_rand_num(rv), "%",
                                                   rv, false, false, '\0'});
                    } else {
                        out_tokens.push_back(Token{TokenKind::Dimension, fmt_rand_num(rv), unit_s,
                                                   rv, false, false, '\0'});
                    }
                    i = j;
                    continue;
                }
                double mn_a = 0.0, mx_a = 0.0, st_a = 0.0;
                if (evaluate_angle_calc_deg(min_t, 0U, min_t.size(), rcctx, mn_a) &&
                    evaluate_angle_calc_deg(max_t, 0U, max_t.size(), rcctx, mx_a) &&
                    (!has_step || evaluate_angle_calc_deg(step_t, 0U, step_t.size(), rcctx, st_a))) {
                    const double rv = eval_rand_range(mn_a, mx_a, st_a, has_step, unit_val);
                    if (!std::isfinite(rv)) {
                        out_tokens.push_back(Token{TokenKind::Function, "calc", {}, 0.0, false, false, '\0'});
                        out_tokens.push_back(Token{TokenKind::Ident, fmt_rand_num(rv), {}, rv, false, false, '\0'});
                        out_tokens.push_back(Token{TokenKind::RightParen, ")", {}, 0.0, false, false, '\0'});
                    } else {
                        out_tokens.push_back(Token{TokenKind::Dimension, fmt_rand_num(rv), "deg",
                                                   rv, false, false, '\0'});
                    }
                    i = j;
                    continue;
                }
                double mn_t = 0.0, mx_t = 0.0, st_t = 0.0;
                if (evaluate_time_calc_sec(min_t, 0U, min_t.size(), rcctx, mn_t) &&
                    evaluate_time_calc_sec(max_t, 0U, max_t.size(), rcctx, mx_t) &&
                    (!has_step || evaluate_time_calc_sec(step_t, 0U, step_t.size(), rcctx, st_t))) {
                    const double rv = eval_rand_range(mn_t, mx_t, st_t, has_step, unit_val);
                    if (!std::isfinite(rv)) {
                        out_tokens.push_back(Token{TokenKind::Function, "calc", {}, 0.0, false, false, '\0'});
                        out_tokens.push_back(Token{TokenKind::Ident, fmt_rand_num(rv), {}, rv, false, false, '\0'});
                        out_tokens.push_back(Token{TokenKind::RightParen, ")", {}, 0.0, false, false, '\0'});
                    } else {
                        out_tokens.push_back(Token{TokenKind::Dimension, fmt_rand_num(rv), "s",
                                                   rv, false, false, '\0'});
                    }
                    i = j;
                    continue;
                }
                return false;
            }
            if (fn == "if") {
                std::vector<std::vector<Token>> branches;
                std::vector<Token> cur_b;
                size_t bd = 0U;
                for (const Token& bt : inner) {
                    if (bt.kind == TokenKind::Function || bt.kind == TokenKind::LeftParen) ++bd;
                    else if (bt.kind == TokenKind::RightParen && bd > 0U) --bd;
                    if (bd == 0U && bt.kind == TokenKind::Semicolon) {
                        branches.push_back(std::move(cur_b));
                        cur_b.clear();
                    } else {
                        cur_b.push_back(bt);
                    }
                }
                if (!trim_ws_token_edges(cur_b).empty()) branches.push_back(std::move(cur_b));
                auto has_top_level_bang = [](const std::vector<Token>& tks) -> bool {
                    size_t td = 0U;
                    for (const Token& tk : tks) {
                        if (tk.kind == TokenKind::Function || tk.kind == TokenKind::LeftParen ||
                            tk.kind == TokenKind::LeftSquare || tk.kind == TokenKind::LeftCurly) {
                            ++td;
                        } else if ((tk.kind == TokenKind::RightParen ||
                                    tk.kind == TokenKind::RightSquare ||
                                    tk.kind == TokenKind::RightCurly) && td > 0U) {
                            --td;
                        } else if (td == 0U && tk.kind == TokenKind::Delim && tk.delim == '!') {
                            return true;
                        }
                    }
                    return false;
                };
                for (const auto& br : branches) {
                    if (trim_ws_token_edges(br).empty()) continue;
                    size_t col = SIZE_MAX;
                    size_t cd = 0U;
                    for (size_t k = 0U; k < br.size(); ++k) {
                        if (br[k].kind == TokenKind::Function || br[k].kind == TokenKind::LeftParen) ++cd;
                        else if (br[k].kind == TokenKind::RightParen && cd > 0U) --cd;
                        else if (cd == 0U && br[k].kind == TokenKind::Colon) {
                            col = k;
                            break;
                        }
                    }
                    if (col == SIZE_MAX) return false;
                    std::vector<Token> c_part(br.begin(), br.begin() + static_cast<ptrdiff_t>(col));
                    std::vector<Token> v_part(br.begin() + static_cast<ptrdiff_t>(col + 1U), br.end());
                    if (has_top_level_bang(c_part) || has_top_level_bang(v_part)) return false;
                }
                bool matched_branch = false;
                bool cond_attr_tainted = false;
                for (const auto& br : branches) {
                    if (trim_ws_token_edges(br).empty()) continue;
                    size_t col = SIZE_MAX;
                    size_t cd = 0U;
                    for (size_t k = 0U; k < br.size(); ++k) {
                        if (br[k].kind == TokenKind::Function || br[k].kind == TokenKind::LeftParen) ++cd;
                        else if (br[k].kind == TokenKind::RightParen && cd > 0U) --cd;
                        else if (cd == 0U && br[k].kind == TokenKind::Colon) {
                            col = k;
                            break;
                        }
                    }
                    if (col == SIZE_MAX) return false;
                    std::vector<Token> cond_toks(br.begin(), br.begin() + static_cast<ptrdiff_t>(col));
                    const auto cond_trim = trim_ws_token_edges(cond_toks);
                    if (!cond_trim.empty() && cond_trim[0].kind == TokenKind::Function) {
                        const std::string cfn = ascii_lower(cond_trim[0].text);
                        if (is_arbitrary_subst_fn_name(cfn)) {
                            std::vector<Token> exp_c;
                            bool cc_cyc = false;
                            if (substitute_vars_and_attr(cond_toks, vars, doc, elem, prefers_dark,
                                                         depth + 1U, max_expansions, expansion_count,
                                                         visiting, exp_c, parent_vars,
                                                         inherited_flag_vars, resolve_opts, attrs_guard,
                                                         ident_ctx, &cc_cyc, nullptr, out_used_vars,
                                                         prop_rules, random_ctx)) {
                                cond_toks = std::move(exp_c);
                            } else if (cc_cyc) {
                                if (out_cycle != nullptr) *out_cycle = true;
                                return false;
                            }
                        }
                    }
                    std::vector<Token> val_toks(br.begin() + static_cast<ptrdiff_t>(col + 1U), br.end());
                    size_t vs = 0U;
                    while (vs < val_toks.size() && val_toks[vs].kind == TokenKind::Whitespace) ++vs;
                    val_toks.erase(val_toks.begin(), val_toks.begin() + static_cast<ptrdiff_t>(vs));
                    bool cond_cycle = false;
                    if (eval_if_condition(cond_toks, vars, doc, elem, prefers_dark, depth,
                                          max_expansions, expansion_count, visiting,
                                          parent_vars, inherited_flag_vars, resolve_opts,
                                          &cond_attr_tainted, &cond_cycle, ident_ctx, prop_rules,
                                          random_ctx)) {
                        std::vector<Token> expanded;
                        bool val_cycle = false;
                        if (!substitute_vars_and_attr(val_toks, vars, doc, elem, prefers_dark,
                                                      depth + 1U, max_expansions, expansion_count,
                                                      visiting, expanded, parent_vars,
                                                      inherited_flag_vars, resolve_opts,
                                                      attrs_guard, ident_ctx, &val_cycle, nullptr,
                                                      out_used_vars, prop_rules, random_ctx)) {
                            if (val_cycle && out_cycle != nullptr) *out_cycle = true;
                            return false;
                        }
                        for (auto& et : expanded) {
                            if (cond_attr_tainted) et.attr_tainted = true;
                            out_tokens.push_back(std::move(et));
                        }
                        matched_branch = true;
                        break;
                    }
                    if (cond_cycle) {
                        if (out_cycle != nullptr) *out_cycle = true;
                        return false;
                    }
                }
                if (!matched_branch) {
                    return false;
                }
                i = j;
                continue;
            }
            const auto comma_split = split_tokens_by_comma(inner);
            bool substituted = false;

            if (fn == "inherit") {
                std::string var_name;
                if (!comma_split.empty()) {
                    const auto head_clean = trim_ws_token_edges(comma_split[0]);
                    if (head_clean.size() == 1U && head_clean[0].kind == TokenKind::Ident &&
                        head_clean[0].text.starts_with("--")) {
                        var_name = head_clean[0].text;
                    }
                }
                if (!var_name.empty() && parent_vars != nullptr) {
                    auto pit = parent_vars->find(var_name);
                    if (pit != parent_vars->end()) {
                        for (const auto& pt : pit->second) out_tokens.push_back(pt);
                        substituted = true;
                    }
                }
            } else if (fn == "var") {
                std::string var_name;
                bool name_attr_taint = false;
                bool name_anim_taint = false;
                if (!comma_split.empty()) {
                    std::vector<Token> head = comma_split[0];
                    bool has_sub = false;
                    for (const Token& ht : head) {
                        if (ht.kind == TokenKind::Function) {
                            has_sub = true;
                            break;
                        }
                    }
                    if (has_sub) {
                        std::vector<Token> sub_h;
                        bool h_cyc = false;
                        if (!substitute_vars_and_attr(head, vars, doc, elem, prefers_dark, depth + 1U,
                                                      max_expansions, expansion_count, visiting, sub_h,
                                                      parent_vars, inherited_flag_vars, resolve_opts,
                                                      attrs_guard, ident_ctx, &h_cyc, nullptr,
                                                      out_used_vars)) {
                            if (h_cyc) {
                                if (out_cycle != nullptr) *out_cycle = true;
                                return false;
                            }
                            sub_h.clear();
                        }
                        name_attr_taint = tokens_have_attr_taint(sub_h);
                        name_anim_taint = tokens_have_anim_taint(sub_h);
                        head = std::move(sub_h);
                    }
                    const auto head_clean = trim_ws_token_edges(head);
                    if (head_clean.size() == 1U && head_clean[0].kind == TokenKind::Ident &&
                        head_clean[0].text.starts_with("--")) {
                        var_name = head_clean[0].text;
                    } else if (!head_clean.empty()) {
                        return false;
                    }
                }
                if (!var_name.empty() && var_name.starts_with("--")) {
                    if (visiting.contains(var_name)) {
                        if (out_cycle != nullptr) *out_cycle = true;
                        return false;
                    }
                    auto it = vars.find(var_name);
                    if (it != vars.end()) {
                        visiting.insert(var_name);
                        std::vector<Token> expanded;
                        bool v_cyc = false;
                        RandomEvalContext* var_rctx =
                            (random_ctx != nullptr &&
                             (random_ctx->in_custom_function ||
                              (prop_rules != nullptr && !prop_rules->contains(var_name))))
                                ? random_ctx
                                : nullptr;
                        const bool ok = substitute_vars_and_attr(
                            it->second, vars, doc, elem, prefers_dark, depth + 1U,
                            max_expansions, expansion_count, visiting, expanded,
                            parent_vars, inherited_flag_vars, resolve_opts, attrs_guard, ident_ctx,
                            &v_cyc, nullptr, out_used_vars, prop_rules, var_rctx);
                        visiting.erase(var_name);
                        if (ok) {
                            if (out_used_vars != nullptr) out_used_vars->insert(var_name);
                            for (auto& et : expanded) {
                                if (name_attr_taint) et.attr_tainted = true;
                                if (name_anim_taint) et.animation_tainted = true;
                                out_tokens.push_back(std::move(et));
                            }
                            substituted = true;
                        } else if (v_cyc) {
                            if (out_cycle != nullptr) *out_cycle = true;
                            return false;
                        }
                    }
                }
            } else {
                /* CSS Values Level 5 attr( <attr-name> [type(<syntax>) | <unit>]? [, <fallback>]? ) */
                std::string attr_name;
                bool has_explicit_type = false;
                bool is_raw_string_type = false;
                std::string syntax_str;
                std::string legacy_unit;
                bool parse_error = false;
                if (comma_split.empty()) {
                    parse_error = true;
                } else {
                    std::vector<Token> head = comma_split[0];
                    bool head_has_subst = false;
                    for (const Token& ht : head) {
                        if (ht.kind == TokenKind::Function) {
                            const std::string hf = ascii_lower(ht.text);
                            if (hf == "var" || hf == "attr" || hf == "if" ||
                                hf == "inherit" || hf == "ident") {
                                head_has_subst = true;
                                break;
                            }
                        }
                    }
                    if (head_has_subst) {
                        std::vector<Token> sub_head;
                        bool h_cyc = false;
                        if (!substitute_vars_and_attr(head, vars, doc, elem, prefers_dark, depth + 1U,
                                                      max_expansions, expansion_count, visiting,
                                                      sub_head, parent_vars, inherited_flag_vars,
                                                      resolve_opts, attrs_guard, ident_ctx, &h_cyc)) {
                            if (h_cyc && out_cycle != nullptr) *out_cycle = true;
                            return false;
                        }
                        head = std::move(sub_head);
                        size_t hd = 0U;
                        for (const Token& ht : head) {
                            if (ht.kind == TokenKind::Function || ht.kind == TokenKind::LeftParen) ++hd;
                            else if (ht.kind == TokenKind::RightParen && hd > 0U) --hd;
                            else if (hd == 0U && ht.kind == TokenKind::Comma) return false;
                        }
                    }
                    size_t hk = 0U;
                    while (hk < head.size() && head[hk].kind == TokenKind::Whitespace) ++hk;
                    if (hk < head.size() && head[hk].kind == TokenKind::Ident) {
                        attr_name = head[hk].text;
                        ++hk;
                    } else {
                        parse_error = true;
                    }
                    while (hk < head.size() && head[hk].kind == TokenKind::Whitespace) ++hk;
                    if (!parse_error && hk < head.size()) {
                        if (head[hk].kind == TokenKind::Function &&
                            ascii_lower(head[hk].text) == "type") {
                            size_t close_t = hk + 1U;
                            size_t tdepth = 1U;
                            while (close_t < head.size() && tdepth > 0U) {
                                if (head[close_t].kind == TokenKind::Function ||
                                    head[close_t].kind == TokenKind::LeftParen) {
                                    ++tdepth;
                                } else if (head[close_t].kind == TokenKind::RightParen) {
                                    --tdepth;
                                    if (tdepth == 0U) break;
                                }
                                ++close_t;
                            }
                            if (tdepth == 0U) {
                                std::vector<Token> type_inner(
                                    head.begin() + static_cast<ptrdiff_t>(hk + 1U),
                                    head.begin() + static_cast<ptrdiff_t>(close_t));
                                syntax_str = ascii_lower(reconstruct_attr_syntax_str(type_inner));
                                if (syntax_str.empty() || syntax_str == "<url>") parse_error = true;
                                has_explicit_type = true;
                                hk = close_t + 1U;
                            } else {
                                parse_error = true;
                            }
                        } else if (head[hk].kind == TokenKind::Ident) {
                            const std::string uw = ascii_lower(head[hk].text);
                            if (uw == "raw-string") {
                                is_raw_string_type = true;
                                has_explicit_type = true;
                            } else if (is_attr_unit_keyword(uw)) {
                                legacy_unit = uw;
                                has_explicit_type = true;
                            } else {
                                parse_error = true;
                            }
                            ++hk;
                        } else if (head[hk].kind == TokenKind::Delim && head[hk].delim == '%') {
                            legacy_unit = "%";
                            has_explicit_type = true;
                            ++hk;
                        } else {
                            parse_error = true;
                        }
                        while (hk < head.size() && head[hk].kind == TokenKind::Whitespace) ++hk;
                        if (hk < head.size()) parse_error = true;
                    }
                }
                if (!parse_error && !attr_name.empty() && doc != nullptr &&
                    elem != GRAVITY_NODE_INVALID) {
                    const std::string attr_guard_key = ascii_lower(attr_name);
                    const bool in_attr_value = !attrs_guard->empty();
                    if (attrs_guard->contains(attr_guard_key)) {
                        if (out_attr_cycle != nullptr) *out_attr_cycle = true;
                        return false;
                    }
                    bool found_attr = false;
                    std::string raw_val;
                    const size_t nattrs = gravity_dom_element_attr_count(doc, elem);
                    for (size_t ai = 0U; ai < nattrs; ++ai) {
                        GravityAttrView av{};
                        if (gravity_dom_element_attr_at(doc, elem, ai, &av) &&
                            gravity_str_eq_ascii_ci(
                                av.name_str, GravityStrSpan{attr_name.data(), attr_name.size()})) {
                            if (av.value.data != nullptr && av.value.length > 0U) {
                                raw_val.assign(av.value.data, av.value.length);
                            }
                            found_attr = true;
                            break;
                        }
                    }
                    if (!found_attr && !has_explicit_type && comma_split.size() < 2U) {
                        Token st{};
                        st.kind = TokenKind::String;
                        st.text = "";
                        st.attr_tainted = true;
                        out_tokens.push_back(std::move(st));
                        substituted = true;
                    } else if (found_attr) {
                        if (!has_explicit_type || is_raw_string_type) {
                            Token st{};
                            st.kind = TokenKind::String;
                            st.text = raw_val;
                            st.attr_tainted = true;
                            out_tokens.push_back(std::move(st));
                            substituted = true;
                        } else if (!legacy_unit.empty()) {
                            const std::string trimmed = trim_ascii_ws(raw_val);
                            char* endp = nullptr;
                            const double num = std::strtod(trimmed.c_str(), &endp);
                            if (!trimmed.empty() && endp == trimmed.c_str() + trimmed.size() &&
                                std::isfinite(num)) {
                                if (legacy_unit == "%") {
                                    out_tokens.push_back(
                                        Token{TokenKind::Percentage, trimmed, "%", num, false, false, '\0', true, false});
                                    substituted = true;
                                } else if (legacy_unit == "number" || legacy_unit == "integer") {
                                    out_tokens.push_back(
                                        Token{TokenKind::Number, trimmed, {}, num,
                                              trimmed.find('.') == std::string::npos, false, '\0', true, false});
                                    substituted = true;
                                } else {
                                    out_tokens.push_back(
                                        Token{TokenKind::Dimension, trimmed, legacy_unit, num, false, false, '\0', true, false});
                                    substituted = true;
                                }
                            } else if (legacy_unit == "color" || legacy_unit == "length") {
                                std::vector<Token> raw_toks;
                                tokenize_css(raw_val, raw_toks);
                                std::vector<Token> clean_toks;
                                for (const Token& rt : raw_toks) {
                                    if (rt.kind != TokenKind::Whitespace && rt.kind != TokenKind::Eof) {
                                        clean_toks.push_back(rt);
                                    }
                                }
                                const std::string syn = (legacy_unit == "color") ? "<color>" : "<length>";
                                if (validate_property_value_syntax(syn, clean_toks, prefers_dark)) {
                                    for (auto& ct : clean_toks) {
                                        ct.attr_tainted = true;
                                        out_tokens.push_back(std::move(ct));
                                    }
                                    substituted = true;
                                }
                            }
                        } else {
                            std::vector<Token> raw_toks;
                            tokenize_css(raw_val, raw_toks);
                            std::vector<Token> trimmed_toks;
                            for (const Token& rt : raw_toks) {
                                if (rt.kind != TokenKind::Eof) trimmed_toks.push_back(rt);
                            }
                            while (!trimmed_toks.empty() &&
                                   trimmed_toks.front().kind == TokenKind::Whitespace) {
                                trimmed_toks.erase(trimmed_toks.begin());
                            }
                            while (!trimmed_toks.empty() &&
                                   trimmed_toks.back().kind == TokenKind::Whitespace) {
                                trimmed_toks.pop_back();
                            }
                            if (syntax_str != "<string>") {
                                std::unordered_set<std::string> seen;
                                if (var_tokens_reach_cycle(trimmed_toks, vars, visiting, seen, doc, elem)) {
                                    if (out_cycle != nullptr) *out_cycle = true;
                                    return false;
                                }
                            }
                            if (syntax_str == "*") {
                                if (!trimmed_toks.empty()) {
                                    attrs_guard->insert(attr_guard_key);
                                    std::vector<Token> exp_attr_val;
                                    bool attr_var_cyc = false;
                                    bool nested_attr_cyc = false;
                                    RandomEvalContext attr_rctx =
                                        (random_ctx != nullptr) ? *random_ctx : RandomEvalContext{};
                                    attr_rctx.in_early_subst = true;
                                    const bool ok_rec = substitute_vars_and_attr(
                                        trimmed_toks, vars, doc, elem, prefers_dark,
                                        depth + 1U, max_expansions, expansion_count,
                                        visiting, exp_attr_val, parent_vars,
                                        inherited_flag_vars, resolve_opts, attrs_guard,
                                        ident_ctx, &attr_var_cyc, &nested_attr_cyc, out_used_vars,
                                        prop_rules, &attr_rctx);
                                    if (random_ctx != nullptr) {
                                        random_ctx->auto_index = attr_rctx.auto_index;
                                        random_ctx->early_index = attr_rctx.early_index;
                                        random_ctx->ri_index = attr_rctx.ri_index;
                                    }
                                    attrs_guard->erase(attr_guard_key);
                                    if (ok_rec) {
                                        for (auto& ct : exp_attr_val) {
                                            ct.attr_tainted = true;
                                            out_tokens.push_back(std::move(ct));
                                        }
                                        substituted = true;
                                    } else if (attr_var_cyc) {
                                        if (out_cycle != nullptr) *out_cycle = true;
                                        return false;
                                    } else if (nested_attr_cyc && in_attr_value) {
                                        if (out_attr_cycle != nullptr) *out_attr_cycle = true;
                                        return false;
                                    }
                                }
                            } else if (!trimmed_toks.empty()) {
                                std::vector<Token> cand_toks = trimmed_toks;
                                bool subst_ok = true;
                                if (syntax_str != "<string>") {
                                    bool has_sub_fn = false;
                                    for (const Token& ct : cand_toks) {
                                        if (ct.kind == TokenKind::Function) {
                                            const std::string cfn = ascii_lower(ct.text);
                                            if (is_arbitrary_subst_fn_name(cfn)) {
                                                has_sub_fn = true;
                                                break;
                                            }
                                        }
                                    }
                                    if (has_sub_fn) {
                                        attrs_guard->insert(attr_guard_key);
                                        std::vector<Token> exp_attr_val;
                                        bool attr_var_cyc = false;
                                        bool nested_attr_cyc = false;
                                        RandomEvalContext attr_rctx =
                                            (random_ctx != nullptr) ? *random_ctx : RandomEvalContext{};
                                        attr_rctx.in_early_subst = true;
                                        subst_ok = substitute_vars_and_attr(
                                            cand_toks, vars, doc, elem, prefers_dark,
                                            depth + 1U, max_expansions, expansion_count,
                                            visiting, exp_attr_val, parent_vars,
                                            inherited_flag_vars, resolve_opts, attrs_guard,
                                            ident_ctx, &attr_var_cyc, &nested_attr_cyc,
                                            out_used_vars, prop_rules, &attr_rctx);
                                        if (random_ctx != nullptr) {
                                            random_ctx->auto_index = attr_rctx.auto_index;
                                            random_ctx->early_index = attr_rctx.early_index;
                                            random_ctx->ri_index = attr_rctx.ri_index;
                                        }
                                        attrs_guard->erase(attr_guard_key);
                                        if (subst_ok) {
                                            cand_toks = std::move(exp_attr_val);
                                        } else if (attr_var_cyc) {
                                            if (out_cycle != nullptr) *out_cycle = true;
                                            return false;
                                        } else if (nested_attr_cyc && in_attr_value) {
                                            if (out_attr_cycle != nullptr) *out_attr_cycle = true;
                                            return false;
                                        }
                                    }
                                }
                                if (subst_ok &&
                                    validate_property_value_syntax(syntax_str, cand_toks, prefers_dark)) {
                                    for (auto& ct : cand_toks) {
                                        if (syntax_str != "<string>" && ct.kind == TokenKind::Dimension) {
                                            ct.unit = ascii_lower(ct.unit);
                                            if (!ct.text.empty()) {
                                                std::string num_part = ct.text;
                                                if (num_part.size() > ct.unit.size() &&
                                                    ascii_lower(std::string_view(num_part).substr(
                                                        num_part.size() - ct.unit.size())) == ct.unit) {
                                                    num_part.resize(num_part.size() - ct.unit.size());
                                                    ct.text = num_part + ct.unit;
                                                }
                                            }
                                        }
                                        ct.attr_tainted = true;
                                        out_tokens.push_back(std::move(ct));
                                    }
                                    substituted = true;
                                }
                            }
                        }
                    }
                }
            }

            if (!substituted) {
                if (comma_split.size() < 2U) {
                    return false;
                }
                std::vector<Token> fallback_raw;
                for (size_t c = 1U; c < comma_split.size(); ++c) {
                    if (c > 1U) {
                        fallback_raw.push_back(Token{TokenKind::Comma, ",", {}, 0.0, false, false, ','});
                    }
                    for (const auto& ft : comma_split[c]) fallback_raw.push_back(ft);
                }
                fallback_raw = unwrap_curly_arg(std::move(fallback_raw));
                fallback_raw = trim_ws_token_edges(fallback_raw);
                std::vector<Token> expanded;
                bool fb_cyc = false;
                if (!substitute_vars_and_attr(fallback_raw, vars, doc, elem, prefers_dark,
                                              depth + 1U, max_expansions, expansion_count,
                                              visiting, expanded, parent_vars,
                                              inherited_flag_vars, resolve_opts,
                                              attrs_guard, ident_ctx, &fb_cyc, nullptr,
                                              out_used_vars)) {
                    if (fb_cyc && out_cycle != nullptr) *out_cycle = true;
                    return false;
                }
                for (auto& et : expanded) out_tokens.push_back(std::move(et));
            }
            i = j;
            continue;
        }
        out_tokens.push_back(t);
    }
    return true;
}

bool is_visited_allowed_color_prop(std::string_view p) noexcept {
    return p == "color" || p == "background-color" ||
           p == "border-top-color" || p == "border-right-color" ||
           p == "border-bottom-color" || p == "border-left-color" ||
           p == "outline-color" || p == "text-decoration-color";
}

std::string extract_first_url_token(const std::vector<Token>& toks) {
    for (size_t ti = 0U; ti < toks.size(); ++ti) {
        const Token& tk = toks[ti];
        if (tk.kind == TokenKind::Url && !tk.text.empty()) {
            return tk.text;
        }
        if (tk.kind == TokenKind::Function && ascii_lower(tk.text) == "url") {
            for (size_t k = ti + 1U; k < toks.size(); ++k) {
                if (toks[k].kind == TokenKind::String || toks[k].kind == TokenKind::Ident) {
                    return toks[k].text;
                }
                if (toks[k].kind == TokenKind::RightParen) break;
            }
        }
    }
    return {};
}


} /* namespace */

void push_candidate(PropMap& map,
                    const std::string& prop,
                    const CascadeKey& key,
                    std::vector<Token> tokens) {
    if (key.from_visited && !is_visited_allowed_color_prop(prop)) return;
    map[prop].push_back(CandidateDecl{key, std::move(tokens)});
}

void push_quad_edges(PropMap& map,
                     const std::string& prefix,
                     const std::string& suffix,
                     const CascadeKey& key,
                     const std::vector<std::vector<Token>>& parts) {
    if (parts.empty() || parts.size() > 4U) return;
    const size_t n = parts.size();
    const auto& top = parts[0];
    const auto& right = (n >= 2U) ? parts[1] : parts[0];
    const auto& bottom = (n >= 3U) ? parts[2] : parts[0];
    const auto& left = (n == 4U) ? parts[3] : right;
    push_candidate(map, prefix + "-top" + suffix, key, top);
    push_candidate(map, prefix + "-right" + suffix, key, right);
    push_candidate(map, prefix + "-bottom" + suffix, key, bottom);
    push_candidate(map, prefix + "-left" + suffix, key, left);
}


namespace {

void collect_expanded_declaration(PropMap& map,
                                  const std::string& raw_name_lower,
                                  const std::vector<Token>& resolved_tokens,
                                  const CascadeKey& key) {
    /* WHATWG Compat §3.1: -webkit-background-clip maps legacy border/padding/content keywords
     * to *-box before resolving as the background-clip alias. */
    if (raw_name_lower == "-webkit-background-clip" &&
        expand_box_layout_shorthand(map, raw_name_lower, resolved_tokens, key)) {
        return;
    }
    const std::string name_lower = raw_name_lower.starts_with("--")
                                       ? raw_name_lower
                                       : std::string(resolve_css_property_alias(raw_name_lower));
    if (name_lower == "all") {
        static constexpr std::array<std::string_view, 61> kAllLonghands = {{
            "align-content", "align-items", "align-self", "aspect-ratio",
            "background-color", "background-image", "border-bottom-color",
            "border-bottom-left-radius", "border-bottom-right-radius",
            "border-bottom-style", "border-bottom-width", "border-collapse",
            "border-left-color", "border-left-style", "border-left-width",
            "border-right-color", "border-right-style", "border-right-width",
            "border-spacing", "border-top-color", "border-top-left-radius",
            "border-top-right-radius", "border-top-style", "border-top-width",
            "bottom", "box-shadow", "box-sizing", "clear", "color", "column-gap",
            "display", "flex-basis", "flex-direction", "flex-grow", "flex-line-count",
            "flex-shrink", "flex-wrap", "float", "font-family", "font-size",
            "font-style", "font-weight", "grid-auto-flow", "grid-column", "grid-row",
            "grid-template-areas", "grid-template-columns", "grid-template-rows",
            "height", "justify-content", "justify-items", "justify-self", "left",
            "letter-spacing", "line-height", "list-style-position", "list-style-type",
            "margin-bottom", "margin-left", "margin-right", "margin-top"
        }};
        static constexpr std::array<std::string_view, 22> kAllLonghands2 = {{
            "max-height", "max-width", "min-height", "min-width", "opacity", "order",
            "outline-color", "outline-offset", "outline-style", "outline-width",
            "overflow-x", "overflow-y", "padding-bottom", "padding-left",
            "padding-right", "padding-top", "position", "right", "row-gap",
            "table-layout", "text-align", "text-decoration-color"
        }};
        static constexpr auto kAllLonghands3 = std::to_array<std::string_view>({
            "anchor-name", "accent-color", "backdrop-filter", "background-clip", "background-position",
            "background-position-x", "background-position-y", "background-repeat",
            "background-size", "caption-side", "clip-path", "column-count",
            "column-rule-color", "column-rule-style", "column-rule-width",
            "column-width", "contain", "container-name", "container-type", "color-scheme", "fill", "filter",
            "inset-block-end", "inset-block-start", "inset-inline-end", "inset-inline-start",
            "isolation", "mask-image", "mix-blend-mode", "overlay", "position-anchor",
            "text-decoration-line", "text-orientation", "text-overflow", "text-shadow",
            "text-wrap-mode", "top", "transform", "visibility", "white-space", "width",
            "will-change", "word-break", "writing-mode", "z-index", "word-spacing", "grid-column-start",
            "grid-column-end", "grid-row-start", "grid-row-end", "grid-auto-columns",
            "grid-auto-rows", "grid-lanes-direction", "grid-lanes-pack", "line-clamp", "-webkit-line-clamp", "object-position",
            "-webkit-box-orient", "-webkit-box-direction",
            "-webkit-box-pack", "-webkit-box-align"
        });
        for (std::string_view p : kAllLonghands) {
            push_candidate(map, std::string(p), key, resolved_tokens);
        }
        for (std::string_view p : kAllLonghands2) {
            push_candidate(map, std::string(p), key, resolved_tokens);
        }
        for (std::string_view p : kAllLonghands3) {
            push_candidate(map, std::string(p), key, resolved_tokens);
        }
        return;
    }
    if (expand_box_layout_shorthand(map, name_lower, resolved_tokens, key)) {
        return;
    }
    if (name_lower == "background") {
        /* CSS Color 5 §9.1 / CSS Backgrounds 3 §3.10: light-dark(<color>, <color>) in the
           final layer of `background` shorthand is a <color>, not a <bg-image>. */
        const auto raw_layers = split_tokens_by_comma(resolved_tokens);
        if (!raw_layers.empty()) {
            const auto last_parts = split_tokens_by_space(raw_layers.back());
            auto is_image_like_fn = [](std::string_view fn_low) noexcept -> bool {
                return fn_low == "url" || fn_low == "src" || fn_low == "image" ||
                       fn_low == "image-set" || fn_low == "-webkit-image-set" ||
                       fn_low == "cross-fade" || fn_low == "linear-gradient" ||
                       fn_low == "repeating-linear-gradient" || fn_low == "radial-gradient" ||
                       fn_low == "repeating-radial-gradient" || fn_low == "conic-gradient" ||
                       fn_low == "repeating-conic-gradient";
            };
            constexpr GravityCssColor kProbeBlack{
                0U, 0U, 0U, static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX)};
            constexpr size_t kMinLightDarkTokens = 4U;
            auto group_is_color_light_dark = [&](const std::vector<Token>& grp) -> bool {
                if (grp.size() < kMinLightDarkTokens || grp.front().kind != TokenKind::Function ||
                    grp.back().kind != TokenKind::RightParen ||
                    ascii_lower(grp.front().text) != "light-dark") {
                    return false;
                }
                for (size_t ti = 1U; ti + 1U < grp.size(); ++ti) {
                    if (grp[ti].kind == TokenKind::Url) return false;
                    if (grp[ti].kind == TokenKind::Function &&
                        is_image_like_fn(ascii_lower(grp[ti].text))) {
                        return false;
                    }
                }
                CssColorValue probe_cv{};
                return parse_css_color_value(grp, css_color_from_u8(kProbeBlack), false, probe_cv);
            };
            size_t ld_idx = last_parts.size();
            for (size_t pi = 0U; pi < last_parts.size(); ++pi) {
                if (group_is_color_light_dark(last_parts[pi])) {
                    ld_idx = pi;
                    break;
                }
            }
            if (ld_idx < last_parts.size()) {
                /* CSS Backgrounds 3 §3.10: reject duplicate <color> in the final background layer. */
                for (size_t pi = 0U; pi < last_parts.size(); ++pi) {
                    if (pi == ld_idx) continue;
                    CssColorValue dup_cv{};
                    if (parse_css_color_value(last_parts[pi], css_color_from_u8(kProbeBlack), false, dup_cv)) {
                        return;
                    }
                }
                std::vector<Token> stripped;
                const Token comma_tok{TokenKind::Comma, ",", {}, 0.0, false, false, '\0'};
                const Token sp_tok{TokenKind::Whitespace, " ", {}, 0.0, false, false, '\0'};
                for (size_t li = 0U; li + 1U < raw_layers.size(); ++li) {
                    stripped.insert(stripped.end(), raw_layers[li].begin(), raw_layers[li].end());
                    stripped.push_back(comma_tok);
                }
                bool any_last = false;
                for (size_t pi = 0U; pi < last_parts.size(); ++pi) {
                    if (pi == ld_idx) continue;
                    if (any_last) stripped.push_back(sp_tok);
                    stripped.insert(stripped.end(), last_parts[pi].begin(), last_parts[pi].end());
                    any_last = true;
                }
                if (!any_last) {
                    stripped.push_back(Token{TokenKind::Ident, "none", {}, 0.0, false, false, '\0'});
                }
                const size_t bgc_before = map["background-color"].size();
                (void)expand_visual_fx_shorthand(map, name_lower, stripped, key);
                if (map["background-color"].size() > bgc_before) {
                    map["background-color"].resize(bgc_before);
                    push_candidate(map, "background-color", key, last_parts[ld_idx]);
                }
                return;
            }
        }
    }
    if (expand_visual_fx_shorthand(map, name_lower, resolved_tokens, key)) {
        return;
    }
    if (expand_text_writing_shorthand(map, name_lower, resolved_tokens, key)) {
        return;
    }
    if (name_lower == "animation") {
        const auto parts = split_tokens_by_space(resolved_tokens);
        bool saw_duration = false;
        bool saw_delay = false;
        for (const auto& grp : parts) {
            if (grp.empty()) continue;
            if (grp[0].kind == TokenKind::Dimension) {
                const std::string du = ascii_lower(grp[0].unit);
                if (du == "s" || du == "ms") {
                    if (!saw_duration) {
                        push_candidate(map, "animation-duration", key, grp);
                        saw_duration = true;
                    } else if (!saw_delay) {
                        push_candidate(map, "animation-delay", key, grp);
                        saw_delay = true;
                    }
                    continue;
                }
            }
            if (grp[0].kind == TokenKind::Number ||
                (grp[0].kind == TokenKind::Ident && ascii_lower(grp[0].text) == "infinite")) {
                push_candidate(map, "animation-iteration-count", key, grp);
            } else if (grp[0].kind == TokenKind::Function) {
                const std::string fn = ascii_lower(grp[0].text);
                if (fn == "steps" || fn == "cubic-bezier") {
                    push_candidate(map, "animation-timing-function", key, grp);
                } else if (fn == "ident") {
                    push_candidate(map, "animation-name", key, grp);
                }
            } else if (grp[0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(grp[0].text);
                if (lw == "linear" || lw == "ease" || lw == "ease-in" || lw == "ease-out" ||
                    lw == "ease-in-out" || lw == "step-start" || lw == "step-end") {
                    push_candidate(map, "animation-timing-function", key, grp);
                } else if (lw != "normal" && lw != "reverse" && lw != "alternate" &&
                           lw != "alternate-reverse" && lw != "forwards" && lw != "backwards" &&
                           lw != "both" && lw != "running" && lw != "paused" && lw != "none") {
                    push_candidate(map, "animation-name", key, grp);
                }
            }
        }
        return;
    }
    if (name_lower == "transition") {
        const auto parts = split_tokens_by_space(resolved_tokens);
        bool saw_duration = false;
        bool saw_delay = false;
        for (const auto& grp : parts) {
            if (grp.empty()) continue;
            if (grp[0].kind == TokenKind::Dimension) {
                const std::string du = ascii_lower(grp[0].unit);
                if (du == "s" || du == "ms") {
                    if (!saw_duration) {
                        push_candidate(map, "transition-duration", key, grp);
                        saw_duration = true;
                    } else if (!saw_delay) {
                        push_candidate(map, "transition-delay", key, grp);
                        saw_delay = true;
                    }
                    continue;
                }
            }
            if (grp[0].kind == TokenKind::Function) {
                const std::string fn = ascii_lower(grp[0].text);
                if (fn == "steps" || fn == "cubic-bezier") {
                    push_candidate(map, "transition-timing-function", key, grp);
                }
            } else if (grp[0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(grp[0].text);
                if (lw == "linear" || lw == "ease" || lw == "ease-in" || lw == "ease-out" ||
                    lw == "ease-in-out" || lw == "step-start" || lw == "step-end") {
                    push_candidate(map, "transition-timing-function", key, grp);
                } else if (lw == "allow-discrete" || lw == "normal") {
                    push_candidate(map, "transition-behavior", key, grp);
                } else {
                    push_candidate(map, "transition-property", key, grp);
                }
            }
        }
        return;
    }
    push_candidate(map, name_lower, key, resolved_tokens);
}

uint8_t cascade_origin_group(uint8_t tier) noexcept {
    if (tier == GRAVITY_CSS_TIER_UA_NORMAL || tier == GRAVITY_CSS_TIER_UA_IMPORTANT) {
        return 0U;
    }
    if (tier == GRAVITY_CSS_TIER_USER_NORMAL || tier == GRAVITY_CSS_TIER_USER_IMPORTANT) {
        return 1U;
    }
    return 2U;
}

bool revert_layer_skips(const CascadeKey& src, const CascadeKey& dst) noexcept {
    if (cascade_origin_group(src.tier) != cascade_origin_group(dst.tier)) {
        return false;
    }
    /* CSS Cascade 5 §6.1 / §7.3.5: presentational hints sit in an independent
     * origin-like bucket between user and author, so author `revert-layer` stops before them. */
    if (!src.is_pres_hint && dst.is_pres_hint) {
        return false;
    }
    if (!src.important) {
        if (dst.important) return false;
        if (src.is_layered) {
            return dst.tier == src.tier && dst.is_layered &&
                   (dst.layer_uid == src.layer_uid || dst.layer_rank == src.layer_rank);
        }
        return dst.tier == src.tier && !dst.is_layered;
    }
    /* CSS Cascade 5 §7.3.5: revert-layer !important rolls back the closed cascade interval
     * spanning this layer's !important level, inline/unlayered declarations, inner/later
     * layers (!important and normal), and this layer's normal level. */
    if (src.tier == GRAVITY_CSS_TIER_INLINE_IMPORTANT) {
        return dst.tier == GRAVITY_CSS_TIER_INLINE_IMPORTANT ||
               dst.tier == GRAVITY_CSS_TIER_INLINE_NORMAL;
    }
    if (src.tier == GRAVITY_CSS_TIER_AUTHOR_IMPORTANT && dst.tier == GRAVITY_CSS_TIER_INLINE_NORMAL) {
        return true;
    }
    if (dst.tier == src.tier || !dst.important) {
        if (!src.is_layered) return !dst.is_layered;
        return !dst.is_layered || dst.layer_rank >= src.layer_rank;
    }
    return false;
}


} /* namespace */

const CandidateDecl* select_winning_candidate(std::vector<CandidateDecl>& cands) {
    if (cands.empty()) return nullptr;
    std::sort(cands.begin(), cands.end(), [](const CandidateDecl& a, const CandidateDecl& b) {
        return compare_cascade_key(a.key, b.key) > 0;
    });

    size_t idx = 0U;
    bool saw_important_layered_revert_rule = false;
    uint32_t imp_rr_layer_rank = 0U;
    while (idx < cands.size()) {
        std::string kw;
        if (is_keyword_token(cands[idx].tokens, "revert-rule")) kw = "revert-rule";
        else if (is_keyword_token(cands[idx].tokens, "revert-layer")) kw = "revert-layer";
        else if (is_keyword_token(cands[idx].tokens, "revert")) kw = "revert";
        if (!kw.empty()) {
            if (kw == "revert-rule") {
                if (cands[idx].key.important && cands[idx].key.is_layered) {
                    saw_important_layered_revert_rule = true;
                    if (cands[idx].key.layer_rank > imp_rr_layer_rank) {
                        imp_rr_layer_rank = cands[idx].key.layer_rank;
                    }
                }
                const uint64_t ruid = cands[idx].key.rule_uid;
                ++idx;
                if (ruid != 0ULL) {
                    const auto rm_it = std::remove_if(
                        cands.begin() + static_cast<std::ptrdiff_t>(idx), cands.end(),
                        [ruid](const CandidateDecl& c) noexcept {
                            return c.key.rule_uid == ruid;
                        });
                    cands.erase(rm_it, cands.end());
                }
                continue;
            }
            if (kw == "revert-layer") {
                const CascadeKey pivot = cands[idx].key;
                if (saw_important_layered_revert_rule && !pivot.important && pivot.is_layered &&
                    pivot.layer_rank > imp_rr_layer_rank) {
                    cands[0].tokens = {Token{TokenKind::Ident, "unset", {}, 0.0, false, false, '\0'}};
                    return &cands[0];
                }
                ++idx;
                while (idx < cands.size() && revert_layer_skips(pivot, cands[idx].key)) {
                    ++idx;
                }
                continue;
            }
            if (kw == "revert") {
                const uint8_t origin_grp = cascade_origin_group(cands[idx].key.tier);
                ++idx;
                while (idx < cands.size() &&
                       cascade_origin_group(cands[idx].key.tier) == origin_grp) {
                    ++idx;
                }
                continue;
            }
        }
        if (idx > 0U) {
            cands.erase(cands.begin(), cands.begin() + static_cast<std::ptrdiff_t>(idx));
        }
        return &cands[0];
    }
    cands.clear();
    return nullptr;
}


namespace {

bool parse_duration_sec(const std::vector<Token>& tokens, float& out_sec) noexcept {
    for (const Token& t : tokens) {
        if (t.kind == TokenKind::Dimension) {
            const std::string u = ascii_lower(t.unit);
            if (u == "s") { out_sec = static_cast<float>(t.number_value); return true; }
            if (u == "ms") {
                out_sec = static_cast<float>(t.number_value / 1000.0);
                return true;
            }
        } else if (t.kind == TokenKind::Number) {
            out_sec = static_cast<float>(t.number_value);
            return true;
        }
    }
    return false;
}

uint8_t lerp_u8(uint8_t a, uint8_t b, float t) noexcept {
    const double v = static_cast<double>(a) + (static_cast<double>(b) - static_cast<double>(a)) * t;
    return static_cast<uint8_t>(std::clamp(std::lround(v), 0L, static_cast<long>(GRAVITY_CSS_CHANNEL_MAX)));
}

bool compute_keyframe_endpoints(const KeyframeRule* matched,
                                float duration_sec,
                                float delay_sec,
                                float iter_count,
                                float anim_time_sec,
                                const KeyframeStop*& out_s0,
                                const KeyframeStop*& out_s1,
                                float& out_local_t) {
    if (matched == nullptr || matched->stops.empty() || duration_sec <= 0.0F) return false;
    const float elapsed = anim_time_sec - delay_sec;
    if (elapsed < 0.0F) return false;
    float phase = 0.0F;
    if (elapsed > 0.0F) {
        if (iter_count > 0.0F && elapsed >= duration_sec * iter_count) {
            phase = 1.0F;
        } else {
            phase = std::fmod(elapsed, duration_sec) / duration_sec;
        }
    }
    std::vector<const KeyframeStop*> sorted;
    sorted.reserve(matched->stops.size());
    for (const auto& s : matched->stops) sorted.push_back(&s);
    std::sort(sorted.begin(), sorted.end(), [](const KeyframeStop* a, const KeyframeStop* b) {
        return a->offset < b->offset;
    });
    out_s0 = nullptr;
    out_s1 = nullptr;
    if (sorted.size() == 1U) {
        if (phase < sorted[0]->offset) {
            out_s0 = nullptr;
            out_s1 = sorted[0];
            const float span = std::max(1e-6F, sorted[0]->offset);
            out_local_t = std::clamp(phase / span, 0.0F, 1.0F);
        } else {
            out_s0 = sorted[0];
            out_s1 = nullptr;
            out_local_t = 0.0F;
        }
        return true;
    }
    if (phase < sorted.front()->offset) {
        out_s0 = nullptr;
        out_s1 = sorted.front();
        const float span = std::max(1e-6F, sorted.front()->offset);
        out_local_t = std::clamp(phase / span, 0.0F, 1.0F);
        return true;
    }
    if (phase > sorted.back()->offset) {
        out_s0 = sorted.back();
        out_s1 = nullptr;
        const float span = std::max(1e-6F, 1.0F - sorted.back()->offset);
        out_local_t = std::clamp((phase - sorted.back()->offset) / span, 0.0F, 1.0F);
        return true;
    }
    out_s0 = sorted.front();
    out_s1 = sorted.back();
    for (size_t i = 0U; i + 1U < sorted.size(); ++i) {
        if (phase >= sorted[i]->offset && phase <= sorted[i + 1U]->offset) {
            out_s0 = sorted[i];
            out_s1 = sorted[i + 1U];
            break;
        }
    }
    const float span = out_s1->offset - out_s0->offset;
    out_local_t =
        (span > 1e-6F) ? std::clamp((phase - out_s0->offset) / span, 0.0F, 1.0F) : 1.0F;
    return true;
}

template <typename RuleT>
bool is_higher_layered_rule(size_t cand_si,
                            const RuleT& cand,
                            size_t best_si,
                            const RuleT* best,
                            const GlobalLayerRegistry* layer_reg) noexcept {
    if (best == nullptr) return true;
    auto resolve_rank = [&](size_t si, const std::string& lname) noexcept -> std::pair<bool, uint32_t> {
        if (lname.empty()) return {false, UINT32_MAX};
        uint32_t rk = UINT32_MAX;
        if (layer_reg != nullptr && si < layer_reg->sheet_layer_ranks.size()) {
            const auto it = layer_reg->sheet_layer_ranks[si].find(lname);
            if (it != layer_reg->sheet_layer_ranks[si].end()) rk = it->second;
        }
        return {true, rk};
    };
    const auto [c_lay, c_rk] = resolve_rank(cand_si, cand.layer_name);
    const auto [b_lay, b_rk] = resolve_rank(best_si, best->layer_name);
    if (c_lay != b_lay) return !c_lay; /* Unlayered at-rule overrides layered */
    if (c_lay && c_rk != b_rk) return c_rk > b_rk;
    if (cand_si != best_si) return cand_si > best_si;
    return cand.source_order >= best->source_order;
}

const KeyframeRule* find_keyframe_rule(const std::vector<const GravityCssStylesheet*>& sheets,
                                       std::string_view anim_name,
                                       const GlobalLayerRegistry* layer_reg = nullptr) noexcept {
    constexpr size_t kKeyframeIndexThreshold = 8U;
    const KeyframeRule* matched = nullptr;
    size_t matched_si = 0U;
    for (size_t si = 0U; si < sheets.size(); ++si) {
        const GravityCssStylesheet* sh = sheets[si];
        if (sh == nullptr || sh->keyframes.empty()) continue;
        if (sh->keyframes.size() >= kKeyframeIndexThreshold) {
            if (sh->keyframe_index_count != sh->keyframes.size()) {
                if (sh->keyframe_index_count > sh->keyframes.size()) {
                    sh->keyframe_index.clear();
                    sh->keyframe_index_count = 0U;
                }
                for (size_t ki = sh->keyframe_index_count; ki < sh->keyframes.size(); ++ki) {
                    sh->keyframe_index[sh->keyframes[ki].name].push_back(ki);
                }
                sh->keyframe_index_count = sh->keyframes.size();
            }
            const auto kit = sh->keyframe_index.find(std::string(anim_name));
            if (kit != sh->keyframe_index.end()) {
                for (const size_t ki : kit->second) {
                    const KeyframeRule& kf = sh->keyframes[ki];
                    if (is_higher_layered_rule(si, kf, matched_si, matched, layer_reg)) {
                        matched = &kf;
                        matched_si = si;
                    }
                }
            }
            continue;
        }
        for (const KeyframeRule& kf : sh->keyframes) {
            if (kf.name == anim_name &&
                is_higher_layered_rule(si, kf, matched_si, matched, layer_reg)) {
                matched = &kf;
                matched_si = si;
            }
        }
    }
    return matched;
}

const CounterStyleRule* find_counter_style_rule(const std::vector<const GravityCssStylesheet*>& sheets,
                                                std::string_view style_name,
                                                const GlobalLayerRegistry* layer_reg) noexcept {
    const CounterStyleRule* matched = nullptr;
    size_t matched_si = 0U;
    for (size_t si = 0U; si < sheets.size(); ++si) {
        const GravityCssStylesheet* sh = sheets[si];
        if (sh == nullptr) continue;
        for (const CounterStyleRule& cs : sh->counter_styles) {
            if (cs.name == style_name &&
                is_higher_layered_rule(si, cs, matched_si, matched, layer_reg)) {
                matched = &cs;
                matched_si = si;
            }
        }
    }
    return matched;
}

void apply_keyframe_animation(PropMap& prop_map,
                              const std::vector<const GravityCssStylesheet*>& sheets,
                              const GravityCssResolveOptions& opts,
                              const GravityCssCalcContext& elem_ctx,
                              const CssFontMetricHint& font_hint,
                              float delay_sec,
                              GravityNodeId node,
                              GravityStyleTree* out_tree,
                              GravityComputedStyle& style,
                              GravityComputedStyleExt& ext,
                              const GlobalLayerRegistry* layer_reg = nullptr) {
    if (style.animation_name[0] == '\0' || style.animation_duration_sec <= 0.0F) return;
    auto has_important_winner = [&](const std::string& prop) -> bool {
        auto it = prop_map.find(prop);
        if (it == prop_map.end()) return false;
        const CandidateDecl* w = select_winning_candidate(it->second);
        return w != nullptr && w->key.important;
    };
    const KeyframeRule* matched = find_keyframe_rule(sheets, style.animation_name, layer_reg);
    const KeyframeStop* s0 = nullptr;
    const KeyframeStop* s1 = nullptr;
    float local_t = 0.0F;
    if (!compute_keyframe_endpoints(matched, style.animation_duration_sec, delay_sec,
                                    style.animation_iteration_count, opts.animation_time_sec,
                                    s0, s1, local_t)) {
        return;
    }

    auto extract_stop_override = [&](const KeyframeStop* st, const std::string& prop)
        -> const Declaration* {
        if (st == nullptr) return nullptr;
        const Declaration* found = nullptr;
        for (const auto& d : st->declarations) {
            if (d.name_lower == prop) found = &d;
        }
        return found;
    };

    auto apply_anim_color = [&](const char* prop_name, const char* alt_shorthand,
                                GravityCssColor& target) {
        if (has_important_winner(prop_name)) return;
        const Declaration* d0 = extract_stop_override(s0, prop_name);
        if (d0 == nullptr && alt_shorthand != nullptr) {
            d0 = extract_stop_override(s0, alt_shorthand);
        }
        if (d0 == nullptr) return;
        const GravityCssColor base_col = target;
        GravityCssColor c0 = base_col;
        GravityCssColor c1 = base_col;
        const bool d0_rev = is_keyword_token(d0->value_tokens, "revert-layer") ||
                            is_keyword_token(d0->value_tokens, "revert");
        if (d0_rev || parse_color_from_tokens(d0->value_tokens, style.color, c0)) {
            if (d0_rev) c0 = base_col;
            const Declaration* d1 = extract_stop_override(s1, prop_name);
            if (d1 == nullptr && alt_shorthand != nullptr) {
                d1 = extract_stop_override(s1, alt_shorthand);
            }
            if (d1 != nullptr) {
                const bool d1_rev = is_keyword_token(d1->value_tokens, "revert-layer") ||
                                    is_keyword_token(d1->value_tokens, "revert");
                if (d1_rev) c1 = base_col;
                else parse_color_from_tokens(d1->value_tokens, style.color, c1);
            } else {
                c1 = c0;
            }
            target = GravityCssColor{
                lerp_u8(c0.r, c1.r, local_t), lerp_u8(c0.g, c1.g, local_t),
                lerp_u8(c0.b, c1.b, local_t), lerp_u8(c0.a, c1.a, local_t)};
        }
    };

    if (!has_important_winner("opacity")) {
        if (const auto* d0 = extract_stop_override(s0, "opacity")) {
            auto parse_kf_opacity = [&](const std::vector<Token>& toks, float& out_v) -> bool {
                if (parse_float_val(toks, out_v)) return true;
                double dv = 0.0;
                if (parse_scalar_number_from_tokens(toks, elem_ctx, dv)) {
                    out_v = static_cast<float>(dv);
                    return true;
                }
                return false;
            };
            float v0 = style.opacity;
            float v1 = style.opacity;
            const bool d0_rev = is_keyword_token(d0->value_tokens, "revert-layer") ||
                                is_keyword_token(d0->value_tokens, "revert");
            if (d0_rev || parse_kf_opacity(d0->value_tokens, v0)) {
                if (const auto* d1 = extract_stop_override(s1, "opacity")) {
                    if (!is_keyword_token(d1->value_tokens, "revert-layer") &&
                        !is_keyword_token(d1->value_tokens, "revert")) {
                        parse_kf_opacity(d1->value_tokens, v1);
                    }
                } else {
                    v1 = v0;
                }
                style.opacity = std::clamp(v0 + (v1 - v0) * local_t, 0.0F, 1.0F);
            }
        }
    }
    apply_anim_color("color", nullptr, style.color);
    apply_anim_color("background-color", "background", style.background_color);
    apply_anim_color("border-top-color", "border-color", style.border_top_color);
    apply_anim_color("border-right-color", "border-color", style.border_right_color);
    apply_anim_color("border-bottom-color", "border-color", style.border_bottom_color);
    apply_anim_color("border-left-color", "border-color", style.border_left_color);
    auto apply_anim_length = [&](const char* prop_name,
                                 GravityCssLength& target_len,
                                 GravityNodeId anim_node,
                                 GravityStyleTree* anim_tree) {
        if (has_important_winner(prop_name)) return;
        const auto* d0 = extract_stop_override(s0, prop_name);
        const auto* d1 = extract_stop_override(s1, prop_name);
        if (d0 == nullptr && d1 == nullptr) return;
        auto is_non_replace_stop = [&](const KeyframeStop* st) -> bool {
            const Declaration* dc = extract_stop_override(st, "animation-composition");
            if (dc == nullptr || dc->value_tokens.empty()) return false;
            const std::string c = ascii_lower(trim_ascii_ws(dc->value_tokens[0].text));
            return c == "add" || c == "accumulate";
        };
        if (is_non_replace_stop(s0) || is_non_replace_stop(s1)) return;
        auto to_px_pct = [&](const GravityCssLength& l, float& out_px, float& out_pct,
                             bool& out_is_pct_only, bool& out_has_calc) noexcept -> bool {
            if (l.unit == GRAVITY_LEN_PX) {
                out_px = l.value;
                out_pct = 0.0F;
                out_is_pct_only = false;
                out_has_calc = false;
                return true;
            }
            if (l.unit == GRAVITY_LEN_PERCENT) {
                out_px = 0.0F;
                out_pct = l.value;
                out_is_pct_only = true;
                out_has_calc = false;
                return true;
            }
            if (l.unit == GRAVITY_LEN_CALC) {
                out_px = l.value;
                out_pct = l.percent;
                out_is_pct_only = false;
                out_has_calc = true;
                return true;
            }
            return false;
        };
        auto resolve_rollback_len = [&](std::string_view kw, GravityCssLength& out_fb) -> bool {
            const auto pit = prop_map.find(prop_name);
            if (pit != prop_map.end()) {
                const bool full_author = (kw == "revert");
                std::vector<CandidateDecl> filtered;
                for (const CandidateDecl& cand : pit->second) {
                    if (full_author) {
                        if (cascade_origin_group(cand.key.tier) == 2U) continue;
                    } else if (!cand.key.is_pres_hint && cascade_origin_group(cand.key.tier) == 2U) {
                        continue;
                    }
                    filtered.push_back(cand);
                }
                if (const CandidateDecl* fw = select_winning_candidate(filtered)) {
                    if (parse_length_from_tokens(fw->tokens, elem_ctx, false, out_fb, &font_hint)) {
                        return true;
                    }
                }
            }
            if (kw == "revert") {
                out_fb = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                return true;
            }
            out_fb = target_len;
            return true;
        };
        auto resolve_kf_len = [&](const Declaration* d, float& out_px, float& out_pct,
                                  bool& out_pct_only, bool& out_calc, bool* out_is_auto = nullptr) -> bool {
            if (d == nullptr) {
                if (out_is_auto != nullptr) *out_is_auto = (target_len.unit == GRAVITY_LEN_AUTO);
                return to_px_pct(target_len, out_px, out_pct, out_pct_only, out_calc);
            }
            if (is_keyword_token(d->value_tokens, "revert-layer") ||
                is_keyword_token(d->value_tokens, "revert") ||
                is_keyword_token(d->value_tokens, "revert-rule")) {
                const std::string rkw = ascii_lower(d->value_tokens[0].text);
                GravityCssLength fb{};
                resolve_rollback_len(rkw, fb);
                if (fb.unit == GRAVITY_LEN_AUTO) {
                    if (out_is_auto != nullptr) *out_is_auto = true;
                    return false;
                }
                return to_px_pct(fb, out_px, out_pct, out_pct_only, out_calc);
            }
            GravityCssLength tmp{};
            if (!parse_length_from_tokens(d->value_tokens, elem_ctx, false, tmp, &font_hint)) {
                return false;
            }
            return to_px_pct(tmp, out_px, out_pct, out_pct_only, out_calc);
        };
        float px0 = 0.0F, pct0 = 0.0F, px1 = 0.0F, pct1 = 0.0F;
        bool p_only0 = false, calc0 = false, p_only1 = false, calc1 = false;
        bool is_auto0 = false, is_auto1 = false;
        const bool ok0 = resolve_kf_len(d0, px0, pct0, p_only0, calc0, &is_auto0);
        const bool ok1 = resolve_kf_len(d1, px1, pct1, p_only1, calc1, &is_auto1);
        if (!ok0 && !ok1 && is_auto0 && is_auto1) {
            target_len = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
            if (anim_tree != nullptr && anim_node != GRAVITY_NODE_INVALID) {
                auto dit = anim_tree->deferred_calcs.find(anim_node);
                if (dit != anim_tree->deferred_calcs.end()) dit->second.erase(prop_name);
            }
        } else if (ok0 && ok1) {
            const float px = px0 + (px1 - px0) * local_t;
            const float pct = pct0 + (pct1 - pct0) * local_t;
            if (!calc0 && !calc1 && p_only0 && p_only1) {
                target_len = GravityCssLength{GRAVITY_LEN_PERCENT, pct, 0.0F};
            } else if (!calc0 && !calc1 && !p_only0 && !p_only1 && std::fabs(pct) < 1e-6F) {
                target_len = GravityCssLength{GRAVITY_LEN_PX, px, 0.0F};
            } else {
                target_len = GravityCssLength{GRAVITY_LEN_CALC, px, pct};
            }
            if (anim_tree != nullptr && anim_node != GRAVITY_NODE_INVALID) {
                auto dit = anim_tree->deferred_calcs.find(anim_node);
                if (dit != anim_tree->deferred_calcs.end()) {
                    dit->second.erase(prop_name);
                }
            }
        }
    };
    struct AnimLenField {
        const char* prop;
        GravityCssLength* field;
    };
    const std::array<AnimLenField, 19> kAnimLenFields = {{
        {"width", &style.width},
        {"height", &style.height},
        {"min-width", &style.min_width},
        {"max-width", &style.max_width},
        {"min-height", &style.min_height},
        {"max-height", &style.max_height},
        {"top", &style.inset.top},
        {"right", &style.inset.right},
        {"bottom", &style.inset.bottom},
        {"left", &style.inset.left},
        {"margin-top", &style.margin.top},
        {"margin-right", &style.margin.right},
        {"margin-bottom", &style.margin.bottom},
        {"margin-left", &style.margin.left},
        {"padding-top", &style.padding.top},
        {"padding-right", &style.padding.right},
        {"padding-bottom", &style.padding.bottom},
        {"padding-left", &style.padding.left},
        {"flex-basis", &style.flex_basis}
    }};
    for (const AnimLenField& af : kAnimLenFields) {
        apply_anim_length(af.prop, *af.field, node, out_tree);
    }
    if (out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
        auto dit = out_tree->deferred_calcs.find(node);
        if (dit != out_tree->deferred_calcs.end()) {
            ext.has_calc_width = dit->second.contains("width");
            ext.has_calc_height = dit->second.contains("height");
        }
    }
    if (!has_important_winner("transform")) {
        if (const auto* d0 = extract_stop_override(s0, "transform")) {
            GravityCssTransform2D xf0{};
            GravityCssTransform2D xf1{};
            if (parse_transform_from_tokens(d0->value_tokens, style.font_size_px, xf0, &elem_ctx)) {
                if (const auto* d1 = extract_stop_override(s1, "transform")) {
                    if (parse_transform_from_tokens(d1->value_tokens, style.font_size_px, xf1, &elem_ctx)) {
                        style.transform.has_transform = true;
                        style.transform.a = xf0.a + (xf1.a - xf0.a) * local_t;
                        style.transform.b = xf0.b + (xf1.b - xf0.b) * local_t;
                        style.transform.c = xf0.c + (xf1.c - xf0.c) * local_t;
                        style.transform.d = xf0.d + (xf1.d - xf0.d) * local_t;
                        style.transform.tx = xf0.tx + (xf1.tx - xf0.tx) * local_t;
                        style.transform.ty = xf0.ty + (xf1.ty - xf0.ty) * local_t;
                    }
                } else {
                    style.transform = xf0;
                }
            }
        }
    }
}


void apply_resolved_properties(PropMap& prop_map,
                               GravityNodeId node,
                               const GravityComputedStyle& parent_style,
                               const GravityComputedStyleExt& parent_ext,
                               const GravityComputedStyle& initial_style,
                               const GravityComputedStyleExt& initial_ext,
                               const GravityCssResolveOptions& in_opts,
                               const GridAreaMap& parent_grid_areas,
                               const std::vector<const GravityCssStylesheet*>& sheets,
                               GravityStyleTree* out_tree,
                               GridAreaMap* out_own_grid_areas,
                               GravityComputedStyle& style,
                               GravityComputedStyleExt& ext,
                               float resolved_root_font_px = 0.0F,
                               bool is_root_element = false,
                               bool is_th_element = false,
                               const GravityDocument* doc = nullptr,
                               bool in_display_none = false,
                               bool in_flex_or_grid_fc = false,
                               float resolved_root_lh_px = 0.0F,
                               const GlobalLayerRegistry* layer_reg = nullptr,
                               const std::unordered_map<GravityNodeId, GravityCssContainerSizeEntry>*
                                   container_sizes = nullptr,
                               uint32_t pre_sib_idx = 0U,
                               uint32_t pre_sib_cnt = 0U,
                               GravityStyleTree::ExtraCssValues* out_extra_vals = nullptr,
                               bool may_have_size_container_ancestor = true) {
    CascadeApplyContext ctx{
        prop_map, node, parent_style, parent_ext, initial_style, initial_ext,
        in_opts, parent_grid_areas, sheets, out_tree, out_own_grid_areas,
        style, ext, resolved_root_font_px, is_root_element, is_th_element,
        doc, in_display_none, in_flex_or_grid_fc, resolved_root_lh_px,
        layer_reg, container_sizes, pre_sib_idx, pre_sib_cnt, out_extra_vals
    };
    ctx.fallback_root_font =
        in_opts.root_font_px > 0.0F ? in_opts.root_font_px
                                    : static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    ctx.incoming_root_font =
        resolved_root_font_px > 0.0F ? resolved_root_font_px : ctx.fallback_root_font;

    /* Phase 0: writing-mode & text-orientation (needed for logical viewport units & vertical ch). */
    apply_text_writing_early(ctx);

    if (pre_sib_cnt > 0U) {
        ctx.sib_idx = pre_sib_idx;
        ctx.sib_cnt = pre_sib_cnt;
    } else {
        compute_elem_sibling_pos(doc, node, ctx.sib_idx, ctx.sib_cnt);
    }

    ctx.quirks_table_reset =
        (doc != nullptr && node != GRAVITY_NODE_INVALID &&
         gravity_document_quirks_mode(doc) == GRAVITY_QUIRKS_YES &&
         gravity_dom_node_local_name(doc, node) == GRAVITY_ATOM_TABLE);

    /* Phase 1: root scrollbar viewport adjustment & CSS zoom. */
    apply_box_layout_root_and_zoom(ctx);

    /* Phase 2: font-size (needed so em on other properties uses element's own font-size). */
    apply_text_writing_font_size(ctx);

    /* Phase 3: initialize calc context & inherited extra CSS values. */
    ctx.elem_root_font =
        is_root_element ? style.font_size_px : (ctx.incoming_root_font * ctx.root_zoom_rel);
    float elem_cq_w = -1.0F;
    float elem_cq_h = -1.0F;
    if (may_have_size_container_ancestor &&
        doc != nullptr && node != GRAVITY_NODE_INVALID && out_tree != nullptr) {
        for (GravityNodeId anc = gravity_dom_node_parent(doc, node);
             anc != GRAVITY_NODE_INVALID;
             anc = gravity_dom_node_parent(doc, anc)) {
            if (gravity_dom_node_kind(doc, anc) != GRAVITY_NODE_ELEMENT ||
                anc >= out_tree->ext_styles.size()) {
                continue;
            }
            const GravityComputedStyleExt& aext = out_tree->ext_styles[anc];
            if (aext.container_type != GRAVITY_CONTAINER_INLINE_SIZE &&
                aext.container_type != GRAVITY_CONTAINER_SIZE) {
                continue;
            }
            if (container_sizes != nullptr) {
                auto csit = container_sizes->find(anc);
                if (csit != container_sizes->end()) {
                    elem_cq_w = csit->second.width_px;
                    elem_cq_h = (aext.container_type == GRAVITY_CONTAINER_SIZE)
                                    ? csit->second.height_px
                                    : -1.0F;
                    break;
                }
            }
            if (anc < out_tree->styles.size()) {
                const GravityComputedStyle& ast = out_tree->styles[anc];
                if (ast.width.unit == GRAVITY_LEN_PX) elem_cq_w = ast.width.value;
                if (aext.container_type == GRAVITY_CONTAINER_SIZE &&
                    ast.height.unit == GRAVITY_LEN_PX) {
                    elem_cq_h = ast.height.value;
                }
            }
            break;
        }
    }
    ctx.elem_cq_w = elem_cq_w;
    ctx.elem_cq_h = elem_cq_h;
    ctx.elem_ctx = GravityCssCalcContext{
        ctx.opts.viewport_width_px, ctx.opts.viewport_height_px, ctx.elem_root_font,
        style.font_size_px, -1.0F, ctx.wm_is_vert_flag, ctx.upright_flag,
        ctx.sib_idx, ctx.sib_cnt, ctx.elem_cq_w, ctx.elem_cq_h, ctx.eff_zoom};
    ctx.font_prop_ctx = ctx.elem_ctx;
    ctx.font_prop_ctx.font_px = parent_style.font_size_px * ctx.own_zoom;
    if (out_tree != nullptr && !out_tree->extra_css_values.empty() &&
        doc != nullptr && node != GRAVITY_NODE_INVALID) {
        const GravityNodeId fp = gravity_dom_flat_parent(doc, node);
        if (fp != GRAVITY_NODE_INVALID) {
            if (const auto peit = out_tree->extra_css_values.find(fp);
                peit != out_tree->extra_css_values.end()) {
                ctx.parent_extra_vals = peit->second;
            }
        }
    }
    ctx.extra_vals.has_tab_size = ctx.parent_extra_vals.has_tab_size;
    ctx.extra_vals.tab_size_is_len = ctx.parent_extra_vals.tab_size_is_len;
    ctx.extra_vals.tab_size_val = ctx.parent_extra_vals.tab_size_val;
    ctx.extra_vals.has_letter_spacing = ctx.parent_extra_vals.has_letter_spacing;
    ctx.extra_vals.letter_spacing_len = ctx.parent_extra_vals.letter_spacing_len;
    ctx.extra_vals.has_word_spacing = ctx.parent_extra_vals.has_word_spacing;
    ctx.extra_vals.orphans = ctx.parent_extra_vals.orphans;
    ctx.extra_vals.widows = ctx.parent_extra_vals.widows;
    ctx.extra_vals.has_image_resolution = ctx.parent_extra_vals.has_image_resolution;
    ctx.extra_vals.image_resolution_dppx = ctx.parent_extra_vals.image_resolution_dppx;
    ctx.extra_vals.extra_inh_props = ctx.parent_extra_vals.extra_inh_props;

    /* Phase 4: color-scheme & color (before currentcolor / light-dark() consumers). */
    apply_visual_fx_color_scheme_and_color(ctx);

    /* Phase 5: inherited typography, text, direction, font_metric_hint & logical->physical mapping. */
    apply_text_writing_inherited_and_logical(ctx);

    /* Phase 6: sizing, box edges, contain, containers, anchors, and table properties. */
    apply_box_layout_sizing_and_edges(ctx);

    /* Phase 7: borders, backgrounds, shadows, blend, clip, filter, mask, transforms, outline, opacity. */
    /* CSS Masking 1 §6.1: preserve valid `clip-path: url(...)` candidates across visual_fx validation,
       which only parses basic shapes / geometry boxes and erases unrecognized candidates from prop_map. */
    bool has_saved_url_cp = false;
    CandidateDecl best_url_cp{};
    if (auto cp_it = prop_map.find("clip-path"); cp_it != prop_map.end()) {
        auto is_url_clip_path_tokens = [](const std::vector<Token>& raw_toks) -> bool {
            const auto tr = trim_ws_token_edges(raw_toks);
            if (tr.empty()) return false;
            if (tr.size() == 1U && tr[0].kind == TokenKind::Url) {
                return !tr[0].attr_tainted;
            }
            if (tr.size() >= 2U && tr[0].kind == TokenKind::Function &&
                ascii_lower(tr[0].text) == "url" && tr.back().kind == TokenKind::RightParen) {
                size_t depth = 1U;
                for (size_t ti = 1U; ti < tr.size(); ++ti) {
                    if (tr[ti].attr_tainted) return false;
                    if (tr[ti].kind == TokenKind::Function || tr[ti].kind == TokenKind::LeftParen) ++depth;
                    else if (tr[ti].kind == TokenKind::RightParen) {
                        --depth;
                        if (depth == 0U && ti + 1U != tr.size()) return false;
                    }
                }
                return depth == 0U;
            }
            return false;
        };
        for (const CandidateDecl& cand : cp_it->second) {
            if (is_url_clip_path_tokens(cand.tokens)) {
                if (!has_saved_url_cp || compare_cascade_key(cand.key, best_url_cp.key) > 0) {
                    best_url_cp = cand;
                    has_saved_url_cp = true;
                }
            }
        }
    }
    apply_visual_fx_properties(ctx);
    if (has_saved_url_cp) {
        auto cp_it = prop_map.find("clip-path");
        bool url_wins = (cp_it == prop_map.end() || cp_it->second.empty());
        if (!url_wins) {
            const CandidateDecl* survivor = select_winning_candidate(cp_it->second);
            if (survivor == nullptr || compare_cascade_key(best_url_cp.key, survivor->key) > 0) {
                url_wins = true;
            }
        }
        if (url_wins) {
            ext.clip_path = initial_ext.clip_path;
            prop_map["clip-path"].push_back(std::move(best_url_cp));
        }
    }

    /* Phase 8: multicol, break-*, overflow, scrollbar-gutter, text-decoration/overflow/indent, line-clamp. */
    apply_text_writing_multicol_and_overflow(ctx);

    /* Phase 9: display, position, float, flex, align, grid, subgrid, grid-lanes, scroll-snap. */
    apply_box_layout_display_position_flex_grid(ctx);

    /* Phase 10: content, animations/transitions, extra serialized/inherited props, position-area, commit. */
    const GravityCssResolveOptions& opts = ctx.opts;
    const GravityCssCalcContext& elem_ctx = ctx.elem_ctx;
    const GravityCssCalcContext& font_prop_ctx = ctx.font_prop_ctx;
    const CssFontMetricHint& font_metric_hint = ctx.font_metric_hint;
    const GravityStyleTree::ExtraCssValues& parent_extra_vals = ctx.parent_extra_vals;
    GravityStyleTree::ExtraCssValues& extra_vals = ctx.extra_vals;

    bool has_pm_content = false;
    bool has_pm_anim = false;
    bool has_pm_trans = false;
    bool has_pm_overlay = false;
    for (const auto& [pmk, pmv] : prop_map) {
        if (pmv.empty()) continue;
        const std::string_view psv(pmk);
        if (psv == "content") has_pm_content = true;
        else if (psv == "overlay") has_pm_overlay = true;
        else if (psv.starts_with("animation")) has_pm_anim = true;
        else if (psv.starts_with("transition")) has_pm_trans = true;
    }

    if (has_pm_content) {
        if (auto it = prop_map.find("content"); it != prop_map.end()) {
            if (const CandidateDecl* w = select_winning_candidate(it->second)) {
                const int mode = eval_keyword("content", false, w);
                if (mode == 2 || is_keyword_token(w->tokens, "normal")) {
                    if (out_tree != nullptr && node != GRAVITY_NODE_INVALID &&
                        !out_tree->content_values.empty()) {
                        out_tree->content_values.erase(node);
                    }
                } else {
                    const std::string url_val = extract_first_url_token(w->tokens);
                    if (!url_val.empty()) {
                        const size_t n = std::min(url_val.size(), static_cast<size_t>(GRAVITY_CSS_URL_MAX - 1));
                        std::memcpy(ext.content_url, url_val.data(), n);
                        ext.content_url[n] = '\0';
                    }
                    if (out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                        const auto trimmed = trim_ws_token_edges(w->tokens);
                        const std::string ser_c = serialize_token_slice(trimmed, 0U, trimmed.size());
                        if (!ser_c.empty()) out_tree->content_values[node] = ser_c;
                        else if (!out_tree->content_values.empty()) out_tree->content_values.erase(node);
                    }
                }
            } else if (out_tree != nullptr && node != GRAVITY_NODE_INVALID &&
                       !out_tree->content_values.empty()) {
                out_tree->content_values.erase(node);
            }
        }
    } else if (out_tree != nullptr && node != GRAVITY_NODE_INVALID &&
               !out_tree->content_values.empty()) {
        out_tree->content_values.erase(node);
    }

    float anim_delay_sec = 0.0F;
    if (has_pm_anim) {
    if (auto it = prop_map.find("animation-name"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            const int mode = eval_keyword("animation-name", false, w);
            std::string nm;
            if (mode == 1) {
                nm = parent_style.animation_name;
            } else if (mode != 2 && !tokens_have_anim_taint(w->tokens)) {
                const auto trimmed_an = trim_ws_token_edges(w->tokens);
                if (trimmed_an.size() == 1U && trimmed_an[0].kind == TokenKind::Ident &&
                    ascii_lower(trimmed_an[0].text) != "none") {
                    nm = trimmed_an[0].text;
                } else if (std::any_of(trimmed_an.begin(), trimmed_an.end(),
                                       [](const Token& tk) { return tk.kind == TokenKind::Comma; })) {
                    std::vector<std::string> an_items;
                    bool ok_list = !trimmed_an.empty();
                    std::vector<Token> cur_an;
                    for (const Token& at : trimmed_an) {
                        if (at.kind == TokenKind::Comma) {
                            const auto c_tr = trim_ws_token_edges(cur_an);
                            if (c_tr.size() != 1U || c_tr[0].kind != TokenKind::Ident) {
                                ok_list = false;
                                break;
                            }
                            an_items.push_back(c_tr[0].text);
                            cur_an.clear();
                        } else {
                            cur_an.push_back(at);
                        }
                    }
                    if (ok_list) {
                        const auto c_tr = trim_ws_token_edges(cur_an);
                        if (c_tr.size() != 1U || c_tr[0].kind != TokenKind::Ident) {
                            ok_list = false;
                        } else {
                            an_items.push_back(c_tr[0].text);
                        }
                    }
                    if (ok_list && !an_items.empty()) {
                        for (size_t ai = 0U; ai < an_items.size(); ++ai) {
                            if (ai > 0U) nm.append(", ");
                            nm.append(an_items[ai]);
                        }
                    }
                } else if (w->tokens.size() >= 2U && w->tokens[0].kind == TokenKind::Function &&
                           ascii_lower(w->tokens[0].text) == "ident") {
                    for (size_t k = 1U; k + 1U < w->tokens.size(); ++k) {
                        const Token& itk = w->tokens[k];
                        if (itk.kind == TokenKind::RightParen) break;
                        if (itk.kind == TokenKind::Whitespace) continue;
                        if (itk.kind == TokenKind::String || itk.kind == TokenKind::Ident) {
                            nm.append(itk.text);
                        } else if (itk.kind == TokenKind::Number && itk.number_is_int) {
                            nm.append(std::to_string(static_cast<long long>(std::llround(itk.number_value))));
                        } else {
                            nm.clear();
                            break;
                        }
                    }
                    if (ascii_lower(nm) == "none") nm.clear();
                }
            }
            if (!nm.empty()) {
                const size_t n = std::min(nm.size(), static_cast<size_t>(GRAVITY_CSS_ANIM_NAME_MAX - 1));
                std::memcpy(style.animation_name, nm.data(), n);
                style.animation_name[n] = '\0';
            } else {
                style.animation_name[0] = '\0';
            }
        }
    }
    if (auto it = prop_map.find("animation-duration"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            double calc_sec = 0.0;
            if (evaluate_time_calc_sec(w->tokens, 0U, w->tokens.size(), elem_ctx, calc_sec)) {
                if (calc_sec >= 0.0 || !std::isfinite(calc_sec) || token_slice_is_calc(w->tokens)) {
                    style.animation_duration_sec = clamp_css_float(static_cast<float>(calc_sec), true);
                }
            } else {
                parse_duration_sec(w->tokens, style.animation_duration_sec);
            }
        }
    }
    if (auto it = prop_map.find("animation-iteration-count"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            if (w->tokens.size() == 1U && w->tokens[0].kind == TokenKind::Ident &&
                ascii_lower(w->tokens[0].text) == "infinite") {
                style.animation_iteration_count = -1.0F;
            } else {
                parse_float_val(w->tokens, style.animation_iteration_count);
            }
        }
    }
    if (auto it = prop_map.find("animation-delay"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            double calc_sec = 0.0;
            if (evaluate_time_calc_sec(w->tokens, 0U, w->tokens.size(), elem_ctx, calc_sec)) {
                anim_delay_sec = clamp_css_float(static_cast<float>(calc_sec), false);
            } else {
                parse_duration_sec(w->tokens, anim_delay_sec);
            }
        }
    }
    ext.animation_delay_s = anim_delay_sec;
    if (auto it = prop_map.find("animation-timing-function"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            std::string tf;
            for (const Token& tk : w->tokens) {
                if (tk.kind == TokenKind::Whitespace) { if (!tf.empty() && tf.back() != ' ') tf.push_back(' '); }
                else if (tk.kind == TokenKind::Function) { tf.append(tk.text); tf.push_back('('); }
                else if (tk.kind == TokenKind::RightParen) { tf.push_back(')'); }
                else if (tk.kind == TokenKind::Comma) { tf.append(", "); }
                else if (tk.kind == TokenKind::Ident) { tf.append(tk.text); }
                else if (tk.kind == TokenKind::Number) { tf.append(tk.text); }
                else if (tk.kind == TokenKind::Delim) { tf.push_back(tk.delim); }
            }
            while (!tf.empty() && tf.back() == ' ') tf.pop_back();
            const size_t n = std::min(tf.size(), static_cast<size_t>(GRAVITY_CSS_ANIM_NAME_MAX - 1));
            std::memcpy(ext.animation_timing_fn, tf.data(), n);
            ext.animation_timing_fn[n] = '\0';
        }
    }
    } /* has_pm_anim */
    if (gravity_dom_is_top_layer(doc, node) || gravity_dom_is_popover_open(doc, node)) {
        ext.overlay_auto = true;
    } else if (has_pm_overlay) {
        if (auto it = prop_map.find("overlay"); it != prop_map.end()) {
            if (const CandidateDecl* w = select_winning_candidate(it->second)) {
                const std::string ov = ident_lower(w->tokens);
                if (ov == "auto") ext.overlay_auto = true;
                else if (ov == "none") ext.overlay_auto = false;
            }
        }
    }
    if (has_pm_trans) {
    if (auto it = prop_map.find("transition-property"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            std::string tp = serialize_token_slice(w->tokens, 0U, w->tokens.size());
            if (!tp.empty()) {
                std::snprintf(ext.transition_property, sizeof(ext.transition_property), "%s", tp.c_str());
            }
        }
    }
    if (auto it = prop_map.find("transition-timing-function"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            std::string tf = serialize_token_slice(w->tokens, 0U, w->tokens.size());
            if (!tf.empty()) {
                std::snprintf(ext.transition_timing_fn, sizeof(ext.transition_timing_fn), "%s", tf.c_str());
            }
        }
    }
    if (auto it = prop_map.find("transition-behavior"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            const std::string tb = ascii_lower(serialize_token_slice(w->tokens, 0U, w->tokens.size()));
            ext.transition_behavior_discrete = (tb == "allow-discrete");
        }
    }
    if (auto it = prop_map.find("transition-delay"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            double calc_sec = 0.0;
            if (evaluate_time_calc_sec(w->tokens, 0U, w->tokens.size(), elem_ctx, calc_sec)) {
                ext.has_transition_delay = true;
                ext.transition_delay_s = clamp_css_float(static_cast<float>(calc_sec), false);
            } else if (parse_duration_sec(w->tokens, ext.transition_delay_s)) {
                ext.has_transition_delay = true;
            }
        }
    }
    if (auto it = prop_map.find("transition-duration"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            double calc_sec = 0.0;
            if (evaluate_time_calc_sec(w->tokens, 0U, w->tokens.size(), elem_ctx, calc_sec) &&
                (calc_sec >= 0.0 || !std::isfinite(calc_sec) || token_slice_is_calc(w->tokens))) {
                ext.has_transition_duration = true;
                ext.transition_duration_s = clamp_css_float(static_cast<float>(calc_sec), true);
            } else if (parse_duration_sec(w->tokens, ext.transition_duration_s) &&
                       ext.transition_duration_s >= 0.0F) {
                ext.has_transition_duration = true;
            }
        }
    } else if (auto it_tr = prop_map.find("transition"); it_tr != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it_tr->second)) {
            std::vector<Token> single(1U);
            bool saw_dur = false;
            bool saw_delay = false;
            for (size_t ti = 0U; ti < w->tokens.size(); ++ti) {
                const Token& tk = w->tokens[ti];
                if (tk.kind == TokenKind::Dimension) {
                    single[0] = tk;
                    float sec = 0.0F;
                    if (parse_duration_sec(single, sec)) {
                        if (!saw_dur && sec >= 0.0F) {
                            saw_dur = true;
                            ext.has_transition_duration = true;
                            ext.transition_duration_s = sec;
                        } else if (!saw_delay && !ext.has_transition_delay) {
                            saw_delay = true;
                            ext.has_transition_delay = true;
                            ext.transition_delay_s = sec;
                        }
                    }
                } else if (tk.kind == TokenKind::Function) {
                    const std::string fn = ascii_lower(tk.text);
                    if (fn == "steps" || fn == "cubic-bezier") {
                        size_t p_end = ti + 1U;
                        size_t depth = 1U;
                        while (p_end < w->tokens.size() && depth > 0U) {
                            if (w->tokens[p_end].kind == TokenKind::Function ||
                                w->tokens[p_end].kind == TokenKind::LeftParen) {
                                ++depth;
                            } else if (w->tokens[p_end].kind == TokenKind::RightParen) {
                                --depth;
                            }
                            ++p_end;
                        }
                        if (ext.transition_timing_fn[0] == '\0') {
                            const std::string fn_s = serialize_token_slice(w->tokens, ti, p_end);
                            std::snprintf(ext.transition_timing_fn, sizeof(ext.transition_timing_fn),
                                          "%s", fn_s.c_str());
                        }
                        ti = (p_end > 0U) ? (p_end - 1U) : ti;
                    }
                } else if (tk.kind == TokenKind::Ident) {
                    const std::string lw = ascii_lower(tk.text);
                    if (lw == "allow-discrete" || lw == "normal") {
                        if (lw == "allow-discrete") ext.transition_behavior_discrete = true;
                    } else if (lw == "ease" || lw == "linear" || lw == "ease-in" ||
                               lw == "ease-out" || lw == "ease-in-out" ||
                               lw == "step-start" || lw == "step-end") {
                        if (ext.transition_timing_fn[0] == '\0') {
                            std::snprintf(ext.transition_timing_fn, sizeof(ext.transition_timing_fn),
                                          "%s", lw.c_str());
                        }
                    } else if (ext.transition_property[0] == '\0') {
                        std::snprintf(ext.transition_property, sizeof(ext.transition_property),
                                      "%s", tk.text.c_str());
                    }
                }
            }
        }
    }
    } /* has_pm_trans */
    if (has_pm_anim) {
        if (out_tree != nullptr && node != GRAVITY_NODE_INVALID && style.animation_name[0] != '\0') {
            out_tree->pre_anim_styles[node] = style;
        }
        apply_keyframe_animation(prop_map, sheets, opts, elem_ctx, font_metric_hint, anim_delay_sec,
                                 node, out_tree, style, ext, layer_reg);
    }

    {
        auto fmt_extra_val = [&](const std::vector<Token>& vtoks,
                                 const GravityCssCalcContext& ctx_use) -> std::string {
            std::string out;
            for (size_t i = 0U; i < vtoks.size() && vtoks[i].kind != TokenKind::Eof; ++i) {
                const Token& tk = vtoks[i];
                if (tk.kind == TokenKind::Function && is_css_math_function_name(ascii_lower(tk.text))) {
                    size_t d = 1U;
                    size_t j = i + 1U;
                    while (j < vtoks.size() && d > 0U) {
                        if (vtoks[j].kind == TokenKind::Function || vtoks[j].kind == TokenKind::LeftParen) ++d;
                        else if (vtoks[j].kind == TokenKind::RightParen) --d;
                        ++j;
                    }
                    if (d == 0U) {
                        std::vector<Token> mt(vtoks.begin() + static_cast<ptrdiff_t>(i),
                                              vtoks.begin() + static_cast<ptrdiff_t>(j));
                        double dv = 0.0;
                        bool ip = false;
                        std::string cs;
                        if (evaluate_scalar_or_pct_calc_ex(mt, 0U, mt.size(), ctx_use,
                                                           true, true, ip, dv)) {
                            if (std::isnan(dv)) dv = 0.0;
                            char buf[48];
                            const double rnd = std::round(dv);
                            if (std::fabs(dv - rnd) < 1e-5) {
                                out.append(std::to_string(static_cast<long long>(rnd)));
                            } else {
                                std::snprintf(buf, sizeof(buf), "%.6g", dv);
                                out.append(buf);
                            }
                            if (ip) out.push_back('%');
                            i = j - 1U;
                            continue;
                        }
                        if (format_deferred_calc_computed(mt, ctx_use, &font_metric_hint, cs)) {
                            out.append(cs);
                            i = j - 1U;
                            continue;
                        }
                    }
                }
                if (tk.kind == TokenKind::Function && ascii_lower(tk.text) == "url") {
                    size_t j = i + 1U;
                    std::string u;
                    while (j < vtoks.size() && vtoks[j].kind != TokenKind::RightParen) {
                        if (vtoks[j].kind == TokenKind::String || vtoks[j].kind == TokenKind::Ident) {
                            u = vtoks[j].text;
                        }
                        ++j;
                    }
                    out.append("url(\"");
                    out.append(u);
                    out.append("\")");
                    if (j < vtoks.size()) i = j;
                    continue;
                }
                if (tk.kind == TokenKind::Url) {
                    out.append("url(\"");
                    out.append(tk.text);
                    out.append("\")");
                    continue;
                }
                if (tk.kind == TokenKind::Function) { out.append(tk.text); out.push_back('('); continue; }
                if (tk.kind == TokenKind::String) { out.push_back('"'); out.append(tk.text); out.push_back('"'); continue; }
                if (tk.kind == TokenKind::Percentage) { out.append(tk.text); out.push_back('%'); continue; }
                if (tk.kind == TokenKind::Dimension) { out.append(tk.text); out.append(tk.unit); continue; }
                if (tk.kind == TokenKind::Whitespace) {
                    if (!out.empty() && out.back() != ' ' && out.back() != '(') out.push_back(' ');
                    continue;
                }
                if (tk.kind == TokenKind::Comma) {
                    if (!out.empty() && out.back() == ' ') out.pop_back();
                    out.append(", ");
                    continue;
                }
                if (tk.kind == TokenKind::RightParen) {
                    if (!out.empty() && out.back() == ' ') out.pop_back();
                    out.push_back(')');
                    continue;
                }
                if (tk.kind == TokenKind::Ident) {
                    out.append(css_escape_ident_string(tk.text));
                } else {
                    out.append(tk.text);
                }
            }
            return trim_ascii_ws(out);
        };
        static constexpr auto kExtraInhProps = std::to_array<const char*>({
            "font-variant", "font-feature-settings", "font-palette",
            "font-size-adjust", "font-variant-alternates", "font-variation-settings",
            "font-width", "font-stretch", "font-kerning", "font-optical-sizing",
            "font-synthesis", "font-synthesis-small-caps", "font-synthesis-style",
            "font-synthesis-weight", "font-synthesis-position",
            "font-variant-caps", "font-variant-east-asian", "font-variant-ligatures",
            "font-variant-numeric", "font-variant-position",
            "hyphens", "hyphenate-character", "hyphenate-limit-chars", "hyphenate-limit-lines",
            "text-justify", "text-align-last", "text-transform",
            "text-underline-position", "text-combine-upright", "text-decoration-skip-ink",
            "text-emphasis", "text-emphasis-color", "text-emphasis-position", "text-emphasis-style",
            "unicode-bidi", "quotes", "line-break", "text-autospace", "overflow-wrap", "word-break",
            "print-color-adjust", "color-adjust", "clip-rule",
            "cursor", "fill-opacity", "math-depth",
            "stroke-dasharray", "stroke-dashoffset", "stroke-width"
        });
        static const std::unordered_set<std::string_view> kExtraInhSet(
            kExtraInhProps.begin(), kExtraInhProps.end());
        static constexpr auto kExtraSerProps = std::to_array<std::string_view>({
            "initial-letter", "text-box-edge", "view-transition-class",
            "view-transition-name", "offset-rotate", "offset-path",
            "animation", "animation-direction", "animation-fill-mode",
            "animation-play-state", "animation-composition",
            "animation-range", "animation-range-start", "animation-range-end",
            "animation-iteration-count", "animation-timeline",
            "transition",
            "text-decoration", "text-decoration-style",
            "border-image-slice", "border-image-source", "corner-shape",
            "filter", "offset-distance", "shape-margin",
            "background-position-x", "background-position-y", "background-size", "display",
            "scroll-padding-top", "scroll-padding-bottom",
            "scroll-padding-left", "scroll-padding-right",
            "cx", "cy", "rx", "ry", "x", "y",
            "clip", "clip-path", "mask", "mask-border", "mask-border-mode",
            "mask-border-outset", "mask-border-repeat", "mask-border-slice",
            "mask-border-source", "mask-border-width", "mask-clip", "mask-composite",
            "mask-image", "mask-mode", "mask-origin", "mask-position", "mask-repeat",
            "mask-size", "mask-type",
            "anchor-name", "position-anchor", "position-area",
            "position-try-fallbacks", "position-try-order",
            "contain-intrinsic-size", "contain-intrinsic-width", "contain-intrinsic-height",
            "contain-intrinsic-inline-size", "contain-intrinsic-block-size",
            "perspective", "perspective-origin", "column-fill", "column-span",
            "column-wrap", "column-rule-style", "image-orientation", "image-rendering",
            "content-visibility",
            "background-attachment", "background-blend-mode", "background-clip",
            "background-origin", "background-repeat", "border-image-repeat",
            "column-height",
            "object-view-box", "overflow-clip-margin", "scroll-axis-lock",
            "backface-visibility"
        });
        static const std::unordered_set<std::string_view> kExtraSerSet(
            kExtraSerProps.begin(), kExtraSerProps.end());
        static constexpr std::array<std::string_view, 7> kRandomFixedOverrideProps = {{
            "translate", "text-indent", "flex-basis",
            "border-top-left-radius", "border-top-right-radius",
            "border-bottom-left-radius", "border-bottom-right-radius"
        }};
        static const std::unordered_set<std::string_view> kRandomOverrideSet(
            kRandomFixedOverrideProps.begin(), kRandomFixedOverrideProps.end());

        for (auto& [eps, pm_cands] : prop_map) {
            if (pm_cands.empty()) continue;
            const std::string_view ep_sv(eps);
            if (kExtraInhSet.contains(ep_sv)) {
                const CandidateDecl* w = select_winning_candidate(pm_cands);
                const int mode = eval_keyword(eps.c_str(), true, w);
                if (mode == 1) {
                    /* inherit */
                } else if (mode == 2) {
                    extra_vals.extra_inh_props.erase(eps);
                } else {
                    const GravityCssCalcContext& ctx_use =
                        ep_sv.starts_with("font-") ? font_prop_ctx : elem_ctx;
                    if (ep_sv == "fill-opacity") {
                        double dv = 1.0;
                        bool is_pct = false;
                        bool ok_fo = true;
                        if (w->tokens.size() == 1U && w->tokens[0].kind == TokenKind::Percentage) {
                            dv = std::clamp(w->tokens[0].number_value / 100.0, 0.0, 1.0);
                        } else if (evaluate_scalar_or_pct_calc_ex(w->tokens, 0U, w->tokens.size(),
                                                                  ctx_use, true, true, is_pct, dv)) {
                            if (is_pct) dv /= 100.0;
                            dv = std::isnan(dv) ? 0.0 : std::clamp(dv, 0.0, 1.0);
                        } else if (w->tokens.size() == 1U && w->tokens[0].kind == TokenKind::Number) {
                            dv = std::clamp(w->tokens[0].number_value, 0.0, 1.0);
                        } else {
                            ok_fo = false;
                        }
                        if (ok_fo) {
                            char buf[48];
                            std::snprintf(buf, sizeof(buf), "%.6g", dv);
                            extra_vals.extra_inh_props[eps] = std::string(buf);
                        }
                    } else if (ep_sv == "math-depth") {
                        const auto trimmed_md = trim_ws_token_edges(w->tokens);
                        if (trimmed_md.size() >= 3U && trimmed_md[0].kind == TokenKind::Function &&
                            ascii_lower(trimmed_md[0].text) == "add" &&
                            trimmed_md.back().kind == TokenKind::RightParen) {
                            std::vector<Token> inner_md(trimmed_md.begin() + 1U, trimmed_md.end() - 1U);
                            const std::string fv = fmt_extra_val(inner_md, ctx_use);
                            if (!fv.empty()) extra_vals.extra_inh_props[eps] = fv;
                        } else {
                            const std::string fv = fmt_extra_val(w->tokens, ctx_use);
                            if (!fv.empty()) extra_vals.extra_inh_props[eps] = fv;
                        }
                    } else if (ep_sv == "font-palette") {
                        std::string pm_canon;
                        if (canonicalize_palette_mix_tokens(w->tokens, &ctx_use, pm_canon)) {
                            extra_vals.extra_inh_props[eps] = std::move(pm_canon);
                        } else {
                            const std::string fv = fmt_extra_val(w->tokens, ctx_use);
                            if (!fv.empty()) extra_vals.extra_inh_props[eps] = fv;
                        }
                    } else if (ep_sv == "font-stretch" || ep_sv == "font-width") {
                        const auto tr = trim_ws_token_edges(w->tokens);
                        bool mapped_fs = false;
                        if (tr.size() == 1U && tr[0].kind == TokenKind::Ident) {
                            const std::string lw = ascii_lower(tr[0].text);
                            if (lw == "normal") { extra_vals.extra_inh_props[eps] = "100%"; mapped_fs = true; }
                            else if (lw == "ultra-condensed") { extra_vals.extra_inh_props[eps] = "50%"; mapped_fs = true; }
                            else if (lw == "extra-condensed") { extra_vals.extra_inh_props[eps] = "62.5%"; mapped_fs = true; }
                            else if (lw == "condensed") { extra_vals.extra_inh_props[eps] = "75%"; mapped_fs = true; }
                            else if (lw == "semi-condensed") { extra_vals.extra_inh_props[eps] = "87.5%"; mapped_fs = true; }
                            else if (lw == "semi-expanded") { extra_vals.extra_inh_props[eps] = "112.5%"; mapped_fs = true; }
                            else if (lw == "expanded") { extra_vals.extra_inh_props[eps] = "125%"; mapped_fs = true; }
                            else if (lw == "extra-expanded") { extra_vals.extra_inh_props[eps] = "150%"; mapped_fs = true; }
                            else if (lw == "ultra-expanded") { extra_vals.extra_inh_props[eps] = "200%"; mapped_fs = true; }
                        }
                        if (!mapped_fs) {
                            const std::string fv = fmt_extra_val(w->tokens, ctx_use);
                            if (!fv.empty()) extra_vals.extra_inh_props[eps] = fv;
                        }
                    } else {
                        const std::string fv = fmt_extra_val(w->tokens, ctx_use);
                        if (!fv.empty()) extra_vals.extra_inh_props[eps] = fv;
                    }
                }
            }
            if (kExtraSerSet.contains(ep_sv)) {
                const CandidateDecl* w = select_winning_candidate(pm_cands);
                const int mode = eval_keyword(eps.c_str(), false, w);
                if (mode == 1) {
                    auto pit = parent_extra_vals.extra_ser_props.find(eps);
                    if (pit != parent_extra_vals.extra_ser_props.end()) {
                        extra_vals.extra_ser_props[eps] = pit->second;
                    }
                } else if (mode != 2) {
                    const std::string fv = fmt_extra_val(w->tokens, elem_ctx);
                    if (!fv.empty()) {
                        bool handled_ser = false;
                        if (ep_sv == "filter" && w->tokens.size() >= 3U &&
                            w->tokens[0].kind == TokenKind::Function &&
                            ascii_lower(w->tokens[0].text) == "drop-shadow" &&
                            w->tokens.back().kind == TokenKind::RightParen) {
                            std::string col_s;
                            std::vector<std::string> lens;
                            for (size_t fi = 1U; fi + 1U < w->tokens.size(); ++fi) {
                                const Token& ft = w->tokens[fi];
                                if (ft.kind == TokenKind::Whitespace) continue;
                                if (ft.kind == TokenKind::Dimension) {
                                    lens.push_back(ft.text + ft.unit);
                                } else if (ft.kind == TokenKind::Ident) {
                                    GravityCssColor fc{};
                                    if (parse_color_from_tokens(std::vector<Token>{ft}, style.color, fc)) {
                                        col_s = (fc.a == 255U)
                                            ? ("rgb(" + std::to_string(fc.r) + ", " + std::to_string(fc.g) + ", " + std::to_string(fc.b) + ")")
                                            : ("rgba(" + std::to_string(fc.r) + ", " + std::to_string(fc.g) + ", " + std::to_string(fc.b) + ", " + std::to_string(static_cast<double>(fc.a) / 255.0) + ")");
                                    }
                                }
                            }
                            if (!col_s.empty() && lens.size() >= 2U) {
                                std::string ds = "drop-shadow(" + col_s;
                                for (const std::string& ls : lens) {
                                    ds.push_back(' ');
                                    ds.append(ls);
                                }
                                ds.push_back(')');
                                extra_vals.extra_ser_props[eps] = std::move(ds);
                                handled_ser = true;
                            }
                        } else if (ep_sv == "clip") {
                            const std::string lfv = ascii_lower(fv);
                            if (lfv.rfind("rect(", 0U) == 0U && fv.back() == ')') {
                                std::vector<Token> itoks;
                                tokenize_css(fv.substr(5U, fv.size() - 6U), itoks);
                                auto parts = split_tokens_by_comma(itoks);
                                if (parts.size() == 1U) parts = split_tokens_by_space(itoks);
                                if (parts.size() == 4U) {
                                    std::string out_r = "rect(";
                                    for (size_t pi = 0U; pi < 4U; ++pi) {
                                        if (pi > 0U) out_r.append(", ");
                                        out_r.append(fmt_extra_val(parts[pi], elem_ctx));
                                    }
                                    out_r.push_back(')');
                                    extra_vals.extra_ser_props[eps] = std::move(out_r);
                                    handled_ser = true;
                                }
                            }
                        } else if (ep_sv == "clip-path" || ep_sv == "object-view-box") {
                            std::string sv = fv;
                            if (ep_sv == "clip-path") {
                                constexpr std::string_view kDefaultClipBox = " border-box";
                                if (sv.size() > kDefaultClipBox.size() &&
                                    sv.find('(') != std::string::npos &&
                                    ascii_lower(sv.substr(sv.size() - kDefaultClipBox.size())) == kDefaultClipBox) {
                                    sv = sv.substr(0U, sv.size() - kDefaultClipBox.size());
                                }
                            }
                            /* CSS Shapes 1 §10: xywh() and rect() compute to equivalent inset(). */
                            const std::string lsv = ascii_lower(sv);
                            if (lsv.rfind("xywh(", 0U) == 0U || lsv.rfind("rect(", 0U) == 0U) {
                                const size_t open_p = sv.find('(');
                                size_t close_p = std::string::npos;
                                int pd = 0;
                                for (size_t ci = open_p; ci < sv.size(); ++ci) {
                                    if (sv[ci] == '(') ++pd;
                                    else if (sv[ci] == ')') {
                                        --pd;
                                        if (pd == 0) { close_p = ci; break; }
                                    }
                                }
                                if (close_p != std::string::npos) {
                                    const bool is_xywh = (lsv[0] == 'x');
                                    const std::string inner = sv.substr(open_p + 1U, close_p - open_p - 1U);
                                    const std::string suffix = sv.substr(close_p + 1U);
                                    std::vector<Token> itoks;
                                    tokenize_css(inner, itoks);
                                    const auto parts = split_tokens_by_space(itoks);
                                    size_t round_i = parts.size();
                                    for (size_t pi = 0U; pi < parts.size(); ++pi) {
                                        if (parts[pi].size() == 1U && parts[pi][0].kind == TokenKind::Ident &&
                                            ascii_lower(parts[pi][0].text) == "round") {
                                            round_i = pi;
                                            break;
                                        }
                                    }
                                    if (round_i == 4U) {
                                        struct LinVal { double pct = 0.0; double px = 0.0; bool ok = false; };
                                        auto parse_lin = [&](const std::vector<Token>& pt) -> LinVal {
                                            if (pt.size() == 1U && pt[0].kind == TokenKind::Percentage) {
                                                return LinVal{pt[0].number_value, 0.0, true};
                                            }
                                            GravityCssLength l{};
                                            if (parse_length_from_tokens(pt, elem_ctx, false, l, &font_metric_hint)) {
                                                if (l.unit == GRAVITY_LEN_PX) return LinVal{0.0, static_cast<double>(l.value), true};
                                                if (l.unit == GRAVITY_LEN_PERCENT) return LinVal{static_cast<double>(l.value), 0.0, true};
                                                if (l.unit == GRAVITY_LEN_CALC) return LinVal{static_cast<double>(l.percent), static_cast<double>(l.value), true};
                                            }
                                            return LinVal{};
                                        };
                                        auto fmt_lin = [](double pct, double px) -> std::string {
                                            constexpr double kZeroEps = 1.0e-6;
                                            auto fn = [](double v) -> std::string {
                                                double r = std::round(v * 10000.0) / 10000.0;
                                                if (std::fabs(r) < 1.0e-9) r = 0.0;
                                                char b[48];
                                                std::snprintf(b, sizeof(b), "%.6g", r);
                                                return std::string(b);
                                            };
                                            const bool zp = std::fabs(pct) < kZeroEps;
                                            const bool zx = std::fabs(px) < kZeroEps;
                                            if (zp && zx) return "0px";
                                            if (zp) return fn(px) + "px";
                                            if (zx) return fn(pct) + "%";
                                            return "calc(" + fn(pct) + "% " + (px < 0.0 ? ("- " + fn(-px)) : ("+ " + fn(px))) + "px)";
                                        };
                                        std::string s4[4];
                                        bool ok4 = true;
                                        if (is_xywh) {
                                            const LinVal lx = parse_lin(parts[0]);
                                            const LinVal ly = parse_lin(parts[1]);
                                            const LinVal lw = parse_lin(parts[2]);
                                            const LinVal lh = parse_lin(parts[3]);
                                            if (lx.ok && ly.ok && lw.ok && lh.ok) {
                                                s4[0] = fmt_lin(ly.pct, ly.px);
                                                s4[1] = fmt_lin(100.0 - lx.pct - lw.pct, -(lx.px + lw.px));
                                                s4[2] = fmt_lin(100.0 - ly.pct - lh.pct, -(ly.px + lh.px));
                                                s4[3] = fmt_lin(lx.pct, lx.px);
                                            } else {
                                                ok4 = false;
                                            }
                                        } else {
                                            auto is_auto_pt = [](const std::vector<Token>& pt) {
                                                return pt.size() == 1U && pt[0].kind == TokenKind::Ident &&
                                                       ascii_lower(pt[0].text) == "auto";
                                            };
                                            for (size_t k = 0U; k < 4U; ++k) {
                                                if (is_auto_pt(parts[k])) {
                                                    s4[k] = "0%";
                                                } else {
                                                    const LinVal lv = parse_lin(parts[k]);
                                                    if (!lv.ok) { ok4 = false; break; }
                                                    if (k == 1U || k == 2U) {
                                                        s4[k] = fmt_lin(100.0 - lv.pct, -lv.px);
                                                    } else {
                                                        s4[k] = fmt_lin(lv.pct, lv.px);
                                                    }
                                                }
                                            }
                                        }
                                        if (ok4) {
                                            size_t n_out = 4U;
                                            if (s4[3] == s4[1]) {
                                                n_out = 3U;
                                                if (s4[2] == s4[0]) {
                                                    n_out = 2U;
                                                    if (s4[1] == s4[0]) n_out = 1U;
                                                }
                                            }
                                            std::string out_ins = "inset(" + s4[0];
                                            for (size_t k = 1U; k < n_out; ++k) { out_ins.push_back(' '); out_ins.append(s4[k]); }
                                            if (round_i < parts.size()) {
                                                out_ins.append(" round");
                                                for (size_t pi = round_i + 1U; pi < parts.size(); ++pi) {
                                                    out_ins.push_back(' ');
                                                    out_ins.append(fmt_extra_val(parts[pi], elem_ctx));
                                                }
                                            }
                                            out_ins.push_back(')');
                                            out_ins.append(suffix);
                                            extra_vals.extra_ser_props[eps] = std::move(out_ins);
                                            handled_ser = true;
                                        }
                                    }
                                }
                            }
                            if (!handled_ser) {
                                extra_vals.extra_ser_props[eps] = std::move(sv);
                                handled_ser = true;
                            }
                        }
                        if (!handled_ser) {
                            extra_vals.extra_ser_props[eps] = fv;
                        }
                    }
                }
            }
            if (kRandomOverrideSet.contains(ep_sv)) {
                const CandidateDecl* w = select_winning_candidate(pm_cands);
                if (w != nullptr && tokens_have_random_fn(w->tokens)) {
                    const std::string fv = fmt_extra_val(w->tokens, elem_ctx);
                    if (!fv.empty()) extra_vals.extra_ser_props[eps] = fv;
                }
            }
        }
    }
    apply_box_layout_position_area(ctx);
    if (out_extra_vals != nullptr) {
        *out_extra_vals = extra_vals;
    }
    if (out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
        const bool any_extra =
            extra_vals.has_tab_size || extra_vals.has_letter_spacing || extra_vals.has_word_spacing ||
            extra_vals.orphans != 2 || extra_vals.widows != 2 ||
            extra_vals.has_image_resolution || extra_vals.has_translate ||
            extra_vals.has_bg_image || extra_vals.has_color_srgb ||
            !extra_vals.extra_ser_props.empty() || !extra_vals.extra_inh_props.empty();
        if (any_extra) {
            out_tree->extra_css_values[node] = std::move(extra_vals);
        } else if (!out_tree->extra_css_values.empty()) {
            out_tree->extra_css_values.erase(node);
        }
    }
}

using CounterTable = std::unordered_map<std::string, std::vector<int32_t>>;

bool validate_property_value_syntax(std::string_view syntax_in,
                                    const std::vector<Token>& tokens,
                                    bool prefers_dark) {
    const std::string syn = trim_ascii_ws(syntax_in);
    if (syn.empty() || syn == "*") return true;
    const auto trimmed = trim_ws_token_edges(tokens);
    if (trimmed.empty()) return false;
    GravityCssCalcContext ctx{};
    ctx.viewport_width_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_WIDTH);
    ctx.viewport_height_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT);
    ctx.root_font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    ctx.font_px = ctx.root_font_px;

    auto validate_single = [&](std::string_view part, const std::vector<Token>& grp) -> bool {
        if (grp.empty()) return false;
        if (part == "<color>") {
            GravityCssColor c{};
            return parse_color_with_scheme(grp, GravityCssColor{0, 0, 0, 255}, prefers_dark, c);
        }
        if (part == "<length>") {
            GravityCssLength l{};
            return parse_length_from_tokens(grp, ctx, false, l) && l.unit != GRAVITY_LEN_PERCENT;
        }
        if (part == "<length-percentage>") {
            GravityCssLength l{};
            return parse_length_from_tokens(grp, ctx, false, l);
        }
        if (part == "<percentage>") {
            bool is_p = false;
            double dv = 0.0;
            return (grp.size() == 1U && grp[0].kind == TokenKind::Percentage) ||
                   (token_slice_is_calc(grp) &&
                    evaluate_scalar_or_pct_calc_ex(grp, 0U, grp.size(), ctx, true, true, is_p, dv) && is_p);
        }
        if (part == "<number>") {
            double nv = 0.0;
            return (grp.size() == 1U && grp[0].kind == TokenKind::Number) ||
                   (token_slice_is_calc(grp) && parse_scalar_number_ex(grp, ctx, false, nv));
        }
        if (part == "<integer>") {
            double nv = 0.0;
            return (grp.size() == 1U && grp[0].kind == TokenKind::Number && grp[0].number_is_int) ||
                   (token_slice_is_calc(grp) && parse_scalar_number_ex(grp, ctx, false, nv) &&
                    std::isfinite(nv) && std::fabs(nv - std::round(nv)) < 1e-4);
        }
        if (part == "<angle>") {
            double deg = 0.0;
            return evaluate_angle_calc_deg(grp, 0U, grp.size(), ctx, deg);
        }
        if (part == "<time>") {
            double sec = 0.0;
            return evaluate_time_calc_sec(grp, 0U, grp.size(), ctx, sec);
        }
        if (part == "<resolution>") {
            double dppx = 0.0;
            return evaluate_resolution_calc_dppx(grp, 0U, grp.size(), ctx, dppx);
        }
        if (part == "<string>") {
            return grp.size() == 1U && grp[0].kind == TokenKind::String;
        }
        if (part == "<url>") {
            if (grp.size() == 1U && grp[0].kind == TokenKind::Url) return true;
            if (grp.size() >= 2U && grp[0].kind == TokenKind::Function &&
                ascii_lower(grp[0].text) == "url" && grp.back().kind == TokenKind::RightParen) {
                return true;
            }
            return false;
        }
        if (part == "<image>") {
            if (grp.size() == 1U && grp[0].kind == TokenKind::Url) return true;
            if (grp[0].kind == TokenKind::Function) {
                const std::string fn = ascii_lower(grp[0].text);
                if (fn == "url" || fn == "src" || fn == "image" || fn == "image-set" ||
                    fn == "-webkit-image-set") {
                    return true;
                }
                GravityCssGradient dg{};
                GravityCssGradientKind dk{};
                bool drep = false;
                float dcx = 50.0F, dcy = 50.0F;
                if (parse_gradient_ex_from_tokens(grp, GravityCssColor{0, 0, 0, 255}, dg, dk, drep, dcx, dcy)) {
                    return true;
                }
            }
            return false;
        }
        if (part == "<custom-ident>") {
            if (grp.size() != 1U || grp[0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(grp[0].text);
            return lw != "initial" && lw != "inherit" && lw != "unset" &&
                   lw != "revert" && lw != "revert-layer" && lw != "revert-rule" &&
                   lw != "default";
        }
        if (part == "<ident>") {
            return grp.size() == 1U && grp[0].kind == TokenKind::Ident;
        }
        if (part == "<transform-function>" || part == "<transform-list>") {
            return grp[0].kind == TokenKind::Function && grp.back().kind == TokenKind::RightParen;
        }
        return grp.size() == 1U && grp[0].kind == TokenKind::Ident &&
               ascii_lower(grp[0].text) == part;
    };

    size_t pos = 0U;
    while (pos <= syn.size()) {
        size_t bar = syn.find('|', pos);
        if (bar == std::string::npos) bar = syn.size();
        const std::string part = ascii_lower(trim_ascii_ws(std::string_view(syn).substr(pos, bar - pos)));
        if (!part.empty()) {
            const char mult = part.back();
            if (mult == '+' || mult == '#') {
                const std::string_view base = std::string_view(part).substr(0U, part.size() - 1U);
                const auto items = (mult == '#') ? split_tokens_by_comma(trimmed)
                                                 : split_tokens_by_space(trimmed);
                if (!items.empty()) {
                    bool all_ok = true;
                    for (const auto& item : items) {
                        if (!validate_single(base, trim_ws_token_edges(item))) {
                            all_ok = false;
                            break;
                        }
                    }
                    if (all_ok) return true;
                }
            } else if (part == "<transform-list>") {
                const auto items = split_tokens_by_space(trimmed);
                if (!items.empty()) {
                    bool all_ok = true;
                    for (const auto& item : items) {
                        if (!validate_single(part, trim_ws_token_edges(item))) {
                            all_ok = false;
                            break;
                        }
                    }
                    if (all_ok) return true;
                }
            } else if (validate_single(part, trimmed)) {
                return true;
            }
        }
        pos = bar + 1U;
    }
    return false;
}

std::string format_counter_value(int32_t value, std::string_view style_kw) {
    if (style_kw == "lower-alpha" || style_kw == "lower-latin" ||
        style_kw == "upper-alpha" || style_kw == "upper-latin") {
        if (value <= 0) return std::to_string(value);
        const char base = (style_kw[0] == 'u') ? 'A' : 'a';
        std::string out;
        int32_t v = value;
        while (v > 0) {
            --v;
            out.push_back(static_cast<char>(base + (v % 26)));
            v /= 26;
        }
        std::reverse(out.begin(), out.end());
        return out;
    }
    if (style_kw == "lower-roman" || style_kw == "upper-roman") {
        if (value <= 0 || value >= 4000) return std::to_string(value);
        static constexpr std::array<std::pair<int32_t, std::string_view>, 13> kRomans = {{
            {1000, "m"}, {900, "cm"}, {500, "d"}, {400, "cd"}, {100, "c"}, {90, "xc"},
            {50, "l"}, {40, "xl"}, {10, "x"}, {9, "ix"}, {5, "v"}, {4, "iv"}, {1, "i"}
        }};
        std::string out;
        int32_t v = value;
        for (const auto& [num, sym] : kRomans) {
            while (v >= num) {
                out.append(sym);
                v -= num;
            }
        }
        if (style_kw[0] == 'u') {
            for (char& ch : out) {
                if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
            }
        }
        return out;
    }
    return std::to_string(value);
}

static thread_local bool g_counter_func_read = false;
static thread_local bool g_counter_func_read_missing = false;

void apply_counter_ops(PropMap& prop_map,
                       CounterTable& counters,
                       std::vector<std::string>& scope_created_names,
                       const GravityCssCalcContext* calc_ctx = nullptr,
                       std::string* out_counter_increment = nullptr,
                       uint64_t* out_counter_op_sig = nullptr) {
    if (out_counter_increment != nullptr) out_counter_increment->clear();
    if (out_counter_op_sig != nullptr) *out_counter_op_sig = 0ULL;
    constexpr uint64_t kCntFnvOffset = 14695981039346656037ULL;
    constexpr uint64_t kCntFnvPrime = 1099511628211ULL;
    uint64_t sig = kCntFnvOffset;
    bool any_op = false;
    auto mix_pair = [&](uint8_t kind, const std::string& nm, int32_t val) noexcept {
        any_op = true;
        sig ^= static_cast<uint64_t>(kind);
        sig *= kCntFnvPrime;
        for (char c : nm) {
            sig ^= static_cast<uint8_t>(c);
            sig *= kCntFnvPrime;
        }
        sig ^= static_cast<uint64_t>(static_cast<uint32_t>(val));
        sig *= kCntFnvPrime;
    };
    const GravityCssCalcContext fallback_ctx{};
    const GravityCssCalcContext& cctx = (calc_ctx != nullptr) ? *calc_ctx : fallback_ctx;
    auto parse_counter_pairs = [&](const std::vector<Token>& toks, int32_t default_val) {
        std::vector<std::pair<std::string, int32_t>> out;
        for (size_t i = 0U; i < toks.size(); ++i) {
            if (toks[i].kind != TokenKind::Ident) continue;
            const std::string nm = toks[i].text;
            if (ascii_lower(nm) == "none") return std::vector<std::pair<std::string, int32_t>>{};
            int32_t val = default_val;
            size_t j = i + 1U;
            while (j < toks.size() && toks[j].kind == TokenKind::Whitespace) ++j;
            if (j < toks.size() && toks[j].kind == TokenKind::Number) {
                val = static_cast<int32_t>(std::lround(toks[j].number_value));
                i = j;
            } else if (j < toks.size() && toks[j].kind == TokenKind::Function) {
                size_t end_j = j + 1U;
                size_t pd = 1U;
                while (end_j < toks.size() && pd > 0U) {
                    if (toks[end_j].kind == TokenKind::Function ||
                        toks[end_j].kind == TokenKind::LeftParen) {
                        ++pd;
                    } else if (toks[end_j].kind == TokenKind::RightParen) {
                        --pd;
                        if (pd == 0U) break;
                    }
                    ++end_j;
                }
                if (end_j < toks.size() && pd == 0U) {
                    std::vector<Token> sub_toks(toks.begin() + static_cast<ptrdiff_t>(j),
                                                toks.begin() + static_cast<ptrdiff_t>(end_j + 1U));
                    double dval = 0.0;
                    if (parse_scalar_number_ex(sub_toks, cctx, false, dval) && std::isfinite(dval)) {
                        val = static_cast<int32_t>(std::lround(dval));
                        i = end_j;
                    }
                }
            }
            out.emplace_back(nm, val);
        }
        return out;
    };

    constexpr uint32_t kCounterOpTagReset = 1U;
    constexpr uint32_t kCounterOpTagSet = 2U;
    constexpr uint32_t kCounterOpTagIncrement = 3U;

    if (auto it = prop_map.find("counter-reset"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            for (const auto& [name, val] : parse_counter_pairs(w->tokens, 0)) {
                mix_pair(kCounterOpTagReset, name, val);
                counters[name].push_back(val);
                scope_created_names.push_back(name);
            }
        }
    }
    if (auto it = prop_map.find("counter-set"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            for (const auto& [name, val] : parse_counter_pairs(w->tokens, 0)) {
                mix_pair(kCounterOpTagSet, name, val);
                auto& vec = counters[name];
                if (vec.empty()) {
                    vec.push_back(val);
                    scope_created_names.push_back(name);
                } else {
                    vec.back() = val;
                }
            }
        }
    }
    if (auto it = prop_map.find("counter-increment"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            const auto pairs = parse_counter_pairs(w->tokens, 1);
            for (size_t pi = 0U; pi < pairs.size(); ++pi) {
                const auto& [name, inc] = pairs[pi];
                mix_pair(kCounterOpTagIncrement, name, inc);
                auto& vec = counters[name];
                if (vec.empty()) {
                    vec.push_back(inc);
                    scope_created_names.push_back(name);
                } else {
                    vec.back() += inc;
                }
                if (out_counter_increment != nullptr) {
                    if (pi > 0U) out_counter_increment->push_back(' ');
                    out_counter_increment->append(name);
                    out_counter_increment->push_back(' ');
                    out_counter_increment->append(std::to_string(inc));
                }
            }
        }
    }
    if (out_counter_op_sig != nullptr) {
        *out_counter_op_sig = any_op ? (sig | 1ULL) : 0ULL;
    }
}

std::string format_counter_value_resolved(int32_t value,
                                          std::string_view style_name,
                                          const std::vector<const GravityCssStylesheet*>* sheets,
                                          const GlobalLayerRegistry* layer_reg) {
    g_counter_func_read = true;
    static constexpr size_t kMaxCounterExtendsDepth = 8U;
    std::string cur_name(style_name);
    if (sheets != nullptr) {
        for (size_t hop = 0U; hop < kMaxCounterExtendsDepth; ++hop) {
            const CounterStyleRule* csr = find_counter_style_rule(*sheets, cur_name, layer_reg);
            if (csr == nullptr) {
                const std::string lw = ascii_lower(cur_name);
                if (lw != cur_name) csr = find_counter_style_rule(*sheets, lw, layer_reg);
            }
            if (csr == nullptr) break;
            if (!csr->extends_name.empty()) {
                cur_name = csr->extends_name;
                continue;
            }
            if (!csr->symbols.empty()) {
                const std::string sys = csr->system.empty() ? std::string("symbolic") : csr->system;
                const size_t n = csr->symbols.size();
                if (sys == "cyclic") {
                    const int64_t idx = ((static_cast<int64_t>(value) - 1) % static_cast<int64_t>(n) + static_cast<int64_t>(n)) % static_cast<int64_t>(n);
                    return csr->symbols[static_cast<size_t>(idx)];
                }
                if (sys == "fixed") {
                    if (value >= 1 && static_cast<size_t>(value) <= n) {
                        return csr->symbols[static_cast<size_t>(value - 1)];
                    }
                    break;
                }
                if (value >= 1 && sys == "symbolic") {
                    const size_t sym_idx = static_cast<size_t>(value - 1) % n;
                    const size_t rep = (static_cast<size_t>(value - 1) / n) + 1U;
                    std::string out;
                    for (size_t r = 0U; r < rep; ++r) out.append(csr->symbols[sym_idx]);
                    return out;
                }
                if (value >= 1 && (sys == "alphabetic" || sys == "numeric")) {
                    std::string out;
                    int64_t v = value;
                    const int64_t base = static_cast<int64_t>(n);
                    if (sys == "alphabetic") {
                        while (v > 0) {
                            --v;
                            out.insert(0U, csr->symbols[static_cast<size_t>(v % base)]);
                            v /= base;
                        }
                    } else {
                        while (v > 0) {
                            out.insert(0U, csr->symbols[static_cast<size_t>(v % base)]);
                            v /= base;
                        }
                    }
                    return out;
                }
            }
            break;
        }
    }
    return format_counter_value(value, ascii_lower(cur_name));
}

std::string eval_content_tokens(const std::vector<Token>& tokens,
                                const GravityDocument* doc,
                                GravityNodeId elem,
                                const CounterTable& counters,
                                const std::vector<const GravityCssStylesheet*>* sheets = nullptr,
                                const GlobalLayerRegistry* layer_reg = nullptr) {
    std::string out;
    for (size_t i = 0U; i < tokens.size(); ++i) {
        const Token& t = tokens[i];
        if (t.kind == TokenKind::String) {
            out.append(t.text);
            continue;
        }
        if (t.kind == TokenKind::Function) {
            const std::string fn = ascii_lower(t.text);
            size_t close_idx = i + 1U;
            size_t pd = 1U;
            while (close_idx < tokens.size() && pd > 0U) {
                if (tokens[close_idx].kind == TokenKind::Function ||
                    tokens[close_idx].kind == TokenKind::LeftParen) {
                    ++pd;
                } else if (tokens[close_idx].kind == TokenKind::RightParen) {
                    --pd;
                    if (pd == 0U) break;
                }
                ++close_idx;
            }
            std::vector<Token> arg_toks;
            if (close_idx < tokens.size()) {
                arg_toks.assign(tokens.begin() + static_cast<ptrdiff_t>(i + 1U),
                                tokens.begin() + static_cast<ptrdiff_t>(close_idx));
                i = close_idx;
            }
            if (fn == "attr" && doc != nullptr && elem != GRAVITY_NODE_INVALID) {
                const auto comma_args = split_tokens_by_comma(arg_toks);
                if (!comma_args.empty()) {
                    std::string attr_name;
                    for (const Token& at : comma_args[0]) {
                        if (at.kind == TokenKind::Ident) {
                            attr_name = at.text;
                            break;
                        }
                    }
                    bool found = false;
                    if (!attr_name.empty()) {
                        const size_t nattrs = gravity_dom_element_attr_count(doc, elem);
                        for (size_t ai = 0U; ai < nattrs; ++ai) {
                            GravityAttrView av{};
                            if (gravity_dom_element_attr_at(doc, elem, ai, &av) &&
                                gravity_str_eq_ascii_ci(
                                    av.name_str, GravityStrSpan{attr_name.data(), attr_name.size()})) {
                                if (av.value.data != nullptr && av.value.length > 0U) {
                                    out.append(av.value.data, av.value.length);
                                }
                                found = true;
                                break;
                            }
                        }
                    }
                    if (!found && comma_args.size() >= 2U) {
                        for (const Token& ft : comma_args[1]) {
                            if (ft.kind == TokenKind::String || ft.kind == TokenKind::Ident) {
                                out.append(ft.text);
                            }
                        }
                    }
                }
            } else if (fn == "counter") {
                const auto args = split_tokens_by_comma(arg_toks);
                if (!args.empty()) {
                    std::string cname;
                    for (const Token& ct : args[0]) {
                        if (ct.kind == TokenKind::Ident) { cname = ct.text; break; }
                    }
                    std::string style_kw = "decimal";
                    if (args.size() >= 2U) {
                        for (const Token& st : args[1]) {
                            if (st.kind == TokenKind::Ident) {
                                style_kw = st.text;
                                break;
                            }
                        }
                    }
                    auto cit = counters.find(cname);
                    if (cit == counters.end() || cit->second.empty()) {
                        g_counter_func_read_missing = true;
                    }
                    const int32_t val = (cit != counters.end() && !cit->second.empty())
                                            ? cit->second.back()
                                            : 0;
                    out.append(format_counter_value_resolved(val, style_kw, sheets, layer_reg));
                }
            } else if (fn == "counters") {
                const auto args = split_tokens_by_comma(arg_toks);
                if (args.size() >= 2U) {
                    std::string cname;
                    for (const Token& ct : args[0]) {
                        if (ct.kind == TokenKind::Ident) { cname = ct.text; break; }
                    }
                    std::string sep;
                    for (const Token& st : args[1]) {
                        if (st.kind == TokenKind::String) { sep = st.text; break; }
                    }
                    std::string style_kw = "decimal";
                    if (args.size() >= 3U) {
                        for (const Token& st : args[2]) {
                            if (st.kind == TokenKind::Ident) {
                                style_kw = st.text;
                                break;
                            }
                        }
                    }
                    auto cit = counters.find(cname);
                    if (cit == counters.end() || cit->second.empty()) {
                        g_counter_func_read_missing = true;
                        out.append(format_counter_value_resolved(0, style_kw, sheets, layer_reg));
                    } else {
                        for (size_t vi = 0U; vi < cit->second.size(); ++vi) {
                            if (vi > 0U) out.append(sep);
                            out.append(format_counter_value_resolved(cit->second[vi], style_kw, sheets, layer_reg));
                        }
                    }
                }
            }
        }
    }
    return out;
}

bool complex_contains_scope(const ComplexSelector& sel) noexcept;

bool compound_contains_scope(const CompoundSelector& comp) noexcept {
    for (const PseudoMatcher& pm : comp.pseudos) {
        if (pm.kind == PseudoKind::Scope || pm.kind == PseudoKind::Nesting) return true;
        for (const ComplexSelector& sub : pm.sub_selectors) {
            if (complex_contains_scope(sub)) return true;
        }
        for (const ComplexSelector& of : pm.of_selectors) {
            if (complex_contains_scope(of)) return true;
        }
    }
    return false;
}

bool complex_contains_scope(const ComplexSelector& sel) noexcept {
    for (const ComplexPart& part : sel.parts) {
        if (compound_contains_scope(part.compound)) return true;
    }
    return false;
}

/* Shadow-including parent for @scope root search: a node directly under a shadow root continues
 * at its host so that `@scope (:host)` roots are reachable (CSS Scoping 1 §3.2.1). */
GravityNodeId scope_walk_parent(const GravityDocument* doc, GravityNodeId n) {
    const GravityNodeId p = gravity_dom_node_parent(doc, n);
    if (p != GRAVITY_NODE_INVALID && gravity_dom_node_kind(doc, p) == GRAVITY_NODE_SHADOW_ROOT) {
        return gravity_dom_shadow_host(doc, p);
    }
    return p;
}

bool match_selector_list_raw_with_scope(const std::vector<ComplexSelector>& sels,
                                        const GravityDocument* doc,
                                        GravityNodeId elem,
                                        uint64_t elem_bloom,
                                        const GravityCssResolveOptions& opts,
                                        std::string_view target_frag,
                                        GravityNodeId scope_root,
                                        HasEvalCache* has_cache,
                                        GravityNodeId sheet_shadow_root = GRAVITY_NODE_INVALID) {
    for (const ComplexSelector& s : sels) {
        if (selector_matches_element_with_state(
                s, doc, elem, elem_bloom, PseudoElementKind::None,
                opts.interaction_states, opts.interaction_state_count, target_frag, scope_root,
                sheet_shadow_root, has_cache)) {
            return true;
        }
    }
    return false;
}

bool node_satisfies_scope_bound(const ScopeRuleBound& bound,
                                const GravityDocument* doc,
                                GravityNodeId cand_root,
                                uint64_t cand_root_bloom,
                                GravityNodeId target_elem,
                                const GravityCssResolveOptions& opts,
                                std::string_view target_frag,
                                HasEvalCache* has_cache,
                                GravityNodeId sheet_shadow_root = GRAVITY_NODE_INVALID,
                                GravityNodeId outer_scope_root = GRAVITY_NODE_INVALID) {
    if (bound.implicit_parent) {
        const GravityNodeId doc_root = gravity_document_root(doc);
        GravityNodeId implicit_root = bound.implicit_root;
        if (implicit_root == GRAVITY_NODE_INVALID) {
            implicit_root = (sheet_shadow_root != GRAVITY_NODE_INVALID)
                                ? gravity_dom_shadow_host(doc, sheet_shadow_root)
                                : doc_root;
        }
        if (cand_root != implicit_root) return false;
    } else {
        if (!match_selector_list_raw_with_scope(
                bound.start_selectors, doc, cand_root, cand_root_bloom, opts, target_frag,
                outer_scope_root, has_cache, sheet_shadow_root)) {
            return false;
        }
    }
    if (!bound.limit_selectors.empty()) {
        for (GravityNodeId x = target_elem;
             x != GRAVITY_NODE_INVALID;
             x = (x == cand_root) ? GRAVITY_NODE_INVALID : scope_walk_parent(doc, x)) {
            if (gravity_dom_node_kind(doc, x) != GRAVITY_NODE_ELEMENT) continue;
            const uint64_t xb = compute_ancestor_bloom(doc, x);
            if (match_selector_list_raw_with_scope(
                    bound.limit_selectors, doc, x, xb, opts, target_frag, cand_root, has_cache,
                    sheet_shadow_root)) {
                return false;
            }
        }
    }
    return true;
}

using SharedVarMap = std::shared_ptr<const VarMap>;
using SharedGridAreaMap = std::shared_ptr<const GridAreaMap>;

const SharedVarMap& empty_shared_var_map() {
    static const SharedVarMap s_empty = std::make_shared<const VarMap>();
    return s_empty;
}

const SharedGridAreaMap& empty_shared_grid_area_map() {
    static const SharedGridAreaMap s_empty = std::make_shared<const GridAreaMap>();
    return s_empty;
}

const std::unordered_map<std::string, std::string>* find_effective_custom_vars(
    const GravityStyleTree* tree,
    const GravityDocument* doc,
    GravityNodeId node) noexcept {
    if (tree == nullptr || node == GRAVITY_NODE_INVALID || tree->custom_vars.empty()) {
        return nullptr;
    }
    if (const auto direct = tree->custom_vars.find(node); direct != tree->custom_vars.end()) {
        return &direct->second;
    }
    const GravityDocument* d = (doc != nullptr) ? doc : tree->cached_doc;
    if (d == nullptr) return nullptr;
    constexpr size_t kMaxCustomVarAncestorWalk = 512U;
    GravityNodeId cur = gravity_dom_flat_parent(d, node);
    for (size_t depth = 0U; cur != GRAVITY_NODE_INVALID && depth < kMaxCustomVarAncestorWalk; ++depth) {
        if (const auto it = tree->custom_vars.find(cur); it != tree->custom_vars.end()) {
            return &it->second;
        }
        cur = gravity_dom_flat_parent(d, cur);
    }
    return nullptr;
}

bool eval_container_queries_for_node(
    const StyleRule& rule,
    const GravityDocument* doc,
    GravityNodeId node,
    const GravityStyleTree* tree,
    const std::unordered_map<GravityNodeId, GravityCssContainerSizeEntry>* container_sizes,
    const GravityCssResolveOptions& opts,
    const PropertyRuleMap* prop_rules = nullptr) {
    if (rule.container_queries.empty()) return true;
    if (tree == nullptr) return false;
    for (const ContainerConditionClause& clause : rule.container_queries) {
        const std::string q_low = ascii_lower(trim_ascii_ws(clause.query_text));
        const bool is_style_only = (q_low.find("style(") != std::string::npos);
        if (!is_style_only && container_sizes == nullptr) return false;
        bool matched_clause = false;
        for (GravityNodeId anc = gravity_dom_node_parent(doc, node);
             anc != GRAVITY_NODE_INVALID;
             anc = gravity_dom_node_parent(doc, anc)) {
            if (gravity_dom_node_kind(doc, anc) != GRAVITY_NODE_ELEMENT ||
                anc >= tree->ext_styles.size()) {
                continue;
            }
            const GravityComputedStyleExt& aext = tree->ext_styles[anc];
            if (!is_style_only &&
                aext.container_type != GRAVITY_CONTAINER_INLINE_SIZE &&
                aext.container_type != GRAVITY_CONTAINER_SIZE) {
                continue;
            }
            if (!clause.name_lower.empty()) {
                bool name_ok = false;
                const std::string_view cname(aext.container_name);
                size_t p = 0U;
                while (p < cname.size()) {
                    while (p < cname.size() && cname[p] == ' ') ++p;
                    const size_t s = p;
                    while (p < cname.size() && cname[p] != ' ') ++p;
                    if (p > s && cname.substr(s, p - s) == clause.name_lower) {
                        name_ok = true;
                        break;
                    }
                }
                if (!name_ok) continue;
            }
            if (is_style_only) {
                VarMap anc_vars;
                if (const auto* cv_map = find_effective_custom_vars(tree, doc, anc)) {
                    for (const auto& [vk, vv] : *cv_map) {
                        std::vector<Token> vtoks;
                        tokenize_css(vv, vtoks);
                        if (!vtoks.empty() && vtoks.back().kind == TokenKind::Eof) vtoks.pop_back();
                        anc_vars[vk] = std::move(vtoks);
                    }
                }
                std::vector<Token> qtoks;
                tokenize_css(clause.query_text, qtoks);
                if (!qtoks.empty() && qtoks.back().kind == TokenKind::Eof) qtoks.pop_back();
                std::unordered_set<std::string> qvisit;
                size_t qexp = 0U;
                bool q_tainted = false;
                if (eval_if_condition(qtoks, anc_vars, doc, anc, opts.prefers_dark_color_scheme,
                                      0U, opts.max_var_expansions, qexp, qvisit, nullptr,
                                      nullptr, &opts, &q_tainted, nullptr, nullptr,
                                      prop_rules)) {
                    matched_clause = true;
                    break;
                }
                continue;
            }
            auto sit = container_sizes->find(anc);
            if (sit == container_sizes->end()) return false;
            const GravityCssContainerSizeEntry& ce = sit->second;
            uint32_t c_sib_idx = 1U;
            uint32_t c_sib_cnt = 1U;
            compute_elem_sibling_pos(doc, anc, c_sib_idx, c_sib_cnt);
            matched_clause = eval_container_query(
                clause.query_text, ce.width_px, ce.height_px, ce.vertical_writing_mode, opts,
                c_sib_idx, c_sib_cnt);
            break;
        }
        if (!matched_clause) return false;
    }
    return true;
}

inline void ascii_lower_into(std::string_view sv, std::string& dst) {
    dst.resize(sv.size());
    for (size_t i = 0U; i < sv.size(); ++i) {
        const char ch = sv[i];
        dst[i] = (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch + ('a' - 'A')) : ch;
    }
}

struct ElemMatchKeys {
    bool is_element = false;
    bool has_attrs = false;
    bool quirks_mode = false;
    std::string tag_lower;
    std::string id_raw;
    std::string id_lower;
    std::vector<std::string> classes_raw;
    std::vector<std::string> classes_lower;
    std::vector<std::string> attrs_lower;
    size_t classes_count = 0U;
    size_t attrs_count = 0U;

    static void push_slot_raw(std::vector<std::string>& vec, size_t& cnt, std::string_view sv) {
        if (cnt < vec.size()) {
            vec[cnt].assign(sv.data(), sv.size());
        } else {
            vec.emplace_back(sv);
        }
        ++cnt;
    }

    static void push_slot_lower(std::vector<std::string>& vec, size_t& cnt, std::string_view sv) {
        if (cnt >= vec.size()) vec.emplace_back();
        ascii_lower_into(sv, vec[cnt]);
        ++cnt;
    }

    void extract(const GravityDocument* doc, GravityNodeId node, bool want_attrs = false) {
        is_element = (doc != nullptr && node != GRAVITY_NODE_INVALID &&
                      gravity_dom_node_kind(doc, node) == GRAVITY_NODE_ELEMENT);
        has_attrs = false;
        quirks_mode = (doc != nullptr && gravity_document_quirks_mode(doc) == GRAVITY_QUIRKS_YES);
        tag_lower.clear();
        id_raw.clear();
        id_lower.clear();
        classes_count = 0U;
        attrs_count = 0U;
        if (!is_element) return;

        const GravityStrSpan tag_sp = gravity_dom_node_tag_name(doc, node);
        if (tag_sp.data != nullptr && tag_sp.length > 0U) {
            ascii_lower_into(std::string_view(tag_sp.data, tag_sp.length), tag_lower);
        }
        GravityStrSpan id_sp{};
        if (gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_ID, &id_sp) &&
            id_sp.data != nullptr && id_sp.length > 0U) {
            id_raw.assign(id_sp.data, id_sp.length);
            ascii_lower_into(id_raw, id_lower);
        }
        GravityStrSpan cls_sp{};
        if (gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_CLASS, &cls_sp) &&
            cls_sp.data != nullptr && cls_sp.length > 0U) {
            const std::string_view cls_sv(cls_sp.data, cls_sp.length);
            size_t p = 0U;
            while (p < cls_sv.size()) {
                while (p < cls_sv.size() &&
                       (cls_sv[p] == ' ' || cls_sv[p] == '\t' || cls_sv[p] == '\n' ||
                        cls_sv[p] == '\r' || cls_sv[p] == '\f')) {
                    ++p;
                }
                if (p >= cls_sv.size()) break;
                const size_t start = p;
                while (p < cls_sv.size() &&
                       cls_sv[p] != ' ' && cls_sv[p] != '\t' && cls_sv[p] != '\n' &&
                       cls_sv[p] != '\r' && cls_sv[p] != '\f') {
                    ++p;
                }
                const std::string_view tok = cls_sv.substr(start, p - start);
                size_t raw_cnt = classes_count;
                push_slot_raw(classes_raw, raw_cnt, tok);
                push_slot_lower(classes_lower, classes_count, tok);
            }
        }
        if (want_attrs) {
            has_attrs = true;
            const size_t nattrs = gravity_dom_element_attr_count(doc, node);
            for (size_t ai = 0U; ai < nattrs; ++ai) {
                GravityAttrView av{};
                if (gravity_dom_element_attr_at(doc, node, ai, &av) &&
                    av.name_str.data != nullptr && av.name_str.length > 0U) {
                    push_slot_lower(attrs_lower, attrs_count,
                                    std::string_view(av.name_str.data, av.name_str.length));
                }
            }
        }
    }
};

bool match_style_rule_on_node(
    const StyleRule& rule,
    const GravityDocument* doc,
    GravityNodeId node,
    uint64_t parent_bloom,
    PseudoElementKind target_pseudo,
    const GravityCssResolveOptions& opts,
    std::string_view target_frag,
    const GravityStyleTree* tree,
    const std::unordered_map<GravityNodeId, GravityCssContainerSizeEntry>* container_sizes,
    GravityCssSpecificity& out_spec,
    bool& out_visited,
    uint32_t& out_scope_prox,
    GravityNodeId stylesheet_shadow_root = GRAVITY_NODE_INVALID,
    HasEvalCache* has_cache = nullptr,
    bool* out_from_part = nullptr,
    GravityNodeId* out_part_host = nullptr,
    const PropertyRuleMap* prop_rules = nullptr,
    bool media_already_checked = false,
    const ElemMatchKeys* pre_keys = nullptr) {
    out_spec = GravityCssSpecificity{};
    out_visited = false;
    out_scope_prox = UINT32_MAX;
    if (out_from_part != nullptr) *out_from_part = false;
    if (out_part_host != nullptr) *out_part_host = GRAVITY_NODE_INVALID;
    if (!media_already_checked && !rule.media_query.empty() && !eval_media_query(rule.media_query, opts)) {
        return false;
    }
    if (!rule.container_queries.empty() &&
        !eval_container_queries_for_node(rule, doc, node, tree, container_sizes, opts, prop_rules)) {
        return false;
    }
    GravityNodeId eff_shadow_scope = stylesheet_shadow_root;
    if (eff_shadow_scope == GRAVITY_NODE_INVALID &&
        rule.origin == GRAVITY_CSS_ORIGIN_USER_AGENT) {
        const GravityNodeId tr = gravity_dom_tree_root(doc, node);
        if (tr != GRAVITY_NODE_INVALID &&
            gravity_dom_node_kind(doc, tr) == GRAVITY_NODE_SHADOW_ROOT) {
            eff_shadow_scope = tr;
        }
    }
    if (rule.scopes.empty()) {
        bool matched = false;
        for (const ComplexSelector& sel : rule.selectors) {
            if (target_pseudo == PseudoElementKind::None) {
                if (sel.pseudo_element != PseudoElementKind::None &&
                    sel.pseudo_element != PseudoElementKind::Slotted &&
                    sel.pseudo_element != PseudoElementKind::Part) {
                    continue;
                }
            } else if (sel.pseudo_element != target_pseudo) {
                continue;
            }
            if ((parent_bloom & sel.required_ancestor_bloom_mask) != sel.required_ancestor_bloom_mask) {
                continue;
            }
            if (pre_keys != nullptr && pre_keys->is_element && !sel.parts.empty() &&
                !sel.has_shadow_scoping_pseudo &&
                sel.pseudo_element != PseudoElementKind::Slotted &&
                sel.pseudo_element != PseudoElementKind::Part) {
                const CompoundSelector& subj = sel.parts[0].compound;
                if (!subj.type_lower.empty() && subj.type_lower != pre_keys->tag_lower) continue;
                if (!subj.ids.empty()) {
                    if (pre_keys->id_lower.empty()) continue;
                    if (!pre_keys->quirks_mode && subj.ids[0] != pre_keys->id_raw) continue;
                }
                if (!subj.classes.empty()) {
                    if (pre_keys->classes_count == 0U) continue;
                    if (!pre_keys->quirks_mode) {
                        bool cls_ok = true;
                        for (const std::string& req_c : subj.classes) {
                            bool found_c = false;
                            for (size_t ci = 0U; ci < pre_keys->classes_count; ++ci) {
                                if (pre_keys->classes_raw[ci] == req_c) {
                                    found_c = true;
                                    break;
                                }
                            }
                            if (!found_c) {
                                cls_ok = false;
                                break;
                            }
                        }
                        if (!cls_ok) continue;
                    }
                }
                if (!subj.attrs.empty() && pre_keys->has_attrs) {
                    const std::string_view an0(subj.attrs[0].name_lower);
                    if (!an0.empty() && an0.find('|') == std::string_view::npos &&
                        an0.find('*') == std::string_view::npos) {
                        bool found_a = false;
                        for (size_t ai = 0U; ai < pre_keys->attrs_count; ++ai) {
                            if (pre_keys->attrs_lower[ai] == an0) {
                                found_a = true;
                                break;
                            }
                        }
                        if (!found_a) continue;
                    }
                }
            }
            GravityNodeId part_host = GRAVITY_NODE_INVALID;
            if (selector_matches_element_with_state(
                    sel, doc, node, parent_bloom, target_pseudo,
                    opts.interaction_states, opts.interaction_state_count, target_frag,
                    GRAVITY_NODE_INVALID, eff_shadow_scope, has_cache, &part_host)) {
                if (!matched || gravity_css_specificity_pack(sel.specificity) >
                                    gravity_css_specificity_pack(out_spec)) {
                    out_spec = sel.specificity;
                    out_visited = selector_contains_visited(sel);
                    if (out_from_part != nullptr) {
                        *out_from_part = (sel.pseudo_element == PseudoElementKind::Part);
                    }
                    if (out_part_host != nullptr) {
                        *out_part_host = part_host;
                    }
                }
                matched = true;
            }
        }
        return matched;
    }

    const GravityNodeId doc_root = gravity_document_root(doc);
    std::vector<GravityNodeId> scope_ancs;
    for (GravityNodeId s_node = node;
         s_node != GRAVITY_NODE_INVALID && gravity_dom_node_kind(doc, s_node) == GRAVITY_NODE_ELEMENT;
         s_node = scope_walk_parent(doc, s_node)) {
        scope_ancs.push_back(s_node);
    }
    if (eff_shadow_scope == GRAVITY_NODE_INVALID &&
        doc_root != GRAVITY_NODE_INVALID &&
        gravity_dom_tree_root(doc, node) == doc_root) {
        scope_ancs.push_back(doc_root);
    }
    const size_t n_anc = scope_ancs.size();
    if (n_anc == 0U) return false;
    std::vector<uint64_t> anc_blooms(n_anc, 0ULL);
    for (size_t ai = 0U; ai < n_anc; ++ai) {
        anc_blooms[ai] = (ai == 0U) ? parent_bloom
                                    : (scope_ancs[ai] == doc_root
                                           ? 0ULL
                                           : compute_ancestor_bloom(doc, scope_ancs[ai]));
    }
    std::vector<uint8_t> prev_ok(n_anc, 0U);
    for (size_t ai = 0U; ai < n_anc; ++ai) {
        if (node_satisfies_scope_bound(rule.scopes[0], doc, scope_ancs[ai], anc_blooms[ai], node, opts,
                                       target_frag, has_cache, eff_shadow_scope)) {
            prev_ok[ai] = 1U;
        }
    }
    for (size_t si = 1U; si < rule.scopes.size(); ++si) {
        const ScopeRuleBound& bound = rule.scopes[si];
        std::vector<uint8_t> cur_ok(n_anc, 0U);
        for (size_t ai = 0U; ai < n_anc; ++ai) {
            for (size_t oi = ai; oi < n_anc; ++oi) {
                if (prev_ok[oi] == 0U) continue;
                if (node_satisfies_scope_bound(bound, doc, scope_ancs[ai], anc_blooms[ai], node, opts,
                                               target_frag, has_cache, eff_shadow_scope,
                                               scope_ancs[oi])) {
                    cur_ok[ai] = 1U;
                    break;
                }
            }
        }
        prev_ok.swap(cur_ok);
    }
    bool matched_any = false;
    for (size_t ai = 0U; ai < n_anc; ++ai) {
        if (prev_ok[ai] == 0U) continue;
        const GravityNodeId s_node = scope_ancs[ai];
        const uint32_t dist = static_cast<uint32_t>(ai);

        for (const ComplexSelector& sel : rule.selectors) {
            if (!sel.has_leading_combinator && !complex_contains_scope(sel) && s_node == node) {
                continue;
            }
            if (selector_matches_element_with_state(
                    sel, doc, node, parent_bloom, target_pseudo,
                    opts.interaction_states, opts.interaction_state_count, target_frag, s_node,
                    eff_shadow_scope, has_cache)) {
                const uint64_t sp = gravity_css_specificity_pack(sel.specificity);
                const uint64_t cur_best = gravity_css_specificity_pack(out_spec);
                if (!matched_any || sp > cur_best || (sp == cur_best && dist < out_scope_prox)) {
                    out_spec = sel.specificity;
                    out_visited = selector_contains_visited(sel);
                    out_scope_prox = dist;
                }
                matched_any = true;
            }
        }
    }
    return matched_any;
}

constexpr size_t kMaxPseudoKindBuckets = 32U;

struct BucketEntry {
    uint64_t packed = 0ULL;
    uint64_t anc_bloom = 0ULL;
};

struct RuleBucketSet {
    std::unordered_map<std::string, std::vector<BucketEntry>> by_id;
    std::unordered_map<std::string, std::vector<BucketEntry>> by_class;
    std::unordered_map<std::string, std::vector<BucketEntry>> by_tag;
    std::unordered_map<std::string, std::vector<BucketEntry>> by_attr;
    std::vector<BucketEntry> universal;

    bool empty() const noexcept {
        return universal.empty() && by_id.empty() && by_class.empty() && by_tag.empty() &&
               by_attr.empty();
    }

    static void push_asc(std::vector<BucketEntry>& vec, uint64_t key, uint64_t anc_bloom) {
        if (!vec.empty() && vec.back().packed == key && vec.back().anc_bloom == anc_bloom) return;
        vec.push_back(BucketEntry{key, anc_bloom});
    }

    static bool is_indexable_attr_name(std::string_view name_lower) noexcept {
        return !name_lower.empty() && name_lower.find('|') == std::string_view::npos &&
               name_lower.find('*') == std::string_view::npos;
    }

    static bool compound_has_direct_key(const CompoundSelector& subj) noexcept {
        return !subj.ids.empty() || !subj.classes.empty() || !subj.type_lower.empty() ||
               (!subj.attrs.empty() && is_indexable_attr_name(subj.attrs[0].name_lower));
    }

    bool add_compound_direct(const CompoundSelector& subj, uint64_t packed, uint64_t anc_bloom) {
        if (!subj.ids.empty()) {
            push_asc(by_id[ascii_lower(subj.ids[0])], packed, anc_bloom);
            return true;
        }
        if (!subj.classes.empty()) {
            push_asc(by_class[ascii_lower(subj.classes[0])], packed, anc_bloom);
            return true;
        }
        if (!subj.type_lower.empty()) {
            push_asc(by_tag[subj.type_lower], packed, anc_bloom);
            return true;
        }
        if (!subj.attrs.empty() && is_indexable_attr_name(subj.attrs[0].name_lower)) {
            push_asc(by_attr[subj.attrs[0].name_lower], packed, anc_bloom);
            return true;
        }
        return false;
    }

    void add(const ComplexSelector& sel, uint64_t packed, bool has_scope = false) {
        const uint64_t bloom =
            (has_scope || sel.has_shadow_scoping_pseudo ||
             sel.pseudo_element == PseudoElementKind::Slotted ||
             sel.pseudo_element == PseudoElementKind::Part)
                ? 0ULL
                : sel.required_ancestor_bloom_mask;
        if (sel.parts.empty() || sel.has_shadow_scoping_pseudo ||
            sel.pseudo_element == PseudoElementKind::Slotted ||
            sel.pseudo_element == PseudoElementKind::Part) {
            push_asc(universal, packed, bloom);
            return;
        }
        const CompoundSelector& subj = sel.parts[0].compound;
        if (add_compound_direct(subj, packed, bloom)) return;
        /* Index :is(...) / :where(...) subjects when every alternative has a concrete key. */
        for (const auto& pm : subj.pseudos) {
            if ((pm.kind != PseudoKind::Is && pm.kind != PseudoKind::Where) ||
                pm.sub_selectors.empty()) {
                continue;
            }
            bool all_direct = true;
            for (const ComplexSelector& sub : pm.sub_selectors) {
                if (sub.parts.empty() || sub.has_shadow_scoping_pseudo ||
                    !compound_has_direct_key(sub.parts[0].compound)) {
                    all_direct = false;
                    break;
                }
            }
            if (all_direct) {
                for (const ComplexSelector& sub : pm.sub_selectors) {
                    (void)add_compound_direct(sub.parts[0].compound, packed, bloom);
                }
                return;
            }
        }
        push_asc(universal, packed, bloom);
    }

    static bool bucket_matches_bloom(const std::vector<BucketEntry>& vec,
                                     uint64_t parent_bloom,
                                     bool use_bloom) noexcept {
        if (!use_bloom) return !vec.empty();
        for (const BucketEntry& e : vec) {
            if ((parent_bloom & e.anc_bloom) == e.anc_bloom) return true;
        }
        return false;
    }

    static void append_bloom_filtered(const std::vector<BucketEntry>& vec,
                                      uint64_t parent_bloom,
                                      bool use_bloom,
                                      std::vector<uint64_t>& out_refs) {
        if (!use_bloom) {
            for (const BucketEntry& e : vec) out_refs.push_back(e.packed);
            return;
        }
        for (const BucketEntry& e : vec) {
            if ((parent_bloom & e.anc_bloom) == e.anc_bloom) {
                out_refs.push_back(e.packed);
            }
        }
    }

    bool has_any_candidate(const ElemMatchKeys& keys,
                           uint64_t parent_bloom = 0ULL,
                           bool use_bloom = false) const noexcept {
        if (!universal.empty() && bucket_matches_bloom(universal, parent_bloom, use_bloom)) return true;
        if (!keys.is_element) return false;
        if (!by_id.empty() && !keys.id_lower.empty()) {
            if (const auto it = by_id.find(keys.id_lower);
                it != by_id.end() && bucket_matches_bloom(it->second, parent_bloom, use_bloom)) {
                return true;
            }
        }
        if (!by_class.empty()) {
            for (size_t i = 0U; i < keys.classes_count; ++i) {
                if (const auto it = by_class.find(keys.classes_lower[i]);
                    it != by_class.end() && bucket_matches_bloom(it->second, parent_bloom, use_bloom)) {
                    return true;
                }
            }
        }
        if (!by_tag.empty() && !keys.tag_lower.empty()) {
            if (const auto it = by_tag.find(keys.tag_lower);
                it != by_tag.end() && bucket_matches_bloom(it->second, parent_bloom, use_bloom)) {
                return true;
            }
        }
        if (!by_attr.empty() && keys.has_attrs) {
            for (size_t i = 0U; i < keys.attrs_count; ++i) {
                if (const auto it = by_attr.find(keys.attrs_lower[i]);
                    it != by_attr.end() && bucket_matches_bloom(it->second, parent_bloom, use_bloom)) {
                    return true;
                }
            }
        }
        return false;
    }

    void collect_with_keys(const ElemMatchKeys& keys,
                           std::vector<uint64_t>& out_refs,
                           uint64_t parent_bloom = 0ULL,
                           bool use_bloom = false) const {
        out_refs.clear();
        if (!universal.empty()) {
            append_bloom_filtered(universal, parent_bloom, use_bloom, out_refs);
        }
        if (keys.is_element) {
            if (!by_id.empty() && !keys.id_lower.empty()) {
                if (const auto it = by_id.find(keys.id_lower); it != by_id.end()) {
                    append_bloom_filtered(it->second, parent_bloom, use_bloom, out_refs);
                }
            }
            if (!by_class.empty()) {
                for (size_t i = 0U; i < keys.classes_count; ++i) {
                    if (const auto it = by_class.find(keys.classes_lower[i]); it != by_class.end()) {
                        append_bloom_filtered(it->second, parent_bloom, use_bloom, out_refs);
                    }
                }
            }
            if (!by_tag.empty() && !keys.tag_lower.empty()) {
                if (const auto it = by_tag.find(keys.tag_lower); it != by_tag.end()) {
                    append_bloom_filtered(it->second, parent_bloom, use_bloom, out_refs);
                }
            }
            if (!by_attr.empty() && keys.has_attrs) {
                for (size_t i = 0U; i < keys.attrs_count; ++i) {
                    if (const auto it = by_attr.find(keys.attrs_lower[i]); it != by_attr.end()) {
                        append_bloom_filtered(it->second, parent_bloom, use_bloom, out_refs);
                    }
                }
            }
        }
        if (out_refs.size() > 1U) {
            std::sort(out_refs.begin(), out_refs.end());
            out_refs.erase(std::unique(out_refs.begin(), out_refs.end()), out_refs.end());
        }
    }

    void collect(const GravityDocument* doc,
                 GravityNodeId node,
                 std::vector<uint64_t>& out_refs,
                 std::string& key_buf) const {
        out_refs.clear();
        if (!universal.empty()) {
            append_bloom_filtered(universal, 0ULL, false, out_refs);
        }
        if (doc != nullptr && node != GRAVITY_NODE_INVALID &&
            gravity_dom_node_kind(doc, node) == GRAVITY_NODE_ELEMENT) {
            if (!by_id.empty()) {
                GravityStrSpan id_sp{};
                if (gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_ID, &id_sp) &&
                    id_sp.data != nullptr && id_sp.length > 0U) {
                    ascii_lower_into(std::string_view(id_sp.data, id_sp.length), key_buf);
                    if (const auto it = by_id.find(key_buf); it != by_id.end()) {
                        append_bloom_filtered(it->second, 0ULL, false, out_refs);
                    }
                }
            }
            if (!by_class.empty()) {
                GravityStrSpan cls_sp{};
                if (gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_CLASS, &cls_sp) &&
                    cls_sp.data != nullptr && cls_sp.length > 0U) {
                    const std::string_view cls_sv(cls_sp.data, cls_sp.length);
                    size_t p = 0U;
                    while (p < cls_sv.size()) {
                        while (p < cls_sv.size() &&
                               (cls_sv[p] == ' ' || cls_sv[p] == '\t' || cls_sv[p] == '\n' ||
                                cls_sv[p] == '\r' || cls_sv[p] == '\f')) {
                            ++p;
                        }
                        if (p >= cls_sv.size()) break;
                        const size_t start = p;
                        while (p < cls_sv.size() &&
                               cls_sv[p] != ' ' && cls_sv[p] != '\t' && cls_sv[p] != '\n' &&
                               cls_sv[p] != '\r' && cls_sv[p] != '\f') {
                            ++p;
                        }
                        ascii_lower_into(cls_sv.substr(start, p - start), key_buf);
                        if (const auto it = by_class.find(key_buf); it != by_class.end()) {
                            append_bloom_filtered(it->second, 0ULL, false, out_refs);
                        }
                    }
                }
            }
            if (!by_tag.empty()) {
                const GravityStrSpan tag_sp = gravity_dom_node_tag_name(doc, node);
                if (tag_sp.data != nullptr && tag_sp.length > 0U) {
                    ascii_lower_into(std::string_view(tag_sp.data, tag_sp.length), key_buf);
                    if (const auto it = by_tag.find(key_buf); it != by_tag.end()) {
                        append_bloom_filtered(it->second, 0ULL, false, out_refs);
                    }
                }
            }
            if (!by_attr.empty()) {
                const size_t nattrs = gravity_dom_element_attr_count(doc, node);
                for (size_t ai = 0U; ai < nattrs; ++ai) {
                    GravityAttrView av{};
                    if (gravity_dom_element_attr_at(doc, node, ai, &av) &&
                        av.name_str.data != nullptr && av.name_str.length > 0U) {
                        ascii_lower_into(std::string_view(av.name_str.data, av.name_str.length), key_buf);
                        if (const auto it = by_attr.find(key_buf); it != by_attr.end()) {
                            append_bloom_filtered(it->second, 0ULL, false, out_refs);
                        }
                    }
                }
            }
        }
        if (out_refs.size() > 1U) {
            std::sort(out_refs.begin(), out_refs.end());
            out_refs.erase(std::unique(out_refs.begin(), out_refs.end()), out_refs.end());
        }
    }
};

struct NonSubjHasCheck {
    ComplexSelector single_sel;
    bool followed_by_sib_comb = false;
};

constexpr size_t kMaxIncrementalNonSubjHasChecks = 64U;

bool pseudo_kind_is_structural_sibling(PseudoKind pk) noexcept {
    switch (pk) {
        case PseudoKind::FirstChild:
        case PseudoKind::LastChild:
        case PseudoKind::OnlyChild:
        case PseudoKind::FirstOfType:
        case PseudoKind::LastOfType:
        case PseudoKind::OnlyOfType:
        case PseudoKind::NthChild:
        case PseudoKind::NthLastChild:
        case PseudoKind::NthOfType:
        case PseudoKind::NthLastOfType:
            return true;
        default:
            return false;
    }
}

bool compound_contains_has_rec(const CompoundSelector& comp) noexcept {
    for (const PseudoMatcher& pm : comp.pseudos) {
        if (pm.kind == PseudoKind::Has) return true;
        for (const ComplexSelector& sub : pm.sub_selectors) {
            for (const ComplexPart& sp : sub.parts) {
                if (compound_contains_has_rec(sp.compound)) return true;
            }
        }
        for (const ComplexSelector& ofs : pm.of_selectors) {
            for (const ComplexPart& sp : ofs.parts) {
                if (compound_contains_has_rec(sp.compound)) return true;
            }
        }
    }
    return false;
}

bool compound_contains_structural_rec(const CompoundSelector& comp) noexcept {
    for (const PseudoMatcher& pm : comp.pseudos) {
        if (pseudo_kind_is_structural_sibling(pm.kind)) return true;
        for (const ComplexSelector& sub : pm.sub_selectors) {
            for (const ComplexPart& sp : sub.parts) {
                if (compound_contains_structural_rec(sp.compound)) return true;
            }
        }
        for (const ComplexSelector& ofs : pm.of_selectors) {
            for (const ComplexPart& sp : ofs.parts) {
                if (compound_contains_structural_rec(sp.compound)) return true;
            }
        }
    }
    return false;
}

bool compound_contains_nth_last_rec(const CompoundSelector& comp) noexcept {
    for (const PseudoMatcher& pm : comp.pseudos) {
        if (pm.kind == PseudoKind::NthLastChild || pm.kind == PseudoKind::NthLastOfType ||
            pm.kind == PseudoKind::LastOfType || pm.kind == PseudoKind::OnlyOfType) {
            return true;
        }
        for (const ComplexSelector& sub : pm.sub_selectors) {
            for (const ComplexPart& sp : sub.parts) {
                if (compound_contains_nth_last_rec(sp.compound)) return true;
            }
        }
        for (const ComplexSelector& ofs : pm.of_selectors) {
            for (const ComplexPart& sp : ofs.parts) {
                if (compound_contains_nth_last_rec(sp.compound)) return true;
            }
        }
    }
    return false;
}

void inspect_selector_for_subtree_inc(const ComplexSelector& root_sel,
                                      uint64_t packed_rule_key,
                                      bool& out_has_has,
                                      bool& out_has_has_sib_rel,
                                      bool& out_has_complex_non_subj_has,
                                      std::vector<NonSubjHasCheck>& out_non_subj_has_checks,
                                      RuleBucketSet& out_non_subj_sib_or_struct_bucket,
                                      RuleBucketSet& out_nth_last_bucket,
                                      bool& out_has_sib_comb,
                                      bool& out_has_style_attr,
                                      bool& out_has_nth_last) {
    /* Index any compound (subject or non-subject) using trailing-sibling-dependent pseudos. */
    for (size_t pi = 0U; pi < root_sel.parts.size(); ++pi) {
        const ComplexPart& pt = root_sel.parts[pi];
        if (compound_contains_nth_last_rec(pt.compound)) {
            ComplexSelector tmp{};
            ComplexPart cp{};
            cp.compound = pt.compound;
            cp.combinator = Combinator::None;
            tmp.parts.push_back(std::move(cp));
            tmp.has_shadow_scoping_pseudo = root_sel.has_shadow_scoping_pseudo;
            out_nth_last_bucket.add(tmp, packed_rule_key);
        }
    }
    /* Non-subject parts (parts[1..]) with :has(...) or structural/sibling dependencies. */
    for (size_t pi = 1U; pi < root_sel.parts.size(); ++pi) {
        const ComplexPart& pt = root_sel.parts[pi];
        if (compound_contains_has_rec(pt.compound)) {
            if (root_sel.has_shadow_scoping_pseudo ||
                out_non_subj_has_checks.size() >= kMaxIncrementalNonSubjHasChecks) {
                out_has_complex_non_subj_has = true;
            } else {
                NonSubjHasCheck chk{};
                ComplexPart cp{};
                cp.compound = pt.compound;
                cp.combinator = Combinator::None;
                chk.single_sel.parts.push_back(std::move(cp));
                chk.single_sel.pseudo_element = PseudoElementKind::None;
                const Combinator right_comb = root_sel.parts[pi - 1U].combinator;
                chk.followed_by_sib_comb =
                    (right_comb == Combinator::NextSibling ||
                     right_comb == Combinator::SubsequentSibling);
                out_non_subj_has_checks.push_back(std::move(chk));
            }
        }
        const bool sib_adj =
            (pt.combinator == Combinator::NextSibling ||
             pt.combinator == Combinator::SubsequentSibling ||
             root_sel.parts[pi - 1U].combinator == Combinator::NextSibling ||
             root_sel.parts[pi - 1U].combinator == Combinator::SubsequentSibling);
        if (sib_adj || compound_contains_structural_rec(pt.compound)) {
            ComplexSelector tmp{};
            ComplexPart cp{};
            cp.compound = pt.compound;
            cp.combinator = Combinator::None;
            tmp.parts.push_back(std::move(cp));
            tmp.has_shadow_scoping_pseudo = root_sel.has_shadow_scoping_pseudo;
            out_non_subj_sib_or_struct_bucket.add(tmp, packed_rule_key);
        }
    }

    std::vector<const ComplexSelector*> stack{&root_sel};
    while (!stack.empty()) {
        const ComplexSelector* cs = stack.back();
        stack.pop_back();
        for (const auto& part : cs->parts) {
            if (part.combinator == Combinator::NextSibling ||
                part.combinator == Combinator::SubsequentSibling) {
                out_has_sib_comb = true;
            }
            for (const auto& attr : part.compound.attrs) {
                if (attr.name_lower == "style") out_has_style_attr = true;
            }
            for (const auto& pm : part.compound.pseudos) {
                if (pm.kind == PseudoKind::Has) {
                    out_has_has = true;
                    for (const ComplexSelector& hsub : pm.sub_selectors) {
                        if (hsub.has_leading_combinator &&
                            (hsub.leading_combinator == Combinator::NextSibling ||
                             hsub.leading_combinator == Combinator::SubsequentSibling)) {
                            out_has_has_sib_rel = true;
                        }
                    }
                }
                if (pm.kind == PseudoKind::NthLastChild || pm.kind == PseudoKind::NthLastOfType ||
                    pm.kind == PseudoKind::LastOfType || pm.kind == PseudoKind::OnlyOfType) {
                    out_has_nth_last = true;
                }
                for (const ComplexSelector& sub : pm.sub_selectors) {
                    if (pm.kind != PseudoKind::Has && sub.parts.size() > 1U) {
                        for (size_t spi = 1U; spi < sub.parts.size(); ++spi) {
                            if (compound_contains_has_rec(sub.parts[spi].compound)) {
                                out_has_complex_non_subj_has = true;
                            }
                        }
                    }
                    stack.push_back(&sub);
                }
                for (const ComplexSelector& ofs : pm.of_selectors) stack.push_back(&ofs);
            }
        }
    }
}

struct CombinedSheetRuleIndex {
    RuleBucketSet primary;
    std::array<RuleBucketSet, kMaxPseudoKindBuckets> pseudo_buckets{};
    RuleBucketSet non_subj_sib_or_struct_bucket;
    RuleBucketSet nth_last_bucket;
    std::vector<NonSubjHasCheck> non_subj_has_checks;
    bool built = false;
    bool media_filtered = false;
    float built_vp_w = 0.0F;
    float built_vp_h = 0.0F;
    float built_root_font_px = 0.0F;
    bool built_prefers_dark = false;
    bool built_prefers_reduced_motion = false;
    bool has_has_selector = false;
    bool has_has_sibling_rel = false;
    bool has_complex_non_subj_has = false;
    bool has_sibling_combinator = false;
    bool has_style_attr_selector = false;
    bool has_nth_last_pseudo = false;
    bool has_sibling_count_fn = false;
    bool has_counter_ops = false;
    bool has_scope_rule = false;
    bool has_property_rules = false;
    bool any_sheet_has_keyframes = false;
    bool has_attr_buckets = false;
    bool has_visited_selector = false;
    bool visited_has_sibling_comb = false;
    bool visited_has_pseudo = false;
    bool any_var_has_dynamic_fn = false;
    static constexpr uint8_t kRuleShareFlagUnshareable = 1U << 0U;
    static constexpr uint8_t kRuleShareFlagUsesVar = 1U << 1U;
    std::vector<std::vector<uint8_t>> rule_unshareable;

    uint64_t eval_non_subj_has_mask(const GravityDocument* doc,
                                    GravityNodeId node,
                                    uint64_t parent_bloom,
                                    const GravityCssResolveOptions& opts,
                                    std::string_view target_frag,
                                    HasEvalCache* has_cache,
                                    const ElemMatchKeys& keys) const {
        if (non_subj_has_checks.empty() || !keys.is_element) return 0ULL;
        uint64_t mask = 0ULL;
        const size_t n = std::min(non_subj_has_checks.size(), kMaxIncrementalNonSubjHasChecks);
        for (size_t i = 0U; i < n; ++i) {
            const ComplexSelector& sel = non_subj_has_checks[i].single_sel;
            if (sel.parts.empty()) continue;
            const CompoundSelector& subj = sel.parts[0].compound;
            if (!subj.type_lower.empty() && subj.type_lower != keys.tag_lower) continue;
            if (!subj.ids.empty()) {
                if (keys.id_lower.empty()) continue;
                if (!keys.quirks_mode && subj.ids[0] != keys.id_raw) continue;
            }
            if (!subj.classes.empty()) {
                if (keys.classes_count == 0U) continue;
                if (!keys.quirks_mode) {
                    bool cls_ok = true;
                    for (const std::string& req_c : subj.classes) {
                        bool found_c = false;
                        for (size_t ci = 0U; ci < keys.classes_count; ++ci) {
                            if (keys.classes_raw[ci] == req_c) {
                                found_c = true;
                                break;
                            }
                        }
                        if (!found_c) {
                            cls_ok = false;
                            break;
                        }
                    }
                    if (!cls_ok) continue;
                }
            }
            if (selector_matches_element_with_state(
                    sel, doc, node, parent_bloom, PseudoElementKind::None,
                    opts.interaction_states, opts.interaction_state_count, target_frag,
                    GRAVITY_NODE_INVALID, GRAVITY_NODE_INVALID, has_cache)) {
                mask |= (1ULL << i);
            }
        }
        return mask;
    }

    static constexpr uint64_t pack(size_t si, size_t ri) noexcept {
        return (static_cast<uint64_t>(si) << 32U) | static_cast<uint64_t>(ri);
    }

    bool matches_media_opts(const GravityCssResolveOptions& opts) const noexcept {
        return built && media_filtered &&
               built_vp_w == opts.viewport_width_px &&
               built_vp_h == opts.viewport_height_px &&
               built_root_font_px == opts.root_font_px &&
               built_prefers_dark == opts.prefers_dark_color_scheme &&
               built_prefers_reduced_motion == opts.prefers_reduced_motion;
    }

    void build(const std::vector<const GravityCssStylesheet*>& sheets,
               const GravityCssResolveOptions& opts) {
        size_t total_rules = 0U;
        for (const GravityCssStylesheet* sh : sheets) {
            if (sh == nullptr) continue;
            total_rules += sh->rules.size();
            if (!sh->keyframes.empty()) any_sheet_has_keyframes = true;
            if (!sh->property_rules.empty()) has_property_rules = true;
        }
        if (total_rules <= kCssRuleIndexMinRules) return;
        std::unordered_map<std::string_view, bool> mq_cache;
        any_var_has_dynamic_fn = false;
        rule_unshareable.clear();
        rule_unshareable.resize(sheets.size());
        for (size_t si = 0U; si < sheets.size(); ++si) {
            const GravityCssStylesheet* sheet = sheets[si];
            if (sheet == nullptr) continue;
            rule_unshareable[si].assign(sheet->rules.size(), 0U);
            for (size_t ri = 0U; ri < sheet->rules.size(); ++ri) {
                const StyleRule& rule = sheet->rules[ri];
                if (!rule.media_query.empty()) {
                    const std::string_view mq_sv(rule.media_query);
                    bool mq_ok = false;
                    if (const auto mit = mq_cache.find(mq_sv); mit != mq_cache.end()) {
                        mq_ok = mit->second;
                    } else {
                        mq_ok = eval_media_query(mq_sv, opts);
                        mq_cache.emplace(mq_sv, mq_ok);
                    }
                    if (!mq_ok) continue;
                }
                if (!rule.scopes.empty()) has_scope_rule = true;
                bool unshareable = rule.is_starting_style || !rule.container_queries.empty();
                bool uses_var = false;
                for (const Declaration& d : rule.declarations) {
                    const bool is_custom_prop =
                        d.name_lower.size() >= 2U && d.name_lower[0] == '-' && d.name_lower[1] == '-';
                    if (d.name_lower == "counter-reset" ||
                        d.name_lower == "counter-increment" ||
                        d.name_lower == "counter-set") {
                        has_counter_ops = true;
                        unshareable = true;
                    }
                    if (!unshareable &&
                        (d.name_lower == "all" || d.name_lower == "content" ||
                         d.name_lower == "grid-template-columns" ||
                         d.name_lower == "grid-template-rows" || d.name_lower == "grid-template" ||
                         d.name_lower == "grid" || d.name_lower == "grid-auto-columns" ||
                         d.name_lower == "grid-auto-rows")) {
                        unshareable = true;
                    }
                    for (const Token& tk : d.value_tokens) {
                        if (tk.kind == TokenKind::Function) {
                            const std::string tl = ascii_lower(tk.text);
                            if (tl.find("sibling-count") != std::string::npos) {
                                has_sibling_count_fn = true;
                                unshareable = true;
                                if (is_custom_prop) any_var_has_dynamic_fn = true;
                            } else if (tl == "attr" || tl == "counter" || tl == "counters" ||
                                       tl == "sibling-index" || tl == "anchor" ||
                                       tl == "anchor-size" || tl == "env" || tl == "random") {
                                unshareable = true;
                                if (is_custom_prop) any_var_has_dynamic_fn = true;
                            } else if (tl == "var") {
                                uses_var = true;
                            }
                        } else if (tk.kind == TokenKind::Ident) {
                            const std::string tl = ascii_lower(tk.text);
                            if (tl == "inherit" || tl == "subgrid") {
                                unshareable = true;
                            } else if (tl.find("sibling-count") != std::string::npos) {
                                has_sibling_count_fn = true;
                                unshareable = true;
                                if (is_custom_prop) any_var_has_dynamic_fn = true;
                            }
                        }
                    }
                }
                rule_unshareable[si][ri] = static_cast<uint8_t>(
                    (unshareable ? kRuleShareFlagUnshareable : 0U) |
                    (uses_var ? kRuleShareFlagUsesVar : 0U));
                const uint64_t packed = pack(si, ri);
                auto record_vis_flags = [&](const ComplexSelector& vsel) {
                    if (!selector_contains_visited(vsel)) return;
                    has_visited_selector = true;
                    if (vsel.pseudo_element != PseudoElementKind::None) {
                        visited_has_pseudo = true;
                    }
                    for (const auto& pt : vsel.parts) {
                        if (pt.combinator == Combinator::NextSibling ||
                            pt.combinator == Combinator::SubsequentSibling) {
                            visited_has_sibling_comb = true;
                        }
                    }
                };
                for (const auto& sb : rule.scopes) {
                    for (const auto& ss : sb.start_selectors) record_vis_flags(ss);
                    for (const auto& ls : sb.limit_selectors) record_vis_flags(ls);
                }
                for (const ComplexSelector& sel : rule.selectors) {
                    record_vis_flags(sel);
                    inspect_selector_for_subtree_inc(
                        sel, packed, has_has_selector, has_has_sibling_rel,
                        has_complex_non_subj_has, non_subj_has_checks,
                        non_subj_sib_or_struct_bucket, nth_last_bucket, has_sibling_combinator,
                        has_style_attr_selector, has_nth_last_pseudo);
                    const bool rule_has_scope = !rule.scopes.empty();
                    if (sel.pseudo_element != PseudoElementKind::None &&
                        sel.pseudo_element != PseudoElementKind::Slotted &&
                        sel.pseudo_element != PseudoElementKind::Part) {
                        const size_t pk = static_cast<size_t>(sel.pseudo_element);
                        if (pk < kMaxPseudoKindBuckets) pseudo_buckets[pk].add(sel, packed, rule_has_scope);
                        continue;
                    }
                    primary.add(sel, packed, rule_has_scope);
                }
            }
        }
        has_attr_buckets = !primary.by_attr.empty() ||
                           !non_subj_sib_or_struct_bucket.by_attr.empty() ||
                           !nth_last_bucket.by_attr.empty();
        if (!has_attr_buckets) {
            for (const RuleBucketSet& pb : pseudo_buckets) {
                if (!pb.by_attr.empty()) {
                    has_attr_buckets = true;
                    break;
                }
            }
        }
        built_vp_w = opts.viewport_width_px;
        built_vp_h = opts.viewport_height_px;
        built_root_font_px = opts.root_font_px;
        built_prefers_dark = opts.prefers_dark_color_scheme;
        built_prefers_reduced_motion = opts.prefers_reduced_motion;
        media_filtered = true;
        built = true;
    }

    bool has_any_pseudo_candidate(PseudoElementKind pk_enum,
                                  const ElemMatchKeys& keys,
                                  uint64_t parent_bloom = 0ULL,
                                  bool use_bloom = false) const noexcept {
        const size_t pk = static_cast<size_t>(pk_enum);
        if (pk >= kMaxPseudoKindBuckets || pseudo_buckets[pk].empty()) return false;
        return pseudo_buckets[pk].has_any_candidate(keys, parent_bloom, use_bloom);
    }

    void collect_with_keys(const ElemMatchKeys& keys,
                           std::vector<uint64_t>& out_refs,
                           uint64_t parent_bloom = 0ULL,
                           bool use_bloom = false) const {
        primary.collect_with_keys(keys, out_refs, parent_bloom, use_bloom);
    }

    void collect(const GravityDocument* doc,
                 GravityNodeId node,
                 std::vector<uint64_t>& out_refs,
                 std::string& key_buf) const {
        primary.collect(doc, node, out_refs, key_buf);
    }

    void collect_pseudo_with_keys(PseudoElementKind pk_enum,
                                  const ElemMatchKeys& keys,
                                  std::vector<uint64_t>& out_refs,
                                  uint64_t parent_bloom = 0ULL,
                                  bool use_bloom = false) const {
        const size_t pk = static_cast<size_t>(pk_enum);
        if (pk >= kMaxPseudoKindBuckets || pseudo_buckets[pk].empty()) {
            out_refs.clear();
            return;
        }
        pseudo_buckets[pk].collect_with_keys(keys, out_refs, parent_bloom, use_bloom);
    }

    void collect_pseudo(PseudoElementKind pk_enum,
                        const GravityDocument* doc,
                        GravityNodeId node,
                        std::vector<uint64_t>& out_refs,
                        std::string& key_buf) const {
        const size_t pk = static_cast<size_t>(pk_enum);
        if (pk >= kMaxPseudoKindBuckets || pseudo_buckets[pk].empty()) {
            out_refs.clear();
            return;
        }
        pseudo_buckets[pk].collect(doc, node, out_refs, key_buf);
    }
};

void resolve_pseudo_element_for_node(const GravityDocument* doc,
                                     GravityNodeId node,
                                     uint64_t parent_bloom,
                                     PseudoElementKind target_pseudo,
                                     const GravityComputedStyle& parent_style,
                                     const GravityComputedStyleExt& parent_ext,
                                     const VarMap& parent_vars,
                                     const GravityComputedStyle& initial_style,
                                     const GravityComputedStyleExt& initial_ext,
                                     const GravityCssResolveOptions& opts,
                                     const GridAreaMap& parent_grid_areas,
                                     const GlobalLayerRegistry& layer_reg,
                                     CounterTable& counters,
                                     std::vector<std::string>& scope_created,
                                     const std::vector<const GravityCssStylesheet*>& sheets,
                                     const std::vector<GravityNodeId>& sheet_scopes,
                                     const std::unordered_map<GravityNodeId, GravityCssContainerSizeEntry>* container_sizes,
                                     GravityStyleTree* out_tree,
                                     bool require_content,
                                     bool& out_has_pseudo,
                                     GravityComputedStyle& out_pseudo_style,
                                     std::string& out_pseudo_text,
                                     std::string& out_pseudo_url,
                                     HasEvalCache* has_cache,
                                     GravityComputedStyleExt* out_pseudo_ext = nullptr,
                                     VarMap* out_pseudo_vars = nullptr,
                                     const CombinedSheetRuleIndex* combined_idx = nullptr,
                                     GravityStyleTree::ExtraCssValues* out_pseudo_extra = nullptr,
                                     bool* out_pseudo_ext_written = nullptr,
                                     std::vector<uint64_t>* scratch_refs = nullptr,
                                     std::string* scratch_key = nullptr,
                                     const ElemMatchKeys* pre_keys = nullptr) {
    out_has_pseudo = false;
    out_pseudo_text.clear();
    out_pseudo_url.clear();
    if (out_pseudo_ext_written != nullptr) *out_pseudo_ext_written = false;

    const bool skip_pseudo_all =
        (out_tree != nullptr && target_pseudo != PseudoElementKind::None &&
         target_pseudo != PseudoElementKind::Backdrop &&
         static_cast<size_t>(target_pseudo) < 32U &&
         (out_tree->active_pseudo_mask & (1U << static_cast<size_t>(target_pseudo))) == 0U);
    if (skip_pseudo_all) return;
    if (combined_idx != nullptr && combined_idx->built &&
        target_pseudo != PseudoElementKind::Backdrop &&
        static_cast<size_t>(target_pseudo) < kMaxPseudoKindBuckets &&
        combined_idx->pseudo_buckets[static_cast<size_t>(target_pseudo)].empty()) {
        return;
    }

    bool any_rule_matched = false;
    struct MatchedPseudoRule {
        size_t si = 0U;
        size_t ri = 0U;
        const GravityCssStylesheet* sheet = nullptr;
        uint64_t spec_u64 = 0ULL;
        uint32_t scope_prox = UINT32_MAX;
        uint32_t lrank = UINT32_MAX;
        uint32_t luid = UINT32_MAX;
    };
    std::vector<MatchedPseudoRule> matched_pseudo_rules;
    const std::string_view target_frag(
        opts.target_fragment.data != nullptr ? opts.target_fragment.data : "",
        opts.target_fragment.length);
    const auto run_pseudo_rule = [&](size_t si, size_t ri, const GravityCssStylesheet* sheet,
                                     bool media_checked) {
            const GravityNodeId sh_scope = (si < sheet_scopes.size()) ? sheet_scopes[si] : GRAVITY_NODE_INVALID;
            const StyleRule& rule = sheet->rules[ri];
            if (rule.is_starting_style) return;
            GravityCssSpecificity best_spec{};
            bool unused_visited = false;
            uint32_t scope_prox = UINT32_MAX;
            if (!match_style_rule_on_node(
                    rule, doc, node, parent_bloom, target_pseudo, opts, target_frag, out_tree,
                    container_sizes, best_spec, unused_visited, scope_prox, sh_scope, has_cache,
                    nullptr, nullptr, nullptr, media_checked, pre_keys)) {
                return;
            }
            any_rule_matched = true;
            const uint64_t spec_u64 = gravity_css_specificity_pack(best_spec);
            uint32_t lrank = UINT32_MAX;
            uint32_t luid = UINT32_MAX;
            if (!rule.layer_name.empty() && si < layer_reg.sheet_layer_ranks.size()) {
                auto rit = layer_reg.sheet_layer_ranks[si].find(rule.layer_name);
                if (rit != layer_reg.sheet_layer_ranks[si].end()) lrank = rit->second;
                auto uit = layer_reg.sheet_layer_uids[si].find(rule.layer_name);
                if (uit != layer_reg.sheet_layer_uids[si].end()) luid = uit->second;
            }
            matched_pseudo_rules.push_back(
                MatchedPseudoRule{si, ri, sheet, spec_u64, scope_prox, lrank, luid});
    };
    if (combined_idx != nullptr && combined_idx->built &&
        static_cast<size_t>(target_pseudo) < kMaxPseudoKindBuckets) {
        std::vector<uint64_t> local_refs;
        std::string local_key;
        std::vector<uint64_t>& pseudo_refs = (scratch_refs != nullptr) ? *scratch_refs : local_refs;
        std::string& pseudo_key = (scratch_key != nullptr) ? *scratch_key : local_key;
        if (pre_keys != nullptr) {
            combined_idx->collect_pseudo_with_keys(target_pseudo, *pre_keys, pseudo_refs,
                                                   parent_bloom, true);
        } else {
            combined_idx->collect_pseudo(target_pseudo, doc, node, pseudo_refs, pseudo_key);
        }
        const bool media_ok = combined_idx->media_filtered;
        for (const uint64_t packed : pseudo_refs) {
            const size_t si = static_cast<size_t>(packed >> 32U);
            const size_t ri = static_cast<size_t>(packed & 0xFFFFFFFFULL);
            if (si >= sheets.size()) continue;
            const GravityCssStylesheet* sheet = sheets[si];
            if (sheet == nullptr || ri >= sheet->rules.size()) continue;
            run_pseudo_rule(si, ri, sheet, media_ok);
        }
    } else {
        std::vector<uint32_t> pseudo_cand_indices;
        for (size_t si = 0U; si < sheets.size(); ++si) {
            const GravityCssStylesheet* sheet = sheets[si];
            if (sheet == nullptr) continue;
            const bool use_idx = sheet->rule_index.built;
            size_t iter_count = sheet->rules.size();
            if (use_idx) {
                collect_stylesheet_candidate_rules(*sheet, doc, node, pseudo_cand_indices);
                iter_count = pseudo_cand_indices.size();
            }
            for (size_t ii = 0U; ii < iter_count; ++ii) {
                const size_t ri = use_idx ? static_cast<size_t>(pseudo_cand_indices[ii]) : ii;
                const StyleRule& rule = sheet->rules[ri];
                bool has_tgt_pseudo = false;
                for (const ComplexSelector& sel : rule.selectors) {
                    if (sel.pseudo_element == target_pseudo) {
                        has_tgt_pseudo = true;
                        break;
                    }
                }
                if (!has_tgt_pseudo) continue;
                run_pseudo_rule(si, ri, sheet, false);
            }
        }
    }

    const bool backdrop_top_layer =
        (target_pseudo == PseudoElementKind::Backdrop &&
         (gravity_dom_is_top_layer(doc, node) || gravity_dom_is_popover_open(doc, node)));
    if (!any_rule_matched && !backdrop_top_layer) {
        return;
    }

    auto is_pseudo_nonbox_observed_prop = [](std::string_view p) noexcept -> bool {
        return p == "background" || p == "background-size" || p == "background-image" ||
               p == "font" || p == "font-family" || p == "mask" || p == "mask-image" ||
               p == "text-transform" || p == "all";
    };
    if (require_content && !matched_pseudo_rules.empty()) {
        bool any_relevant_decl = false;
        for (const MatchedPseudoRule& mr : matched_pseudo_rules) {
            const StyleRule& rule = mr.sheet->rules[mr.ri];
            for (const Declaration& d : rule.declarations) {
                if (d.name_lower == "content" ||
                    (out_pseudo_ext != nullptr && is_pseudo_nonbox_observed_prop(d.name_lower))) {
                    any_relevant_decl = true;
                    break;
                }
            }
            if (any_relevant_decl) break;
        }
        if (!any_relevant_decl) return;
    }

    PropMap prop_map;
    size_t total_expansions = 0U;
    VarMap pseudo_vars;
    const std::string fallback_pseudo_base =
        (opts.base_url.data != nullptr && opts.base_url.length > 0U)
            ? std::string(opts.base_url.data, opts.base_url.length)
            : std::string{};
    const auto tag_pseudo_url_tokens = [](std::vector<Token>& toks, const std::string& base_u) {
        if (base_u.empty()) return;
        for (Token& tk : toks) {
            if (tk.url_base.empty() &&
                (tk.kind == TokenKind::Url ||
                 (tk.kind == TokenKind::Function &&
                  (ascii_lower(tk.text) == "url" || ascii_lower(tk.text) == "src")))) {
                tk.url_base = base_u;
            }
        }
    };
    if (target_pseudo == PseudoElementKind::Backdrop) {
        auto push_ua = [&](const char* pname, std::vector<Token> toks) {
            CascadeKey uk{};
            uk.tier = compute_tier(GRAVITY_CSS_ORIGIN_USER_AGENT, false, false);
            collect_expanded_declaration(prop_map, pname, std::move(toks), uk);
        };
        push_ua("position", {Token{TokenKind::Ident, "fixed", {}, 0.0, false, false, '\0'}});
        auto zero_px = Token{TokenKind::Dimension, "0px", "px", 0.0, false, false, '\0'};
        push_ua("top", {zero_px});
        push_ua("right", {zero_px});
        push_ua("bottom", {zero_px});
        push_ua("left", {zero_px});
    }

    /* Two-pass pseudo declaration expansion: custom properties (--*) cascade first, then
       standard properties expand against pseudo_vars with stylesheet-relative URL bases. */
    if (!matched_pseudo_rules.empty()) {
        std::unordered_map<std::string, std::pair<CascadeKey, std::vector<Token>>> custom_winners;
        for (const MatchedPseudoRule& mr : matched_pseudo_rules) {
            const StyleRule& rule = mr.sheet->rules[mr.ri];
            const std::string& eff_base =
                !mr.sheet->base_url.empty() ? mr.sheet->base_url : fallback_pseudo_base;
            for (uint32_t di = 0U; di < rule.declarations.size(); ++di) {
                const Declaration& d = rule.declarations[di];
                if (!d.name_lower.starts_with("--")) continue;
                CascadeKey k;
                k.tier = compute_tier(rule.origin, d.important, false);
                k.layer_rank = mr.lrank;
                k.layer_uid = mr.luid;
                k.is_layered = !rule.layer_name.empty();
                k.important = d.important;
                k.specificity = mr.spec_u64;
                k.scope_proximity = mr.scope_prox;
                k.sheet_index = static_cast<uint32_t>(mr.si);
                k.source_order = rule.source_order;
                k.decl_index = di;
                k.rule_uid = (static_cast<uint64_t>(mr.si + 1U) << 32U) | static_cast<uint64_t>(mr.ri + 1U);
                auto cit = custom_winners.find(d.name_lower);
                if (cit == custom_winners.end() || compare_cascade_key(cit->second.first, k) < 0) {
                    std::vector<Token> toks = d.value_tokens;
                    tag_pseudo_url_tokens(toks, eff_base);
                    custom_winners[d.name_lower] = std::make_pair(k, std::move(toks));
                }
            }
        }
        const VarMap* active_vars_ptr = &parent_vars;
        if (!custom_winners.empty()) {
            pseudo_vars = parent_vars;
            for (const auto& [cname, cval] : custom_winners) {
                std::vector<Token> expanded;
                std::unordered_set<std::string> visiting;
                if (substitute_vars_and_attr(cval.second, pseudo_vars, doc, node,
                                             opts.prefers_dark_color_scheme, 0U,
                                             opts.max_var_expansions, total_expansions,
                                             visiting, expanded, &parent_vars, nullptr, &opts)) {
                    pseudo_vars[cname] = std::move(expanded);
                }
            }
            active_vars_ptr = &pseudo_vars;
        }
        for (const MatchedPseudoRule& mr : matched_pseudo_rules) {
            const StyleRule& rule = mr.sheet->rules[mr.ri];
            const std::string& eff_base =
                !mr.sheet->base_url.empty() ? mr.sheet->base_url : fallback_pseudo_base;
            for (uint32_t di = 0U; di < rule.declarations.size(); ++di) {
                const Declaration& d = rule.declarations[di];
                if (d.name_lower.starts_with("--")) continue;
                CascadeKey k;
                k.tier = compute_tier(rule.origin, d.important, false);
                k.layer_rank = mr.lrank;
                k.layer_uid = mr.luid;
                k.is_layered = !rule.layer_name.empty();
                k.important = d.important;
                k.specificity = mr.spec_u64;
                k.scope_proximity = mr.scope_prox;
                k.sheet_index = static_cast<uint32_t>(mr.si);
                k.source_order = rule.source_order;
                k.decl_index = di;
                k.rule_uid = (static_cast<uint64_t>(mr.si + 1U) << 32U) | static_cast<uint64_t>(mr.ri + 1U);
                std::vector<Token> src_toks = d.value_tokens;
                tag_pseudo_url_tokens(src_toks, eff_base);
                std::vector<Token> expanded;
                std::unordered_set<std::string> visiting;
                if (substitute_vars_and_attr(src_toks, *active_vars_ptr, doc, node,
                                             opts.prefers_dark_color_scheme, 0U,
                                             opts.max_var_expansions, total_expansions,
                                             visiting, expanded, &parent_vars, nullptr, &opts)) {
                    tag_pseudo_url_tokens(expanded, eff_base);
                    collect_expanded_declaration(prop_map, d.name_lower, expanded, k);
                } else {
                    collect_expanded_declaration(
                        prop_map, d.name_lower,
                        {Token{TokenKind::Ident, "unset", {}, 0.0, false, false, '\0'}}, k);
                }
            }
        }
    }

    auto is_valid_content_value = [](const std::vector<Token>& toks) -> bool {
        if (toks.empty()) return false;
        if (is_keyword_token(toks, "none") || is_keyword_token(toks, "normal") ||
            is_keyword_token(toks, "inherit") || is_keyword_token(toks, "initial") ||
            is_keyword_token(toks, "unset") || is_keyword_token(toks, "revert") ||
            is_keyword_token(toks, "revert-layer") || is_keyword_token(toks, "revert-rule")) {
            return true;
        }
        bool saw_item = false;
        for (size_t ti = 0U; ti < toks.size(); ++ti) {
            const Token& tk = toks[ti];
            if (tk.kind == TokenKind::Whitespace || tk.kind == TokenKind::Eof) continue;
            if (tk.kind == TokenKind::String || (tk.kind == TokenKind::Url && !tk.text.empty())) {
                saw_item = true;
                continue;
            }
            if (tk.kind == TokenKind::Function) {
                const std::string fn = ascii_lower(tk.text);
                if (fn == "counter" || fn == "counters" || fn == "attr" || fn == "url") {
                    size_t pd = 1U;
                    ++ti;
                    while (ti < toks.size() && pd > 0U) {
                        if (toks[ti].kind == TokenKind::Function ||
                            toks[ti].kind == TokenKind::LeftParen) {
                            ++pd;
                        } else if (toks[ti].kind == TokenKind::RightParen) {
                            --pd;
                            if (pd == 0U) break;
                        }
                        ++ti;
                    }
                    saw_item = true;
                    continue;
                }
            }
            return false;
        }
        return saw_item;
    };

    bool content_blocks_box = false;
    if (require_content) {
        auto content_it = prop_map.find("content");
        if (content_it == prop_map.end()) {
            content_blocks_box = true;
        } else {
            const CandidateDecl* content_win = select_winning_candidate(content_it->second);
            if (content_win == nullptr || !is_valid_content_value(content_win->tokens) ||
                is_keyword_token(content_win->tokens, "none") ||
                is_keyword_token(content_win->tokens, "normal") ||
                is_keyword_token(content_win->tokens, "unset") ||
                is_keyword_token(content_win->tokens, "initial")) {
                content_blocks_box = true;
            } else {
                apply_counter_ops(prop_map, counters, scope_created);
                out_pseudo_text = eval_content_tokens(content_win->tokens, doc, node, counters, &sheets, &layer_reg);
                out_pseudo_url = extract_first_url_token(content_win->tokens);
            }
        }
        if (content_blocks_box) {
            if (!any_rule_matched || out_pseudo_ext == nullptr) return;
            bool has_observed_ext_prop = false;
            for (const auto& [pk, pv] : prop_map) {
                (void)pv;
                if (is_pseudo_nonbox_observed_prop(pk)) {
                    has_observed_ext_prop = true;
                    break;
                }
            }
            if (!has_observed_ext_prop) return;
        }
    } else {
        if (!any_rule_matched && target_pseudo != PseudoElementKind::Backdrop) return;
        if (auto content_it = prop_map.find("content"); content_it != prop_map.end()) {
            const CandidateDecl* cw = select_winning_candidate(content_it->second);
            if (cw != nullptr && is_valid_content_value(cw->tokens) &&
                !is_keyword_token(cw->tokens, "none") &&
                !is_keyword_token(cw->tokens, "normal") &&
                !is_keyword_token(cw->tokens, "unset") &&
                !is_keyword_token(cw->tokens, "initial")) {
                out_pseudo_text = eval_content_tokens(cw->tokens, doc, node, counters, &sheets, &layer_reg);
                out_pseudo_url = extract_first_url_token(cw->tokens);
            }
        }
    }

    if (target_pseudo == PseudoElementKind::FirstLine) {
        /* CSS Pseudo-Elements Level 4 §2.1: restrict ::first-line to allowed properties. */
        auto is_first_line_allowed = [](std::string_view p) noexcept -> bool {
            return p == "color" || p == "opacity" || p == "direction" ||
                   p == "unicode-bidi" || p == "white-space" || p == "visibility" ||
                   p == "cursor" || p == "clear" || p == "line-height" ||
                   p == "vertical-align" || p == "word-spacing" || p == "letter-spacing" ||
                   p == "text-transform" || p == "text-shadow" || p == "text-justify" ||
                   p == "text-indent" || p == "text-underline-position" ||
                   p == "text-underline-offset" || p.starts_with("font") ||
                   p.starts_with("background") || p.starts_with("text-decoration") ||
                   p.starts_with("animation");
        };
        for (auto it = prop_map.begin(); it != prop_map.end(); ) {
            if (!is_first_line_allowed(it->first)) {
                it = prop_map.erase(it);
            } else {
                ++it;
            }
        }
    } else if (target_pseudo == PseudoElementKind::Marker) {
        /* CSS Pseudo-Elements Level 4 §3.2: layout & list-style properties do not apply to ::marker. */
        auto is_marker_disallowed = [](std::string_view p) noexcept -> bool {
            return p == "display" || p == "position" || p == "float" ||
                   p == "list-style" || p == "list-style-image" ||
                   p == "list-style-position" || p == "list-style-type";
        };
        for (auto it = prop_map.begin(); it != prop_map.end(); ) {
            if (is_marker_disallowed(it->first)) {
                it = prop_map.erase(it);
            } else {
                ++it;
            }
        }
    }
    out_has_pseudo = !content_blocks_box;
    out_pseudo_style = initial_style;
    out_pseudo_style.color = parent_style.color;
    out_pseudo_style.font_size_px = parent_style.font_size_px;
    out_pseudo_style.line_height_px = parent_style.line_height_px;
    out_pseudo_style.font_weight = parent_style.font_weight;
    out_pseudo_style.direction = parent_style.direction;
    /* CSS Cascade 4 §6.2 / CSS Pseudo-Elements 4 §4: start non-inherited ext properties at initial values. */
    std::unique_ptr<GravityComputedStyleExt> local_pext_holder;
    GravityComputedStyleExt& pseudo_ext =
        (out_pseudo_ext != nullptr)
            ? *out_pseudo_ext
            : *(local_pext_holder = std::make_unique<GravityComputedStyleExt>());
    pseudo_ext = initial_ext;
    apply_resolved_properties(prop_map, node, parent_style, parent_ext,
                              initial_style, initial_ext, opts, parent_grid_areas, sheets,
                              nullptr, nullptr, out_pseudo_style, pseudo_ext,
                              opts.root_font_px > 0.0F ? opts.root_font_px
                                                       : static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX),
                              false, false, doc, false, false, 0.0F, &layer_reg,
                              nullptr, 0U, 0U, out_pseudo_extra);
    if (out_pseudo_ext != nullptr && out_pseudo_ext_written != nullptr) *out_pseudo_ext_written = true;
    if (out_pseudo_vars != nullptr) *out_pseudo_vars = std::move(pseudo_vars);
}

enum class HtmlTableRulesKind : uint8_t {
    Unset = 0U,
    None,
    Groups,
    Rows,
    Cols,
    All
};

enum class HtmlTableFrameKind : uint8_t {
    Unset = 0U,
    Void,
    Above,
    Below,
    Hsides,
    Vsides,
    Lhs,
    Rhs,
    Box
};

struct PreMatchedPrimaryRule {
    uint32_t si = 0U;
    uint32_t ri = 0U;
    GravityCssSpecificity spec{};
    uint32_t scope_prox = UINT32_MAX;
    bool visited = false;
    bool from_part = false;
    GravityNodeId part_host = GRAVITY_NODE_INVALID;
};

struct ParallelNodeMatchEntry {
    bool ready = false;
    bool share_eligible = false;
    uint64_t self_bloom = 0ULL;
    uint64_t non_style_sig = 0ULL;
    uint64_t child_sig = 0ULL;
    uint64_t has_nonsubj_mask = 0ULL;
    uint32_t pseudo_hit_mask = 0U;
    std::vector<PreMatchedPrimaryRule> primary;
};

void resolve_single_node_styles(const GravityDocument* doc,
                                GravityNodeId node,
                                const GravityComputedStyle& parent_style,
                                const GravityComputedStyleExt& parent_ext,
                                const SharedVarMap& parent_vars_sp,
                                uint64_t parent_bloom,
                                const SharedGridAreaMap& parent_grid_areas_sp,
                                const GlobalLayerRegistry& layer_reg,
                                const PropertyRuleMap& prop_rules,
                                CounterTable& counters,
                                std::vector<std::string>& parent_scope_created,
                                const std::vector<const GravityCssStylesheet*>& sheets,
                                const std::vector<GravityNodeId>& sheet_scopes,
                                const std::unordered_map<GravityNodeId, GravityCssContainerSizeEntry>* container_sizes,
                                const GravityCssResolveOptions& opts,
                                const GravityComputedStyle& initial_style,
                                const GravityComputedStyleExt& initial_ext,
                                GravityStyleTree* out_tree,
                                std::unordered_map<GravityNodeId, SharedVarMap>& slot_var_map,
                                bool in_html_border_table,
                                float resolved_root_font_px,
                                HtmlTableRulesKind in_table_rules,
                                float in_table_cellpadding_px,
                                bool in_display_none,
                                bool in_flex_or_grid_fc,
                                SharedVarMap& out_node_vars_sp,
                                uint64_t& out_self_bloom,
                                SharedGridAreaMap& out_grid_areas_sp,
                                std::vector<std::string>& child_created_counters,
                                bool& out_child_in_html_border_table,
                                float& out_child_root_font_px,
                                HtmlTableRulesKind& out_child_table_rules,
                                float& out_child_table_cellpadding_px,
                                bool& out_child_in_display_none,
                                bool& out_child_in_flex_or_grid_fc,
                                HasEvalCache* has_cache,
                                uint32_t pre_sib_idx = 0U,
                                uint32_t pre_sib_cnt = 0U,
                                const std::string* pre_doc_base_url = nullptr,
                                const CombinedSheetRuleIndex* combined_idx = nullptr,
                                std::vector<uint64_t>* scratch_refs = nullptr,
                                std::string* scratch_key = nullptr,
                                GravityComputedStyleExt* scratch_pseudo_ext = nullptr,
                                bool any_sheet_has_keyframes = true,
                                ElemMatchKeys* scratch_elem_keys = nullptr,
                                bool in_size_container = true,
                                bool* out_child_in_size_container = nullptr,
                                bool ext_preinitialized = false,
                                PropMap* scratch_prop_map = nullptr,
                                uint64_t* out_counter_op_sig = nullptr,
                                const ParallelNodeMatchEntry* pre_match = nullptr) {
    if (out_counter_op_sig != nullptr) *out_counter_op_sig = 0ULL;
    if (node == GRAVITY_NODE_INVALID) return;
    if (out_tree != nullptr && node < out_tree->styles.size()) {
        out_tree->visited_nodes.push_back(node);
    }
    const GravityNodeKind kind = gravity_dom_node_kind(doc, node);

    const SharedVarMap& safe_parent_vars_sp =
        parent_vars_sp ? parent_vars_sp : empty_shared_var_map();
    const SharedGridAreaMap& safe_parent_grid_sp =
        parent_grid_areas_sp ? parent_grid_areas_sp : empty_shared_grid_area_map();
    const VarMap& parent_vars = *safe_parent_vars_sp;
    const GridAreaMap& parent_grid_areas = *safe_parent_grid_sp;
    out_node_vars_sp = safe_parent_vars_sp;
    out_grid_areas_sp = empty_shared_grid_area_map();

    GravityComputedStyle style = initial_style;
    const bool direct_ext =
        (out_tree != nullptr && node < out_tree->ext_styles.size() &&
         &out_tree->ext_styles[node] != &parent_ext);
    std::unique_ptr<GravityComputedStyleExt> local_ext_holder;
    GravityComputedStyleExt& ext =
        direct_ext ? out_tree->ext_styles[node]
                   : *(local_ext_holder = std::make_unique<GravityComputedStyleExt>());

    bool needs_prop_rule_clone = false;
    for (const auto& [pname, prule] : prop_rules) {
        if (!prule.inherits) {
            if (!prule.initial_value.empty() || parent_vars.contains(pname)) {
                needs_prop_rule_clone = true;
                break;
            }
        } else if (!parent_vars.contains(pname) && !prule.initial_value.empty()) {
            needs_prop_rule_clone = true;
            break;
        }
    }

    uint64_t self_bloom = parent_bloom;
    child_created_counters.clear();
    const std::string_view target_frag(
        opts.target_fragment.data != nullptr ? opts.target_fragment.data : "",
        opts.target_fragment.length);
    bool child_in_html_border_table = in_html_border_table;
    float child_root_font_px = resolved_root_font_px;
    HtmlTableRulesKind child_table_rules = in_table_rules;
    float child_table_cellpadding_px = in_table_cellpadding_px;

    ElemMatchKeys local_elem_keys;
    ElemMatchKeys* elem_keys_ptr = nullptr;
    if (kind == GRAVITY_NODE_ELEMENT) {
        if (!direct_ext || !ext_preinitialized) ext = initial_ext;
        elem_keys_ptr = (scratch_elem_keys != nullptr) ? scratch_elem_keys : &local_elem_keys;
        elem_keys_ptr->extract(doc, node, combined_idx != nullptr && combined_idx->has_attr_buckets);
        const std::string& tag = elem_keys_ptr->tag_lower;
        bloom_add_string(self_bloom, tag);

        /* HTML presentational fallbacks (`dir`, `table border/cellspacing/cellpadding/rules/frame`) */
        GravityComputedStyle inherited_base = parent_style;
        const GravityComputedStyleExt& inherited_ext_base = parent_ext;
        bool own_html_border_table = false;
        float html_table_border_px = 0.0F;
        float own_cellspacing_px = -1.0F;
        HtmlTableRulesKind own_table_rules = HtmlTableRulesKind::Unset;
        HtmlTableFrameKind own_table_frame = HtmlTableFrameKind::Unset;
        std::string br_clear_kw;
        if (tag == "table") {
            child_in_html_border_table = false;
            child_table_rules = HtmlTableRulesKind::Unset;
            child_table_cellpadding_px = -1.0F;
        }
        const size_t nattrs = gravity_dom_element_attr_count(doc, node);
        for (size_t ai = 0U; ai < nattrs; ++ai) {
            GravityAttrView av{};
            if (gravity_dom_element_attr_at(doc, node, ai, &av) &&
                av.name_str.data != nullptr && av.value.data != nullptr) {
                if (tag == "br" &&
                    gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"clear", 5U})) {
                    const std::string clr_val =
                        ascii_lower(std::string_view(av.value.data, av.value.length));
                    if (clr_val == "all" || clr_val == "both") br_clear_kw = "both";
                    else if (clr_val == "left" || clr_val == "right" || clr_val == "none") {
                        br_clear_kw = clr_val;
                    }
                } else if (gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"dir", 3U})) {
                    if (gravity_str_eq_ascii_ci(av.value, GravityStrSpan{"rtl", 3U})) {
                        inherited_base.direction = GRAVITY_DIRECTION_RTL;
                    } else if (gravity_str_eq_ascii_ci(av.value, GravityStrSpan{"ltr", 3U})) {
                        inherited_base.direction = GRAVITY_DIRECTION_LTR;
                    }
                } else if (tag == "table" &&
                           gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"cellspacing", 11U})) {
                    const std::string vs(av.value.data, av.value.length);
                    char* ep = nullptr;
                    const double spv = std::strtod(vs.c_str(), &ep);
                    if (ep != vs.c_str() && std::isfinite(spv) && spv >= 0.0) {
                        own_cellspacing_px = static_cast<float>(spv);
                    }
                } else if (tag == "table" &&
                           gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"cellpadding", 11U})) {
                    const std::string vs(av.value.data, av.value.length);
                    char* ep = nullptr;
                    const double cpv = std::strtod(vs.c_str(), &ep);
                    if (ep != vs.c_str() && std::isfinite(cpv) && cpv >= 0.0) {
                        child_table_cellpadding_px = static_cast<float>(cpv);
                    }
                } else if (tag == "table" &&
                           gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"border", 6U})) {
                    const std::string vs(av.value.data, av.value.length);
                    char* ep = nullptr;
                    const double bdv = std::strtod(vs.c_str(), &ep);
                    if (vs.empty() || ep == vs.c_str()) {
                        own_html_border_table = true;
                        html_table_border_px = 1.0F;
                        child_in_html_border_table = true;
                    } else if (std::isfinite(bdv) && bdv > 0.0) {
                        own_html_border_table = true;
                        html_table_border_px = static_cast<float>(bdv);
                        child_in_html_border_table = true;
                    }
                } else if (tag == "table" &&
                           gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"rules", 5U})) {
                    const std::string rv = ascii_lower(std::string_view(av.value.data, av.value.length));
                    if (rv == "none") own_table_rules = HtmlTableRulesKind::None;
                    else if (rv == "groups") own_table_rules = HtmlTableRulesKind::Groups;
                    else if (rv == "rows") own_table_rules = HtmlTableRulesKind::Rows;
                    else if (rv == "cols") own_table_rules = HtmlTableRulesKind::Cols;
                    else if (rv == "all") own_table_rules = HtmlTableRulesKind::All;
                    child_table_rules = own_table_rules;
                } else if (tag == "table" &&
                           gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"frame", 5U})) {
                    const std::string fv = ascii_lower(std::string_view(av.value.data, av.value.length));
                    if (fv == "void") own_table_frame = HtmlTableFrameKind::Void;
                    else if (fv == "above") own_table_frame = HtmlTableFrameKind::Above;
                    else if (fv == "below") own_table_frame = HtmlTableFrameKind::Below;
                    else if (fv == "hsides") own_table_frame = HtmlTableFrameKind::Hsides;
                    else if (fv == "vsides") own_table_frame = HtmlTableFrameKind::Vsides;
                    else if (fv == "lhs") own_table_frame = HtmlTableFrameKind::Lhs;
                    else if (fv == "rhs") own_table_frame = HtmlTableFrameKind::Rhs;
                    else if (fv == "box" || fv == "border") own_table_frame = HtmlTableFrameKind::Box;
                }
            }
        }
        /* HTML §15.4.1 / DOM directionality: <input type="tel"> without explicit valid dir resolves LTR */
        if (tag == "input") {
            GravityStrSpan t_sp{};
            if (gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_TYPE, &t_sp) &&
                gravity_str_eq_ascii_ci(t_sp, GravityStrSpan{"tel", 3U})) {
                bool has_valid_dir = false;
                for (size_t ai = 0U; ai < nattrs; ++ai) {
                    GravityAttrView av{};
                    if (gravity_dom_element_attr_at(doc, node, ai, &av) &&
                        gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"dir", 3U})) {
                        const std::string dl =
                            ascii_lower(std::string_view(av.value.data, av.value.length));
                        if (dl == "rtl" || dl == "ltr" || dl == "auto") has_valid_dir = true;
                        break;
                    }
                }
                if (!has_valid_dir) inherited_base.direction = GRAVITY_DIRECTION_LTR;
            }
        }

        struct RawCand {
            CascadeKey key;
            const Declaration* decl = nullptr;
            size_t owned_idx = SIZE_MAX;
            const std::string* url_base = nullptr;
            bool is_custom = false;
        };
        std::vector<Declaration> owned_decls;
        std::vector<RawCand> raw_decls;
        auto raw_cand_decl = [&](const RawCand& rc) -> const Declaration& {
            return (rc.decl != nullptr) ? *rc.decl : owned_decls[rc.owned_idx];
        };

        /* HTML §15.3.10 table border/cellspacing/cellpadding/frame/rules presentational hints */
        std::vector<Declaration> pres_decls;
        auto push_pres_decl = [&](const char* pname, std::vector<Token> toks) {
            pres_decls.push_back(Declaration{pname, std::move(toks), "", false});
        };
        if (tag == "table" && own_cellspacing_px >= 0.0F) {
            const Token sp_tok{TokenKind::Dimension, std::to_string(own_cellspacing_px), "px",
                               static_cast<double>(own_cellspacing_px), false, false, '\0'};
            push_pres_decl("border-spacing", {sp_tok});
        }
        if ((tag == "td" || tag == "th") && in_table_cellpadding_px >= 0.0F) {
            const Token pad_tok{TokenKind::Dimension, std::to_string(in_table_cellpadding_px), "px",
                                static_cast<double>(in_table_cellpadding_px), false, false, '\0'};
            push_pres_decl("padding", {pad_tok});
        }
        if (tag == "td" || tag == "th") {
            for (size_t ai = 0U; ai < nattrs; ++ai) {
                GravityAttrView av{};
                if (gravity_dom_element_attr_at(doc, node, ai, &av) &&
                    gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"nowrap", 6U})) {
                    push_pres_decl("white-space",
                                   {Token{TokenKind::Ident, "nowrap", {}, 0.0, false, false, '\0'}});
                    break;
                }
            }
        }
        if (own_html_border_table) {
            const Token bw_tok{TokenKind::Dimension, std::to_string(html_table_border_px), "px",
                               static_cast<double>(html_table_border_px), true, false, '\0'};
            const Token bs_outset{TokenKind::Ident, "outset", {}, 0.0, false, false, '\0'};
            const Token bc_gray{TokenKind::Hash, "808080", {}, 0.0, false, false, '\0'};
            push_pres_decl("border-width", {bw_tok});
            push_pres_decl("border-style", {bs_outset});
            push_pres_decl("border-color", {bc_gray});
        } else if (in_html_border_table && (tag == "td" || tag == "th")) {
            const Token bw_tok{TokenKind::Dimension, "1px", "px", 1.0, true, false, '\0'};
            const Token bs_cell{
                TokenKind::Ident,
                (in_table_rules == HtmlTableRulesKind::All) ? "solid" : "inset",
                {}, 0.0, false, false, '\0'};
            const Token bc_gray{TokenKind::Hash, "808080", {}, 0.0, false, false, '\0'};
            push_pres_decl("border-width", {bw_tok});
            push_pres_decl("border-style", {bs_cell});
            push_pres_decl("border-color", {bc_gray});
        }
        if (own_table_rules != HtmlTableRulesKind::Unset) {
            push_pres_decl("border-collapse",
                           {Token{TokenKind::Ident, "collapse", {}, 0.0, false, false, '\0'}});
            if (!own_html_border_table && own_table_frame == HtmlTableFrameKind::Unset) {
                push_pres_decl("border-style",
                               {Token{TokenKind::Ident, "hidden", {}, 0.0, false, false, '\0'}});
            }
        } else if (in_table_rules != HtmlTableRulesKind::Unset) {
            const Token bs_tok{TokenKind::Ident, "solid", {}, 0.0, false, false, '\0'};
            const Token bw_tok{TokenKind::Dimension, "1px", "px", 1.0, true, false, '\0'};
            const Token cur_tok{TokenKind::Ident, "currentcolor", {}, 0.0, false, false, '\0'};
            const bool is_rowgroup = (tag == "thead" || tag == "tbody" || tag == "tfoot");
            const bool is_colgroup = (tag == "colgroup" || tag == "col");
            const bool is_cell = (tag == "td" || tag == "th");
            if (in_table_rules == HtmlTableRulesKind::Groups) {
                if (is_rowgroup) {
                    push_pres_decl("border-top-width", {bw_tok});
                    push_pres_decl("border-top-style", {bs_tok});
                    push_pres_decl("border-top-color", {cur_tok});
                    push_pres_decl("border-bottom-width", {bw_tok});
                    push_pres_decl("border-bottom-style", {bs_tok});
                    push_pres_decl("border-bottom-color", {cur_tok});
                } else if (is_colgroup) {
                    push_pres_decl("border-left-width", {bw_tok});
                    push_pres_decl("border-left-style", {bs_tok});
                    push_pres_decl("border-left-color", {cur_tok});
                    push_pres_decl("border-right-width", {bw_tok});
                    push_pres_decl("border-right-style", {bs_tok});
                    push_pres_decl("border-right-color", {cur_tok});
                }
            } else if (in_table_rules == HtmlTableRulesKind::Rows && tag == "tr") {
                push_pres_decl("border-top-width", {bw_tok});
                push_pres_decl("border-top-style", {bs_tok});
                push_pres_decl("border-top-color", {cur_tok});
                push_pres_decl("border-bottom-width", {bw_tok});
                push_pres_decl("border-bottom-style", {bs_tok});
                push_pres_decl("border-bottom-color", {cur_tok});
            } else if (in_table_rules == HtmlTableRulesKind::Cols && (is_cell || is_colgroup)) {
                push_pres_decl("border-left-width", {bw_tok});
                push_pres_decl("border-left-style", {bs_tok});
                push_pres_decl("border-left-color", {cur_tok});
                push_pres_decl("border-right-width", {bw_tok});
                push_pres_decl("border-right-style", {bs_tok});
                push_pres_decl("border-right-color", {cur_tok});
            } else if (in_table_rules == HtmlTableRulesKind::All && is_cell) {
                push_pres_decl("border-width", {bw_tok});
                push_pres_decl("border-style", {bs_tok});
                if (!in_html_border_table) push_pres_decl("border-color", {cur_tok});
            }
        }
        if (tag == "table" && own_table_frame != HtmlTableFrameKind::Unset) {
            const bool f_top = (own_table_frame == HtmlTableFrameKind::Above ||
                                own_table_frame == HtmlTableFrameKind::Hsides ||
                                own_table_frame == HtmlTableFrameKind::Box);
            const bool f_bot = (own_table_frame == HtmlTableFrameKind::Below ||
                                own_table_frame == HtmlTableFrameKind::Hsides ||
                                own_table_frame == HtmlTableFrameKind::Box);
            const bool f_left = (own_table_frame == HtmlTableFrameKind::Lhs ||
                                 own_table_frame == HtmlTableFrameKind::Vsides ||
                                 own_table_frame == HtmlTableFrameKind::Box);
            const bool f_right = (own_table_frame == HtmlTableFrameKind::Rhs ||
                                  own_table_frame == HtmlTableFrameKind::Vsides ||
                                  own_table_frame == HtmlTableFrameKind::Box);
            auto emit_frame_side = [&](const char* w_prop, const char* s_prop, const char* c_prop,
                                       bool active) {
                const Token hid_tok{TokenKind::Ident, "hidden", {}, 0.0, false, false, '\0'};
                const Token out_tok{TokenKind::Ident, "outset", {}, 0.0, false, false, '\0'};
                push_pres_decl(s_prop, {active ? out_tok : hid_tok});
                if (!own_html_border_table && active) {
                    const Token w1_tok{TokenKind::Dimension, "1px", "px", 1.0, true, false, '\0'};
                    const Token cur_tok{TokenKind::Ident, "currentcolor", {}, 0.0, false, false, '\0'};
                    push_pres_decl(w_prop, {w1_tok});
                    push_pres_decl(c_prop, {cur_tok});
                }
            };
            emit_frame_side("border-top-width", "border-top-style", "border-top-color", f_top);
            emit_frame_side("border-right-width", "border-right-style", "border-right-color", f_right);
            emit_frame_side("border-bottom-width", "border-bottom-style", "border-bottom-color", f_bot);
            emit_frame_side("border-left-width", "border-left-style", "border-left-color", f_left);
        }
        const bool maps_dim_attrs =
            (tag == "img" || tag == "iframe" || tag == "embed" || tag == "object" ||
             tag == "video" || tag == "table" || tag == "td" || tag == "th");
        auto try_push_dim_attr = [&](std::string_view attr_val, const char* css_prop) {
            std::string trimmed(attr_val);
            size_t b = 0U;
            while (b < trimmed.size() && (trimmed[b] == ' ' || trimmed[b] == '\t' || trimmed[b] == '\n' || trimmed[b] == '\r')) ++b;
            size_t e = trimmed.size();
            while (e > b && (trimmed[e - 1U] == ' ' || trimmed[e - 1U] == '\t' || trimmed[e - 1U] == '\n' || trimmed[e - 1U] == '\r')) --e;
            if (b >= e) return;
            const std::string_view sv(trimmed.data() + b, e - b);
            const std::string num_buf(sv);
            char* ep = nullptr;
            const double num = std::strtod(num_buf.c_str(), &ep);
            if (ep == nullptr || !std::isfinite(num) || num < 0.0) return;
            const std::string_view rem(ep);
            if (!rem.empty() && rem[0] == '%') {
                push_pres_decl(css_prop, {Token{TokenKind::Percentage, std::string(sv), "%", num, false, false, '\0'}});
            } else if (rem.empty() || ascii_lower(rem) == "px") {
                push_pres_decl(css_prop, {Token{TokenKind::Dimension, std::string(sv), "px", num, false, false, '\0'}});
            }
        };
        if (maps_dim_attrs) {
            for (size_t ai = 0U; ai < nattrs; ++ai) {
                GravityAttrView av{};
                if (gravity_dom_element_attr_at(doc, node, ai, &av) &&
                    av.name_str.data != nullptr && av.value.data != nullptr) {
                    if (gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"width", 5U})) {
                        try_push_dim_attr(std::string_view(av.value.data, av.value.length), "width");
                    } else if (gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"height", 6U})) {
                        try_push_dim_attr(std::string_view(av.value.data, av.value.length), "height");
                    }
                }
            }
        }
        /* HTML §15.3.1 presentational hint: <br clear="left|right|all|both|none"> */
        if (!br_clear_kw.empty()) {
            push_pres_decl("clear",
                           {Token{TokenKind::Ident, br_clear_kw, {}, 0.0, false, false, '\0'}});
        }
        /* HTML §15.3.2 / §15.3.4 presentational hints: bgcolor and align */
        const bool maps_bgcolor =
            (tag == "body" || tag == "table" || tag == "thead" || tag == "tbody" ||
             tag == "tfoot" || tag == "tr" || tag == "td" || tag == "th" || tag == "marquee");
        const bool maps_align =
            (tag == "table" || tag == "div" || tag == "p" || tag == "h1" || tag == "h2" ||
             tag == "h3" || tag == "h4" || tag == "h5" || tag == "h6" || tag == "td" ||
             tag == "th" || tag == "tr" || tag == "thead" || tag == "tbody" || tag == "tfoot" ||
             tag == "caption");
        if (maps_bgcolor || maps_align) {
            for (size_t ai = 0U; ai < nattrs; ++ai) {
                GravityAttrView av{};
                if (!gravity_dom_element_attr_at(doc, node, ai, &av) ||
                    av.name_str.data == nullptr || av.value.data == nullptr) {
                    continue;
                }
                if (maps_bgcolor &&
                    gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"bgcolor", 7U})) {
                    std::string_view raw_bg(av.value.data, av.value.length);
                    while (!raw_bg.empty() && (raw_bg.front() == ' ' || raw_bg.front() == '\t' ||
                                               raw_bg.front() == '\r' || raw_bg.front() == '\n')) {
                        raw_bg.remove_prefix(1U);
                    }
                    while (!raw_bg.empty() && (raw_bg.back() == ' ' || raw_bg.back() == '\t' ||
                                               raw_bg.back() == '\r' || raw_bg.back() == '\n')) {
                        raw_bg.remove_suffix(1U);
                    }
                    if (!raw_bg.empty()) {
                        if (raw_bg.front() == '#') {
                            const std::string hex_val(raw_bg.substr(1U));
                            push_pres_decl(
                                "background-color",
                                {Token{TokenKind::Hash, hex_val, {}, 0.0, false, false, '\0'}});
                        } else {
                            auto is_hex_str = [](std::string_view sv) noexcept {
                                if (sv.size() != 3U && sv.size() != 6U) return false;
                                for (const char c : sv) {
                                    const bool ok = (c >= '0' && c <= '9') ||
                                                    (c >= 'a' && c <= 'f') ||
                                                    (c >= 'A' && c <= 'F');
                                    if (!ok) return false;
                                }
                                return true;
                            };
                            if (is_hex_str(raw_bg)) {
                                push_pres_decl(
                                    "background-color",
                                    {Token{TokenKind::Hash, std::string(raw_bg), {}, 0.0, false, false, '\0'}});
                            } else {
                                push_pres_decl(
                                    "background-color",
                                    {Token{TokenKind::Ident, ascii_lower(raw_bg), {}, 0.0, false, false, '\0'}});
                            }
                        }
                    }
                } else if (maps_align &&
                           gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"align", 5U})) {
                    const std::string al = ascii_lower(std::string_view(av.value.data, av.value.length));
                    if (tag == "table") {
                        if (al == "center" || al == "middle") {
                            push_pres_decl("margin-left", {Token{TokenKind::Ident, "auto", {}, 0.0, false, false, '\0'}});
                            push_pres_decl("margin-right", {Token{TokenKind::Ident, "auto", {}, 0.0, false, false, '\0'}});
                        } else if (al == "left" || al == "right") {
                            push_pres_decl("float", {Token{TokenKind::Ident, al, {}, 0.0, false, false, '\0'}});
                        }
                    } else if (al == "left" || al == "right" || al == "center" || al == "justify") {
                        push_pres_decl("text-align", {Token{TokenKind::Ident, al, {}, 0.0, false, false, '\0'}});
                    } else if (al == "middle") {
                        push_pres_decl("text-align", {Token{TokenKind::Ident, "center", {}, 0.0, false, false, '\0'}});
                    }
                }
            }
        }
        /* SVG 2 §6.5 / §8.5: presentation attributes on outermost <svg> (display, visibility, transform). */
        if (tag == "svg") {
            for (size_t ai = 0U; ai < nattrs; ++ai) {
                GravityAttrView av{};
                if (!gravity_dom_element_attr_at(doc, node, ai, &av) ||
                    av.name_str.data == nullptr || av.value.data == nullptr ||
                    av.value.length == 0U) {
                    continue;
                }
                if (gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"display", 7U}) ||
                    gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"visibility", 10U})) {
                    const std::string pname = ascii_lower(std::string_view(av.name_str.data, av.name_str.length));
                    std::vector<Token> ptoks;
                    tokenize_css(std::string_view(av.value.data, av.value.length), ptoks);
                    if (!ptoks.empty()) push_pres_decl(pname.c_str(), std::move(ptoks));
                }
            }
            const GravityNodeId par = gravity_dom_node_parent(doc, node);
            const bool is_outer_svg =
                (par == GRAVITY_NODE_INVALID ||
                 gravity_dom_node_namespace(doc, par) != GRAVITY_NS_SVG);
            if (is_outer_svg) {
                for (size_t ai = 0U; ai < nattrs; ++ai) {
                    GravityAttrView av{};
                    if (!gravity_dom_element_attr_at(doc, node, ai, &av) ||
                        av.name_str.data == nullptr || av.value.data == nullptr ||
                        av.value.length == 0U ||
                        !gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"transform", 9U})) {
                        continue;
                    }
                    const std::string_view raw_tf(av.value.data, av.value.length);
                    std::string css_tf;
                    size_t ti = 0U;
                    while (ti < raw_tf.size()) {
                        while (ti < raw_tf.size() && (raw_tf[ti] == ' ' || raw_tf[ti] == '\t' ||
                                                      raw_tf[ti] == '\n' || raw_tf[ti] == '\r' ||
                                                      raw_tf[ti] == ',')) {
                            ++ti;
                        }
                        if (ti >= raw_tf.size()) break;
                        const size_t ns = ti;
                        while (ti < raw_tf.size() && ((raw_tf[ti] >= 'a' && raw_tf[ti] <= 'z') ||
                                                      (raw_tf[ti] >= 'A' && raw_tf[ti] <= 'Z'))) {
                            ++ti;
                        }
                        const std::string fn = ascii_lower(raw_tf.substr(ns, ti - ns));
                        while (ti < raw_tf.size() && (raw_tf[ti] == ' ' || raw_tf[ti] == '\t')) ++ti;
                        if (fn.empty() || ti >= raw_tf.size() || raw_tf[ti] != '(') break;
                        ++ti;
                        const size_t cl = raw_tf.find(')', ti);
                        if (cl == std::string_view::npos) break;
                        const std::string_view args = raw_tf.substr(ti, cl - ti);
                        ti = cl + 1U;
                        std::vector<std::string> nums;
                        size_t ai2 = 0U;
                        while (ai2 < args.size()) {
                            while (ai2 < args.size() && (args[ai2] == ' ' || args[ai2] == '\t' ||
                                                         args[ai2] == '\n' || args[ai2] == '\r' ||
                                                         args[ai2] == ',')) {
                                ++ai2;
                            }
                            if (ai2 >= args.size()) break;
                            const size_t num_s = ai2;
                            if (args[ai2] == '+' || args[ai2] == '-') ++ai2;
                            bool dot = false;
                            while (ai2 < args.size() && ((args[ai2] >= '0' && args[ai2] <= '9') ||
                                                         (args[ai2] == '.' && !dot))) {
                                if (args[ai2] == '.') dot = true;
                                ++ai2;
                            }
                            if (ai2 < args.size() && (args[ai2] == 'e' || args[ai2] == 'E')) {
                                ++ai2;
                                if (ai2 < args.size() && (args[ai2] == '+' || args[ai2] == '-')) ++ai2;
                                while (ai2 < args.size() && args[ai2] >= '0' && args[ai2] <= '9') ++ai2;
                            }
                            if (ai2 == num_s) break;
                            nums.emplace_back(args.substr(num_s, ai2 - num_s));
                        }
                        if (nums.empty()) continue;
                        if (!css_tf.empty()) css_tf.push_back(' ');
                        if (fn == "translate") {
                            css_tf += "translate(" + nums[0] + "px" +
                                      (nums.size() >= 2U ? (", " + nums[1] + "px") : std::string{}) + ")";
                        } else if (fn == "translatex") {
                            css_tf += "translateX(" + nums[0] + "px)";
                        } else if (fn == "translatey") {
                            css_tf += "translateY(" + nums[0] + "px)";
                        } else if (fn == "rotate") {
                            if (nums.size() >= 3U) {
                                css_tf += "translate(" + nums[1] + "px, " + nums[2] + "px) rotate(" +
                                          nums[0] + "deg) translate(-" + nums[1] + "px, -" + nums[2] + "px)";
                            } else {
                                css_tf += "rotate(" + nums[0] + "deg)";
                            }
                        } else if (fn == "skewx") {
                            css_tf += "skewX(" + nums[0] + "deg)";
                        } else if (fn == "skewy") {
                            css_tf += "skewY(" + nums[0] + "deg)";
                        } else if (fn == "scale" || fn == "scalex" || fn == "scaley" || fn == "matrix") {
                            css_tf += fn + "(";
                            for (size_t ni = 0U; ni < nums.size(); ++ni) {
                                if (ni > 0U) css_tf += ", ";
                                css_tf += nums[ni];
                            }
                            css_tf.push_back(')');
                        }
                    }
                    if (!css_tf.empty()) {
                        std::vector<Token> ttoks;
                        tokenize_css(css_tf, ttoks);
                        if (!ttoks.empty()) {
                            push_pres_decl("transform", std::move(ttoks));
                        }
                    }
                    break;
                }
            }
        }
        for (uint32_t pi = 0U; pi < pres_decls.size(); ++pi) {
            CascadeKey pk{};
            pk.tier = compute_tier(GRAVITY_CSS_ORIGIN_AUTHOR, false, false);
            pk.is_pres_hint = true;
            pk.decl_index = pi;
            pk.rule_uid = static_cast<uint64_t>(pi + 1U);
            const size_t oi = owned_decls.size();
            owned_decls.push_back(std::move(pres_decls[pi]));
            raw_decls.push_back(RawCand{pk, nullptr, oi, nullptr, false});
        }

        /* Use precomputed document effective base URL (hoisted to resolve_node_iterative). */
        std::string fallback_base_url;
        const std::string& doc_base_url = (pre_doc_base_url != nullptr) ? *pre_doc_base_url : [&]() -> const std::string& {
            if (opts.base_url.data != nullptr && opts.base_url.length > 0U) {
                fallback_base_url.assign(opts.base_url.data, opts.base_url.length);
            }
            return fallback_base_url;
        }();
        auto tag_decl_url_tokens = [&](Declaration& decl_mut, const std::string& base_u) {
            if (base_u.empty()) return;
            for (Token& tk : decl_mut.value_tokens) {
                if (tk.url_base.empty() &&
                    (tk.kind == TokenKind::Url ||
                     (tk.kind == TokenKind::Function && ascii_lower(tk.text) == "url"))) {
                    tk.url_base = base_u;
                }
            }
        };

        /* Match stylesheet rules using combined rule-hash index, ancestor Bloom mask, @container, and @scope */
        std::vector<RawCand> starting_raw_decls;
        bool has_starting_match = false;
        auto emit_matched_rule_decls = [&](size_t si, size_t ri, const GravityCssStylesheet* sheet,
                                           const std::string& sheet_base_u,
                                           const GravityCssSpecificity& best_spec, bool best_visited,
                                           bool best_from_part, GravityNodeId best_part_host,
                                           uint32_t scope_prox) {
            const StyleRule& rule = sheet->rules[ri];
            const uint64_t spec_u64 = gravity_css_specificity_pack(best_spec);
            uint32_t lrank = UINT32_MAX;
            uint32_t luid = UINT32_MAX;
            if (!rule.layer_name.empty() && si < layer_reg.sheet_layer_ranks.size()) {
                auto rit = layer_reg.sheet_layer_ranks[si].find(rule.layer_name);
                if (rit != layer_reg.sheet_layer_ranks[si].end()) lrank = rit->second;
                auto uit = layer_reg.sheet_layer_uids[si].find(rule.layer_name);
                if (uit != layer_reg.sheet_layer_uids[si].end()) luid = uit->second;
            }
            auto& dst_vec = rule.is_starting_style ? starting_raw_decls : raw_decls;
            if (rule.is_starting_style) has_starting_match = true;
            const std::string* base_ptr = sheet_base_u.empty() ? nullptr : &sheet_base_u;
            for (uint32_t di = 0U; di < rule.declarations.size(); ++di) {
                const Declaration& d = rule.declarations[di];
                CascadeKey k;
                k.tier = compute_tier(rule.origin, d.important, false);
                k.layer_rank = lrank;
                k.layer_uid = luid;
                k.is_layered = !rule.layer_name.empty();
                k.important = d.important;
                k.specificity = spec_u64;
                k.scope_proximity = scope_prox;
                k.sheet_index = static_cast<uint32_t>(si);
                k.source_order = rule.source_order;
                k.decl_index = di;
                k.rule_uid = (static_cast<uint64_t>(si + 1U) << 32U) | static_cast<uint64_t>(ri + 1U);
                k.from_visited = best_visited;
                k.from_part_rule = best_from_part;
                k.attr_origin_elem = best_part_host;
                const bool is_custom_decl = d.name_lower.starts_with("--");
                const bool tag_custom = !is_custom_decl || prop_rules.contains(d.name_lower);
                bool has_rel_url_tok = false;
                if (base_ptr != nullptr && tag_custom) {
                    for (const Token& tk : d.value_tokens) {
                        if (tk.kind == TokenKind::Url ||
                            (tk.kind == TokenKind::Function && ascii_lower(tk.text) == "url")) {
                            has_rel_url_tok = true;
                            break;
                        }
                    }
                }
                if (has_rel_url_tok) {
                    Declaration d_copy = d;
                    tag_decl_url_tokens(d_copy, *base_ptr);
                    const size_t oi = owned_decls.size();
                    owned_decls.push_back(std::move(d_copy));
                    dst_vec.push_back(RawCand{k, nullptr, oi, base_ptr, is_custom_decl});
                } else {
                    dst_vec.push_back(RawCand{k, &d, SIZE_MAX, base_ptr, is_custom_decl});
                }
            }
        };
        auto match_candidate_rule = [&](size_t si, size_t ri, const GravityCssStylesheet* sheet,
                                        const std::string& sheet_base_u, GravityNodeId sh_scope,
                                        bool media_checked) {
                const StyleRule& rule = sheet->rules[ri];
                GravityCssSpecificity best_spec{};
                bool best_visited = false;
                bool best_from_part = false;
                GravityNodeId best_part_host = GRAVITY_NODE_INVALID;
                uint32_t scope_prox = UINT32_MAX;
                if (!match_style_rule_on_node(
                        rule, doc, node, parent_bloom, PseudoElementKind::None, opts, target_frag,
                        out_tree, container_sizes, best_spec, best_visited, scope_prox, sh_scope,
                        has_cache, &best_from_part, &best_part_host, &prop_rules, media_checked,
                        elem_keys_ptr)) {
                    return;
                }
                emit_matched_rule_decls(si, ri, sheet, sheet_base_u, best_spec, best_visited,
                                        best_from_part, best_part_host, scope_prox);
        };
        if (pre_match != nullptr && pre_match->ready) {
            for (const PreMatchedPrimaryRule& pmr : pre_match->primary) {
                if (pmr.si >= sheets.size()) continue;
                const GravityCssStylesheet* sheet = sheets[pmr.si];
                if (sheet == nullptr || pmr.ri >= sheet->rules.size()) continue;
                const std::string& sheet_base_u =
                    !sheet->base_url.empty() ? sheet->base_url : doc_base_url;
                emit_matched_rule_decls(pmr.si, pmr.ri, sheet, sheet_base_u, pmr.spec, pmr.visited,
                                        pmr.from_part, pmr.part_host, pmr.scope_prox);
            }
        } else if (combined_idx != nullptr && combined_idx->built &&
                   scratch_refs != nullptr) {
            combined_idx->collect_with_keys(*elem_keys_ptr, *scratch_refs, parent_bloom, true);
            const bool media_ok = combined_idx->media_filtered;
            for (const uint64_t packed : *scratch_refs) {
                const size_t si = static_cast<size_t>(packed >> 32U);
                const size_t ri = static_cast<size_t>(packed & 0xFFFFFFFFULL);
                if (si >= sheets.size()) continue;
                const GravityCssStylesheet* sheet = sheets[si];
                if (sheet == nullptr || ri >= sheet->rules.size()) continue;
                const std::string& sheet_base_u =
                    !sheet->base_url.empty() ? sheet->base_url : doc_base_url;
                const GravityNodeId sh_scope = (si < sheet_scopes.size()) ? sheet_scopes[si] : GRAVITY_NODE_INVALID;
                match_candidate_rule(si, ri, sheet, sheet_base_u, sh_scope, media_ok);
            }
        } else {
            std::vector<uint32_t> sheet_cand_indices;
            for (size_t si = 0U; si < sheets.size(); ++si) {
                const GravityCssStylesheet* sheet = sheets[si];
                if (sheet == nullptr) continue;
                const std::string& sheet_base_u =
                    !sheet->base_url.empty() ? sheet->base_url : doc_base_url;
                const GravityNodeId sh_scope = (si < sheet_scopes.size()) ? sheet_scopes[si] : GRAVITY_NODE_INVALID;
                const bool use_idx = sheet->rule_index.built;
                size_t iter_count = sheet->rules.size();
                if (use_idx) {
                    collect_stylesheet_candidate_rules(*sheet, doc, node, sheet_cand_indices);
                    iter_count = sheet_cand_indices.size();
                }
                for (size_t ii = 0U; ii < iter_count; ++ii) {
                    const size_t ri = use_idx ? static_cast<size_t>(sheet_cand_indices[ii]) : ii;
                    match_candidate_rule(si, ri, sheet, sheet_base_u, sh_scope, false);
                }
            }
        }

        /* Inline style="" attribute */
        bool has_inline_counter_decl = false;
        GravityStrSpan inline_sp{};
        if (gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_STYLE, &inline_sp) &&
            inline_sp.length > 0U) {
            std::vector<Declaration> inline_decls;
            std::vector<Token> itoks;
            tokenize_css(std::string_view(inline_sp.data, inline_sp.length), itoks);
            parse_declaration_tokens(itoks, inline_decls);
            const std::string* doc_base_ptr = doc_base_url.empty() ? nullptr : &doc_base_url;
            for (uint32_t di = 0U; di < inline_decls.size(); ++di) {
                const std::string& nm = inline_decls[di].name_lower;
                const bool is_custom_decl = nm.starts_with("--");
                if (nm == "counter-reset" || nm == "counter-increment" || nm == "counter-set") {
                    has_inline_counter_decl = true;
                }
                if (!is_custom_decl || prop_rules.contains(nm)) {
                    tag_decl_url_tokens(inline_decls[di], doc_base_url);
                }
                CascadeKey k;
                k.tier = compute_tier(GRAVITY_CSS_ORIGIN_AUTHOR, inline_decls[di].important, true);
                k.important = inline_decls[di].important;
                k.sheet_index = UINT32_MAX;
                k.decl_index = di;
                k.rule_uid = UINT64_MAX;
                const size_t oi = owned_decls.size();
                owned_decls.push_back(std::move(inline_decls[di]));
                raw_decls.push_back(RawCand{k, nullptr, oi, doc_base_ptr, is_custom_decl});
            }
        }

        /* Pass A: copy-on-write custom property (--*) resolution, @property validation, & var()/attr()/if() */
        auto has_subst_fn = [](const std::vector<Token>& toks) -> bool {
            for (size_t i = 0U; i < toks.size(); ++i) {
                const Token& tk = toks[i];
                if (tk.kind == TokenKind::Function) {
                    const std::string fn = ascii_lower(tk.text);
                    if (fn == "random" && is_canonical_fixed_pct_random(toks, i)) {
                        while (i + 1U < toks.size() && toks[i].kind != TokenKind::RightParen) ++i;
                        continue;
                    }
                    if (is_arbitrary_subst_fn_name(fn) || tk.text.starts_with("--")) {
                        return true;
                    }
                }
            }
            return false;
        };
        auto needs_token_subst = [](const std::vector<Token>& toks) -> bool {
            for (const Token& tk : toks) {
                if (tk.kind == TokenKind::Function) {
                    const std::string fn = ascii_lower(tk.text);
                    if (is_arbitrary_subst_fn_name(fn) || tk.text.starts_with("--")) {
                        return true;
                    }
                }
            }
            return false;
        };
        bool has_custom_decl = false;
        bool has_anim_decl = false;
        bool any_std_needs_subst = false;
        for (const RawCand& entry : raw_decls) {
            const Declaration& d = raw_cand_decl(entry);
            if (entry.is_custom) {
                has_custom_decl = true;
            } else {
                if (any_sheet_has_keyframes &&
                    (d.name_lower == "animation" || d.name_lower == "animation-name")) {
                    has_anim_decl = true;
                }
                if (!any_std_needs_subst && needs_token_subst(d.value_tokens)) {
                    any_std_needs_subst = true;
                }
            }
        }
        uint32_t cnt_sib_idx = 1U;
        uint32_t cnt_sib_cnt = 1U;
        if (pre_sib_cnt > 0U) {
            cnt_sib_idx = pre_sib_idx;
            cnt_sib_cnt = pre_sib_cnt;
        } else {
            compute_elem_sibling_pos(doc, node, cnt_sib_idx, cnt_sib_cnt);
        }
        float pre_elem_font_px = parent_style.font_size_px > 0.0F
                                     ? parent_style.font_size_px
                                     : (opts.root_font_px > 0.0F
                                            ? opts.root_font_px
                                            : static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX));
        if (has_custom_decl || needs_prop_rule_clone || has_starting_match ||
            has_anim_decl || any_std_needs_subst) {
            std::vector<CandidateDecl> fs_cands;
            for (const RawCand& entry : raw_decls) {
                const Declaration& d = raw_cand_decl(entry);
                if (d.name_lower == "font-size") {
                    fs_cands.push_back(CandidateDecl{entry.key, d.value_tokens});
                }
            }
            if (const CandidateDecl* fsw = select_winning_candidate(fs_cands)) {
                GravityCssCalcContext fs_ctx{
                    opts.viewport_width_px, opts.viewport_height_px,
                    resolved_root_font_px > 0.0F ? resolved_root_font_px : pre_elem_font_px,
                    pre_elem_font_px, 0.0F, 0U, 0U, cnt_sib_idx, cnt_sib_cnt, 0.0F, 0.0F, 0.0F};
                GravityCssLength fsl{};
                if (parse_length_from_tokens(fsw->tokens, fs_ctx, false, fsl)) {
                    if (fsl.unit == GRAVITY_LEN_PX && std::isfinite(fsl.value) && fsl.value >= 0.0F) {
                        pre_elem_font_px = fsl.value;
                    } else if (fsl.unit == GRAVITY_LEN_PERCENT) {
                        pre_elem_font_px = pre_elem_font_px * fsl.value / kCssPercentDenominator;
                    }
                }
            }
        }
        const GravityCssCalcContext pass_a_ctx{
            opts.viewport_width_px, opts.viewport_height_px,
            resolved_root_font_px > 0.0F ? resolved_root_font_px : opts.root_font_px,
            pre_elem_font_px, 0.0F, 0U, 0U, cnt_sib_idx, cnt_sib_cnt, 0.0F, 0.0F, 0.0F};
        std::unordered_set<std::string> inherited_flag_vars;
        std::unordered_set<std::string> registered_font_rel_vars;
        std::unordered_set<std::string> registered_vp_rel_vars;

        const bool need_var_mutation =
            has_custom_decl || needs_prop_rule_clone || has_starting_match || has_anim_decl;
        if (!need_var_mutation) {
            if (out_tree != nullptr && node != GRAVITY_NODE_INVALID && !out_tree->custom_vars.empty()) {
                out_tree->custom_vars.erase(node);
            }
        } else {
            auto owned_vars = std::make_shared<VarMap>(parent_vars);
            VarMap& node_vars = *owned_vars;
            for (const auto& [pname, prule] : prop_rules) {
                if (!prule.inherits) {
                    if (!prule.initial_value.empty()) {
                        node_vars[pname] = prule.initial_value;
                    } else {
                        node_vars.erase(pname);
                    }
                } else if (!node_vars.contains(pname) && !prule.initial_value.empty()) {
                    node_vars[pname] = prule.initial_value;
                }
            }
            std::unordered_map<std::string, std::vector<CandidateDecl>> custom_cands;
            for (const RawCand& entry : raw_decls) {
                if (!entry.is_custom) continue;
                const Declaration& d = raw_cand_decl(entry);
                custom_cands[d.name_lower].push_back(CandidateDecl{entry.key, d.value_tokens});
            }
            std::unordered_map<std::string, GravityNodeId> var_attr_elems;
            std::vector<std::string> set_var_order;
            for (auto& [var_name, cvec] : custom_cands) {
                if (const CandidateDecl* w = select_winning_candidate(cvec)) {
                    if (w->key.attr_origin_elem != GRAVITY_NODE_INVALID) {
                        var_attr_elems[var_name] = w->key.attr_origin_elem;
                    }
                    auto prit = prop_rules.find(var_name);
                    const auto trimmed_wt = trim_ws_token_edges(w->tokens);
                    if (trimmed_wt.size() == 1U && trimmed_wt[0].kind == TokenKind::Ident) {
                        const std::string kw = ascii_lower(trimmed_wt[0].text);
                        if (kw == "initial") {
                            if (prit != prop_rules.end() && !prit->second.initial_value.empty()) {
                                node_vars[var_name] = prit->second.initial_value;
                            } else {
                                node_vars.erase(var_name);
                            }
                            continue;
                        }
                        if (kw == "inherit" || kw == "unset" || kw == "revert" ||
                            kw == "revert-layer" || kw == "revert-rule") {
                            const bool is_inh = (prit == prop_rules.end() || prit->second.inherits);
                            if (kw == "inherit" || is_inh) {
                                auto pit = parent_vars.find(var_name);
                                if (pit != parent_vars.end()) {
                                    node_vars[var_name] = pit->second;
                                    inherited_flag_vars.insert(var_name);
                                } else {
                                    node_vars.erase(var_name);
                                }
                            } else if (!prit->second.initial_value.empty()) {
                                node_vars[var_name] = prit->second.initial_value;
                            } else {
                                node_vars.erase(var_name);
                            }
                            continue;
                        }
                    }
                    if (prit == prop_rules.end() ||
                        validate_property_value_syntax(prit->second.syntax, w->tokens,
                                                       opts.prefers_dark_color_scheme) ||
                        has_subst_fn(w->tokens)) {
                        node_vars[var_name] = w->tokens;
                        set_var_order.push_back(var_name);
                    }
                }
            }
            auto apply_post_expand_custom_vars = [&]() {
            for (const std::string& vname : set_var_order) {
                auto it = node_vars.find(vname);
                if (it == node_vars.end()) continue;
                auto prit = prop_rules.find(vname);
                if (prit != prop_rules.end() && tokens_have_font_relative_dim(it->second)) {
                    registered_font_rel_vars.insert(vname);
                }
                if (tokens_have_viewport_relative_dim(it->second)) {
                    registered_vp_rel_vars.insert(vname);
                }
                const auto trimmed_t = trim_ws_token_edges(it->second);
                if (trimmed_t.size() == 1U && trimmed_t[0].kind == TokenKind::Ident) {
                    const std::string kw = ascii_lower(trimmed_t[0].text);
                    if (kw == "initial") {
                        if (prit != prop_rules.end() && !prit->second.initial_value.empty()) {
                            it->second = prit->second.initial_value;
                        } else {
                            node_vars.erase(it);
                        }
                        continue;
                    }
                    if (kw == "inherit" || kw == "unset" || kw == "revert" ||
                        kw == "revert-layer" || kw == "revert-rule") {
                        const bool is_inh = (prit == prop_rules.end() || prit->second.inherits);
                        if (kw == "inherit" || is_inh) {
                            auto pit = parent_vars.find(vname);
                            if (pit != parent_vars.end()) {
                                it->second = pit->second;
                                inherited_flag_vars.insert(vname);
                            } else {
                                node_vars.erase(it);
                            }
                        } else if (!prit->second.initial_value.empty()) {
                            it->second = prit->second.initial_value;
                        } else {
                            node_vars.erase(it);
                        }
                        continue;
                    }
                }
                if (prit != prop_rules.end()) {
                    const bool is_tainted_a = tokens_have_attr_taint(it->second);
                    const bool is_tainted_k = tokens_have_anim_taint(it->second);
                    const std::string syn = ascii_lower(trim_ascii_ws(prit->second.syntax));
                    if (syn == "<length>") {
                        GravityCssLength lv{};
                        if (parse_length_from_tokens(it->second, pass_a_ctx, false, lv) &&
                            lv.unit == GRAVITY_LEN_PX && std::isfinite(lv.value)) {
                            std::ostringstream los;
                            los << lv.value;
                            it->second = {Token{TokenKind::Dimension, los.str(), "px",
                                                static_cast<double>(lv.value), false, false, '\0',
                                                is_tainted_a, is_tainted_k}};
                        }
                    } else if (syn == "<number>") {
                        double nv = 0.0;
                        if (parse_scalar_number_ex(it->second, pass_a_ctx, false, nv) &&
                            std::isfinite(nv)) {
                            std::ostringstream nos;
                            nos << nv;
                            it->second = {Token{TokenKind::Number, nos.str(), {}, nv,
                                                std::floor(nv) == nv, false, '\0',
                                                is_tainted_a, is_tainted_k}};
                        }
                    } else if (syn == "<color>") {
                        const auto tr_c = trim_ws_token_edges(it->second);
                        const bool already_color_fn =
                            (!tr_c.empty() && tr_c[0].kind == TokenKind::Function &&
                             ascii_lower(tr_c[0].text) == "color");
                        GravityCssColor cv{};
                        if (!already_color_fn &&
                            parse_color_with_scheme(it->second, GravityCssColor{0, 0, 0, 255},
                                                    opts.prefers_dark_color_scheme, cv,
                                                    &pass_a_ctx)) {
                            std::vector<Token> ctoks;
                            tokenize_css(format_css_color_srgb(cv), ctoks);
                            if (!ctoks.empty() && ctoks.back().kind == TokenKind::Eof) ctoks.pop_back();
                            for (Token& ct : ctoks) {
                                ct.attr_tainted = is_tainted_a;
                                ct.animation_tainted = is_tainted_k;
                            }
                            it->second = std::move(ctoks);
                        }
                    }
                }
            }
            for (const auto& [pname, prule] : prop_rules) {
                auto it = node_vars.find(pname);
                if (it == node_vars.end()) continue;
                const std::string syn = ascii_lower(trim_ascii_ws(prule.syntax));
                if (syn == "<color>") {
                    const auto tr_c = trim_ws_token_edges(it->second);
                    const bool already_color_fn =
                        (!tr_c.empty() && tr_c[0].kind == TokenKind::Function &&
                         ascii_lower(tr_c[0].text) == "color");
                    GravityCssColor cv{};
                    if (!already_color_fn &&
                        parse_color_with_scheme(it->second, GravityCssColor{0, 0, 0, 255},
                                                opts.prefers_dark_color_scheme, cv,
                                                &pass_a_ctx)) {
                        const bool ta = tokens_have_attr_taint(it->second);
                        const bool tk = tokens_have_anim_taint(it->second);
                        std::vector<Token> ctoks;
                        tokenize_css(format_css_color_srgb(cv), ctoks);
                        if (!ctoks.empty() && ctoks.back().kind == TokenKind::Eof) ctoks.pop_back();
                        for (Token& ct : ctoks) {
                            ct.attr_tainted = ta;
                            ct.animation_tainted = tk;
                        }
                        it->second = std::move(ctoks);
                    }
                }
            }
        };
        auto expand_custom_vars_pass = [&]() {
            std::unordered_set<std::string> failed_cycle_vars;
            for (size_t pass = 0U; pass < 4U && !set_var_order.empty(); ++pass) {
                bool changed = false;
                std::vector<std::string> to_erase;
                for (const std::string& vname : set_var_order) {
                    auto it = node_vars.find(vname);
                    if (it == node_vars.end()) continue;
                    if (!has_subst_fn(it->second)) continue;
                    std::vector<Token> expanded;
                    std::unordered_set<std::string> visiting_c;
                    visiting_c.insert(vname);
                    size_t exp_cnt = 0U;
                    GravityNodeId attr_el = node;
                    if (auto aeit = var_attr_elems.find(vname); aeit != var_attr_elems.end()) {
                        attr_el = aeit->second;
                    }
                    bool var_cyc = false;
                    uint32_t v_call_seq = 0U;
                    RandomEvalContext v_rctx{};
                    v_rctx.property_name = &vname;
                    v_rctx.custom_functions =
                        (out_tree != nullptr && !out_tree->custom_functions.empty())
                            ? &out_tree->custom_functions
                            : nullptr;
                    v_rctx.defer_random_eval = !prop_rules.contains(vname);
                    v_rctx.fn_call_seq = &v_call_seq;
                    if (substitute_vars_and_attr(it->second, node_vars, doc, attr_el,
                                                 opts.prefers_dark_color_scheme, 0U,
                                                 opts.max_var_expansions, exp_cnt, visiting_c,
                                                 expanded, &parent_vars, &inherited_flag_vars,
                                                 &opts, nullptr, &pass_a_ctx, &var_cyc,
                                                 nullptr, nullptr, &prop_rules, &v_rctx)) {
                        auto tokens_same_pass_a = [](const std::vector<Token>& a,
                                                     const std::vector<Token>& b) noexcept -> bool {
                            if (a.size() != b.size()) return false;
                            for (size_t k = 0U; k < a.size(); ++k) {
                                if (a[k].kind != b[k].kind || a[k].text != b[k].text ||
                                    a[k].unit != b[k].unit || a[k].delim != b[k].delim) {
                                    return false;
                                }
                            }
                            return true;
                        };
                        auto prit = prop_rules.find(vname);
                        const auto trimmed_exp = trim_ws_token_edges(expanded);
                        const bool is_wide_kw =
                            (trimmed_exp.size() == 1U && trimmed_exp[0].kind == TokenKind::Ident &&
                             (ascii_lower(trimmed_exp[0].text) == "inherit" ||
                              ascii_lower(trimmed_exp[0].text) == "initial" ||
                              ascii_lower(trimmed_exp[0].text) == "unset" ||
                              ascii_lower(trimmed_exp[0].text) == "revert" ||
                              ascii_lower(trimmed_exp[0].text) == "revert-layer" ||
                              ascii_lower(trimmed_exp[0].text) == "revert-rule"));
                        if (is_wide_kw || prit == prop_rules.end() ||
                            validate_property_value_syntax(prit->second.syntax, expanded,
                                                           opts.prefers_dark_color_scheme)) {
                            const bool really_changed = !tokens_same_pass_a(it->second, expanded);
                            it->second = std::move(expanded);
                            if (really_changed) changed = true;
                        } else {
                            to_erase.push_back(vname);
                        }
                    } else {
                        if (var_cyc) failed_cycle_vars.insert(vname);
                        to_erase.push_back(vname);
                    }
                }
                for (const std::string& en : to_erase) {
                    auto prit_e = prop_rules.find(en);
                    if (prit_e != prop_rules.end()) {
                        auto pit_e = parent_vars.find(en);
                        if (prit_e->second.inherits && pit_e != parent_vars.end()) {
                            node_vars[en] = pit_e->second;
                            inherited_flag_vars.insert(en);
                        } else if (!prit_e->second.initial_value.empty()) {
                            node_vars[en] = prit_e->second.initial_value;
                        } else {
                            node_vars.erase(en);
                        }
                    } else {
                        node_vars.erase(en);
                    }
                }
                if (!changed) break;
            }
            apply_post_expand_custom_vars();
        };
        std::unordered_map<std::string, std::vector<Token>> raw_unexpanded_node_vars = node_vars;
        expand_custom_vars_pass();

        /* Apply active @keyframes custom property animations before finalizing custom_vars / Pass B */
        {
            PropMap anim_probe;
            for (const RawCand& entry : raw_decls) {
                const Declaration& d = raw_cand_decl(entry);
                if (d.name_lower == "animation" || d.name_lower == "animation-name" ||
                    d.name_lower == "animation-duration" || d.name_lower == "animation-delay" ||
                    d.name_lower == "animation-iteration-count" ||
                    d.name_lower == "animation-composition") {
                    collect_expanded_declaration(anim_probe, d.name_lower, d.value_tokens,
                                                 entry.key);
                }
            }
            bool kf_is_additive = false;
            if (auto cit = anim_probe.find("animation-composition"); cit != anim_probe.end()) {
                if (const CandidateDecl* cw = select_winning_candidate(cit->second)) {
                    const std::string ckw = ident_lower(cw->tokens);
                    kf_is_additive = (ckw == "add" || ckw == "accumulate");
                }
            }
            if (auto nit = anim_probe.find("animation-name"); nit != anim_probe.end()) {
                if (const CandidateDecl* nw = select_winning_candidate(nit->second);
                    nw != nullptr && nw->tokens.size() == 1U &&
                    nw->tokens[0].kind == TokenKind::Ident &&
                    ascii_lower(nw->tokens[0].text) != "none") {
                    float dur = 0.0F, dly = 0.0F, ic = 1.0F;
                    if (auto dit = anim_probe.find("animation-duration"); dit != anim_probe.end()) {
                        if (const CandidateDecl* dw = select_winning_candidate(dit->second)) {
                            parse_duration_sec(dw->tokens, dur);
                        }
                    }
                    if (auto dlit = anim_probe.find("animation-delay"); dlit != anim_probe.end()) {
                        if (const CandidateDecl* dlw = select_winning_candidate(dlit->second)) {
                            parse_duration_sec(dlw->tokens, dly);
                        }
                    }
                    if (auto iit = anim_probe.find("animation-iteration-count"); iit != anim_probe.end()) {
                        if (const CandidateDecl* iw = select_winning_candidate(iit->second)) {
                            if (iw->tokens.size() == 1U && iw->tokens[0].kind == TokenKind::Ident &&
                                ascii_lower(iw->tokens[0].text) == "infinite") {
                                ic = -1.0F;
                            } else {
                                parse_float_val(iw->tokens, ic);
                            }
                        }
                    }
                    const KeyframeRule* kfr = find_keyframe_rule(sheets, nw->tokens[0].text, &layer_reg);
                    const KeyframeStop* ks0 = nullptr;
                    const KeyframeStop* ks1 = nullptr;
                    float lt = 0.0F;
                    const float kf_root_font =
                        resolved_root_font_px > 0.0F ? resolved_root_font_px : opts.root_font_px;
                    if (compute_keyframe_endpoints(kfr, dur, dly, ic, opts.animation_time_sec,
                                                   ks0, ks1, lt) &&
                        ks0 != nullptr && ks1 != nullptr) {
                        uint32_t kf_sib_idx = 1U;
                        uint32_t kf_sib_cnt = 1U;
                        if (pre_sib_cnt > 0U) {
                            kf_sib_idx = pre_sib_idx;
                            kf_sib_cnt = pre_sib_cnt;
                        } else {
                            compute_elem_sibling_pos(doc, node, kf_sib_idx, kf_sib_cnt);
                        }
                        GravityCssCalcContext cctx{
                            opts.viewport_width_px, opts.viewport_height_px,
                            kf_root_font, style.font_size_px, 0.0F,
                            static_cast<uint8_t>((ext.writing_mode != GRAVITY_WM_HORIZONTAL_TB) ? 1U : 0U),
                            static_cast<uint8_t>((ext.text_orientation == GRAVITY_TEXT_ORIENT_UPRIGHT) ? 1U : 0U),
                            kf_sib_idx, kf_sib_cnt, 0.0F, 0.0F, 0.0F};
                        std::unordered_set<std::string> kf_var_names;
                        for (const Declaration& kd : ks0->declarations) {
                            if (kd.name_lower.starts_with("--")) kf_var_names.insert(kd.name_lower);
                        }
                        for (const Declaration& kd : ks1->declarations) {
                            if (kd.name_lower.starts_with("--")) kf_var_names.insert(kd.name_lower);
                        }
                        auto fmt_kf_num = [](double nv) -> std::string {
                            if (std::fabs(nv) < 1e-9) return "0";
                            std::ostringstream nos;
                            nos << nv;
                            return nos.str();
                        };
                        auto resolve_tree_fns_in_tokens = [&](std::vector<Token>& toks) {
                            std::vector<Token> out;
                            out.reserve(toks.size());
                            for (size_t ti = 0U; ti < toks.size(); ++ti) {
                                const Token& tk = toks[ti];
                                if (tk.kind == TokenKind::Function &&
                                    ti + 1U < toks.size() &&
                                    toks[ti + 1U].kind == TokenKind::RightParen) {
                                    const std::string fn = ascii_lower(tk.text);
                                    if (fn == "sibling-index" || fn == "sibling-count") {
                                        const uint32_t v =
                                            (fn == "sibling-index") ? cctx.sibling_index : cctx.sibling_count;
                                        out.push_back(Token{TokenKind::Number, std::to_string(v), {},
                                                            static_cast<double>(v), true, false, '\0',
                                                            tk.attr_tainted, tk.animation_tainted});
                                        ++ti;
                                        continue;
                                    }
                                }
                                if (tk.kind == TokenKind::Function &&
                                    is_css_math_function_name(ascii_lower(tk.text))) {
                                    size_t me = ti + 1U;
                                    size_t md = 1U;
                                    while (me < toks.size() && md > 0U) {
                                        if (toks[me].kind == TokenKind::Function ||
                                            toks[me].kind == TokenKind::LeftParen) ++md;
                                        else if (toks[me].kind == TokenKind::RightParen) {
                                            --md;
                                            if (md == 0U) break;
                                        }
                                        ++me;
                                    }
                                    if (md == 0U) {
                                        std::vector<Token> mslice(
                                            toks.begin() + static_cast<ptrdiff_t>(ti),
                                            toks.begin() + static_cast<ptrdiff_t>(me + 1U));
                                        double mv = 0.0;
                                        if (parse_scalar_number_ex(mslice, cctx, false, mv) &&
                                            std::isfinite(mv)) {
                                            out.push_back(Token{TokenKind::Number, fmt_kf_num(mv), {}, mv,
                                                                std::floor(mv) == mv, false, '\0',
                                                                tokens_have_attr_taint(mslice),
                                                                tokens_have_anim_taint(mslice)});
                                            ti = me;
                                            continue;
                                        }
                                    }
                                }
                                out.push_back(tk);
                            }
                            toks = std::move(out);
                        };
                        std::unordered_set<std::string> kf_updated_vars;
                        for (const std::string& vname : kf_var_names) {
                            auto find_kd = [&](const KeyframeStop* st) -> const Declaration* {
                                for (const Declaration& d : st->declarations) {
                                    if (d.name_lower == vname) return &d;
                                }
                                return nullptr;
                            };
                            const Declaration* kd0 = find_kd(ks0);
                            const Declaration* kd1 = find_kd(ks1);
                            auto base_it = node_vars.find(vname);
                            const bool has_base = (base_it != node_vars.end());
                            const bool base_taint =
                                has_base && tokens_have_attr_taint(base_it->second);
                            auto compose_tokens_add = [&](std::vector<Token>& kf_t) {
                                if (!kf_is_additive || !has_base) return;
                                const bool any_t = base_taint || tokens_have_attr_taint(kf_t);
                                GravityCssLength bl{}, kl{};
                                if (parse_length_from_tokens(base_it->second, cctx, false, bl) &&
                                    bl.unit == GRAVITY_LEN_PX &&
                                    parse_length_from_tokens(kf_t, cctx, false, kl) &&
                                    kl.unit == GRAVITY_LEN_PX) {
                                    const float sv = bl.value + kl.value;
                                    kf_t = {Token{TokenKind::Dimension, fmt_kf_num(sv), "px",
                                                  static_cast<double>(sv), false, false, '\0',
                                                  any_t, true}};
                                    return;
                                }
                                double bn = 0.0, kn = 0.0;
                                if (parse_scalar_number_ex(base_it->second, cctx, false, bn) &&
                                    parse_scalar_number_ex(kf_t, cctx, false, kn) &&
                                    std::isfinite(bn) && std::isfinite(kn)) {
                                    const double sn = bn + kn;
                                    kf_t = {Token{TokenKind::Number, fmt_kf_num(sn), {}, sn,
                                                  std::floor(sn) == sn, false, '\0', any_t, true}};
                                }
                            };
                            auto resolve_kf_toks = [&](const Declaration* d,
                                                       std::vector<Token>& out_t) -> bool {
                                if (d == nullptr || is_keyword_token(d->value_tokens, "revert-layer") ||
                                    is_keyword_token(d->value_tokens, "revert")) {
                                    if (!has_base) return false;
                                    out_t = base_it->second;
                                    return true;
                                }
                                std::vector<Token> exp;
                                std::unordered_set<std::string> kv;
                                size_t kexp = 0U;
                                if (!substitute_vars_and_attr(d->value_tokens, node_vars, doc, node,
                                                              opts.prefers_dark_color_scheme, 0U,
                                                              opts.max_var_expansions, kexp, kv, exp,
                                                              &parent_vars, &inherited_flag_vars, &opts)) {
                                    return false;
                                }
                                resolve_tree_fns_in_tokens(exp);
                                compose_tokens_add(exp);
                                out_t = std::move(exp);
                                return true;
                            };
                            std::vector<Token> t0, t1;
                            if (!resolve_kf_toks(kd0, t0) || !resolve_kf_toks(kd1, t1)) continue;
                            const bool any_kf_attr =
                                tokens_have_attr_taint(t0) || tokens_have_attr_taint(t1) ||
                                (kf_is_additive && base_taint);
                            const auto pr_kf = prop_rules.find(vname);
                            const std::string syn_kf =
                                (pr_kf != prop_rules.end()) ? ascii_lower(trim_ascii_ws(pr_kf->second.syntax)) : std::string{};
                            GravityCssLength l0{}, l1{};
                            double n0 = 0.0, n1 = 0.0;
                            bool is_p0 = false, is_p1 = false;
                            GravityCssCalcContext lp_kf_ctx = cctx;
                            lp_kf_ctx.percentage_basis_px = -1.0F;
                            if (syn_kf == "<length-percentage>" &&
                                parse_length_from_tokens(t0, lp_kf_ctx, true, l0) &&
                                parse_length_from_tokens(t1, lp_kf_ctx, true, l1) &&
                                (l0.unit == GRAVITY_LEN_CALC || l1.unit == GRAVITY_LEN_CALC)) {
                                auto to_px_pct = [](const GravityCssLength& l, float& px_o, float& pct_o) {
                                    if (l.unit == GRAVITY_LEN_PX) { px_o = l.value; pct_o = 0.0F; return true; }
                                    if (l.unit == GRAVITY_LEN_PERCENT) { px_o = 0.0F; pct_o = l.value; return true; }
                                    if (l.unit == GRAVITY_LEN_CALC) { px_o = l.value; pct_o = l.percent; return true; }
                                    return false;
                                };
                                float x0 = 0.0F, p0 = 0.0F, x1 = 0.0F, p1 = 0.0F;
                                if (to_px_pct(l0, x0, p0) && to_px_pct(l1, x1, p1)) {
                                    const double xr = static_cast<double>(x0 + (x1 - x0) * lt);
                                    const double pr = static_cast<double>(p0 + (p1 - p0) * lt);
                                    if (std::fabs(pr) < 1e-6) {
                                        node_vars[vname] = {Token{TokenKind::Dimension, fmt_kf_num(xr),
                                                                  "px", xr, false, false, '\0', any_kf_attr, true}};
                                    } else {
                                        std::string cs = "calc(" + fmt_kf_num(pr) + "%";
                                        if (xr >= 0.0) cs += " + " + fmt_kf_num(xr) + "px)";
                                        else cs += " - " + fmt_kf_num(-xr) + "px)";
                                        node_vars[vname] = {Token{TokenKind::Ident, cs, {}, 0.0, false,
                                                                  false, '\0', any_kf_attr, true}};
                                    }
                                    kf_updated_vars.insert(vname);
                                    continue;
                                }
                            }
                            if (parse_length_from_tokens(t0, cctx, false, l0) &&
                                l0.unit == GRAVITY_LEN_PX &&
                                parse_length_from_tokens(t1, cctx, false, l1) &&
                                l1.unit == GRAVITY_LEN_PX) {
                                const float v = l0.value + (l1.value - l0.value) * lt;
                                node_vars[vname] = {Token{TokenKind::Dimension, fmt_kf_num(v),
                                                          "px", static_cast<double>(v), false,
                                                          false, '\0', any_kf_attr, true}};
                            } else if (evaluate_resolution_calc_dppx(t0, 0U, t0.size(), cctx, n0) &&
                                       evaluate_resolution_calc_dppx(t1, 0U, t1.size(), cctx, n1) &&
                                       std::isfinite(n0) && std::isfinite(n1)) {
                                const double rv = n0 + (n1 - n0) * static_cast<double>(lt);
                                node_vars[vname] = {Token{TokenKind::Dimension, fmt_kf_num(rv), "dppx", rv,
                                                          std::floor(rv) == rv, false, '\0',
                                                          any_kf_attr, true}};
                            } else if (evaluate_scalar_or_pct_calc_ex(t0, 0U, t0.size(), cctx, true, true, is_p0, n0) &&
                                       is_p0 &&
                                       evaluate_scalar_or_pct_calc_ex(t1, 0U, t1.size(), cctx, true, true, is_p1, n1) &&
                                       is_p1 && std::isfinite(n0) && std::isfinite(n1)) {
                                const double pv = n0 + (n1 - n0) * static_cast<double>(lt);
                                node_vars[vname] = {Token{TokenKind::Percentage, fmt_kf_num(pv), "%", pv,
                                                          std::floor(pv) == pv, false, '\0',
                                                          any_kf_attr, true}};
                            } else if (evaluate_angle_calc_deg(t0, 0U, t0.size(), cctx, n0) &&
                                       evaluate_angle_calc_deg(t1, 0U, t1.size(), cctx, n1) &&
                                       std::isfinite(n0) && std::isfinite(n1)) {
                                const double av = n0 + (n1 - n0) * static_cast<double>(lt);
                                node_vars[vname] = {Token{TokenKind::Dimension, fmt_kf_num(av), "deg", av,
                                                          std::floor(av) == av, false, '\0',
                                                          any_kf_attr, true}};
                            } else if (evaluate_time_calc_sec(t0, 0U, t0.size(), cctx, n0) &&
                                       evaluate_time_calc_sec(t1, 0U, t1.size(), cctx, n1) &&
                                       std::isfinite(n0) && std::isfinite(n1)) {
                                const double sv = n0 + (n1 - n0) * static_cast<double>(lt);
                                node_vars[vname] = {Token{TokenKind::Dimension, fmt_kf_num(sv), "s", sv,
                                                          std::floor(sv) == sv, false, '\0',
                                                          any_kf_attr, true}};
                            } else if (parse_scalar_number_ex(t0, cctx, false, n0) &&
                                       parse_scalar_number_ex(t1, cctx, false, n1) &&
                                       std::isfinite(n0) && std::isfinite(n1)) {
                                const double nv = n0 + (n1 - n0) * static_cast<double>(lt);
                                node_vars[vname] = {Token{TokenKind::Number, fmt_kf_num(nv), {}, nv,
                                                          std::floor(nv) == nv, false, '\0',
                                                          any_kf_attr, true}};
                            } else {
                                std::vector<Token> picked = (lt < 0.5F) ? t0 : t1;
                                for (Token& tk : picked) {
                                    tk.animation_tainted = true;
                                    if (any_kf_attr) tk.attr_tainted = true;
                                }
                                node_vars[vname] = std::move(picked);
                            }
                            kf_updated_vars.insert(vname);
                        }
                        if (!kf_updated_vars.empty()) {
                            for (const std::string& sv_name : set_var_order) {
                                if (kf_updated_vars.contains(sv_name)) continue;
                                auto rit = raw_unexpanded_node_vars.find(sv_name);
                                if (rit != raw_unexpanded_node_vars.end() && has_subst_fn(rit->second)) {
                                    node_vars[sv_name] = rit->second;
                                }
                            }
                        }
                        expand_custom_vars_pass();
                    }
                }
            }
        }
        /* Apply active @starting-style custom property transitions before finalizing custom_vars */
        if (has_starting_match) {
            PropMap tr_probe;
            for (const RawCand& entry : raw_decls) {
                const Declaration& d = raw_cand_decl(entry);
                if (d.name_lower == "transition" || d.name_lower == "transition-duration" ||
                    d.name_lower == "transition-delay" || d.name_lower == "transition-property" ||
                    d.name_lower == "transition-timing-function" ||
                    d.name_lower == "transition-behavior") {
                    collect_expanded_declaration(tr_probe, d.name_lower, d.value_tokens,
                                                 entry.key);
                }
            }
            float tr_dur = 0.0F;
            if (auto tdit = tr_probe.find("transition-duration"); tdit != tr_probe.end()) {
                if (const CandidateDecl* dw = select_winning_candidate(tdit->second)) {
                    parse_duration_sec(dw->tokens, tr_dur);
                }
            }
            if (tr_dur > 0.0F) {
                for (const RawCand& sentry : starting_raw_decls) {
                    if (!sentry.is_custom) continue;
                    const Declaration& sd = raw_cand_decl(sentry);
                    const std::string& vname = sd.name_lower;
                    auto end_it = node_vars.find(vname);
                    if (end_it == node_vars.end()) continue;
                    std::vector<Token> st_toks;
                    std::unordered_set<std::string> sv;
                    size_t sexp = 0U;
                    if (!substitute_vars_and_attr(sd.value_tokens, node_vars, doc, node,
                                                  opts.prefers_dark_color_scheme, 0U,
                                                  opts.max_var_expansions, sexp, sv, st_toks,
                                                  &parent_vars, &inherited_flag_vars, &opts,
                                                  nullptr, &pass_a_ctx)) {
                        continue;
                    }
                    const bool any_taint =
                        tokens_have_attr_taint(st_toks) || tokens_have_attr_taint(end_it->second);
                    if (any_taint) {
                        for (Token& tk : end_it->second) tk.attr_tainted = true;
                    }
                }
            }
        }
            out_node_vars_sp = owned_vars;
            if (out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                if (node_vars.empty() && parent_vars.empty()) {
                    out_tree->custom_vars.erase(node);
                } else {
                    auto& cv_map = out_tree->custom_vars[node];
                    cv_map.clear();
                    for (const auto& [vn, vtoks] : node_vars) {
                        const auto tc = trim_ws_token_edges(vtoks);
                        cv_map[vn] = tc.empty()
                                         ? std::string{}
                                         : serialize_token_slice_verbatim(vtoks, 0U, vtoks.size());
                    }
                }
            }
        }
        const VarMap& node_vars = *out_node_vars_sp;

        /* Pass B: expand var() tokens (record IACVT as unset!) and flatten shorthands into PropMap */
        PropMap local_prop_map;
        PropMap& prop_map = (scratch_prop_map != nullptr) ? *scratch_prop_map : local_prop_map;
        prop_map.clear();
        size_t total_expansions = 0U;
        for (const RawCand& entry : raw_decls) {
            if (entry.is_custom) continue;
            const Declaration& d = raw_cand_decl(entry);
            CascadeKey exp_key = entry.key;
            if (!needs_token_subst(d.value_tokens)) {
                collect_expanded_declaration(prop_map, d.name_lower, d.value_tokens, exp_key);
                continue;
            }
            std::vector<Token> expanded;
            std::unordered_set<std::string> visiting;
            std::unordered_set<std::string> used_vars;
            const GravityNodeId attr_el =
                (entry.key.attr_origin_elem != GRAVITY_NODE_INVALID)
                    ? entry.key.attr_origin_elem
                    : node;
            GravityCssCalcContext decl_ctx = pass_a_ctx;
            if (d.name_lower == "font-palette" || d.name_lower == "font-feature-settings" ||
                d.name_lower == "font-variation-settings" || d.name_lower == "font-variant-alternates" ||
                d.name_lower == "font-size-adjust" || d.name_lower == "font-weight" ||
                d.name_lower == "font-width" || d.name_lower == "font-style") {
                decl_ctx.font_px = parent_style.font_size_px > 0.0F
                                       ? parent_style.font_size_px
                                       : decl_ctx.root_font_px;
            }
            if (has_subst_fn(d.value_tokens)) exp_key.from_arbitrary_subst = true;
            const bool track_fs_cycle = (d.name_lower == "font-size" && exp_key.from_arbitrary_subst);
            uint32_t d_call_seq = 0U;
            RandomEvalContext d_rctx{};
            d_rctx.property_name = &d.name_lower;
            d_rctx.custom_functions =
                (out_tree != nullptr && !out_tree->custom_functions.empty())
                    ? &out_tree->custom_functions
                    : nullptr;
            d_rctx.fn_call_seq = &d_call_seq;
            if (!substitute_vars_and_attr(d.value_tokens, node_vars, doc, attr_el,
                                          opts.prefers_dark_color_scheme, 0U,
                                          opts.max_var_expansions, total_expansions,
                                          visiting, expanded, &parent_vars,
                                          &inherited_flag_vars, &opts, nullptr, &decl_ctx,
                                          nullptr, nullptr,
                                          track_fs_cycle ? &used_vars : nullptr, &prop_rules,
                                          &d_rctx)) {
                collect_expanded_declaration(
                    prop_map, d.name_lower,
                    {Token{TokenKind::Ident, "unset", {}, 0.0, false, false, '\0'}},
                    exp_key);
                continue;
            }
            if (track_fs_cycle && !tokens_have_font_relative_dim(d.value_tokens)) {
                bool fs_cycle = false;
                for (const std::string& uv : used_vars) {
                    if (registered_font_rel_vars.contains(uv)) {
                        fs_cycle = true;
                        break;
                    }
                }
                if (fs_cycle) {
                    collect_expanded_declaration(
                        prop_map, d.name_lower,
                        {Token{TokenKind::Ident, "unset", {}, 0.0, false, false, '\0'}},
                        exp_key);
                    continue;
                }
            }
            /* CSS Values 5 / csswg-drafts#13189: break viewport-unit scrollbar cycles on root overflow. */
            if (exp_key.from_arbitrary_subst && !registered_vp_rel_vars.empty() &&
                gravity_dom_node_parent(doc, node) == gravity_document_root(doc) &&
                (d.name_lower == "overflow" || d.name_lower == "overflow-x" || d.name_lower == "overflow-y")) {
                bool vp_cycle = false;
                for (const Token& tk : d.value_tokens) {
                    if (tk.kind == TokenKind::Ident && tk.text.starts_with("--") &&
                        registered_vp_rel_vars.contains(tk.text)) {
                        vp_cycle = true;
                        break;
                    }
                }
                if (vp_cycle) {
                    collect_expanded_declaration(
                        prop_map, d.name_lower,
                        {Token{TokenKind::Ident, "unset", {}, 0.0, false, false, '\0'}},
                        exp_key);
                    continue;
                }
            }
            if (entry.url_base != nullptr && !entry.url_base->empty()) {
                for (Token& tk : expanded) {
                    if (tk.url_base.empty() &&
                        (tk.kind == TokenKind::Url ||
                         (tk.kind == TokenKind::Function && ascii_lower(tk.text) == "url"))) {
                        tk.url_base = *entry.url_base;
                    }
                }
            }
            collect_expanded_declaration(prop_map, d.name_lower, expanded, exp_key);
        }

        const bool is_root_elem =
            (gravity_dom_node_parent(doc, node) == gravity_document_root(doc));
        const bool is_th_elem = (tag == "th");
        if (has_inline_counter_decl || combined_idx == nullptr || !combined_idx->built ||
            combined_idx->has_counter_ops) {
            const GravityCssCalcContext cnt_ctx{
                opts.viewport_width_px, opts.viewport_height_px, resolved_root_font_px,
                style.font_size_px, 0.0F, 0U, 0U, cnt_sib_idx, cnt_sib_cnt, 0.0F, 0.0F, 0.0F};
            std::string counter_inc_text;
            apply_counter_ops(prop_map, counters, parent_scope_created, &cnt_ctx,
                              &counter_inc_text, out_counter_op_sig);
            if (!counter_inc_text.empty() && out_tree != nullptr) {
                out_tree->counter_increment_texts[node] = std::move(counter_inc_text);
            }
        }
        float root_lh_px = 0.0F;
        if (!is_root_elem && out_tree != nullptr && doc != nullptr) {
            for (GravityNodeId ch = gravity_dom_node_first_child(doc, gravity_document_root(doc));
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_next_sibling(doc, ch)) {
                if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_ELEMENT &&
                    ch < out_tree->styles.size()) {
                    root_lh_px = out_tree->styles[ch].line_height_px;
                    break;
                }
            }
        }
        GridAreaMap own_grid_areas;
        apply_resolved_properties(prop_map, node, inherited_base, inherited_ext_base,
                                  initial_style, initial_ext, opts, parent_grid_areas, sheets,
                                  out_tree, &own_grid_areas, style, ext,
                                  resolved_root_font_px, is_root_elem, is_th_elem, doc,
                                  in_display_none, in_flex_or_grid_fc, root_lh_px, &layer_reg,
                                  container_sizes, pre_sib_idx, pre_sib_cnt, nullptr,
                                  in_size_container || container_sizes != nullptr);
        if (out_child_in_size_container != nullptr) {
            *out_child_in_size_container =
                in_size_container || ext.container_type == GRAVITY_CONTAINER_INLINE_SIZE ||
                ext.container_type == GRAVITY_CONTAINER_SIZE;
        }
        if (!own_grid_areas.empty()) {
            out_grid_areas_sp = std::make_shared<const GridAreaMap>(std::move(own_grid_areas));
        }
        if (is_root_elem) {
            child_root_font_px = style.font_size_px;
        }
        if (node < out_tree->styles.size()) {
            out_tree->styles[node] = style;
            if (!direct_ext) out_tree->ext_styles[node] = ext;
            if (has_starting_match) {
                ext.has_starting_style = true;
                out_tree->ext_styles[node].has_starting_style = true;
                PropMap st_map = prop_map;
                size_t st_exp = 0U;
                for (const RawCand& sentry : starting_raw_decls) {
                    if (sentry.is_custom) continue;
                    const Declaration& sd = raw_cand_decl(sentry);
                    std::vector<Token> expanded;
                    std::unordered_set<std::string> visiting;
                    const GravityNodeId sattr_el =
                        (sentry.key.attr_origin_elem != GRAVITY_NODE_INVALID)
                            ? sentry.key.attr_origin_elem
                            : node;
                    if (substitute_vars_and_attr(sd.value_tokens, node_vars, doc, sattr_el,
                                                 opts.prefers_dark_color_scheme, 0U,
                                                 opts.max_var_expansions, st_exp, visiting, expanded,
                                                 &parent_vars, &inherited_flag_vars, &opts)) {
                        collect_expanded_declaration(st_map, sd.name_lower, expanded, sentry.key);
                    }
                }
                GravityComputedStyle st_style = style;
                GravityComputedStyleExt st_ext = ext;
                apply_resolved_properties(st_map, node, inherited_base, inherited_ext_base,
                                          initial_style, initial_ext, opts, parent_grid_areas, sheets,
                                          out_tree, nullptr, st_style, st_ext,
                                          resolved_root_font_px, is_root_elem, is_th_elem, doc,
                                          false, false, 0.0F, nullptr, container_sizes,
                                          pre_sib_idx, pre_sib_cnt);
                out_tree->starting_styles[node] = st_style;
                out_tree->starting_ext_styles[node] = st_ext;
                if (ext.transition_duration_s > 0.0F) {
                    const float raw_t = (opts.animation_time_sec - ext.transition_delay_s) /
                                        ext.transition_duration_s;
                    if (raw_t >= 0.0F && raw_t < 1.0F) {
                        auto solve_cubic_bezier_y = [](float x1, float y1, float x2, float y2,
                                                       float x) noexcept -> float {
                            constexpr int kBisectIters = 24;
                            constexpr float kThree = 3.0F;
                            constexpr float kHalf = 0.5F;
                            auto sample = [](float a, float b, float t) noexcept -> float {
                                const float omt = 1.0F - t;
                                return (kThree * omt * omt * t * a) + (kThree * omt * t * t * b) +
                                       (t * t * t);
                            };
                            float lo = 0.0F;
                            float hi = 1.0F;
                            float mid = x;
                            for (int bi = 0; bi < kBisectIters; ++bi) {
                                mid = (lo + hi) * kHalf;
                                if (sample(x1, x2, mid) < x) lo = mid;
                                else hi = mid;
                            }
                            return sample(y1, y2, mid);
                        };
                        auto eval_tr_ease = [&](const char* fn_cstr, float x) -> float {
                            constexpr float kEaseX1 = 0.25F;
                            constexpr float kEaseY1 = 0.1F;
                            constexpr float kEaseX2 = 0.25F;
                            constexpr float kEaseInX1 = 0.42F;
                            constexpr float kEaseOutX2 = 0.58F;
                            const std::string fn = ascii_lower(
                                trim_ascii_ws(fn_cstr != nullptr ? std::string_view(fn_cstr) : std::string_view{}));
                            if (fn.empty() || fn == "ease") {
                                return solve_cubic_bezier_y(kEaseX1, kEaseY1, kEaseX2, 1.0F, x);
                            }
                            if (fn == "linear") return x;
                            if (fn == "ease-in") {
                                return solve_cubic_bezier_y(kEaseInX1, 0.0F, 1.0F, 1.0F, x);
                            }
                            if (fn == "ease-out") {
                                return solve_cubic_bezier_y(0.0F, 0.0F, kEaseOutX2, 1.0F, x);
                            }
                            if (fn == "ease-in-out") {
                                return solve_cubic_bezier_y(kEaseInX1, 0.0F, kEaseOutX2, 1.0F, x);
                            }
                            if (fn == "step-start") return 1.0F;
                            if (fn == "step-end") return 0.0F;
                            if (fn.starts_with("steps(") && fn.back() == ')') {
                                constexpr size_t kStepsPrefixLen = 6U;
                                constexpr size_t kStepsWrapperLen = 7U;
                                const std::string inner =
                                    fn.substr(kStepsPrefixLen, fn.size() - kStepsWrapperLen);
                                const size_t cm = inner.find(',');
                                const int n_steps = std::max(1, std::atoi(
                                    (cm == std::string::npos ? inner : inner.substr(0U, cm)).c_str()));
                                const std::string dir = (cm == std::string::npos)
                                                            ? std::string("end")
                                                            : ascii_lower(trim_ascii_ws(inner.substr(cm + 1U)));
                                if (dir == "start" || dir == "jump-start") {
                                    const float k = std::floor(x * static_cast<float>(n_steps)) + 1.0F;
                                    return std::clamp(k / static_cast<float>(n_steps), 0.0F, 1.0F);
                                }
                                if (dir == "jump-both") {
                                    const float k = std::floor(x * static_cast<float>(n_steps)) + 1.0F;
                                    return std::clamp(k / static_cast<float>(n_steps + 1), 0.0F, 1.0F);
                                }
                                const float k = std::floor(x * static_cast<float>(n_steps));
                                return std::clamp(k / static_cast<float>(n_steps), 0.0F, 1.0F);
                            }
                            if (fn.starts_with("cubic-bezier(") && fn.back() == ')') {
                                constexpr size_t kCbPrefixLen = 13U;
                                constexpr size_t kCbWrapperLen = 14U;
                                constexpr size_t kCbArgCount = 4U;
                                const std::string inner =
                                    fn.substr(kCbPrefixLen, fn.size() - kCbWrapperLen);
                                float cv[kCbArgCount] = {kEaseX1, kEaseY1, kEaseX2, 1.0F};
                                size_t pos_c = 0U;
                                for (size_t ci = 0U; ci < kCbArgCount; ++ci) {
                                    const size_t nxt = inner.find(',', pos_c);
                                    const std::string sub = (nxt == std::string::npos)
                                                                ? inner.substr(pos_c)
                                                                : inner.substr(pos_c, nxt - pos_c);
                                    cv[ci] = static_cast<float>(std::atof(sub.c_str()));
                                    if (nxt == std::string::npos) break;
                                    pos_c = nxt + 1U;
                                }
                                return solve_cubic_bezier_y(cv[0], cv[1], cv[2], cv[3], x);
                            }
                            return x;
                        };
                        const float prog = eval_tr_ease(ext.transition_timing_fn, raw_t);
                        const std::string tp_l = ascii_lower(trim_ascii_ws(
                            ext.transition_property[0] != '\0'
                                ? std::string_view(ext.transition_property)
                                : std::string_view("all")));
                        auto wants_prop = [&](std::string_view p) -> bool {
                            if (tp_l == "all") return true;
                            size_t cur = 0U;
                            while (cur < tp_l.size()) {
                                const size_t cm = tp_l.find(',', cur);
                                const std::string tok = trim_ascii_ws(
                                    cm == std::string_view::npos
                                        ? std::string_view(tp_l).substr(cur)
                                        : std::string_view(tp_l).substr(cur, cm - cur));
                                if (tok == p) return true;
                                if (cm == std::string_view::npos) break;
                                cur = cm + 1U;
                            }
                            return false;
                        };
                        auto interp_len = [&](GravityCssLength& dst, const GravityCssLength& src) {
                            if (dst.unit == src.unit &&
                                (dst.unit == GRAVITY_LEN_PX || dst.unit == GRAVITY_LEN_PERCENT) &&
                                dst.value != src.value) {
                                dst.value = src.value + (dst.value - src.value) * prog;
                            }
                        };
                        auto interp_col = [&](GravityCssColor& dst, const GravityCssColor& src) {
                            auto ch = [&](uint8_t a, uint8_t b) noexcept -> uint8_t {
                                const float v = static_cast<float>(a) +
                                                (static_cast<float>(b) - static_cast<float>(a)) * prog;
                                return static_cast<uint8_t>(std::clamp(std::lround(v), 0L, 255L));
                            };
                            dst.r = ch(src.r, dst.r);
                            dst.g = ch(src.g, dst.g);
                            dst.b = ch(src.b, dst.b);
                            dst.a = ch(src.a, dst.a);
                        };
                        if (wants_prop("width")) interp_len(style.width, st_style.width);
                        if (wants_prop("height")) interp_len(style.height, st_style.height);
                        if (wants_prop("min-width")) interp_len(style.min_width, st_style.min_width);
                        if (wants_prop("min-height")) interp_len(style.min_height, st_style.min_height);
                        if (wants_prop("max-width")) interp_len(style.max_width, st_style.max_width);
                        if (wants_prop("max-height")) interp_len(style.max_height, st_style.max_height);
                        if (wants_prop("opacity")) {
                            style.opacity = st_style.opacity + (style.opacity - st_style.opacity) * prog;
                        }
                        if (wants_prop("color")) interp_col(style.color, st_style.color);
                        if (wants_prop("background-color")) {
                            interp_col(style.background_color, st_style.background_color);
                        }
                        out_tree->styles[node] = style;
                    }
                }
            }
            const uint32_t pm = (out_tree != nullptr) ? out_tree->active_pseudo_mask : UINT32_MAX;
            auto has_pm = [pm, combined_idx, elem_keys_ptr, parent_bloom, pre_match](PseudoElementKind k) noexcept -> bool {
                const uint32_t bit = 1U << static_cast<uint32_t>(k);
                if ((pm & bit) == 0U) return false;
                if (pre_match != nullptr && pre_match->ready) {
                    return (pre_match->pseudo_hit_mask & bit) != 0U;
                }
                if (combined_idx != nullptr && combined_idx->built &&
                    static_cast<size_t>(k) < kMaxPseudoKindBuckets) {
                    if (elem_keys_ptr != nullptr) {
                        return combined_idx->has_any_pseudo_candidate(k, *elem_keys_ptr,
                                                                      parent_bloom, true);
                    }
                    if (combined_idx->pseudo_buckets[static_cast<size_t>(k)].empty()) {
                        return false;
                    }
                }
                return true;
            };
            if (style.display != GRAVITY_DISPLAY_NONE) {
                std::unique_ptr<GravityComputedStyleExt> fallback_pext;
                auto get_pext = [&]() -> GravityComputedStyleExt* {
                    if (scratch_pseudo_ext != nullptr) return scratch_pseudo_ext;
                    if (!fallback_pext) fallback_pext = std::make_unique<GravityComputedStyleExt>();
                    return fallback_pext.get();
                };
                if (has_pm(PseudoElementKind::Before)) {
                    bool hb = false;
                    bool bext_written = false;
                    GravityComputedStyle bst = out_tree->fallback_style;
                    std::string btxt;
                    std::string burl;
                    GravityComputedStyleExt* bext_p = get_pext();
                    resolve_pseudo_element_for_node(
                        doc, node, parent_bloom, PseudoElementKind::Before, style, ext, node_vars,
                        initial_style, initial_ext, opts, parent_grid_areas, layer_reg, counters,
                        child_created_counters, sheets, sheet_scopes, container_sizes, out_tree, true, hb,
                        bst, btxt, burl, has_cache, bext_p, nullptr, combined_idx, nullptr,
                        &bext_written, scratch_refs, scratch_key, elem_keys_ptr);
                    if (hb) {
                        if (out_tree->before_styles.empty()) {
                            const size_t ncap = out_tree->has_before.size();
                            out_tree->before_styles.assign(ncap, out_tree->fallback_style);
                            out_tree->before_texts.resize(ncap);
                            out_tree->before_content_urls.resize(ncap);
                        }
                        out_tree->has_before[node] = true;
                        out_tree->before_styles[node] = bst;
                        out_tree->before_texts[node] = std::move(btxt);
                        out_tree->before_content_urls[node] = std::move(burl);
                    }
                    if (bext_written &&
                        (hb || bext_p->bg_layers[0].size_kind != GRAVITY_BG_SIZE_AUTO ||
                         bext_p->font_family[0] != '\0' || bext_p->mask_image_url[0] != '\0' ||
                         bext_p->background_image_url[0] != '\0' ||
                         bext_p->text_transform != GRAVITY_TEXT_TRANSFORM_NONE)) {
                        out_tree->before_ext_styles[node] = *bext_p;
                    }
                }
                if (has_pm(PseudoElementKind::After)) {
                    bool ha = false;
                    bool aext_written = false;
                    GravityComputedStyle ast = out_tree->fallback_style;
                    std::string atxt;
                    std::string aurl;
                    GravityComputedStyleExt* aext_p = get_pext();
                    resolve_pseudo_element_for_node(
                        doc, node, parent_bloom, PseudoElementKind::After, style, ext, node_vars,
                        initial_style, initial_ext, opts, parent_grid_areas, layer_reg, counters,
                        child_created_counters, sheets, sheet_scopes, container_sizes, out_tree, true, ha,
                        ast, atxt, aurl, has_cache, aext_p, nullptr, combined_idx, nullptr,
                        &aext_written, scratch_refs, scratch_key, elem_keys_ptr);
                    if (ha) {
                        if (out_tree->after_styles.empty()) {
                            const size_t ncap = out_tree->has_after.size();
                            out_tree->after_styles.assign(ncap, out_tree->fallback_style);
                            out_tree->after_texts.resize(ncap);
                            out_tree->after_content_urls.resize(ncap);
                        }
                        out_tree->has_after[node] = true;
                        out_tree->after_styles[node] = ast;
                        out_tree->after_texts[node] = std::move(atxt);
                        out_tree->after_content_urls[node] = std::move(aurl);
                    }
                    if (aext_written &&
                        (ha || aext_p->bg_layers[0].size_kind != GRAVITY_BG_SIZE_AUTO ||
                         aext_p->font_family[0] != '\0' || aext_p->mask_image_url[0] != '\0' ||
                         aext_p->background_image_url[0] != '\0' ||
                         aext_p->text_transform != GRAVITY_TEXT_TRANSFORM_NONE)) {
                        out_tree->after_ext_styles[node] = *aext_p;
                    }
                }
                if (has_pm(PseudoElementKind::Marker)) {
                    bool hm = false;
                    bool mext_written = false;
                    GravityComputedStyle mstyle{};
                    GravityStyleTree::ExtraCssValues mxtra{};
                    std::string mtext;
                    std::string murl;
                    GravityComputedStyleExt* mext_p = get_pext();
                    resolve_pseudo_element_for_node(
                        doc, node, parent_bloom, PseudoElementKind::Marker, style, ext, node_vars,
                        initial_style, initial_ext, opts, parent_grid_areas, layer_reg, counters,
                        child_created_counters, sheets, sheet_scopes, container_sizes, out_tree, false, hm,
                        mstyle, mtext, murl, has_cache, mext_p, nullptr, combined_idx, &mxtra,
                        &mext_written, scratch_refs, scratch_key, elem_keys_ptr);
                    if (hm) {
                        out_tree->marker_styles[node] = mstyle;
                        if (mext_written) out_tree->marker_ext_styles[node] = *mext_p;
                        out_tree->marker_extra_values[node] = std::move(mxtra);
                        if (!mtext.empty()) out_tree->marker_texts[node] = std::move(mtext);
                    }
                }
                if (out_tree->has_before[node] && has_pm(PseudoElementKind::BeforeMarker)) {
                    bool hbm = false;
                    GravityComputedStyle bmstyle{};
                    std::string bmtext;
                    std::string bmurl;
                    resolve_pseudo_element_for_node(
                        doc, node, parent_bloom, PseudoElementKind::BeforeMarker,
                        out_tree->before_styles[node], ext, node_vars,
                        initial_style, initial_ext, opts, parent_grid_areas, layer_reg, counters,
                        child_created_counters, sheets, sheet_scopes, container_sizes, out_tree,
                        false, hbm, bmstyle, bmtext, bmurl, has_cache, nullptr, nullptr, combined_idx,
                        nullptr, nullptr, scratch_refs, scratch_key, elem_keys_ptr);
                    if (hbm) out_tree->before_marker_styles[node] = bmstyle;
                }
                if (out_tree->has_after[node] && has_pm(PseudoElementKind::AfterMarker)) {
                    bool ham = false;
                    GravityComputedStyle amstyle{};
                    std::string amtext;
                    std::string amurl;
                    resolve_pseudo_element_for_node(
                        doc, node, parent_bloom, PseudoElementKind::AfterMarker,
                        out_tree->after_styles[node], ext, node_vars,
                        initial_style, initial_ext, opts, parent_grid_areas, layer_reg, counters,
                        child_created_counters, sheets, sheet_scopes, container_sizes, out_tree,
                        false, ham, amstyle, amtext, amurl, has_cache, nullptr, nullptr, combined_idx,
                        nullptr, nullptr, scratch_refs, scratch_key, elem_keys_ptr);
                    if (ham) out_tree->after_marker_styles[node] = amstyle;
                }
                if (has_pm(PseudoElementKind::Placeholder)) {
                    bool hp = false;
                    GravityComputedStyle pstyle{};
                    std::string ptext;
                    std::string purl;
                    resolve_pseudo_element_for_node(
                        doc, node, parent_bloom, PseudoElementKind::Placeholder, style, ext, node_vars,
                        initial_style, initial_ext, opts, parent_grid_areas, layer_reg, counters,
                        child_created_counters, sheets, sheet_scopes, container_sizes, out_tree, false, hp,
                        pstyle, ptext, purl, has_cache, nullptr, nullptr, combined_idx,
                        nullptr, nullptr, scratch_refs, scratch_key, elem_keys_ptr);
                    if (hp) out_tree->placeholder_styles[node] = pstyle;
                }
                if (has_pm(PseudoElementKind::FileSelectorButton)) {
                    bool hfsb = false;
                    GravityComputedStyle fsbstyle{};
                    std::string fsbtext;
                    std::string fsburl;
                    resolve_pseudo_element_for_node(
                        doc, node, parent_bloom, PseudoElementKind::FileSelectorButton, style, ext, node_vars,
                        initial_style, initial_ext, opts, parent_grid_areas, layer_reg, counters,
                        child_created_counters, sheets, sheet_scopes, container_sizes, out_tree, false, hfsb,
                        fsbstyle, fsbtext, fsburl, has_cache, nullptr, nullptr, combined_idx,
                        nullptr, nullptr, scratch_refs, scratch_key, elem_keys_ptr);
                    if (hfsb) out_tree->file_selector_button_styles[node] = fsbstyle;
                }
                if (has_pm(PseudoElementKind::DetailsContent)) {
                    bool hdc = false;
                    GravityComputedStyle dcstyle{};
                    std::string dctext;
                    std::string dcurl;
                    resolve_pseudo_element_for_node(
                        doc, node, parent_bloom, PseudoElementKind::DetailsContent, style, ext, node_vars,
                        initial_style, initial_ext, opts, parent_grid_areas, layer_reg, counters,
                        child_created_counters, sheets, sheet_scopes, container_sizes, out_tree, false, hdc,
                        dcstyle, dctext, dcurl, has_cache, nullptr, nullptr, combined_idx,
                        nullptr, nullptr, scratch_refs, scratch_key, elem_keys_ptr);
                    if (hdc) out_tree->details_content_styles[node] = dcstyle;
                }
                if (has_pm(PseudoElementKind::FirstLine)) {
                    bool hfl = false;
                    bool flext_written = false;
                    GravityComputedStyle flstyle{};
                    GravityStyleTree::ExtraCssValues flxtra{};
                    std::string fltext;
                    std::string flurl;
                    GravityComputedStyleExt* flext_p = get_pext();
                    resolve_pseudo_element_for_node(
                        doc, node, parent_bloom, PseudoElementKind::FirstLine, style, ext, node_vars,
                        initial_style, initial_ext, opts, parent_grid_areas, layer_reg, counters,
                        child_created_counters, sheets, sheet_scopes, container_sizes, out_tree, false, hfl,
                        flstyle, fltext, flurl, has_cache, flext_p, nullptr, combined_idx, &flxtra,
                        &flext_written, scratch_refs, scratch_key, elem_keys_ptr);
                    if (hfl) {
                        out_tree->first_line_styles[node] = flstyle;
                        if (flext_written) out_tree->first_line_ext_styles[node] = *flext_p;
                        out_tree->first_line_extra_values[node] = std::move(flxtra);
                    }
                }
                const bool fl_ignored_cont =
                    (style.display == GRAVITY_DISPLAY_FLEX || style.display == GRAVITY_DISPLAY_INLINE_FLEX ||
                     style.display == GRAVITY_DISPLAY_GRID || style.display == GRAVITY_DISPLAY_INLINE_GRID);
                if (has_pm(PseudoElementKind::FirstLetter) && !fl_ignored_cont) {
                    bool hflet = false;
                    bool fletext_written = false;
                    GravityComputedStyle fletstyle{};
                    GravityStyleTree::ExtraCssValues fletxtra{};
                    std::string flettext;
                    std::string fleturl;
                    GravityComputedStyleExt* fletext_p = get_pext();
                    resolve_pseudo_element_for_node(
                        doc, node, parent_bloom, PseudoElementKind::FirstLetter, style, ext, node_vars,
                        initial_style, initial_ext, opts, parent_grid_areas, layer_reg, counters,
                        child_created_counters, sheets, sheet_scopes, container_sizes, out_tree, false, hflet,
                        fletstyle, flettext, fleturl, has_cache, fletext_p, nullptr, combined_idx, &fletxtra,
                        &fletext_written, scratch_refs, scratch_key, elem_keys_ptr);
                    if (hflet) {
                        out_tree->first_letter_styles[node] = fletstyle;
                        if (fletext_written) out_tree->first_letter_ext_styles[node] = *fletext_p;
                        out_tree->first_letter_extra_values[node] = std::move(fletxtra);
                    }
                }
                if (has_pm(PseudoElementKind::Backdrop) ||
                    gravity_dom_is_top_layer(doc, node) ||
                    gravity_dom_is_popover_open(doc, node)) {
                    bool hbd = false;
                    bool bdext_written = false;
                    GravityComputedStyle bdstyle{};
                    VarMap bdvars;
                    std::string bdtext;
                    std::string bdurl;
                    GravityComputedStyleExt* bdext_p = get_pext();
                    resolve_pseudo_element_for_node(
                        doc, node, parent_bloom, PseudoElementKind::Backdrop, style, ext, node_vars,
                        initial_style, initial_ext, opts, parent_grid_areas, layer_reg, counters,
                        child_created_counters, sheets, sheet_scopes, container_sizes, out_tree, false,
                        hbd, bdstyle, bdtext, bdurl, has_cache, bdext_p, &bdvars, combined_idx,
                        nullptr, &bdext_written, scratch_refs, scratch_key, elem_keys_ptr);
                    if (hbd) {
                        out_tree->backdrop_styles[node] = bdstyle;
                        if (bdext_written) out_tree->backdrop_ext_styles[node] = *bdext_p;
                        if (!bdvars.empty()) {
                            std::unordered_map<std::string, std::string> bd_ser;
                            for (const auto& [vk, vt] : bdvars) {
                                bd_ser[vk] = serialize_token_slice(vt, 0U, vt.size());
                            }
                            out_tree->backdrop_vars[node] = std::move(bd_ser);
                        }
                    }
                }
            }
        }
    } else if (kind == GRAVITY_NODE_TEXT) {
        /* Text nodes inherit ONLY CSS inherited properties; never box/position/paint properties.
           When direct_ext is true, out_tree->ext_styles[node] already holds initial_ext for all
           non-inherited fields (node kinds are immutable across arena lifetime), saving ~18 KiB/node. */
        style = initial_style;
        if (!direct_ext) ext = initial_ext;
        style.visibility = parent_style.visibility;
        style.color = parent_style.color;
        style.direction = parent_style.direction;
        style.border_collapse = parent_style.border_collapse;
        style.border_spacing_x_px = parent_style.border_spacing_x_px;
        style.border_spacing_y_px = parent_style.border_spacing_y_px;
        style.font_size_px = parent_style.font_size_px;
        style.line_height_px = parent_style.line_height_px;
        style.font_weight = parent_style.font_weight;
        style.text_align = parent_style.text_align;
        style.white_space = parent_style.white_space;
        ext.letter_spacing_px = parent_ext.letter_spacing_px;
        ext.word_spacing_px = parent_ext.word_spacing_px;
        ext.font_italic = parent_ext.font_italic;
        ext.has_font_style_oblique = parent_ext.has_font_style_oblique;
        ext.has_font_style_oblique_angle = parent_ext.has_font_style_oblique_angle;
        ext.font_style_oblique_deg = parent_ext.font_style_oblique_deg;
        ext.text_size_adjust_mode = parent_ext.text_size_adjust_mode;
        ext.text_size_adjust_pct = parent_ext.text_size_adjust_pct;
        std::memcpy(ext.font_family, parent_ext.font_family, sizeof(ext.font_family));
        ext.loaded_font_ch_ratio = parent_ext.loaded_font_ch_ratio;
        ext.unicode_bidi_override = parent_ext.unicode_bidi_override;
        ext.list_style_type = parent_ext.list_style_type;
        ext.list_style_inside = parent_ext.list_style_inside;
        ext.writing_mode = parent_ext.writing_mode;
        ext.text_orientation = parent_ext.text_orientation;
        ext.text_wrap = parent_ext.text_wrap;
        ext.word_break_break_all = parent_ext.word_break_break_all;
        ext.text_transform = parent_ext.text_transform;
        ext.color_scheme_flags = parent_ext.color_scheme_flags;
        if (node < out_tree->styles.size()) {
            out_tree->styles[node] = style;
            if (!direct_ext) out_tree->ext_styles[node] = ext;
        }
    } else {
        if (node < out_tree->styles.size()) {
            out_tree->styles[node] = parent_style;
            if (&out_tree->ext_styles[node] != &parent_ext) {
                out_tree->ext_styles[node] = parent_ext;
            }
        }
    }

    /* Update Bloom filter with element id/classes before visiting children (zero-alloc via scratch_key) */
    if (kind == GRAVITY_NODE_ELEMENT && elem_keys_ptr != nullptr) {
        std::string local_bk;
        std::string& bk = (scratch_key != nullptr) ? *scratch_key : local_bk;
        if (!elem_keys_ptr->id_raw.empty()) {
            bk.clear();
            bk.push_back('#');
            bk.append(elem_keys_ptr->id_raw);
            bloom_add_string(self_bloom, bk);
        }
        for (size_t ci = 0U; ci < elem_keys_ptr->classes_count; ++ci) {
            bk.clear();
            bk.push_back('.');
            bk.append(elem_keys_ptr->classes_raw[ci]);
            bloom_add_string(self_bloom, bk);
        }
    } else if (out_child_in_size_container != nullptr) {
        *out_child_in_size_container = in_size_container;
    }

    if (kind == GRAVITY_NODE_SHADOW_ROOT) {
        self_bloom = 0ULL;
    } else if (kind == GRAVITY_NODE_ELEMENT &&
               gravity_dom_node_local_name(doc, node) == GRAVITY_ATOM_SLOT) {
        slot_var_map[node] = out_node_vars_sp;
    }

    out_self_bloom = self_bloom;
    out_child_in_html_border_table = child_in_html_border_table;
    out_child_root_font_px = child_root_font_px;
    out_child_table_rules = child_table_rules;
    out_child_table_cellpadding_px = child_table_cellpadding_px;
    if (kind == GRAVITY_NODE_ELEMENT) {
        if (in_display_none || style.display == GRAVITY_DISPLAY_NONE) {
            out_child_in_display_none = true;
            out_child_in_flex_or_grid_fc = false;
        } else if (style.display == GRAVITY_DISPLAY_CONTENTS) {
            out_child_in_display_none = in_display_none;
            out_child_in_flex_or_grid_fc = in_flex_or_grid_fc;
        } else {
            out_child_in_display_none = false;
            out_child_in_flex_or_grid_fc =
                (style.display == GRAVITY_DISPLAY_FLEX || style.display == GRAVITY_DISPLAY_INLINE_FLEX ||
                 style.display == GRAVITY_DISPLAY_GRID || style.display == GRAVITY_DISPLAY_INLINE_GRID);
        }
    } else {
        out_child_in_display_none = in_display_none;
        out_child_in_flex_or_grid_fc = in_flex_or_grid_fc;
    }
}

struct ResolveStackFrame {
    GravityNodeId node = GRAVITY_NODE_INVALID;
    GravityNodeId style_source_node = GRAVITY_NODE_INVALID;
    size_t parent_frame_idx = SIZE_MAX;
    uint64_t parent_bloom = 0ULL;
    SharedVarMap input_vars = empty_shared_var_map();
    SharedGridAreaMap input_grid_areas = empty_shared_grid_area_map();
    SharedVarMap node_vars = empty_shared_var_map();
    SharedGridAreaMap own_grid_areas = empty_shared_grid_area_map();
    uint64_t self_bloom = 0ULL;
    std::vector<std::string> child_created_counters;
    bool in_html_border_table = false;
    float root_font_px = 0.0F;
    HtmlTableRulesKind table_rules = HtmlTableRulesKind::Unset;
    float table_cellpadding_px = -1.0F;
    bool in_display_none = false;
    bool in_flex_or_grid_fc = false;
    bool in_size_container = false;
    bool child_in_html_border_table = false;
    float child_root_font_px = 0.0F;
    HtmlTableRulesKind child_table_rules = HtmlTableRulesKind::Unset;
    float child_table_cellpadding_px = -1.0F;
    bool child_in_display_none = false;
    bool child_in_flex_or_grid_fc = false;
    bool child_in_size_container = false;
    uint32_t parent_inh_id = 0U;
    uint32_t child_inh_id = 0U;
    uint8_t cb_dir = 0U;
    uint8_t child_cb_dir = 0U;
    uint32_t sibling_index = 1U;
    uint32_t sibling_count = 1U;
    bool expanded = false;
};

struct IncrementalDomSigTable {
    const GravityDocument* doc = nullptr;
    uint64_t interaction_hash = 0ULL;
    std::vector<GravityNodeInteractionState> prev_interaction_states;
    bool include_style_in_sig = false;
    bool any_active_animation = false;
    std::vector<uint64_t> non_style_sig;
    std::vector<uint64_t> child_sig;
    std::vector<uint64_t> has_nonsubj_mask;
    std::vector<uint64_t> counter_op_sig;
    std::vector<GravityNodeId> prev_first_child;
    std::vector<GravityNodeId> prev_next_sibling;
};

namespace {
constexpr uint64_t kDomSigFnvOffset = 14695981039346656037ULL;
constexpr uint64_t kDomSigFnvPrime = 1099511628211ULL;

inline uint64_t dom_sig_mix_u64(uint64_t h, uint64_t v) noexcept {
    h ^= v;
    h *= kDomSigFnvPrime;
    return h;
}

uint64_t hash_interaction_states(const GravityCssResolveOptions& opts) noexcept {
    uint64_t h = kDomSigFnvOffset;
    h = dom_sig_mix_u64(h, static_cast<uint64_t>(opts.interaction_state_count));
    if (opts.interaction_states != nullptr) {
        for (size_t i = 0U; i < opts.interaction_state_count; ++i) {
            h = dom_sig_mix_u64(h, static_cast<uint64_t>(opts.interaction_states[i].node));
            h = dom_sig_mix_u64(h, static_cast<uint64_t>(opts.interaction_states[i].state_bits));
        }
    }
    return h;
}

inline uint64_t dom_sig_mix_bytes(uint64_t h, const char* data, size_t len) noexcept {
    h = dom_sig_mix_u64(h, static_cast<uint64_t>(len));
    if (data != nullptr) {
        for (size_t i = 0U; i < len; ++i) {
            h ^= static_cast<uint8_t>(data[i]);
            h *= kDomSigFnvPrime;
        }
    }
    return h;
}

uint64_t compute_node_non_style_sig(const GravityDocument* doc,
                                    GravityNodeId node,
                                    bool include_style = false) noexcept {
    uint64_t h = kDomSigFnvOffset;
    const GravityNodeKind k = gravity_dom_node_kind(doc, node);
    h = dom_sig_mix_u64(h, static_cast<uint64_t>(k));
    if (k != GRAVITY_NODE_ELEMENT) return h;
    h = dom_sig_mix_u64(h, static_cast<uint64_t>(gravity_dom_node_local_name(doc, node)));
    h = dom_sig_mix_u64(h, gravity_dom_is_top_layer(doc, node) ? 1ULL : 0ULL);
    h = dom_sig_mix_u64(h, gravity_dom_is_popover_open(doc, node) ? 1ULL : 0ULL);
    h = dom_sig_mix_u64(h, gravity_dom_is_custom_defined(doc, node) ? 1ULL : 0ULL);
    h = dom_sig_mix_u64(h, static_cast<uint64_t>(gravity_dom_media_state_flags(doc, node)));
    const size_t nattrs = gravity_dom_element_attr_count(doc, node);
    for (size_t ai = 0U; ai < nattrs; ++ai) {
        GravityAttrView av{};
        if (!gravity_dom_element_attr_at(doc, node, ai, &av)) continue;
        if (!include_style && av.ns == GRAVITY_NS_NONE && av.name == GRAVITY_ATOM_ATTR_STYLE) continue;
        h = dom_sig_mix_u64(h, static_cast<uint64_t>(av.ns));
        h = dom_sig_mix_u64(h, static_cast<uint64_t>(av.name));
        h = dom_sig_mix_bytes(h, av.name_str.data, av.name_str.length);
        h = dom_sig_mix_bytes(h, av.value.data, av.value.length);
    }
    return h;
}

uint64_t compute_node_child_sig(const GravityDocument* doc, GravityNodeId node) noexcept {
    uint64_t h = kDomSigFnvOffset;
    if (gravity_dom_node_kind(doc, node) == GRAVITY_NODE_ELEMENT) {
        h = dom_sig_mix_u64(h, static_cast<uint64_t>(gravity_dom_shadow_root(doc, node)));
    }
    for (GravityNodeId ch = gravity_dom_node_first_child(doc, node);
         ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_next_sibling(doc, ch)) {
        h = dom_sig_mix_u64(h, static_cast<uint64_t>(ch));
        const GravityNodeKind ck = gravity_dom_node_kind(doc, ch);
        h = dom_sig_mix_u64(h, static_cast<uint64_t>(ck));
        if (ck == GRAVITY_NODE_TEXT) {
            const GravityStrSpan sp = gravity_dom_node_text(doc, ch);
            h = dom_sig_mix_u64(h, sp.length > 0U ? 1ULL : 0ULL);
        }
    }
    return h;
}

bool is_dynamic_interactive_tag(const GravityDocument* doc, GravityNodeId node) noexcept {
    if (gravity_dom_node_kind(doc, node) != GRAVITY_NODE_ELEMENT) return false;
    const GravityStrSpan ts = gravity_dom_node_tag_name(doc, node);
    if (ts.data == nullptr || ts.length == 0U) return false;
    return gravity_str_eq_ascii_ci(ts, GravityStrSpan{"input", 5U}) ||
           gravity_str_eq_ascii_ci(ts, GravityStrSpan{"option", 6U}) ||
           gravity_str_eq_ascii_ci(ts, GravityStrSpan{"select", 6U}) ||
           gravity_str_eq_ascii_ci(ts, GravityStrSpan{"textarea", 8U}) ||
           gravity_str_eq_ascii_ci(ts, GravityStrSpan{"details", 7U}) ||
           gravity_str_eq_ascii_ci(ts, GravityStrSpan{"dialog", 6U}) ||
           gravity_str_eq_ascii_ci(ts, GravityStrSpan{"fieldset", 8U}) ||
           gravity_str_eq_ascii_ci(ts, GravityStrSpan{"button", 6U}) ||
           gravity_str_eq_ascii_ci(ts, GravityStrSpan{"style", 5U}) ||
           gravity_str_eq_ascii_ci(ts, GravityStrSpan{"link", 4U}) ||
           gravity_str_eq_ascii_ci(ts, GravityStrSpan{"base", 4U}) ||
           gravity_str_eq_ascii_ci(ts, GravityStrSpan{"slot", 4U});
}

struct InheritedExtSnapshot {
    static constexpr uint32_t kRgbaShiftR = 24U;
    static constexpr uint32_t kRgbaShiftG = 16U;
    static constexpr uint32_t kRgbaShiftB = 8U;
    static uint32_t pack_rgba(GravityCssColor c) noexcept {
        return (static_cast<uint32_t>(c.r) << kRgbaShiftR) |
               (static_cast<uint32_t>(c.g) << kRgbaShiftG) |
               (static_cast<uint32_t>(c.b) << kRgbaShiftB) |
               static_cast<uint32_t>(c.a);
    }

    float letter_spacing_px = 0.0F;
    float word_spacing_px = 0.0F;
    float font_style_oblique_deg = 0.0F;
    float text_size_adjust_pct = 0.0F;
    float loaded_font_ch_ratio = 0.0F;
    float line_height_number = -1.0F;
    float zoom = 1.0F;
    float effective_zoom = 1.0F;
    float text_stroke_width_px = 0.0F;
    float tab_size_value = 0.0F;
    float text_shadow_ox = 0.0F;
    float text_shadow_oy = 0.0F;
    float text_shadow_blur = 0.0F;
    float text_indent_value = 0.0F;
    float text_indent_percent = 0.0F;
    uint32_t text_fill_color_rgba = 0U;
    uint32_t text_stroke_color_rgba = 0U;
    uint32_t text_shadow_color_rgba = 0U;
    uint32_t accent_color_rgba = 0U;
    uint32_t svg_fill_rgba = 0U;
    uint8_t font_italic = 0U;
    uint8_t has_font_style_oblique = 0U;
    uint8_t has_font_style_oblique_angle = 0U;
    uint8_t text_size_adjust_mode = 0U;
    uint8_t unicode_bidi_override = 0U;
    uint8_t list_style_type = 0U;
    uint8_t list_style_inside = 0U;
    uint8_t writing_mode = 0U;
    uint8_t text_orientation = 0U;
    uint8_t text_wrap = 0U;
    uint8_t word_break_break_all = 0U;
    uint8_t text_transform = 0U;
    uint8_t color_scheme_flags = 0U;
    uint8_t container_type = 0U;
    uint8_t caption_side_bottom = 0U;
    uint8_t empty_cells_hide = 0U;
    uint8_t interpolate_size = 0U;
    uint8_t has_text_fill_color = 0U;
    uint8_t has_text_stroke_color = 0U;
    uint8_t word_break = 0U;
    uint8_t overflow_wrap = 0U;
    uint8_t hyphens = 0U;
    uint8_t text_align_last = 0U;
    uint8_t hanging_punctuation_flags = 0U;
    uint8_t white_space_collapse = 0U;
    uint8_t has_tab_size = 0U;
    uint8_t tab_size_is_px = 0U;
    uint8_t has_text_shadow = 0U;
    uint8_t text_indent_unit = 0U;
    uint8_t text_indent_hanging = 0U;
    uint8_t text_indent_each_line = 0U;
    uint8_t has_accent_color = 0U;
    uint8_t has_svg_fill = 0U;
    uint8_t content_visibility = 0U;
    uint8_t contain_flags = 0U;
    char font_family[GRAVITY_CSS_FONT_FAMILY_MAX]{};
    char position_anchor[GRAVITY_CSS_ANCHOR_NAME_MAX]{};

    static InheritedExtSnapshot capture(const GravityComputedStyleExt& e) noexcept {
        InheritedExtSnapshot s{};
        s.letter_spacing_px = e.letter_spacing_px;
        s.word_spacing_px = e.word_spacing_px;
        s.font_style_oblique_deg = e.font_style_oblique_deg;
        s.text_size_adjust_pct = e.text_size_adjust_pct;
        s.loaded_font_ch_ratio = e.loaded_font_ch_ratio;
        s.line_height_number = e.line_height_number;
        s.zoom = e.zoom;
        s.effective_zoom = e.effective_zoom;
        s.text_stroke_width_px = e.text_stroke_width_px;
        s.tab_size_value = e.tab_size_value;
        s.text_shadow_ox = e.text_shadow.offset_x_px;
        s.text_shadow_oy = e.text_shadow.offset_y_px;
        s.text_shadow_blur = e.text_shadow.blur_px;
        s.text_indent_value = e.text_indent.value;
        s.text_indent_percent = e.text_indent.percent;
        s.text_fill_color_rgba = pack_rgba(e.text_fill_color);
        s.text_stroke_color_rgba = pack_rgba(e.text_stroke_color);
        s.text_shadow_color_rgba = pack_rgba(e.text_shadow.color);
        s.accent_color_rgba = pack_rgba(e.accent_color);
        s.svg_fill_rgba = pack_rgba(e.svg_fill);
        s.font_italic = e.font_italic ? 1U : 0U;
        s.has_font_style_oblique = e.has_font_style_oblique ? 1U : 0U;
        s.has_font_style_oblique_angle = e.has_font_style_oblique_angle ? 1U : 0U;
        s.text_size_adjust_mode = e.text_size_adjust_mode;
        s.unicode_bidi_override = e.unicode_bidi_override ? 1U : 0U;
        s.list_style_type = static_cast<uint8_t>(e.list_style_type);
        s.list_style_inside = e.list_style_inside ? 1U : 0U;
        s.writing_mode = static_cast<uint8_t>(e.writing_mode);
        s.text_orientation = static_cast<uint8_t>(e.text_orientation);
        s.text_wrap = static_cast<uint8_t>(e.text_wrap);
        s.word_break_break_all = e.word_break_break_all ? 1U : 0U;
        s.text_transform = static_cast<uint8_t>(e.text_transform);
        s.color_scheme_flags = e.color_scheme_flags;
        s.container_type = static_cast<uint8_t>(e.container_type);
        s.caption_side_bottom = e.caption_side_bottom ? 1U : 0U;
        s.empty_cells_hide = e.empty_cells_hide ? 1U : 0U;
        s.interpolate_size = e.interpolate_size;
        s.has_text_fill_color = e.has_text_fill_color ? 1U : 0U;
        s.has_text_stroke_color = e.has_text_stroke_color ? 1U : 0U;
        s.word_break = static_cast<uint8_t>(e.word_break);
        s.overflow_wrap = static_cast<uint8_t>(e.overflow_wrap);
        s.hyphens = static_cast<uint8_t>(e.hyphens);
        s.text_align_last = static_cast<uint8_t>(e.text_align_last);
        s.hanging_punctuation_flags = e.hanging_punctuation_flags;
        s.white_space_collapse = static_cast<uint8_t>(e.white_space_collapse);
        s.has_tab_size = e.has_tab_size ? 1U : 0U;
        s.tab_size_is_px = e.tab_size_is_px ? 1U : 0U;
        s.has_text_shadow = e.text_shadow.has_shadow ? 1U : 0U;
        s.text_indent_unit = static_cast<uint8_t>(e.text_indent.unit);
        s.text_indent_hanging = e.text_indent_hanging ? 1U : 0U;
        s.text_indent_each_line = e.text_indent_each_line ? 1U : 0U;
        s.has_accent_color = e.has_accent_color ? 1U : 0U;
        s.has_svg_fill = e.has_svg_fill ? 1U : 0U;
        s.content_visibility = static_cast<uint8_t>(e.content_visibility);
        s.contain_flags = e.contain_flags;
        std::memcpy(s.font_family, e.font_family, sizeof(s.font_family));
        std::memcpy(s.position_anchor, e.position_anchor, sizeof(s.position_anchor));
        return s;
    }

    bool equals(const InheritedExtSnapshot& o) const noexcept {
        return letter_spacing_px == o.letter_spacing_px &&
               word_spacing_px == o.word_spacing_px &&
               font_style_oblique_deg == o.font_style_oblique_deg &&
               text_size_adjust_pct == o.text_size_adjust_pct &&
               loaded_font_ch_ratio == o.loaded_font_ch_ratio &&
               line_height_number == o.line_height_number &&
               zoom == o.zoom && effective_zoom == o.effective_zoom &&
               text_stroke_width_px == o.text_stroke_width_px &&
               tab_size_value == o.tab_size_value &&
               text_shadow_ox == o.text_shadow_ox &&
               text_shadow_oy == o.text_shadow_oy &&
               text_shadow_blur == o.text_shadow_blur &&
               text_indent_value == o.text_indent_value &&
               text_indent_percent == o.text_indent_percent &&
               text_fill_color_rgba == o.text_fill_color_rgba &&
               text_stroke_color_rgba == o.text_stroke_color_rgba &&
               text_shadow_color_rgba == o.text_shadow_color_rgba &&
               accent_color_rgba == o.accent_color_rgba &&
               svg_fill_rgba == o.svg_fill_rgba &&
               font_italic == o.font_italic &&
               has_font_style_oblique == o.has_font_style_oblique &&
               has_font_style_oblique_angle == o.has_font_style_oblique_angle &&
               text_size_adjust_mode == o.text_size_adjust_mode &&
               unicode_bidi_override == o.unicode_bidi_override &&
               list_style_type == o.list_style_type &&
               list_style_inside == o.list_style_inside &&
               writing_mode == o.writing_mode &&
               text_orientation == o.text_orientation &&
               text_wrap == o.text_wrap &&
               word_break_break_all == o.word_break_break_all &&
               text_transform == o.text_transform &&
               color_scheme_flags == o.color_scheme_flags &&
               container_type == o.container_type &&
               caption_side_bottom == o.caption_side_bottom &&
               empty_cells_hide == o.empty_cells_hide &&
               interpolate_size == o.interpolate_size &&
               has_text_fill_color == o.has_text_fill_color &&
               has_text_stroke_color == o.has_text_stroke_color &&
               word_break == o.word_break &&
               overflow_wrap == o.overflow_wrap &&
               hyphens == o.hyphens &&
               text_align_last == o.text_align_last &&
               hanging_punctuation_flags == o.hanging_punctuation_flags &&
               white_space_collapse == o.white_space_collapse &&
               has_tab_size == o.has_tab_size &&
               tab_size_is_px == o.tab_size_is_px &&
               has_text_shadow == o.has_text_shadow &&
               text_indent_unit == o.text_indent_unit &&
               text_indent_hanging == o.text_indent_hanging &&
               text_indent_each_line == o.text_indent_each_line &&
               has_accent_color == o.has_accent_color &&
               has_svg_fill == o.has_svg_fill &&
               content_visibility == o.content_visibility &&
               contain_flags == o.contain_flags &&
               std::memcmp(font_family, o.font_family, sizeof(font_family)) == 0 &&
               std::memcmp(position_anchor, o.position_anchor, sizeof(position_anchor)) == 0;
    }
};

bool inherited_style_unchanged(const GravityComputedStyle& a,
                               const GravityComputedStyle& b) noexcept {
    return a.display == b.display &&
           a.visibility == b.visibility &&
           a.color.r == b.color.r && a.color.g == b.color.g &&
           a.color.b == b.color.b && a.color.a == b.color.a &&
           a.direction == b.direction &&
           a.border_collapse == b.border_collapse &&
           a.border_spacing_x_px == b.border_spacing_x_px &&
           a.border_spacing_y_px == b.border_spacing_y_px &&
           a.font_size_px == b.font_size_px &&
           a.line_height_px == b.line_height_px &&
           a.font_weight == b.font_weight &&
           a.text_align == b.text_align &&
           a.white_space == b.white_space;
}

std::mutex& dom_sig_registry_mutex() noexcept {
    static std::mutex m;
    return m;
}

std::unordered_map<const GravityStyleTree*, std::shared_ptr<IncrementalDomSigTable>>&
dom_sig_registry() {
    static std::unordered_map<const GravityStyleTree*, std::shared_ptr<IncrementalDomSigTable>> reg;
    return reg;
}

void store_dom_sig_table(const GravityStyleTree* tree,
                         std::shared_ptr<IncrementalDomSigTable> tbl) {
    if (tree == nullptr) return;
    std::lock_guard<std::mutex> lk(dom_sig_registry_mutex());
    if (tbl) dom_sig_registry()[tree] = std::move(tbl);
    else dom_sig_registry().erase(tree);
}

std::shared_ptr<IncrementalDomSigTable> lookup_dom_sig_table(const GravityStyleTree* tree) {
    if (tree == nullptr) return nullptr;
    std::lock_guard<std::mutex> lk(dom_sig_registry_mutex());
    auto& reg = dom_sig_registry();
    const auto it = reg.find(tree);
    return (it != reg.end()) ? it->second : nullptr;
}

void erase_dom_sig_table(const GravityStyleTree* tree) {
    if (tree == nullptr) return;
    std::lock_guard<std::mutex> lk(dom_sig_registry_mutex());
    dom_sig_registry().erase(tree);
}

} /* namespace */

void resolve_node_iterative(const GravityDocument* doc,
                            GravityNodeId root_node,
                            const GravityComputedStyle& initial_style,
                            const GravityComputedStyleExt& initial_ext,
                            const GlobalLayerRegistry& layer_reg,
                            const PropertyRuleMap& prop_rules,
                            CounterTable& counters,
                            std::vector<std::string>& root_scope_created,
                            const std::vector<const GravityCssStylesheet*>& sheets,
                            const std::vector<GravityNodeId>& sheet_scopes,
                            const std::unordered_map<GravityNodeId, GravityCssContainerSizeEntry>* container_sizes,
                            const GravityCssResolveOptions& opts,
                            GravityStyleTree* out_tree,
                            std::unordered_map<GravityNodeId, SharedVarMap>& slot_var_map,
                            HasEvalCache* has_cache,
                            const CombinedSheetRuleIndex* prebuilt_combined_idx = nullptr,
                            IncrementalDomSigTable* out_sig_table = nullptr,
                            bool ext_preinitialized = false) {
    if (doc == nullptr || root_node == GRAVITY_NODE_INVALID) return;
    /* Compute document effective <base href> once per style pass instead of per element. */
    std::string doc_base_url;
    if (opts.base_url.data != nullptr && opts.base_url.length > 0U) {
        doc_base_url.assign(opts.base_url.data, opts.base_url.length);
    }
    {
        std::vector<GravityNodeId> b_stk{gravity_document_root(doc)};
        while (!b_stk.empty()) {
            const GravityNodeId bn = b_stk.back();
            b_stk.pop_back();
            if (bn == GRAVITY_NODE_INVALID) continue;
            if (gravity_dom_node_kind(doc, bn) == GRAVITY_NODE_ELEMENT &&
                gravity_dom_node_local_name(doc, bn) == GRAVITY_ATOM_BASE) {
                GravityStrSpan bh{};
                if (gravity_dom_element_get_attr(doc, bn, GRAVITY_ATOM_ATTR_HREF, &bh) &&
                    bh.data != nullptr && bh.length > 0U) {
                    const std::string_view bv(bh.data, bh.length);
                    const std::string cand =
                        doc_base_url.empty() ? std::string(bv) : resolve_css_relative_url(doc_base_url, bv);
                    if (cand.find("://") != std::string::npos &&
                        cand.find('{') == std::string::npos &&
                        cand.find('}') == std::string::npos) {
                        doc_base_url = cand;
                    }
                }
                break;
            }
            for (GravityNodeId ch = gravity_dom_node_last_child(doc, bn);
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_prev_sibling(doc, ch)) {
                b_stk.push_back(ch);
            }
        }
    }
    if (out_tree != nullptr) out_tree->cached_doc_base_url = doc_base_url;
    CombinedSheetRuleIndex local_combined_idx;
    const CombinedSheetRuleIndex* active_combined_idx = prebuilt_combined_idx;
    if (active_combined_idx == nullptr || !active_combined_idx->matches_media_opts(opts)) {
        local_combined_idx.build(sheets, opts);
        active_combined_idx = &local_combined_idx;
    }
    std::vector<uint64_t> scratch_refs;
    std::string scratch_key;
    ElemMatchKeys scratch_elem_keys;
    PropMap scratch_prop_map;
    auto scratch_pseudo_ext = std::make_unique<GravityComputedStyleExt>();
    bool any_sheet_has_kf = false;
    if (active_combined_idx != nullptr && active_combined_idx->built) {
        any_sheet_has_kf = active_combined_idx->any_sheet_has_keyframes;
    } else {
        for (const GravityCssStylesheet* sh : sheets) {
            if (sh != nullptr && !sh->keyframes.empty()) {
                any_sheet_has_kf = true;
                break;
            }
        }
    }
    if (out_sig_table != nullptr && out_tree != nullptr) {
        out_sig_table->doc = doc;
        out_sig_table->include_style_in_sig =
            (active_combined_idx != nullptr && active_combined_idx->has_style_attr_selector);
        out_sig_table->any_active_animation = false;
        out_sig_table->non_style_sig.assign(out_tree->styles.size(), 0ULL);
        out_sig_table->child_sig.assign(out_tree->styles.size(), 0ULL);
        if (active_combined_idx != nullptr && !active_combined_idx->non_subj_has_checks.empty()) {
            out_sig_table->has_nonsubj_mask.assign(out_tree->styles.size(), 0ULL);
        } else {
            out_sig_table->has_nonsubj_mask.clear();
        }
        out_sig_table->counter_op_sig.assign(out_tree->styles.size(), 0ULL);
        out_sig_table->prev_first_child.assign(out_tree->styles.size(), GRAVITY_NODE_INVALID);
        out_sig_table->prev_next_sibling.assign(out_tree->styles.size(), GRAVITY_NODE_INVALID);
    }
    const std::string_view iter_target_frag(
        opts.target_fragment.data != nullptr ? opts.target_fragment.data : "",
        opts.target_fragment.length);

    constexpr size_t kMinElemsForParallelMatch = 512U;
    constexpr size_t kMaxCascadeMatchThreads = 8U;
    constexpr size_t kStyleShareCacheMaxEntries = 2048U;
    constexpr size_t kWorkItemsInitDivisor = 2U;
    constexpr size_t kWorkItemsInitPad = 16U;
    constexpr size_t kBloomWalkInitCap = 256U;
    constexpr size_t kWorkerRefsInitCap = 128U;
    constexpr size_t kInhInternInitCap = 256U;
    constexpr size_t kStyleShareInitCap = 512U;
    constexpr uint64_t kStyleShareFnvOffset = 14695981039346656037ULL;
    constexpr uint64_t kStyleShareFnvPrime = 1099511628211ULL;

    std::vector<ParallelNodeMatchEntry> parallel_matches;
    const bool use_parallel_match =
        (out_tree != nullptr && active_combined_idx != nullptr && active_combined_idx->built &&
         container_sizes == nullptr && !active_combined_idx->has_scope_rule &&
         !out_tree->has_container_queries && out_tree->styles.size() >= kMinElemsForParallelMatch);
    if (use_parallel_match) {
        struct PreMatchWorkItem {
            GravityNodeId node = GRAVITY_NODE_INVALID;
            uint64_t parent_bloom = 0ULL;
            uint64_t self_bloom = 0ULL;
        };
        std::vector<PreMatchWorkItem> work_items;
        work_items.reserve(out_tree->styles.size() / kWorkItemsInitDivisor + kWorkItemsInitPad);
        const GravityNodeId doc_root_pm = gravity_document_root(doc);
        {
            struct BloomWalk {
                GravityNodeId node = GRAVITY_NODE_INVALID;
                uint64_t parent_bloom = 0ULL;
            };
            std::vector<BloomWalk> bstk;
            bstk.reserve(kBloomWalkInitCap);
            bstk.push_back(BloomWalk{root_node, 0ULL});
            std::string bk_buf;
            while (!bstk.empty()) {
                const BloomWalk bw = bstk.back();
                bstk.pop_back();
                const GravityNodeKind nk = gravity_dom_node_kind(doc, bw.node);
                if (nk == GRAVITY_NODE_SHADOW_ROOT) continue;
                uint64_t next_bloom = bw.parent_bloom;
                if (nk == GRAVITY_NODE_ELEMENT) {
                    const GravityStrSpan tsp = gravity_dom_node_tag_name(doc, bw.node);
                    if (tsp.data != nullptr && tsp.length > 0U) {
                        bloom_add_string(next_bloom, ascii_lower(std::string_view(tsp.data, tsp.length)));
                    }
                    GravityStrSpan id_sp{};
                    if (gravity_dom_element_get_attr(doc, bw.node, GRAVITY_ATOM_ATTR_ID, &id_sp) &&
                        id_sp.data != nullptr && id_sp.length > 0U) {
                        bk_buf.clear();
                        bk_buf.push_back('#');
                        bk_buf.append(id_sp.data, id_sp.length);
                        bloom_add_string(next_bloom, bk_buf);
                    }
                    GravityStrSpan cls_sp{};
                    if (gravity_dom_element_get_attr(doc, bw.node, GRAVITY_ATOM_ATTR_CLASS, &cls_sp) &&
                        cls_sp.data != nullptr && cls_sp.length > 0U) {
                        const std::string_view csv(cls_sp.data, cls_sp.length);
                        size_t p = 0U;
                        while (p < csv.size()) {
                            while (p < csv.size() &&
                                   (csv[p] == ' ' || csv[p] == '\t' || csv[p] == '\n' ||
                                    csv[p] == '\r' || csv[p] == '\f')) {
                                ++p;
                            }
                            const size_t s = p;
                            while (p < csv.size() &&
                                   csv[p] != ' ' && csv[p] != '\t' && csv[p] != '\n' &&
                                   csv[p] != '\r' && csv[p] != '\f') {
                                ++p;
                            }
                            if (p > s) {
                                bk_buf.clear();
                                bk_buf.push_back('.');
                                bk_buf.append(csv.data() + s, p - s);
                                bloom_add_string(next_bloom, bk_buf);
                            }
                        }
                    }
                    work_items.push_back(PreMatchWorkItem{bw.node, bw.parent_bloom, next_bloom});
                }
                for (GravityNodeId ch = gravity_dom_node_last_child(doc, bw.node);
                     ch != GRAVITY_NODE_INVALID;
                     ch = gravity_dom_node_prev_sibling(doc, ch)) {
                    bstk.push_back(BloomWalk{ch, next_bloom});
                }
            }
        }
        if (work_items.size() >= kMinElemsForParallelMatch) {
            parallel_matches.resize(out_tree->styles.size());
            const uint32_t active_pm = out_tree->active_pseudo_mask;
            const bool need_sig = (out_sig_table != nullptr);
            const bool inc_style_sig = (out_sig_table != nullptr && out_sig_table->include_style_in_sig);
            const bool need_has_mask =
                (out_sig_table != nullptr && !out_sig_table->has_nonsubj_mask.empty());
            const bool media_ok = active_combined_idx->media_filtered;
            const bool check_share = prop_rules.empty();
            static constexpr std::array<PseudoElementKind, 9U> kPreMatchPseudos = {
                PseudoElementKind::Before,
                PseudoElementKind::After,
                PseudoElementKind::Marker,
                PseudoElementKind::Placeholder,
                PseudoElementKind::FileSelectorButton,
                PseudoElementKind::DetailsContent,
                PseudoElementKind::FirstLine,
                PseudoElementKind::FirstLetter,
                PseudoElementKind::Backdrop,
            };
            auto is_pre_pseudo_nonbox_prop = [](std::string_view p) noexcept -> bool {
                return p == "content" || p == "background" || p == "background-size" ||
                       p == "background-image" || p == "font" || p == "font-family" ||
                       p == "mask" || p == "mask-image" || p == "text-transform" || p == "all";
            };

            auto is_shareable_html_tag = [](std::string_view t) noexcept -> bool {
                return t == "a" || t == "span" || t == "div" || t == "p" || t == "li" ||
                       t == "i" || t == "b" || t == "em" || t == "strong" || t == "small" ||
                       t == "sup" || t == "sub" || t == "cite" || t == "code" || t == "abbr" ||
                       t == "kbd" || t == "samp" || t == "var" || t == "mark" || t == "q" ||
                       t == "s" || t == "u" || t == "dd" || t == "dt" || t == "td" || t == "tr" ||
                       t == "tbody" || t == "thead" || t == "tfoot" || t == "ol" || t == "label" ||
                       t == "h1" || t == "h2" || t == "h3" || t == "h4" || t == "h5" || t == "h6" ||
                       t == "section" || t == "article" || t == "nav" || t == "aside" ||
                       t == "header" || t == "footer" || t == "main" || t == "figure" ||
                       t == "figcaption" || t == "ul" || t == "dl" || t == "bdi" || t == "dfn" ||
                       t == "time" || t == "ins" || t == "del" || t == "pre" || t == "blockquote";
            };
            auto is_non_presentational_attr = [](const GravityAttrView& av) noexcept -> bool {
                if (av.ns != GRAVITY_NS_NONE) return false;
                if (av.name == GRAVITY_ATOM_ATTR_CLASS || av.name == GRAVITY_ATOM_ATTR_ID ||
                    av.name == GRAVITY_ATOM_ATTR_HREF || av.name == GRAVITY_ATOM_ATTR_REL ||
                    av.name == GRAVITY_ATOM_ATTR_NAME) {
                    return true;
                }
                if (av.name_str.data == nullptr || av.name_str.length == 0U) return false;
                const std::string_view an(av.name_str.data, av.name_str.length);
                if (an.size() >= 5U &&
                    (gravity_str_eq_ascii_ci(GravityStrSpan{an.data(), 5U}, GravityStrSpan{"data-", 5U}) ||
                     gravity_str_eq_ascii_ci(GravityStrSpan{an.data(), 5U}, GravityStrSpan{"aria-", 5U}))) {
                    return true;
                }
                return gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"title", 5U}) ||
                       gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"lang", 4U}) ||
                       gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"for", 3U}) ||
                       gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"target", 6U}) ||
                       gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"role", 4U}) ||
                       gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"tabindex", 8U}) ||
                       gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"typeof", 6U}) ||
                       gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"property", 8U}) ||
                       gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"about", 5U}) ||
                       gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"resource", 8U}) ||
                       gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"rev", 3U}) ||
                       gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"accesskey", 9U}) ||
                       gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"cite", 4U}) ||
                       gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"datetime", 8U}) ||
                       gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"download", 8U}) ||
                       gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"hreflang", 8U}) ||
                       gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"referrerpolicy", 14U}) ||
                       gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"itemprop", 8U}) ||
                       gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"itemscope", 9U}) ||
                       gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"itemtype", 8U});
            };

            const uint8_t req_share_flag_mask =
                active_combined_idx->any_var_has_dynamic_fn
                    ? static_cast<uint8_t>(CombinedSheetRuleIndex::kRuleShareFlagUnshareable |
                                           CombinedSheetRuleIndex::kRuleShareFlagUsesVar)
                    : CombinedSheetRuleIndex::kRuleShareFlagUnshareable;

            auto worker_fn = [&](size_t beg, size_t end) {
                HasEvalCache local_has;
                ElemMatchKeys local_keys;
                std::vector<uint64_t> local_refs;
                local_refs.reserve(kWorkerRefsInitCap);
                for (size_t wi = beg; wi < end; ++wi) {
                    const PreMatchWorkItem& item = work_items[wi];
                    const GravityNodeId nid = item.node;
                    if (nid >= parallel_matches.size()) continue;
                    ParallelNodeMatchEntry& out_e = parallel_matches[nid];
                    out_e.self_bloom = item.self_bloom;
                    local_keys.extract(doc, nid, active_combined_idx->has_attr_buckets);
                    active_combined_idx->collect_with_keys(local_keys, local_refs, item.parent_bloom, true);
                    bool all_rules_shareable = true;
                    for (const uint64_t packed : local_refs) {
                        const uint32_t si = static_cast<uint32_t>(packed >> 32U);
                        const uint32_t ri = static_cast<uint32_t>(packed & 0xFFFFFFFFULL);
                        if (si >= sheets.size()) continue;
                        const GravityCssStylesheet* sheet = sheets[si];
                        if (sheet == nullptr || ri >= sheet->rules.size()) continue;
                        const GravityNodeId sh_scope =
                            (si < sheet_scopes.size()) ? sheet_scopes[si] : GRAVITY_NODE_INVALID;
                        GravityCssSpecificity bspec{};
                        bool bvis = false;
                        bool bpart = false;
                        GravityNodeId bph = GRAVITY_NODE_INVALID;
                        uint32_t sprox = UINT32_MAX;
                        if (match_style_rule_on_node(
                                sheet->rules[ri], doc, nid, item.parent_bloom,
                                PseudoElementKind::None, opts, iter_target_frag, out_tree,
                                nullptr, bspec, bvis, sprox, sh_scope, &local_has, &bpart, &bph,
                                &prop_rules, media_ok, &local_keys)) {
                            out_e.primary.push_back(
                                PreMatchedPrimaryRule{si, ri, bspec, sprox, bvis, bpart, bph});
                            if (all_rules_shareable &&
                                (si >= active_combined_idx->rule_unshareable.size() ||
                                 ri >= active_combined_idx->rule_unshareable[si].size() ||
                                 (active_combined_idx->rule_unshareable[si][ri] & req_share_flag_mask) != 0U)) {
                                all_rules_shareable = false;
                            }
                        }
                    }

                    uint32_t pmask = 0U;
                    for (const PseudoElementKind pk : kPreMatchPseudos) {
                        const uint32_t pbit = 1U << static_cast<uint32_t>(pk);
                        if ((active_pm & pbit) == 0U) continue;
                        if (!active_combined_idx->has_any_pseudo_candidate(
                                pk, local_keys, item.parent_bloom, true)) {
                            continue;
                        }
                        active_combined_idx->collect_pseudo_with_keys(
                            pk, local_keys, local_refs, item.parent_bloom, true);
                        const bool is_ba = (pk == PseudoElementKind::Before || pk == PseudoElementKind::After);
                        for (const uint64_t packed : local_refs) {
                            const uint32_t si = static_cast<uint32_t>(packed >> 32U);
                            const uint32_t ri = static_cast<uint32_t>(packed & 0xFFFFFFFFULL);
                            if (si >= sheets.size()) continue;
                            const GravityCssStylesheet* sheet = sheets[si];
                            if (sheet == nullptr || ri >= sheet->rules.size()) continue;
                            const StyleRule& prule = sheet->rules[ri];
                            if (prule.is_starting_style) continue;
                            if (is_ba) {
                                bool has_rel = false;
                                for (const Declaration& d : prule.declarations) {
                                    if (is_pre_pseudo_nonbox_prop(d.name_lower)) {
                                        has_rel = true;
                                        break;
                                    }
                                }
                                if (!has_rel) continue;
                            }
                            const GravityNodeId sh_scope =
                                (si < sheet_scopes.size()) ? sheet_scopes[si] : GRAVITY_NODE_INVALID;
                            GravityCssSpecificity bspec{};
                            bool bvis = false;
                            uint32_t sprox = UINT32_MAX;
                            if (match_style_rule_on_node(
                                    prule, doc, nid, item.parent_bloom, pk, opts, iter_target_frag,
                                    out_tree, nullptr, bspec, bvis, sprox, sh_scope, &local_has,
                                    nullptr, nullptr, nullptr, media_ok, &local_keys)) {
                                pmask |= pbit;
                                break;
                            }
                        }
                    }
                    if ((pmask & (1U << static_cast<uint32_t>(PseudoElementKind::Before))) != 0U &&
                        (active_pm & (1U << static_cast<uint32_t>(PseudoElementKind::BeforeMarker))) != 0U) {
                        pmask |= (1U << static_cast<uint32_t>(PseudoElementKind::BeforeMarker));
                    }
                    if ((pmask & (1U << static_cast<uint32_t>(PseudoElementKind::After))) != 0U &&
                        (active_pm & (1U << static_cast<uint32_t>(PseudoElementKind::AfterMarker))) != 0U) {
                        pmask |= (1U << static_cast<uint32_t>(PseudoElementKind::AfterMarker));
                    }
                    out_e.pseudo_hit_mask = pmask;

                    bool elig = check_share && all_rules_shareable &&
                                (pmask == 0U) &&
                                gravity_dom_node_namespace(doc, nid) == GRAVITY_NS_HTML &&
                                gravity_dom_node_parent(doc, nid) != doc_root_pm &&
                                gravity_dom_shadow_root(doc, nid) == GRAVITY_NODE_INVALID &&
                                !gravity_dom_is_top_layer(doc, nid) &&
                                !gravity_dom_is_popover_open(doc, nid) &&
                                is_shareable_html_tag(local_keys.tag_lower);
                    if (elig) {
                        const size_t nac = gravity_dom_element_attr_count(doc, nid);
                        for (size_t ai = 0U; ai < nac; ++ai) {
                            GravityAttrView av{};
                            if (!gravity_dom_element_attr_at(doc, nid, ai, &av) ||
                                !is_non_presentational_attr(av)) {
                                elig = false;
                                break;
                            }
                        }
                    }
                    out_e.share_eligible = elig;

                    if (need_sig) {
                        out_e.non_style_sig = compute_node_non_style_sig(doc, nid, inc_style_sig);
                        out_e.child_sig = compute_node_child_sig(doc, nid);
                        if (need_has_mask) {
                            out_e.has_nonsubj_mask = active_combined_idx->eval_non_subj_has_mask(
                                doc, nid, item.parent_bloom, opts, iter_target_frag, &local_has,
                                local_keys);
                        }
                    }
                    out_e.ready = true;
                }
            };

            const size_t hw = std::max<size_t>(1U, static_cast<size_t>(std::thread::hardware_concurrency()));
            const size_t n_threads = std::min<size_t>(kMaxCascadeMatchThreads, hw);
            if (n_threads <= 1U) {
                worker_fn(0U, work_items.size());
            } else {
                std::vector<std::thread> threads;
                threads.reserve(n_threads - 1U);
                const size_t total_w = work_items.size();
                for (size_t ti = 1U; ti < n_threads; ++ti) {
                    const size_t beg = (total_w * ti) / n_threads;
                    const size_t end = (total_w * (ti + 1U)) / n_threads;
                    threads.emplace_back(worker_fn, beg, end);
                }
                worker_fn(0U, total_w / n_threads);
                for (std::thread& th : threads) th.join();
            }
        }
    }

    constexpr uint32_t kCtxShiftTableRules = 1U;
    constexpr uint32_t kCtxBitDisplayNone = 1U << 5U;
    constexpr uint32_t kCtxBitFlexOrGrid = 1U << 6U;
    constexpr uint32_t kCtxBitSizeContainer = 1U << 7U;
    struct InheritedStateKey {
        uint8_t visibility = 0U;
        uint8_t direction = 0U;
        uint8_t border_collapse = 0U;
        uint8_t text_align = 0U;
        uint8_t white_space = 0U;
        uint8_t cb_dir = 0U;
        uint8_t parent_display = 0U;
        uint8_t parent_position = 0U;
        uint8_t parent_flex_dir = 0U;
        uint16_t font_weight = 0U;
        uint32_t color_rgba = 0U;
        uint32_t font_size_bits = 0U;
        uint32_t line_height_bits = 0U;
        uint32_t border_sp_x_bits = 0U;
        uint32_t border_sp_y_bits = 0U;
        uint32_t ctx_bits = 0U;
        uint32_t root_font_bits = 0U;
        uint32_t cellpad_bits = 0U;
        uintptr_t vars_ptr = 0U;
        uintptr_t areas_ptr = 0U;
        InheritedExtSnapshot ext_snap{};
        bool operator==(const InheritedStateKey& o) const noexcept {
            return visibility == o.visibility && direction == o.direction &&
                   border_collapse == o.border_collapse && text_align == o.text_align &&
                   white_space == o.white_space && cb_dir == o.cb_dir &&
                   parent_display == o.parent_display && parent_position == o.parent_position &&
                   parent_flex_dir == o.parent_flex_dir &&
                   font_weight == o.font_weight && color_rgba == o.color_rgba &&
                   font_size_bits == o.font_size_bits && line_height_bits == o.line_height_bits &&
                   border_sp_x_bits == o.border_sp_x_bits && border_sp_y_bits == o.border_sp_y_bits &&
                   ctx_bits == o.ctx_bits && root_font_bits == o.root_font_bits &&
                   cellpad_bits == o.cellpad_bits && vars_ptr == o.vars_ptr &&
                   areas_ptr == o.areas_ptr && ext_snap.equals(o.ext_snap);
        }
    };
    struct InheritedStateKeyHash {
        size_t operator()(const InheritedStateKey& k) const noexcept {
            uint64_t h = kStyleShareFnvOffset;
            auto mix = [&](uint64_t v) noexcept { h ^= v; h *= kStyleShareFnvPrime; };
            mix((static_cast<uint64_t>(k.color_rgba) << 32U) |
                (static_cast<uint64_t>(k.font_weight) << 16U) |
                (static_cast<uint64_t>(k.visibility) << 8U) |
                (static_cast<uint64_t>(k.direction) << 4U) |
                (static_cast<uint64_t>(k.cb_dir) << 2U) | k.border_collapse);
            mix((static_cast<uint64_t>(k.font_size_bits) << 32U) | k.line_height_bits);
            mix((static_cast<uint64_t>(k.ctx_bits) << 32U) | k.root_font_bits);
            mix((static_cast<uint64_t>(k.text_align) << 24U) | (static_cast<uint64_t>(k.white_space) << 16U) |
                (static_cast<uint64_t>(k.ext_snap.writing_mode) << 8U) | k.ext_snap.font_italic);
            mix((static_cast<uint64_t>(k.parent_display) << 16U) |
                (static_cast<uint64_t>(k.parent_position) << 8U) |
                static_cast<uint64_t>(k.parent_flex_dir));
            mix((static_cast<uint64_t>(k.ext_snap.word_break) << 24U) |
                (static_cast<uint64_t>(k.ext_snap.overflow_wrap) << 16U) |
                (static_cast<uint64_t>(k.ext_snap.has_text_shadow) << 8U) |
                static_cast<uint64_t>(k.ext_snap.text_indent_unit));
            mix(static_cast<uint64_t>(k.vars_ptr));
            mix(static_cast<uint64_t>(k.areas_ptr));
            const void* fnul = std::memchr(k.ext_snap.font_family, '\0', sizeof(k.ext_snap.font_family));
            const size_t flen = (fnul != nullptr)
                                    ? static_cast<size_t>(static_cast<const char*>(fnul) - k.ext_snap.font_family)
                                    : sizeof(k.ext_snap.font_family);
            for (size_t i = 0U; i < flen; ++i) mix(static_cast<uint8_t>(k.ext_snap.font_family[i]));
            return static_cast<size_t>(h);
        }
    };
    std::unordered_map<InheritedStateKey, uint32_t, InheritedStateKeyHash> inh_intern;
    /* Pin shared_ptr instances whose raw addresses are keyed in inh_intern to prevent ABA reuse. */
    std::vector<SharedVarMap> pinned_var_maps;
    std::vector<SharedGridAreaMap> pinned_grid_maps;
    if (!parallel_matches.empty()) inh_intern.reserve(kInhInternInitCap);
    uint32_t next_inh_id = 1U;
    auto intern_child_inh_id = [&](GravityNodeId nid, const ResolveStackFrame& rf) -> uint32_t {
        if (parallel_matches.empty() || out_tree == nullptr || nid >= out_tree->styles.size()) return 0U;
        const GravityComputedStyle& st = out_tree->styles[nid];
        if (st.display == GRAVITY_DISPLAY_GRID || st.display == GRAVITY_DISPLAY_INLINE_GRID) return 0U;
        /* Size containers can have distinct dimensions (cqw/cqh); isolate per container ancestor. */
        if (rf.child_in_size_container) return next_inh_id++;
        if (const auto xit = out_tree->extra_css_values.find(nid); xit != out_tree->extra_css_values.end()) {
            const auto& xv = xit->second;
            if (xv.has_tab_size || xv.has_letter_spacing || xv.has_word_spacing ||
                xv.orphans != kDefaultOrphansWidows || xv.widows != kDefaultOrphansWidows ||
                xv.has_image_resolution || !xv.extra_inh_props.empty()) {
                return next_inh_id++;
            }
        }
        InheritedStateKey ik{};
        ik.visibility = static_cast<uint8_t>(st.visibility);
        ik.direction = static_cast<uint8_t>(st.direction);
        ik.border_collapse = static_cast<uint8_t>(st.border_collapse);
        ik.text_align = static_cast<uint8_t>(st.text_align);
        ik.white_space = static_cast<uint8_t>(st.white_space);
        ik.cb_dir = rf.child_cb_dir;
        ik.parent_display = static_cast<uint8_t>(st.display);
        ik.parent_position = static_cast<uint8_t>(st.position);
        ik.parent_flex_dir = static_cast<uint8_t>(st.flex_direction);
        ik.font_weight = st.font_weight;
        ik.color_rgba = InheritedExtSnapshot::pack_rgba(st.color);
        std::memcpy(&ik.font_size_bits, &st.font_size_px, sizeof(uint32_t));
        std::memcpy(&ik.line_height_bits, &st.line_height_px, sizeof(uint32_t));
        std::memcpy(&ik.border_sp_x_bits, &st.border_spacing_x_px, sizeof(uint32_t));
        std::memcpy(&ik.border_sp_y_bits, &st.border_spacing_y_px, sizeof(uint32_t));
        ik.ctx_bits =
            (rf.child_in_html_border_table ? 1U : 0U) |
            (static_cast<uint32_t>(rf.child_table_rules) << kCtxShiftTableRules) |
            (rf.child_in_display_none ? kCtxBitDisplayNone : 0U) |
            (rf.child_in_flex_or_grid_fc ? kCtxBitFlexOrGrid : 0U) |
            (rf.child_in_size_container ? kCtxBitSizeContainer : 0U);
        std::memcpy(&ik.root_font_bits, &rf.child_root_font_px, sizeof(uint32_t));
        std::memcpy(&ik.cellpad_bits, &rf.child_table_cellpadding_px, sizeof(uint32_t));
        ik.vars_ptr = reinterpret_cast<uintptr_t>(rf.node_vars.get());
        ik.areas_ptr = reinterpret_cast<uintptr_t>(rf.own_grid_areas.get());
        ik.ext_snap = InheritedExtSnapshot::capture(out_tree->ext_styles[nid]);
        if (const auto it = inh_intern.find(ik); it != inh_intern.end()) {
            return it->second;
        }
        const uint32_t id = next_inh_id++;
        if (inh_intern.size() < kStyleShareCacheMaxEntries) {
            if (rf.node_vars) pinned_var_maps.push_back(rf.node_vars);
            if (rf.own_grid_areas) pinned_grid_maps.push_back(rf.own_grid_areas);
            inh_intern.emplace(std::move(ik), id);
        }
        return id;
    };

    struct StyleShareKey {
        uint32_t parent_inh_id = 0U;
        uint32_t local_name = 0U;
        std::vector<uint64_t> rule_sigs;
        bool operator==(const StyleShareKey& o) const noexcept {
            return parent_inh_id == o.parent_inh_id &&
                   local_name == o.local_name &&
                   rule_sigs == o.rule_sigs;
        }
    };
    struct StyleShareKeyHash {
        size_t operator()(const StyleShareKey& k) const noexcept {
            uint64_t h = kStyleShareFnvOffset;
            auto mix = [&](uint64_t v) noexcept {
                h ^= v;
                h *= kStyleShareFnvPrime;
            };
            mix((static_cast<uint64_t>(k.parent_inh_id) << 32U) | k.local_name);
            for (const uint64_t rs : k.rule_sigs) mix(rs);
            return static_cast<size_t>(h);
        }
    };
    struct StyleShareEntry {
        GravityNodeId tmpl_node = GRAVITY_NODE_INVALID;
        uint32_t child_inh_id = 0U;
        uint8_t child_cb_dir = 0U;
        uint16_t side_mask = 0U;
        SharedVarMap out_vars = empty_shared_var_map();
        SharedGridAreaMap out_areas = empty_shared_grid_area_map();
        bool child_bt = false;
        float child_rf = 0.0F;
        HtmlTableRulesKind child_tr = HtmlTableRulesKind::Unset;
        float child_cp = -1.0F;
        bool child_dn = false;
        bool child_fg = false;
        bool child_sc = false;
    };
    constexpr uint16_t kSideBitExtra = 1U << 0U;
    constexpr uint16_t kSideBitVars = 1U << 1U;
    constexpr uint16_t kSideBitGrid = 1U << 2U;
    constexpr uint16_t kSideBitBorderRadius = 1U << 3U;
    constexpr uint16_t kSideBitContent = 1U << 4U;
    constexpr uint16_t kSideBitObjPos = 1U << 5U;
    constexpr uint16_t kSideBitPreAnim = 1U << 6U;
    constexpr uint16_t kSideBitDeferredCalc = 1U << 7U;
    constexpr uint16_t kSideBitCalcSize = 1U << 8U;
    constexpr uint16_t kSideBitCounterInc = 1U << 9U;
    std::unordered_map<StyleShareKey, StyleShareEntry, StyleShareKeyHash> style_share_cache;
    if (!parallel_matches.empty()) style_share_cache.reserve(kStyleShareInitCap);

    std::vector<ResolveStackFrame> stk;
    ResolveStackFrame root_f;
    root_f.node = root_node;
    stk.push_back(std::move(root_f));

    while (!stk.empty()) {
        const size_t idx = stk.size() - 1U;
        if (stk[idx].expanded) {
            for (const std::string& cn : stk[idx].child_created_counters) {
                auto it = counters.find(cn);
                if (it != counters.end() && !it->second.empty()) it->second.pop_back();
            }
            stk.pop_back();
            continue;
        }

        ResolveStackFrame& f = stk[idx];
        const ParallelNodeMatchEntry* cur_pre =
            (f.node < parallel_matches.size() && parallel_matches[f.node].ready)
                ? &parallel_matches[f.node]
                : nullptr;
        uint64_t node_counter_sig = 0ULL;
        bool shared_hit = false;
        StyleShareKey share_key{};
        const bool try_share =
            (cur_pre != nullptr && cur_pre->share_eligible && f.parent_inh_id != 0U &&
             out_tree != nullptr && f.node < out_tree->styles.size() &&
             !f.in_html_border_table && f.table_rules == HtmlTableRulesKind::Unset &&
             f.table_cellpadding_px < 0.0F);
        if (try_share) {
            share_key.parent_inh_id = f.parent_inh_id;
            share_key.local_name = static_cast<uint32_t>(gravity_dom_node_local_name(doc, f.node));
            share_key.rule_sigs.reserve(cur_pre->primary.size() * 2U);
            for (const PreMatchedPrimaryRule& pr : cur_pre->primary) {
                share_key.rule_sigs.push_back(
                    (static_cast<uint64_t>(pr.si) << 32U) | static_cast<uint64_t>(pr.ri));
                share_key.rule_sigs.push_back(
                    (gravity_css_specificity_pack(pr.spec) << 2U) |
                    (pr.visited ? 2ULL : 0ULL) |
                    (pr.from_part ? 1ULL : 0ULL));
            }
            if (const auto sit = style_share_cache.find(share_key); sit != style_share_cache.end()) {
                const StyleShareEntry& se = sit->second;
                out_tree->visited_nodes.push_back(f.node);
                out_tree->styles[f.node] = out_tree->styles[se.tmpl_node];
                out_tree->ext_styles[f.node] = out_tree->ext_styles[se.tmpl_node];
                if (se.side_mask != 0U) {
                    if ((se.side_mask & kSideBitExtra) != 0U) {
                        if (const auto it = out_tree->extra_css_values.find(se.tmpl_node);
                            it != out_tree->extra_css_values.end()) {
                            out_tree->extra_css_values[f.node] = it->second;
                        }
                    }
                    if ((se.side_mask & kSideBitVars) != 0U) {
                        if (const auto it = out_tree->custom_vars.find(se.tmpl_node);
                            it != out_tree->custom_vars.end()) {
                            out_tree->custom_vars[f.node] = it->second;
                        }
                    }
                    if ((se.side_mask & kSideBitGrid) != 0U) {
                        if (const auto it = out_tree->node_grid_extras.find(se.tmpl_node);
                            it != out_tree->node_grid_extras.end()) {
                            out_tree->node_grid_extras[f.node] = it->second;
                        }
                    }
                    if ((se.side_mask & kSideBitBorderRadius) != 0U) {
                        if (const auto it = out_tree->border_radius_pairs.find(se.tmpl_node);
                            it != out_tree->border_radius_pairs.end()) {
                            out_tree->border_radius_pairs[f.node] = it->second;
                        }
                    }
                    if ((se.side_mask & kSideBitContent) != 0U) {
                        if (const auto it = out_tree->content_values.find(se.tmpl_node);
                            it != out_tree->content_values.end()) {
                            out_tree->content_values[f.node] = it->second;
                        }
                    }
                    if ((se.side_mask & kSideBitObjPos) != 0U) {
                        if (const auto it = out_tree->node_object_position_canon.find(se.tmpl_node);
                            it != out_tree->node_object_position_canon.end()) {
                            out_tree->node_object_position_canon[f.node] = it->second;
                        }
                    }
                    if ((se.side_mask & kSideBitPreAnim) != 0U) {
                        if (const auto it = out_tree->pre_anim_styles.find(se.tmpl_node);
                            it != out_tree->pre_anim_styles.end()) {
                            out_tree->pre_anim_styles[f.node] = it->second;
                        }
                    }
                    if ((se.side_mask & kSideBitDeferredCalc) != 0U) {
                        if (const auto it = out_tree->deferred_calcs.find(se.tmpl_node);
                            it != out_tree->deferred_calcs.end()) {
                            out_tree->deferred_calcs[f.node] = it->second;
                        }
                    }
                    if ((se.side_mask & kSideBitCalcSize) != 0U) {
                        if (const auto it = out_tree->calc_size_extras.find(se.tmpl_node);
                            it != out_tree->calc_size_extras.end()) {
                            out_tree->calc_size_extras[f.node] = it->second;
                        }
                    }
                    if ((se.side_mask & kSideBitCounterInc) != 0U) {
                        if (const auto it = out_tree->counter_increment_texts.find(se.tmpl_node);
                            it != out_tree->counter_increment_texts.end()) {
                            out_tree->counter_increment_texts[f.node] = it->second;
                        }
                    }
                }
                f.node_vars = se.out_vars;
                f.own_grid_areas = se.out_areas;
                f.self_bloom = cur_pre->self_bloom;
                f.child_in_html_border_table = se.child_bt;
                f.child_root_font_px = se.child_rf;
                f.child_table_rules = se.child_tr;
                f.child_table_cellpadding_px = se.child_cp;
                f.child_in_display_none = se.child_dn;
                f.child_in_flex_or_grid_fc = se.child_fg;
                f.child_in_size_container = se.child_sc;
                f.child_cb_dir = se.child_cb_dir;
                f.child_inh_id = se.child_inh_id;
                shared_hit = true;
            }
        }
        if (!shared_hit) {
            const GravityComputedStyle& pstyle =
                (f.style_source_node != GRAVITY_NODE_INVALID &&
                 f.style_source_node < out_tree->styles.size())
                    ? out_tree->styles[f.style_source_node]
                    : initial_style;
            const GravityComputedStyleExt& pext =
                (f.style_source_node != GRAVITY_NODE_INVALID &&
                 f.style_source_node < out_tree->ext_styles.size())
                    ? out_tree->ext_styles[f.style_source_node]
                    : initial_ext;
            std::vector<std::string>& p_created =
                (f.parent_frame_idx != SIZE_MAX)
                    ? stk[f.parent_frame_idx].child_created_counters
                    : root_scope_created;

            resolve_single_node_styles(
                doc, f.node, pstyle, pext, f.input_vars, f.parent_bloom, f.input_grid_areas,
                layer_reg, prop_rules, counters, p_created, sheets, sheet_scopes, container_sizes,
                opts, initial_style, initial_ext, out_tree, slot_var_map,
                f.in_html_border_table, f.root_font_px, f.table_rules, f.table_cellpadding_px,
                f.in_display_none, f.in_flex_or_grid_fc,
                f.node_vars, f.self_bloom, f.own_grid_areas, f.child_created_counters,
                f.child_in_html_border_table, f.child_root_font_px, f.child_table_rules,
                f.child_table_cellpadding_px,
                f.child_in_display_none, f.child_in_flex_or_grid_fc, has_cache,
                f.sibling_index, f.sibling_count,
                &doc_base_url,
                (active_combined_idx != nullptr && active_combined_idx->built) ? active_combined_idx
                                                                              : nullptr,
                &scratch_refs, &scratch_key, scratch_pseudo_ext.get(), any_sheet_has_kf,
                &scratch_elem_keys, f.in_size_container, &f.child_in_size_container,
                ext_preinitialized, &scratch_prop_map, &node_counter_sig, cur_pre);
            const GravityNodeKind cur_k_inh = gravity_dom_node_kind(doc, f.node);
            if (cur_k_inh == GRAVITY_NODE_ELEMENT && out_tree != nullptr && f.node < out_tree->styles.size()) {
                const GravityComputedStyle& cst = out_tree->styles[f.node];
                f.child_cb_dir = (cst.display != GRAVITY_DISPLAY_INLINE &&
                                  cst.display != GRAVITY_DISPLAY_CONTENTS)
                                     ? static_cast<uint8_t>(cst.direction)
                                     : f.cb_dir;
                f.child_inh_id = intern_child_inh_id(f.node, f);
            } else {
                f.child_cb_dir = f.cb_dir;
                f.child_inh_id = 0U;
            }
            if (try_share && node_counter_sig == 0ULL &&
                style_share_cache.size() < kStyleShareCacheMaxEntries &&
                out_tree->styles[f.node].display != GRAVITY_DISPLAY_GRID &&
                out_tree->styles[f.node].display != GRAVITY_DISPLAY_INLINE_GRID &&
                !out_tree->has_before[f.node] && !out_tree->has_after[f.node]) {
                uint16_t sm = 0U;
                if (out_tree->extra_css_values.contains(f.node)) sm |= kSideBitExtra;
                if (out_tree->custom_vars.contains(f.node)) sm |= kSideBitVars;
                if (out_tree->node_grid_extras.contains(f.node)) sm |= kSideBitGrid;
                if (out_tree->border_radius_pairs.contains(f.node)) sm |= kSideBitBorderRadius;
                if (out_tree->content_values.contains(f.node)) sm |= kSideBitContent;
                if (out_tree->node_object_position_canon.contains(f.node)) sm |= kSideBitObjPos;
                if (out_tree->pre_anim_styles.contains(f.node)) sm |= kSideBitPreAnim;
                if (out_tree->deferred_calcs.contains(f.node)) sm |= kSideBitDeferredCalc;
                if (out_tree->calc_size_extras.contains(f.node)) sm |= kSideBitCalcSize;
                if (out_tree->counter_increment_texts.contains(f.node)) sm |= kSideBitCounterInc;
                style_share_cache.emplace(
                    std::move(share_key),
                    StyleShareEntry{f.node, f.child_inh_id, f.child_cb_dir, sm, f.node_vars,
                                    f.own_grid_areas, f.child_in_html_border_table,
                                    f.child_root_font_px, f.child_table_rules,
                                    f.child_table_cellpadding_px, f.child_in_display_none,
                                    f.child_in_flex_or_grid_fc, f.child_in_size_container});
            }
        }

        if (out_sig_table != nullptr && f.node < out_sig_table->non_style_sig.size()) {
            if (!out_sig_table->any_active_animation && out_tree != nullptr &&
                f.node < out_tree->styles.size() &&
                out_tree->styles[f.node].animation_name[0] != '\0' &&
                out_tree->styles[f.node].animation_duration_sec > 0.0F) {
                out_sig_table->any_active_animation = true;
            }
            if (cur_pre != nullptr) {
                out_sig_table->non_style_sig[f.node] = cur_pre->non_style_sig;
                out_sig_table->child_sig[f.node] = cur_pre->child_sig;
                if (!out_sig_table->has_nonsubj_mask.empty()) {
                    out_sig_table->has_nonsubj_mask[f.node] = cur_pre->has_nonsubj_mask;
                }
            } else {
                out_sig_table->non_style_sig[f.node] =
                    compute_node_non_style_sig(doc, f.node, out_sig_table->include_style_in_sig);
                out_sig_table->child_sig[f.node] = compute_node_child_sig(doc, f.node);
                if (!out_sig_table->has_nonsubj_mask.empty() && active_combined_idx != nullptr &&
                    gravity_dom_node_kind(doc, f.node) == GRAVITY_NODE_ELEMENT) {
                    scratch_elem_keys.extract(doc, f.node, false);
                    out_sig_table->has_nonsubj_mask[f.node] =
                        active_combined_idx->eval_non_subj_has_mask(
                            doc, f.node, f.parent_bloom, opts, iter_target_frag, has_cache,
                            scratch_elem_keys);
                }
            }
            out_sig_table->counter_op_sig[f.node] = node_counter_sig;
            out_sig_table->prev_first_child[f.node] = gravity_dom_node_first_child(doc, f.node);
            out_sig_table->prev_next_sibling[f.node] = gravity_dom_node_next_sibling(doc, f.node);
        }

        /* Release input handles on this frame early (O(1) refcount drop). */
        f.input_vars.reset();
        f.input_grid_areas.reset();
        f.expanded = true;

        const GravityNodeId cur_node = f.node;
        const GravityNodeKind k = gravity_dom_node_kind(doc, cur_node);
        const GravityNodeId own_sr =
            (k == GRAVITY_NODE_ELEMENT) ? gravity_dom_shadow_root(doc, cur_node) : GRAVITY_NODE_INVALID;

        std::vector<GravityNodeId> rev_children;
        uint32_t elem_kid_total = 0U;
        for (GravityNodeId ch = gravity_dom_node_first_child(doc, cur_node);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_next_sibling(doc, ch)) {
            rev_children.push_back(ch);
            if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_ELEMENT) {
                ++elem_kid_total;
            }
        }
        const uint32_t eff_sib_cnt = std::max<uint32_t>(1U, elem_kid_total);
        uint32_t cur_elem_ord = elem_kid_total;

        const uint64_t bloom_for_kids = stk[idx].self_bloom;
        const bool kid_border = stk[idx].child_in_html_border_table;
        const float kid_root_px = stk[idx].child_root_font_px;
        const HtmlTableRulesKind kid_rules = stk[idx].child_table_rules;
        const float kid_cellpad = stk[idx].child_table_cellpadding_px;
        const bool kid_disp_none = stk[idx].child_in_display_none;
        const bool kid_fg_fc = stk[idx].child_in_flex_or_grid_fc;
        const bool kid_size_cont = stk[idx].child_in_size_container;
        const uint32_t kid_parent_inh = (own_sr == GRAVITY_NODE_INVALID) ? stk[idx].child_inh_id : 0U;
        const uint8_t kid_cb_dir = stk[idx].child_cb_dir;
        const SharedVarMap vars_for_kids = stk[idx].node_vars;
        const SharedGridAreaMap areas_for_kids = stk[idx].own_grid_areas;

        for (size_t ri = rev_children.size(); ri-- > 0U;) {
            const GravityNodeId ch = rev_children[ri];
            ResolveStackFrame cf;
            cf.node = ch;
            cf.parent_frame_idx = idx;
            cf.parent_inh_id = kid_parent_inh;
            cf.cb_dir = kid_cb_dir;
            if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_ELEMENT && cur_elem_ord > 0U) {
                cf.sibling_index = cur_elem_ord--;
                cf.sibling_count = eff_sib_cnt;
            }
            cf.parent_bloom = bloom_for_kids;
            cf.in_html_border_table = kid_border;
            cf.root_font_px = kid_root_px;
            cf.table_rules = kid_rules;
            cf.table_cellpadding_px = kid_cellpad;
            cf.in_display_none = kid_disp_none;
            cf.in_flex_or_grid_fc = kid_fg_fc;
            cf.in_size_container = kid_size_cont;
            cf.input_grid_areas = areas_for_kids;
            GravityNodeId src_n = cur_node;
            bool copied_slot = false;
            if (own_sr != GRAVITY_NODE_INVALID) {
                const GravityNodeId flat_p = gravity_dom_flat_parent(doc, ch);
                if (flat_p != GRAVITY_NODE_INVALID && flat_p < out_tree->styles.size()) {
                    src_n = flat_p;
                    const auto svit = slot_var_map.find(flat_p);
                    cf.input_vars = (svit != slot_var_map.end()) ? svit->second : vars_for_kids;
                    copied_slot = true;
                }
            }
            cf.style_source_node = src_n;
            if (!copied_slot) cf.input_vars = vars_for_kids;
            stk.push_back(std::move(cf));
        }

        if (own_sr != GRAVITY_NODE_INVALID) {
            ResolveStackFrame sr_f;
            sr_f.node = own_sr;
            sr_f.style_source_node = cur_node;
            sr_f.parent_frame_idx = idx;
            sr_f.parent_bloom = 0ULL;
            sr_f.input_vars = vars_for_kids;
            sr_f.input_grid_areas = areas_for_kids;
            sr_f.in_html_border_table = false;
            sr_f.root_font_px = kid_root_px;
            sr_f.table_rules = HtmlTableRulesKind::Unset;
            sr_f.in_display_none = kid_disp_none;
            sr_f.in_flex_or_grid_fc = kid_fg_fc;
            sr_f.in_size_container = kid_size_cont;
            stk.push_back(std::move(sr_f));
        }
    }
}

struct ScopedStyleText {
    std::string css;
    GravityNodeId shadow_root = GRAVITY_NODE_INVALID;
    GravityNodeId owner_parent = GRAVITY_NODE_INVALID;
};

/* Binds prelude-less `@scope` rules to the parent element of their owner <style>. */
void bind_implicit_scope_roots(GravityCssStylesheet* sheet, GravityNodeId owner_parent) {
    if (sheet == nullptr || owner_parent == GRAVITY_NODE_INVALID) return;
    for (auto& rule : sheet->rules) {
        for (auto& sb : rule.scopes) {
            if (sb.implicit_parent) sb.implicit_root = owner_parent;
        }
    }
}

void collect_style_elements_scoped(const GravityDocument* doc,
                                   GravityNodeId root_node,
                                   GravityNodeId initial_shadow_root,
                                   std::vector<ScopedStyleText>& out_css) {
    if (doc == nullptr || root_node == GRAVITY_NODE_INVALID) return;
    std::vector<std::pair<GravityNodeId, GravityNodeId>> stk{{root_node, initial_shadow_root}};
    while (!stk.empty()) {
        const auto [node, cur_sr] = stk.back();
        stk.pop_back();
        const GravityNodeKind k = gravity_dom_node_kind(doc, node);
        const GravityNodeId next_sr = (k == GRAVITY_NODE_SHADOW_ROOT) ? node : cur_sr;
        if (k == GRAVITY_NODE_ELEMENT && gravity_dom_node_local_name(doc, node) == GRAVITY_ATOM_STYLE) {
            std::string buf;
            for (GravityNodeId ch = gravity_dom_node_first_child(doc, node);
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_next_sibling(doc, ch)) {
                if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_TEXT) {
                    const GravityStrSpan sp = gravity_dom_node_text(doc, ch);
                    if (sp.data != nullptr && sp.length > 0U) buf.append(sp.data, sp.length);
                }
            }
            if (!buf.empty()) {
                const GravityNodeId par0 = gravity_dom_node_parent(doc, node);
                const GravityNodeId par =
                    (par0 != GRAVITY_NODE_INVALID &&
                     gravity_dom_node_kind(doc, par0) == GRAVITY_NODE_SHADOW_ROOT)
                        ? gravity_dom_shadow_host(doc, par0)
                        : par0;
                out_css.push_back(ScopedStyleText{
                    std::move(buf), next_sr,
                    (par != GRAVITY_NODE_INVALID &&
                     gravity_dom_node_kind(doc, par) == GRAVITY_NODE_ELEMENT)
                        ? par
                        : GRAVITY_NODE_INVALID});
            }
        }
        std::vector<GravityNodeId> kids;
        for (GravityNodeId ch = gravity_dom_node_first_child(doc, node);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_next_sibling(doc, ch)) {
            kids.push_back(ch);
        }
        for (size_t i = kids.size(); i-- > 0U;) {
            stk.emplace_back(kids[i], next_sr);
        }
        if (k == GRAVITY_NODE_ELEMENT) {
            const GravityNodeId sr = gravity_dom_shadow_root(doc, node);
            if (sr != GRAVITY_NODE_INVALID) stk.emplace_back(sr, sr);
        }
    }
}

void rebuild_sparse_cssom_unvisited_overlay(
    const GravityDocument* doc,
    GravityStyleTree* tree,
    const std::vector<const GravityCssStylesheet*>& merged_sheets,
    const std::vector<GravityNodeId>& merged_scopes,
    const GlobalLayerRegistry& layer_reg,
    const PropertyRuleMap& prop_rules,
    const std::unordered_map<GravityNodeId, GravityCssContainerSizeEntry>& cq_map,
    const GravityCssResolveOptions& opts,
    const GravityAllocator* alloc,
    const CombinedSheetRuleIndex* prebuilt_combined_idx,
    bool has_visited_selector,
    bool visited_has_sibling_comb,
    bool visited_has_pseudo) {
    (void)visited_has_pseudo;
    if (tree == nullptr) return;
    if (tree->cssom_unvisited_tree != nullptr) {
        gravity_css_style_tree_destroy(tree->cssom_unvisited_tree);
        tree->cssom_unvisited_tree = nullptr;
    }
    if (!has_visited_selector || opts.interaction_states == nullptr) {
        return;
    }
    const GravityComputedStyle initial = tree->fallback_style;
    const GravityComputedStyleExt& initial_ext = tree->fallback_ext;
    std::vector<GravityNodeId> vis_node_ids;
    std::unordered_set<GravityNodeId> vis_set;
    for (size_t i = 0U; i < opts.interaction_state_count; ++i) {
        if ((opts.interaction_states[i].state_bits & GRAVITY_STATE_VISITED) != 0U) {
            const GravityNodeId vn = opts.interaction_states[i].node;
            if (vn != GRAVITY_NODE_INVALID && vn < tree->styles.size() && vis_set.insert(vn).second) {
                vis_node_ids.push_back(vn);
            }
        }
    }
    if (vis_node_ids.empty()) return;

    std::vector<GravityNodeInteractionState> unvis_states(
        opts.interaction_states,
        opts.interaction_states + opts.interaction_state_count);
    for (auto& st : unvis_states) {
        if ((st.state_bits & GRAVITY_STATE_VISITED) != 0U) {
            st.state_bits = (st.state_bits & ~GRAVITY_STATE_VISITED) | GRAVITY_STATE_LINK;
        }
    }
    GravityCssResolveOptions unvis_opts = opts;
    unvis_opts.interaction_states = unvis_states.data();

    /* CSS Selectors 4 §8.1 / CSS Color 4: sparse O(|affected|) unvisited CSSOM overlay
       (including :visited::before/::after/::marker/::first-line/::first-letter)
       eliminates redundant 2x full-document cascade & 18 KiB/node ext_styles allocation. */
    std::vector<GravityNodeId> roots;
    std::unordered_set<GravityNodeId> root_set;
    auto has_visited_ancestor = [&](GravityNodeId n) -> bool {
        GravityNodeId p = gravity_dom_node_parent(doc, n);
        while (p != GRAVITY_NODE_INVALID) {
            if (vis_set.contains(p)) return true;
            p = gravity_dom_node_parent(doc, p);
        }
        return false;
    };
    for (const GravityNodeId vn : vis_node_ids) {
        if (!has_visited_ancestor(vn) && root_set.insert(vn).second) {
            roots.push_back(vn);
        }
        if (visited_has_sibling_comb) {
            for (GravityNodeId sib = gravity_dom_node_next_sibling(doc, vn);
                 sib != GRAVITY_NODE_INVALID;
                 sib = gravity_dom_node_next_sibling(doc, sib)) {
                if (gravity_dom_node_kind(doc, sib) == GRAVITY_NODE_ELEMENT &&
                    sib < tree->styles.size() && !has_visited_ancestor(sib) &&
                    root_set.insert(sib).second) {
                    roots.push_back(sib);
                }
            }
        }
    }

    void* umem = gravity_alloc_aligned(alloc, sizeof(GravityStyleTree),
                                       alignof(GravityStyleTree));
    GravityStyleTree* unvis_tree = (umem != nullptr) ? new (umem) GravityStyleTree() : nullptr;
    if (unvis_tree == nullptr) return;
    unvis_tree->allocator = alloc;
    unvis_tree->cached_doc = doc;
    unvis_tree->fallback_style = tree->fallback_style;
    unvis_tree->fallback_ext = tree->fallback_ext;

    struct SavedVisNode {
        GravityNodeId node = GRAVITY_NODE_INVALID;
        GravityComputedStyle style{};
        std::unique_ptr<GravityComputedStyleExt> ext;
        std::optional<GravityComputedStyle> pre_anim;
        std::optional<GravityStyleTree::ExtraCssValues> extra;
        std::optional<std::unordered_map<std::string, std::string>> vars;
        std::optional<GravityStyleTree::NodeGridExtras> grid_extras;
        std::optional<std::array<GravityStyleTree::BorderRadiusPair, 4>> border_radii;
        std::optional<std::string> content_val;
        std::optional<std::string> obj_pos_canon;
        std::optional<std::string> counter_inc_text;
        std::optional<std::unordered_map<std::string, DeferredCalcEntry>> deferred_calcs;
        std::optional<GravityStyleTree::NodeCalcSizeExtras> calc_size_extras;
        std::optional<GravityComputedStyle> starting_style;
        std::unique_ptr<GravityComputedStyleExt> starting_ext;

        bool had_before = false;
        GravityComputedStyle before_style{};
        std::string before_text;
        std::string before_url;
        std::unique_ptr<GravityComputedStyleExt> before_ext;

        bool had_after = false;
        GravityComputedStyle after_style{};
        std::string after_text;
        std::string after_url;
        std::unique_ptr<GravityComputedStyleExt> after_ext;

        std::optional<GravityComputedStyle> before_marker;
        std::optional<GravityComputedStyle> after_marker;
        std::optional<GravityComputedStyle> marker_style;
        std::optional<std::string> marker_text;
        std::unique_ptr<GravityComputedStyleExt> marker_ext;
        std::optional<GravityStyleTree::ExtraCssValues> marker_extra;
        std::optional<GravityComputedStyle> placeholder_style;
        std::optional<GravityComputedStyle> file_sel_style;
        std::optional<GravityComputedStyle> details_content_style;
        std::optional<GravityComputedStyle> first_line_style;
        std::unique_ptr<GravityComputedStyleExt> first_line_ext;
        std::optional<GravityStyleTree::ExtraCssValues> first_line_extra;
        std::optional<GravityComputedStyle> first_letter_style;
        std::unique_ptr<GravityComputedStyleExt> first_letter_ext;
        std::optional<GravityStyleTree::ExtraCssValues> first_letter_extra;
        std::optional<GravityComputedStyle> backdrop_style;
        std::unique_ptr<GravityComputedStyleExt> backdrop_ext;
        std::optional<std::unordered_map<std::string, std::string>> backdrop_vars;
    };
    auto save_and_erase_opt = [](auto& map, GravityNodeId nid, auto& out_opt) {
        if (auto it = map.find(nid); it != map.end()) {
            out_opt = std::move(it->second);
            map.erase(it);
        }
    };
    auto save_and_erase_ext = [](auto& map, GravityNodeId nid,
                                 std::unique_ptr<GravityComputedStyleExt>& out_ptr) {
        if (auto it = map.find(nid); it != map.end()) {
            out_ptr = std::make_unique<GravityComputedStyleExt>(std::move(it->second));
            map.erase(it);
        }
    };
    auto copy_map_entry = [](const auto& src, GravityNodeId nid, auto& dst) {
        if (const auto it = src.find(nid); it != src.end()) {
            dst[nid] = it->second;
        }
    };
    auto restore_opt_entry = [](auto& map, GravityNodeId nid, const auto& saved_opt) {
        if (saved_opt.has_value()) {
            map[nid] = *saved_opt;
        } else {
            map.erase(nid);
        }
    };
    auto restore_ext_entry = [](auto& map, GravityNodeId nid,
                                const std::unique_ptr<GravityComputedStyleExt>& saved_ptr) {
        if (saved_ptr) {
            map[nid] = *saved_ptr;
        } else {
            map.erase(nid);
        }
    };
    std::vector<SavedVisNode> saved;
    std::unordered_set<GravityNodeId> processed;
    const size_t saved_vis_nodes_len = tree->visited_nodes.size();

    CombinedSheetRuleIndex local_vis_idx;
    const CombinedSheetRuleIndex* active_vis_idx = prebuilt_combined_idx;
    if (active_vis_idx == nullptr || !active_vis_idx->matches_media_opts(unvis_opts)) {
        local_vis_idx.build(merged_sheets, unvis_opts);
        active_vis_idx = &local_vis_idx;
    }
    CounterTable local_counters;
    std::vector<std::string> local_created;
    std::unordered_map<GravityNodeId, SharedVarMap> local_slot_vars;
    HasEvalCache local_has_cache;
    std::vector<uint64_t> scratch_refs;
    std::string scratch_key;
    ElemMatchKeys vis_elem_keys;
    auto vis_scratch_pext = std::make_unique<GravityComputedStyleExt>();
    const HtmlTableRulesKind no_rules = HtmlTableRulesKind::Unset;

    struct VisSubFrame {
        GravityNodeId node = GRAVITY_NODE_INVALID;
        GravityNodeId parent_style_node = GRAVITY_NODE_INVALID;
        uint64_t parent_bloom = 0ULL;
        float root_font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
        bool in_display_none = false;
        bool in_fg_fc = false;
        SharedVarMap input_vars = empty_shared_var_map();
        uint32_t sib_idx = 1U;
        uint32_t sib_cnt = 1U;
    };

    for (const GravityNodeId rnode : roots) {
        if (rnode == GRAVITY_NODE_INVALID || rnode >= tree->styles.size()) continue;
        std::vector<GravityNodeId> anc_path;
        for (GravityNodeId anc = gravity_dom_node_parent(doc, rnode);
             anc != GRAVITY_NODE_INVALID;
             anc = gravity_dom_node_parent(doc, anc)) {
            anc_path.push_back(anc);
        }
        std::reverse(anc_path.begin(), anc_path.end());
        uint64_t p_bloom = 0ULL;
        bool p_dn = false;
        bool p_fg = false;
        float p_rf = unvis_opts.root_font_px;
        GravityNodeId p_style_node = GRAVITY_NODE_INVALID;
        for (const GravityNodeId anc : anc_path) {
            const GravityNodeKind ak = gravity_dom_node_kind(doc, anc);
            if (ak == GRAVITY_NODE_SHADOW_ROOT) {
                p_bloom = 0ULL;
                continue;
            }
            if (ak != GRAVITY_NODE_ELEMENT || anc >= tree->styles.size()) continue;
            p_style_node = anc;
            const GravityStrSpan tag_sp = gravity_dom_node_tag_name(doc, anc);
            if (tag_sp.data != nullptr && tag_sp.length > 0U) {
                bloom_add_string(p_bloom, ascii_lower(std::string_view(tag_sp.data, tag_sp.length)));
            }
            GravityStrSpan id_sp{};
            if (gravity_dom_element_get_attr(doc, anc, GRAVITY_ATOM_ATTR_ID, &id_sp) &&
                id_sp.length > 0U) {
                bloom_add_string(p_bloom, std::string("#").append(id_sp.data, id_sp.length));
            }
            GravityStrSpan cls_sp{};
            if (gravity_dom_element_get_attr(doc, anc, GRAVITY_ATOM_ATTR_CLASS, &cls_sp) &&
                cls_sp.length > 0U) {
                const std::string_view csv(cls_sp.data, cls_sp.length);
                size_t pos = 0U;
                while (pos < csv.size()) {
                    while (pos < csv.size() && csv[pos] == ' ') ++pos;
                    const size_t st = pos;
                    while (pos < csv.size() && csv[pos] != ' ') ++pos;
                    if (pos > st) {
                        bloom_add_string(p_bloom, std::string(".").append(csv.substr(st, pos - st)));
                    }
                }
            }
            const GravityComputedStyle& ast = tree->styles[anc];
            if (gravity_dom_node_parent(doc, anc) == gravity_document_root(doc)) {
                p_rf = ast.font_size_px;
            }
            if (p_dn || ast.display == GRAVITY_DISPLAY_NONE) {
                p_dn = true;
                p_fg = false;
            } else if (ast.display != GRAVITY_DISPLAY_CONTENTS) {
                p_dn = false;
                p_fg = (ast.display == GRAVITY_DISPLAY_FLEX ||
                        ast.display == GRAVITY_DISPLAY_INLINE_FLEX ||
                        ast.display == GRAVITY_DISPLAY_GRID ||
                        ast.display == GRAVITY_DISPLAY_INLINE_GRID);
            }
        }
        SharedVarMap root_in_vars = empty_shared_var_map();
        if (p_style_node != GRAVITY_NODE_INVALID) {
            if (const auto* cv_map = find_effective_custom_vars(tree, doc, p_style_node);
                cv_map != nullptr && !cv_map->empty()) {
                auto rv = std::make_shared<VarMap>();
                for (const auto& [vk, vv] : *cv_map) {
                    std::vector<Token> vtoks;
                    tokenize_css(vv, vtoks);
                    while (!vtoks.empty() && vtoks.back().kind == TokenKind::Eof) {
                        vtoks.pop_back();
                    }
                    (*rv)[vk] = std::move(vtoks);
                }
                root_in_vars = std::move(rv);
            }
        }
        uint32_t r_sidx = 1U;
        uint32_t r_scnt = 1U;
        compute_elem_sibling_pos(doc, rnode, r_sidx, r_scnt);

        std::vector<VisSubFrame> vstk;
        vstk.push_back(VisSubFrame{rnode, p_style_node, p_bloom, p_rf, p_dn, p_fg,
                                   std::move(root_in_vars), r_sidx, r_scnt});
        while (!vstk.empty()) {
            VisSubFrame cur = std::move(vstk.back());
            vstk.pop_back();
            if (cur.node == GRAVITY_NODE_INVALID || cur.node >= tree->styles.size() ||
                !processed.insert(cur.node).second) {
                continue;
            }
            SavedVisNode snap{};
            snap.node = cur.node;
            snap.style = tree->styles[cur.node];
            snap.ext = std::make_unique<GravityComputedStyleExt>(tree->ext_styles[cur.node]);
            save_and_erase_opt(tree->pre_anim_styles, cur.node, snap.pre_anim);
            save_and_erase_opt(tree->extra_css_values, cur.node, snap.extra);
            save_and_erase_opt(tree->custom_vars, cur.node, snap.vars);
            save_and_erase_opt(tree->node_grid_extras, cur.node, snap.grid_extras);
            save_and_erase_opt(tree->border_radius_pairs, cur.node, snap.border_radii);
            save_and_erase_opt(tree->content_values, cur.node, snap.content_val);
            save_and_erase_opt(tree->node_object_position_canon, cur.node, snap.obj_pos_canon);
            save_and_erase_opt(tree->counter_increment_texts, cur.node, snap.counter_inc_text);
            save_and_erase_opt(tree->deferred_calcs, cur.node, snap.deferred_calcs);
            save_and_erase_opt(tree->calc_size_extras, cur.node, snap.calc_size_extras);
            save_and_erase_opt(tree->starting_styles, cur.node, snap.starting_style);
            save_and_erase_ext(tree->starting_ext_styles, cur.node, snap.starting_ext);

            if (cur.node < tree->has_before.size() && tree->has_before[cur.node]) {
                snap.had_before = true;
                if (cur.node < tree->before_styles.size()) snap.before_style = tree->before_styles[cur.node];
                if (cur.node < tree->before_texts.size()) snap.before_text = tree->before_texts[cur.node];
                if (cur.node < tree->before_content_urls.size()) snap.before_url = tree->before_content_urls[cur.node];
                tree->has_before[cur.node] = false;
                if (cur.node < tree->before_texts.size()) tree->before_texts[cur.node].clear();
                if (cur.node < tree->before_content_urls.size()) tree->before_content_urls[cur.node].clear();
            }
            save_and_erase_ext(tree->before_ext_styles, cur.node, snap.before_ext);
            if (cur.node < tree->has_after.size() && tree->has_after[cur.node]) {
                snap.had_after = true;
                if (cur.node < tree->after_styles.size()) snap.after_style = tree->after_styles[cur.node];
                if (cur.node < tree->after_texts.size()) snap.after_text = tree->after_texts[cur.node];
                if (cur.node < tree->after_content_urls.size()) snap.after_url = tree->after_content_urls[cur.node];
                tree->has_after[cur.node] = false;
                if (cur.node < tree->after_texts.size()) tree->after_texts[cur.node].clear();
                if (cur.node < tree->after_content_urls.size()) tree->after_content_urls[cur.node].clear();
            }
            save_and_erase_ext(tree->after_ext_styles, cur.node, snap.after_ext);
            save_and_erase_opt(tree->before_marker_styles, cur.node, snap.before_marker);
            save_and_erase_opt(tree->after_marker_styles, cur.node, snap.after_marker);
            save_and_erase_opt(tree->marker_styles, cur.node, snap.marker_style);
            save_and_erase_opt(tree->marker_texts, cur.node, snap.marker_text);
            save_and_erase_ext(tree->marker_ext_styles, cur.node, snap.marker_ext);
            save_and_erase_opt(tree->marker_extra_values, cur.node, snap.marker_extra);
            save_and_erase_opt(tree->placeholder_styles, cur.node, snap.placeholder_style);
            save_and_erase_opt(tree->file_selector_button_styles, cur.node, snap.file_sel_style);
            save_and_erase_opt(tree->details_content_styles, cur.node, snap.details_content_style);
            save_and_erase_opt(tree->first_line_styles, cur.node, snap.first_line_style);
            save_and_erase_ext(tree->first_line_ext_styles, cur.node, snap.first_line_ext);
            save_and_erase_opt(tree->first_line_extra_values, cur.node, snap.first_line_extra);
            save_and_erase_opt(tree->first_letter_styles, cur.node, snap.first_letter_style);
            save_and_erase_ext(tree->first_letter_ext_styles, cur.node, snap.first_letter_ext);
            save_and_erase_opt(tree->first_letter_extra_values, cur.node, snap.first_letter_extra);
            save_and_erase_opt(tree->backdrop_styles, cur.node, snap.backdrop_style);
            save_and_erase_ext(tree->backdrop_ext_styles, cur.node, snap.backdrop_ext);
            save_and_erase_opt(tree->backdrop_vars, cur.node, snap.backdrop_vars);

            const bool orig_had_vars = snap.vars.has_value();
            saved.push_back(std::move(snap));

            const GravityComputedStyle& pstyle =
                (cur.parent_style_node != GRAVITY_NODE_INVALID &&
                 cur.parent_style_node < tree->styles.size())
                    ? tree->styles[cur.parent_style_node]
                    : initial;
            const GravityComputedStyleExt& pext =
                (cur.parent_style_node != GRAVITY_NODE_INVALID &&
                 cur.parent_style_node < tree->ext_styles.size())
                    ? tree->ext_styles[cur.parent_style_node]
                    : initial_ext;
            SharedVarMap out_vars = empty_shared_var_map();
            uint64_t out_bloom = 0ULL;
            SharedGridAreaMap out_areas = empty_shared_grid_area_map();
            std::vector<std::string> child_created;
            bool dummy_bt = false;
            float next_rf = cur.root_font_px;
            HtmlTableRulesKind dummy_tr = no_rules;
            float dummy_cp = -1.0F;
            bool next_dn = cur.in_display_none;
            bool next_fg = cur.in_fg_fc;
            local_created.clear();
            resolve_single_node_styles(
                doc, cur.node, pstyle, pext,
                cur.input_vars,
                cur.parent_bloom, empty_shared_grid_area_map(), layer_reg, prop_rules,
                local_counters, local_created, merged_sheets, merged_scopes,
                cq_map.empty() ? nullptr : &cq_map, unvis_opts, initial, initial_ext,
                tree, local_slot_vars, false, cur.root_font_px, no_rules, -1.0F,
                cur.in_display_none, cur.in_fg_fc, out_vars, out_bloom, out_areas,
                child_created, dummy_bt, next_rf, dummy_tr, dummy_cp, next_dn,
                next_fg, &local_has_cache, cur.sib_idx, cur.sib_cnt,
                &tree->cached_doc_base_url,
                active_vis_idx->built ? active_vis_idx : nullptr,
                &scratch_refs, &scratch_key, vis_scratch_pext.get(),
                active_vis_idx->built ? active_vis_idx->any_sheet_has_keyframes : true,
                &vis_elem_keys, !cq_map.empty(), nullptr);

            unvis_tree->starting_styles[cur.node] = tree->styles[cur.node];
            unvis_tree->starting_ext_styles[cur.node] = tree->ext_styles[cur.node];

            if (cur.node < tree->has_before.size() && tree->has_before[cur.node]) {
                if (unvis_tree->has_before.empty()) {
                    const size_t nc = tree->styles.size();
                    unvis_tree->has_before.assign(nc, false);
                    unvis_tree->before_styles.assign(nc, unvis_tree->fallback_style);
                    unvis_tree->before_texts.resize(nc);
                    unvis_tree->before_content_urls.resize(nc);
                }
                unvis_tree->has_before[cur.node] = true;
                if (cur.node < tree->before_styles.size()) {
                    unvis_tree->before_styles[cur.node] = tree->before_styles[cur.node];
                }
                if (cur.node < tree->before_texts.size()) {
                    unvis_tree->before_texts[cur.node] = tree->before_texts[cur.node];
                }
                if (cur.node < tree->before_content_urls.size()) {
                    unvis_tree->before_content_urls[cur.node] = tree->before_content_urls[cur.node];
                }
            }
            copy_map_entry(tree->before_ext_styles, cur.node, unvis_tree->before_ext_styles);
            if (cur.node < tree->has_after.size() && tree->has_after[cur.node]) {
                if (unvis_tree->has_after.empty()) {
                    const size_t nc = tree->styles.size();
                    unvis_tree->has_after.assign(nc, false);
                    unvis_tree->after_styles.assign(nc, unvis_tree->fallback_style);
                    unvis_tree->after_texts.resize(nc);
                    unvis_tree->after_content_urls.resize(nc);
                }
                unvis_tree->has_after[cur.node] = true;
                if (cur.node < tree->after_styles.size()) {
                    unvis_tree->after_styles[cur.node] = tree->after_styles[cur.node];
                }
                if (cur.node < tree->after_texts.size()) {
                    unvis_tree->after_texts[cur.node] = tree->after_texts[cur.node];
                }
                if (cur.node < tree->after_content_urls.size()) {
                    unvis_tree->after_content_urls[cur.node] = tree->after_content_urls[cur.node];
                }
            }
            copy_map_entry(tree->after_ext_styles, cur.node, unvis_tree->after_ext_styles);
            copy_map_entry(tree->before_marker_styles, cur.node, unvis_tree->before_marker_styles);
            copy_map_entry(tree->after_marker_styles, cur.node, unvis_tree->after_marker_styles);
            copy_map_entry(tree->marker_styles, cur.node, unvis_tree->marker_styles);
            copy_map_entry(tree->marker_texts, cur.node, unvis_tree->marker_texts);
            copy_map_entry(tree->marker_ext_styles, cur.node, unvis_tree->marker_ext_styles);
            copy_map_entry(tree->marker_extra_values, cur.node, unvis_tree->marker_extra_values);
            copy_map_entry(tree->placeholder_styles, cur.node, unvis_tree->placeholder_styles);
            copy_map_entry(tree->file_selector_button_styles, cur.node,
                           unvis_tree->file_selector_button_styles);
            copy_map_entry(tree->details_content_styles, cur.node, unvis_tree->details_content_styles);
            copy_map_entry(tree->first_line_styles, cur.node, unvis_tree->first_line_styles);
            copy_map_entry(tree->first_line_ext_styles, cur.node, unvis_tree->first_line_ext_styles);
            copy_map_entry(tree->first_line_extra_values, cur.node, unvis_tree->first_line_extra_values);
            copy_map_entry(tree->first_letter_styles, cur.node, unvis_tree->first_letter_styles);
            copy_map_entry(tree->first_letter_ext_styles, cur.node, unvis_tree->first_letter_ext_styles);
            copy_map_entry(tree->first_letter_extra_values, cur.node,
                           unvis_tree->first_letter_extra_values);
            copy_map_entry(tree->backdrop_styles, cur.node, unvis_tree->backdrop_styles);
            copy_map_entry(tree->backdrop_ext_styles, cur.node, unvis_tree->backdrop_ext_styles);
            copy_map_entry(tree->backdrop_vars, cur.node, unvis_tree->backdrop_vars);

            copy_map_entry(tree->pre_anim_styles, cur.node, unvis_tree->pre_anim_styles);
            copy_map_entry(tree->extra_css_values, cur.node, unvis_tree->extra_css_values);
            if (auto vit = tree->custom_vars.find(cur.node); vit != tree->custom_vars.end()) {
                unvis_tree->custom_vars[cur.node] = vit->second;
            } else if (orig_had_vars) {
                auto& uv_cv = unvis_tree->custom_vars[cur.node];
                if (out_vars && !out_vars->empty()) {
                    for (const auto& [vk, vtoks] : *out_vars) {
                        const auto tc = trim_ws_token_edges(vtoks);
                        uv_cv[vk] = tc.empty()
                                        ? std::string{}
                                        : serialize_token_slice_verbatim(vtoks, 0U, vtoks.size());
                    }
                }
            }
            copy_map_entry(tree->node_grid_extras, cur.node, unvis_tree->node_grid_extras);
            copy_map_entry(tree->border_radius_pairs, cur.node, unvis_tree->border_radius_pairs);
            copy_map_entry(tree->content_values, cur.node, unvis_tree->content_values);
            copy_map_entry(tree->node_object_position_canon, cur.node,
                           unvis_tree->node_object_position_canon);
            copy_map_entry(tree->counter_increment_texts, cur.node, unvis_tree->counter_increment_texts);
            copy_map_entry(tree->deferred_calcs, cur.node, unvis_tree->deferred_calcs);
            copy_map_entry(tree->calc_size_extras, cur.node, unvis_tree->calc_size_extras);

            std::vector<GravityNodeId> kids;
            uint32_t elem_total = 0U;
            for (GravityNodeId ch = gravity_dom_node_first_child(doc, cur.node);
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_next_sibling(doc, ch)) {
                kids.push_back(ch);
                if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_ELEMENT) ++elem_total;
            }
            uint32_t cur_ord = elem_total;
            const uint32_t eff_cnt = std::max<uint32_t>(1U, elem_total);
            for (size_t ki = kids.size(); ki-- > 0U;) {
                const GravityNodeId ch = kids[ki];
                const bool is_el = (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_ELEMENT);
                const uint32_t sidx = is_el ? cur_ord-- : 1U;
                vstk.push_back(VisSubFrame{ch, cur.node, out_bloom, next_rf, next_dn,
                                           next_fg, out_vars, sidx, eff_cnt});
            }
        }
    }

    for (const SavedVisNode& snap : saved) {
        tree->styles[snap.node] = snap.style;
        if (snap.ext) tree->ext_styles[snap.node] = *snap.ext;
        restore_opt_entry(tree->pre_anim_styles, snap.node, snap.pre_anim);
        restore_opt_entry(tree->extra_css_values, snap.node, snap.extra);
        restore_opt_entry(tree->custom_vars, snap.node, snap.vars);
        restore_opt_entry(tree->node_grid_extras, snap.node, snap.grid_extras);
        restore_opt_entry(tree->border_radius_pairs, snap.node, snap.border_radii);
        restore_opt_entry(tree->content_values, snap.node, snap.content_val);
        restore_opt_entry(tree->node_object_position_canon, snap.node, snap.obj_pos_canon);
        restore_opt_entry(tree->counter_increment_texts, snap.node, snap.counter_inc_text);
        restore_opt_entry(tree->deferred_calcs, snap.node, snap.deferred_calcs);
        restore_opt_entry(tree->calc_size_extras, snap.node, snap.calc_size_extras);
        restore_opt_entry(tree->starting_styles, snap.node, snap.starting_style);
        restore_ext_entry(tree->starting_ext_styles, snap.node, snap.starting_ext);

        if (snap.node < tree->has_before.size()) {
            tree->has_before[snap.node] = snap.had_before;
            if (snap.had_before && snap.node < tree->before_styles.size()) {
                tree->before_styles[snap.node] = snap.before_style;
                if (snap.node < tree->before_texts.size()) tree->before_texts[snap.node] = snap.before_text;
                if (snap.node < tree->before_content_urls.size()) {
                    tree->before_content_urls[snap.node] = snap.before_url;
                }
            } else {
                if (snap.node < tree->before_texts.size()) tree->before_texts[snap.node].clear();
                if (snap.node < tree->before_content_urls.size()) tree->before_content_urls[snap.node].clear();
            }
        }
        restore_ext_entry(tree->before_ext_styles, snap.node, snap.before_ext);
        if (snap.node < tree->has_after.size()) {
            tree->has_after[snap.node] = snap.had_after;
            if (snap.had_after && snap.node < tree->after_styles.size()) {
                tree->after_styles[snap.node] = snap.after_style;
                if (snap.node < tree->after_texts.size()) tree->after_texts[snap.node] = snap.after_text;
                if (snap.node < tree->after_content_urls.size()) {
                    tree->after_content_urls[snap.node] = snap.after_url;
                }
            } else {
                if (snap.node < tree->after_texts.size()) tree->after_texts[snap.node].clear();
                if (snap.node < tree->after_content_urls.size()) tree->after_content_urls[snap.node].clear();
            }
        }
        restore_ext_entry(tree->after_ext_styles, snap.node, snap.after_ext);
        restore_opt_entry(tree->before_marker_styles, snap.node, snap.before_marker);
        restore_opt_entry(tree->after_marker_styles, snap.node, snap.after_marker);
        restore_opt_entry(tree->marker_styles, snap.node, snap.marker_style);
        restore_opt_entry(tree->marker_texts, snap.node, snap.marker_text);
        restore_ext_entry(tree->marker_ext_styles, snap.node, snap.marker_ext);
        restore_opt_entry(tree->marker_extra_values, snap.node, snap.marker_extra);
        restore_opt_entry(tree->placeholder_styles, snap.node, snap.placeholder_style);
        restore_opt_entry(tree->file_selector_button_styles, snap.node, snap.file_sel_style);
        restore_opt_entry(tree->details_content_styles, snap.node, snap.details_content_style);
        restore_opt_entry(tree->first_line_styles, snap.node, snap.first_line_style);
        restore_ext_entry(tree->first_line_ext_styles, snap.node, snap.first_line_ext);
        restore_opt_entry(tree->first_line_extra_values, snap.node, snap.first_line_extra);
        restore_opt_entry(tree->first_letter_styles, snap.node, snap.first_letter_style);
        restore_ext_entry(tree->first_letter_ext_styles, snap.node, snap.first_letter_ext);
        restore_opt_entry(tree->first_letter_extra_values, snap.node, snap.first_letter_extra);
        restore_opt_entry(tree->backdrop_styles, snap.node, snap.backdrop_style);
        restore_ext_entry(tree->backdrop_ext_styles, snap.node, snap.backdrop_ext);
        restore_opt_entry(tree->backdrop_vars, snap.node, snap.backdrop_vars);
    }
    tree->visited_nodes.resize(saved_vis_nodes_len);

    if (!unvis_tree->starting_styles.empty()) {
        tree->cssom_unvisited_tree = unvis_tree;
    } else {
        gravity_css_style_tree_destroy(unvis_tree);
    }
}

/* CSS Masking 1 §6.1: resolve inline SVG `clip-path: url("#clip")` references into ext.clip_path
   while preserving the original serialized `url(...)` string in extra_ser_props for CSSOM. */
void resolve_inline_svg_clip_path_urls(const GravityDocument* doc,
                                       GravityStyleTree* tree,
                                       const GravityCssResolveOptions& opts) {
    if (doc == nullptr || tree == nullptr) return;
    auto trim_sv = [](std::string_view sv) noexcept -> std::string_view {
        while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' ||
                               sv.front() == '\n' || sv.front() == '\r')) {
            sv.remove_prefix(1U);
        }
        while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' ||
                               sv.back() == '\n' || sv.back() == '\r')) {
            sv.remove_suffix(1U);
        }
        return sv;
    };
    auto extract_clip_frag_id = [&](std::string_view raw) -> std::string {
        constexpr size_t kUrlPrefixLen = 4U;
        constexpr size_t kMinUrlFragLen = 6U;
        const std::string_view s = trim_sv(raw);
        if (s.size() < kMinUrlFragLen) return {};
        if (ascii_lower(s.substr(0U, kUrlPrefixLen)) != "url(") return {};
        const size_t rp = s.find(')', kUrlPrefixLen);
        if (rp == std::string_view::npos) return {};
        std::string_view inner = trim_sv(s.substr(kUrlPrefixLen, rp - kUrlPrefixLen));
        if (inner.size() >= 2U &&
            ((inner.front() == '"' && inner.back() == '"') ||
             (inner.front() == '\'' && inner.back() == '\''))) {
            inner = trim_sv(inner.substr(1U, inner.size() - 2U));
        }
        /* CSS Masking 1 §6.1: only local same-document fragment "#id" resolves to inline DOM. */
        if (inner.size() < 2U || inner.front() != '#') return {};
        return std::string(inner.substr(1U));
    };

    std::vector<std::pair<GravityNodeId, std::string>> url_clip_nodes;
    for (const auto& [nid, xval] : tree->extra_css_values) {
        if (nid >= tree->ext_styles.size()) continue;
        const auto cpit = xval.extra_ser_props.find("clip-path");
        if (cpit == xval.extra_ser_props.end()) continue;
        std::string fid = extract_clip_frag_id(cpit->second);
        if (!fid.empty()) {
            url_clip_nodes.emplace_back(nid, std::move(fid));
        }
    }
    if (url_clip_nodes.empty()) return;

    constexpr uint8_t kClipPathObjectBBoxTag = 0xFAU;
    constexpr uint8_t kClipPathEmptyTag = 0xFBU;
    constexpr uint8_t kClipExtParamsTagLocal = 0xFFU;
    constexpr size_t kClipIdxCxPct = 0U;
    constexpr size_t kClipIdxCxPx = 1U;
    constexpr size_t kClipIdxCyPct = 2U;
    constexpr size_t kClipIdxCyPx = 3U;
    constexpr size_t kClipIdxRxMode = 4U;
    constexpr size_t kClipIdxRxPct = 5U;
    constexpr size_t kClipIdxRxPx = 6U;
    constexpr size_t kClipIdxRyMode = 7U;
    constexpr size_t kClipIdxRyPct = 8U;
    constexpr size_t kClipIdxRyPx = 9U;
    constexpr int kCircleFallbackSegs = 24;
    constexpr int kQuadSteps = 6;
    constexpr int kCubicSteps = 8;
    constexpr double kPiD = 3.14159265358979323846;
    constexpr double kDegToRad = kPiD / 180.0;
    constexpr float kDedupEps = 1.0e-3F;
    constexpr int kMaxUseDepth = 4;
    constexpr double kDpiBase = static_cast<double>(GRAVITY_CSS_DPI_BASE);
    constexpr double kPtPerIn = static_cast<double>(GRAVITY_CSS_POINTS_PER_INCH);
    constexpr double kCmPerIn = static_cast<double>(GRAVITY_CSS_CM_PER_INCH_NUM) /
                                static_cast<double>(GRAVITY_CSS_CM_PER_INCH_DEN);
    constexpr double kMmPerIn = static_cast<double>(GRAVITY_CSS_MM_PER_INCH_NUM) /
                                static_cast<double>(GRAVITY_CSS_MM_PER_INCH_DEN);
    constexpr double kMaxFloatD = static_cast<double>(std::numeric_limits<float>::max());

    auto safe_double_to_float = [&](double d, float& out) noexcept -> bool {
        if (!std::isfinite(d) || std::fabs(d) > kMaxFloatD) return false;
        out = static_cast<float>(d);
        return true;
    };

    const GravityNodeId doc_root = gravity_document_root(doc);
    std::unordered_map<std::string, GravityNodeId> clip_by_id;
    std::unordered_map<std::string, GravityNodeId> elem_by_id;
    const size_t doc_n = gravity_document_node_count(doc);
    for (size_t id_s = 1U; id_s <= doc_n; ++id_s) {
        const GravityNodeId nid = static_cast<GravityNodeId>(id_s);
        if (gravity_dom_node_kind(doc, nid) != GRAVITY_NODE_ELEMENT) continue;
        if (gravity_dom_tree_root(doc, nid) != doc_root) continue;
        GravityStrSpan id_sp{};
        if (!gravity_dom_element_get_attr(doc, nid, GRAVITY_ATOM_ATTR_ID, &id_sp) ||
            id_sp.data == nullptr || id_sp.length == 0U) {
            continue;
        }
        const std::string id_str(id_sp.data, id_sp.length);
        elem_by_id.try_emplace(id_str, nid);
        const GravityStrSpan t_sp = gravity_dom_node_tag_name(doc, nid);
        if (t_sp.data != nullptr &&
            ascii_lower(std::string_view(t_sp.data, t_sp.length)) == "clippath") {
            clip_by_id.try_emplace(id_str, nid);
        }
    }

    auto get_attr_ci = [&](GravityNodeId el, std::string_view wanted_low) -> std::string {
        const size_t ac = gravity_dom_element_attr_count(doc, el);
        for (size_t ai = 0U; ai < ac; ++ai) {
            GravityAttrView av{};
            if (gravity_dom_element_attr_at(doc, el, ai, &av) &&
                av.name_str.data != nullptr && av.value.data != nullptr &&
                ascii_lower(std::string_view(av.name_str.data, av.name_str.length)) == wanted_low) {
                return std::string(av.value.data, av.value.length);
            }
        }
        return {};
    };
    auto apply_inline_style_clip_rule = [&](std::string_view style_raw, bool& out_evenodd) {
        size_t pos = 0U;
        while (pos < style_raw.size()) {
            const size_t semi = style_raw.find(';', pos);
            const std::string_view decl =
                (semi == std::string_view::npos) ? style_raw.substr(pos)
                                                 : style_raw.substr(pos, semi - pos);
            pos = (semi == std::string_view::npos) ? style_raw.size() : (semi + 1U);
            const size_t colon = decl.find(':');
            if (colon == std::string_view::npos) continue;
            const std::string prop = ascii_lower(trim_sv(decl.substr(0U, colon)));
            if (prop != "clip-rule") continue;
            std::string_view val_sv = trim_sv(decl.substr(colon + 1U));
            if (const size_t bang = val_sv.find('!'); bang != std::string_view::npos) {
                val_sv = trim_sv(val_sv.substr(0U, bang));
            }
            const std::string val = ascii_lower(val_sv);
            if (val == "evenodd") out_evenodd = true;
            else if (val == "nonzero") out_evenodd = false;
        }
    };

    struct Mat2D {
        float a = 1.0F, b = 0.0F, c = 0.0F, d = 1.0F, e = 0.0F, f = 0.0F;
        bool is_identity() const noexcept {
            constexpr float kEps = 1.0e-6F;
            return std::fabs(a - 1.0F) < kEps && std::fabs(b) < kEps &&
                   std::fabs(c) < kEps && std::fabs(d - 1.0F) < kEps &&
                   std::fabs(e) < kEps && std::fabs(f) < kEps;
        }
    };
    auto mat_mul = [](const Mat2D& m1, const Mat2D& m2) noexcept -> Mat2D {
        return Mat2D{
            m1.a * m2.a + m1.c * m2.b,
            m1.b * m2.a + m1.d * m2.b,
            m1.a * m2.c + m1.c * m2.d,
            m1.b * m2.c + m1.d * m2.d,
            m1.a * m2.e + m1.c * m2.f + m1.e,
            m1.b * m2.e + m1.d * m2.f + m1.f};
    };
    auto parse_svg_transform = [&](std::string_view s) -> Mat2D {
        Mat2D acc{};
        size_t p = 0U;
        while (p < s.size()) {
            while (p < s.size() && (s[p] == ' ' || s[p] == '\t' || s[p] == '\n' ||
                                    s[p] == '\r' || s[p] == ',')) {
                ++p;
            }
            const size_t fn_s = p;
            while (p < s.size() && ((s[p] >= 'a' && s[p] <= 'z') || (s[p] >= 'A' && s[p] <= 'Z'))) ++p;
            if (p == fn_s) break;
            const std::string fn = ascii_lower(s.substr(fn_s, p - fn_s));
            while (p < s.size() && (s[p] == ' ' || s[p] == '\t')) ++p;
            if (p >= s.size() || s[p] != '(') break;
            ++p;
            const size_t rp = s.find(')', p);
            if (rp == std::string_view::npos) break;
            const std::string_view args_sv = s.substr(p, rp - p);
            p = rp + 1U;
            std::vector<float> vals;
            size_t ap = 0U;
            while (ap < args_sv.size()) {
                while (ap < args_sv.size() && (args_sv[ap] == ' ' || args_sv[ap] == '\t' ||
                                              args_sv[ap] == '\n' || args_sv[ap] == '\r' ||
                                              args_sv[ap] == ',')) {
                    ++ap;
                }
                if (ap >= args_sv.size()) break;
                const size_t ns = ap;
                if (args_sv[ap] == '+' || args_sv[ap] == '-') ++ap;
                while (ap < args_sv.size() && args_sv[ap] >= '0' && args_sv[ap] <= '9') ++ap;
                if (ap < args_sv.size() && args_sv[ap] == '.') {
                    ++ap;
                    while (ap < args_sv.size() && args_sv[ap] >= '0' && args_sv[ap] <= '9') ++ap;
                }
                if (ap < args_sv.size() && (args_sv[ap] == 'e' || args_sv[ap] == 'E')) {
                    const size_t ep = ap++;
                    if (ap < args_sv.size() && (args_sv[ap] == '+' || args_sv[ap] == '-')) ++ap;
                    const size_t d0 = ap;
                    while (ap < args_sv.size() && args_sv[ap] >= '0' && args_sv[ap] <= '9') ++ap;
                    if (ap == d0) ap = ep;
                }
                if (ap == ns) break;
                const std::string nb(args_sv.substr(ns, ap - ns));
                float fv = 0.0F;
                if (safe_double_to_float(std::strtod(nb.c_str(), nullptr), fv)) vals.push_back(fv);
            }
            Mat2D m{};
            if (fn == "translate" && !vals.empty()) {
                m.e = vals[0];
                m.f = (vals.size() >= 2U) ? vals[1] : 0.0F;
            } else if (fn == "scale" && !vals.empty()) {
                m.a = vals[0];
                m.d = (vals.size() >= 2U) ? vals[1] : vals[0];
            } else if (fn == "rotate" && !vals.empty()) {
                const double rad = static_cast<double>(vals[0]) * kDegToRad;
                const float cs = static_cast<float>(std::cos(rad));
                const float sn = static_cast<float>(std::sin(rad));
                if (vals.size() >= 3U) {
                    const Mat2D t1{1.0F, 0.0F, 0.0F, 1.0F, vals[1], vals[2]};
                    const Mat2D r{cs, sn, -sn, cs, 0.0F, 0.0F};
                    const Mat2D t2{1.0F, 0.0F, 0.0F, 1.0F, -vals[1], -vals[2]};
                    m = mat_mul(mat_mul(t1, r), t2);
                } else {
                    m = Mat2D{cs, sn, -sn, cs, 0.0F, 0.0F};
                }
            } else if (fn == "skewx" && !vals.empty()) {
                float sk = 0.0F;
                if (!safe_double_to_float(std::tan(static_cast<double>(vals[0]) * kDegToRad), sk)) continue;
                m.c = sk;
            } else if (fn == "skewy" && !vals.empty()) {
                float sk = 0.0F;
                if (!safe_double_to_float(std::tan(static_cast<double>(vals[0]) * kDegToRad), sk)) continue;
                m.b = sk;
            } else if (fn == "matrix" && vals.size() >= 6U) {
                m = Mat2D{vals[0], vals[1], vals[2], vals[3], vals[4], vals[5]};
            } else {
                continue;
            }
            acc = mat_mul(acc, m);
        }
        return acc;
    };

    auto parse_svg_len = [&](std::string_view raw, float basis_px, float font_px, bool& ok_out) -> float {
        ok_out = false;
        raw = trim_sv(raw);
        if (raw.empty()) return 0.0F;
        char* ep = nullptr;
        const std::string buf(raw);
        const double v = std::strtod(buf.c_str(), &ep);
        if (ep == buf.c_str() || !std::isfinite(v)) return 0.0F;
        const std::string unit = ascii_lower(std::string_view(ep));
        double scaled = v;
        if (unit.empty() || unit == "px") {
            scaled = v;
        } else if (unit == "%") {
            scaled = (v / static_cast<double>(GRAVITY_CSS_PERCENT_FULL)) * static_cast<double>(basis_px);
        } else if (unit == "em") {
            scaled = v * static_cast<double>(font_px);
        } else if (unit == "rem") {
            scaled = v * static_cast<double>(opts.root_font_px);
        } else if (unit == "pt") {
            scaled = v * kDpiBase / kPtPerIn;
        } else if (unit == "in") {
            scaled = v * kDpiBase;
        } else if (unit == "cm") {
            scaled = v * kDpiBase / kCmPerIn;
        } else if (unit == "mm") {
            scaled = v * kDpiBase / kMmPerIn;
        }
        float out = 0.0F;
        if (!safe_double_to_float(scaled, out)) return 0.0F;
        ok_out = true;
        return out;
    };

    struct SvgClipPathBuilder {
        GravityCssClipPath& cp;
        Mat2D mat{};
        float cur_x = 0.0F;
        float cur_y = 0.0F;
        float start_x = 0.0F;
        float start_y = 0.0F;
        uint16_t sub_start = 0U;
        bool has_open_sub = false;

        void add_pt(float x, float y) noexcept {
            const float tx = mat.a * x + mat.c * y + mat.e;
            const float ty = mat.b * x + mat.d * y + mat.f;
            if (!std::isfinite(tx) || !std::isfinite(ty)) return;
            if (cp.path_point_count >= static_cast<uint16_t>(GRAVITY_CSS_CLIP_PATH_MAX_SEGMENTS)) return;
            if (cp.path_point_count > sub_start) {
                const float px = cp.path_xy[(cp.path_point_count - 1U) * 2U + 0U];
                const float py = cp.path_xy[(cp.path_point_count - 1U) * 2U + 1U];
                if (std::fabs(px - tx) < kDedupEps && std::fabs(py - ty) < kDedupEps) return;
            }
            cp.path_xy[cp.path_point_count * 2U + 0U] = tx;
            cp.path_xy[cp.path_point_count * 2U + 1U] = ty;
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
            cur_x = x; cur_y = y;
            add_pt(x, y);
        }
        void quad_to(float cx, float cy, float x, float y) noexcept {
            if (!has_open_sub) move_to(cur_x, cur_y);
            const float x0 = cur_x, y0 = cur_y;
            for (int s = 1; s <= kQuadSteps; ++s) {
                const float t = static_cast<float>(s) / static_cast<float>(kQuadSteps);
                const float mt = 1.0F - t;
                add_pt(mt * mt * x0 + 2.0F * mt * t * cx + t * t * x,
                       mt * mt * y0 + 2.0F * mt * t * cy + t * t * y);
            }
            cur_x = x; cur_y = y;
        }
        void cubic_to(float c1x, float c1y, float c2x, float c2y, float x, float y) noexcept {
            if (!has_open_sub) move_to(cur_x, cur_y);
            const float x0 = cur_x, y0 = cur_y;
            for (int s = 1; s <= kCubicSteps; ++s) {
                const float t = static_cast<float>(s) / static_cast<float>(kCubicSteps);
                const float mt = 1.0F - t;
                const float mt2 = mt * mt;
                const float t2 = t * t;
                add_pt(mt2 * mt * x0 + 3.0F * mt2 * t * c1x + 3.0F * mt * t2 * c2x + t2 * t * x,
                       mt2 * mt * y0 + 3.0F * mt2 * t * c1y + 3.0F * mt * t2 * c2y + t2 * t * y);
            }
            cur_x = x; cur_y = y;
        }
        void arc_to(float rx_in, float ry_in, float x_rot_deg, bool large_arc, bool sweep,
                    float x2, float y2) noexcept {
            if (!has_open_sub) move_to(cur_x, cur_y);
            const double x1 = static_cast<double>(cur_x), y1 = static_cast<double>(cur_y);
            const double ex = static_cast<double>(x2), ey = static_cast<double>(y2);
            constexpr double kMinChord = 1.0e-4;
            constexpr double kMinRad = 1.0e-5;
            constexpr double kDenEps = 1.0e-12;
            constexpr double kStepDiv = 8.0;
            constexpr int kArcMin = 2;
            constexpr int kArcMax = 16;
            if (std::hypot(ex - x1, ey - y1) < kMinChord) return;
            double rx = std::fabs(static_cast<double>(rx_in));
            double ry = std::fabs(static_cast<double>(ry_in));
            if (rx < kMinRad || ry < kMinRad) { line_to(x2, y2); return; }
            const double phi = static_cast<double>(x_rot_deg) * kDegToRad;
            const double cphi = std::cos(phi), sphi = std::sin(phi);
            const double dx2 = 0.5 * (x1 - ex), dy2 = 0.5 * (y1 - ey);
            const double x1p = cphi * dx2 + sphi * dy2;
            const double y1p = -sphi * dx2 + cphi * dy2;
            const double lam = (x1p * x1p) / (rx * rx) + (y1p * y1p) / (ry * ry);
            if (!std::isfinite(lam)) return;
            if (lam > 1.0) { const double sc = std::sqrt(lam); rx *= sc; ry *= sc; }
            const double rx2 = rx * rx, ry2 = ry * ry, x1p2 = x1p * x1p, y1p2 = y1p * y1p;
            const double num = std::max(0.0, rx2 * ry2 - rx2 * y1p2 - ry2 * x1p2);
            const double den = std::max(kDenEps, rx2 * y1p2 + ry2 * x1p2);
            const double coef = ((large_arc == sweep) ? -1.0 : 1.0) * std::sqrt(num / den);
            const double cxp = coef * (rx * y1p / ry);
            const double cyp = coef * (-ry * x1p / rx);
            const double cx = cphi * cxp - sphi * cyp + 0.5 * (x1 + ex);
            const double cy = sphi * cxp + cphi * cyp + 0.5 * (y1 + ey);
            auto vec_ang = [&](double ux, double uy, double vx, double vy) noexcept -> double {
                const double dot = ux * vx + uy * vy;
                const double len = std::max(kDenEps, std::hypot(ux, uy) * std::hypot(vx, vy));
                const double a = std::acos(std::clamp(dot / len, -1.0, 1.0));
                return (ux * vy - uy * vx < 0.0) ? -a : a;
            };
            const double vx1 = (x1p - cxp) / rx, vy1 = (y1p - cyp) / ry;
            const double vx2 = (-x1p - cxp) / rx, vy2 = (-y1p - cyp) / ry;
            const double theta1 = vec_ang(1.0, 0.0, vx1, vy1);
            double dtheta = vec_ang(vx1, vy1, vx2, vy2);
            if (!sweep && dtheta > 0.0) dtheta -= 2.0 * kPiD;
            else if (sweep && dtheta < 0.0) dtheta += 2.0 * kPiD;
            if (!std::isfinite(theta1) || !std::isfinite(dtheta)) return;
            const double raw_steps = std::ceil(std::fabs(dtheta) / (kPiD / kStepDiv));
            if (!std::isfinite(raw_steps)) return;
            const int steps = static_cast<int>(std::clamp(
                raw_steps, static_cast<double>(kArcMin), static_cast<double>(kArcMax)));
            for (int s = 1; s <= steps; ++s) {
                const double ang = theta1 + dtheta * (static_cast<double>(s) / static_cast<double>(steps));
                const double ca = std::cos(ang), sa = std::sin(ang);
                const double pxd = cphi * (rx * ca) - sphi * (ry * sa) + cx;
                const double pyd = sphi * (rx * ca) + cphi * (ry * sa) + cy;
                if (std::isfinite(pxd) && std::isfinite(pyd) &&
                    std::fabs(pxd) <= kMaxFloatD && std::fabs(pyd) <= kMaxFloatD) {
                    add_pt(static_cast<float>(pxd), static_cast<float>(pyd));
                }
            }
            cur_x = x2; cur_y = y2;
        }
        void close_subpath() noexcept {
            cur_x = start_x; cur_y = start_y;
            finish_subpath();
        }
    };

    auto append_svg_path_d = [&](std::string_view d, SvgClipPathBuilder& b) {
        size_t i = 0U;
        const size_t n = d.size();
        auto skip_sep = [&]() noexcept {
            while (i < n && (d[i] == ' ' || d[i] == '\t' || d[i] == '\n' ||
                             d[i] == '\r' || d[i] == ',')) {
                ++i;
            }
        };
        auto read_num = [&](float& out_v) noexcept -> bool {
            skip_sep();
            if (i >= n) return false;
            const size_t st = i;
            if (d[i] == '+' || d[i] == '-') ++i;
            bool dig = false;
            while (i < n && d[i] >= '0' && d[i] <= '9') { dig = true; ++i; }
            if (i < n && d[i] == '.') {
                ++i;
                while (i < n && d[i] >= '0' && d[i] <= '9') { dig = true; ++i; }
            }
            if (!dig) { i = st; return false; }
            if (i < n && (d[i] == 'e' || d[i] == 'E')) {
                const size_t ep = i++;
                if (i < n && (d[i] == '+' || d[i] == '-')) ++i;
                bool ed = false;
                while (i < n && d[i] >= '0' && d[i] <= '9') { ed = true; ++i; }
                if (!ed) i = ep;
            }
            constexpr size_t kBufCap = 64U;
            char buf[kBufCap]{};
            const size_t len = std::min(i - st, sizeof(buf) - 1U);
            std::memcpy(buf, d.data() + st, len);
            return safe_double_to_float(std::strtod(buf, nullptr), out_v);
        };
        auto read_flag = [&](bool& out_f) noexcept -> bool {
            skip_sep();
            if (i >= n || (d[i] != '0' && d[i] != '1')) return false;
            out_f = (d[i++] == '1');
            return true;
        };
        char cmd = '\0';
        char last_cmd = '\0';
        float last_cx = 0.0F, last_cy = 0.0F;
        while (true) {
            skip_sep();
            if (i >= n) break;
            const char ch = d[i];
            if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z')) {
                cmd = ch;
                ++i;
            } else if (cmd == '\0') {
                break;
            }
            const bool rel = (cmd >= 'a' && cmd <= 'z');
            const char up = rel ? static_cast<char>(cmd - 'a' + 'A') : cmd;
            if (up == 'Z') {
                b.close_subpath();
                last_cmd = up;
                cmd = '\0';
            } else if (up == 'M' || up == 'L' || up == 'T') {
                float x = 0.0F, y = 0.0F;
                if (!read_num(x) || !read_num(y)) break;
                if (rel) { x += b.cur_x; y += b.cur_y; }
                if (up == 'M') { b.move_to(x, y); cmd = rel ? 'l' : 'L'; }
                else if (up == 'L') { b.line_to(x, y); }
                else {
                    const float qx = (last_cmd == 'Q' || last_cmd == 'T') ? (2.0F * b.cur_x - last_cx) : b.cur_x;
                    const float qy = (last_cmd == 'Q' || last_cmd == 'T') ? (2.0F * b.cur_y - last_cy) : b.cur_y;
                    b.quad_to(qx, qy, x, y);
                    last_cx = qx; last_cy = qy;
                }
                last_cmd = up;
            } else if (up == 'H' || up == 'V') {
                float v = 0.0F;
                if (!read_num(v)) break;
                if (up == 'H') b.line_to(rel ? (b.cur_x + v) : v, b.cur_y);
                else b.line_to(b.cur_x, rel ? (b.cur_y + v) : v);
                last_cmd = up;
            } else if (up == 'Q') {
                float qx = 0.0F, qy = 0.0F, x = 0.0F, y = 0.0F;
                if (!read_num(qx) || !read_num(qy) || !read_num(x) || !read_num(y)) break;
                if (rel) { qx += b.cur_x; qy += b.cur_y; x += b.cur_x; y += b.cur_y; }
                b.quad_to(qx, qy, x, y);
                last_cx = qx; last_cy = qy; last_cmd = up;
            } else if (up == 'C') {
                float c1x = 0.0F, c1y = 0.0F, c2x = 0.0F, c2y = 0.0F, x = 0.0F, y = 0.0F;
                if (!read_num(c1x) || !read_num(c1y) || !read_num(c2x) || !read_num(c2y) ||
                    !read_num(x) || !read_num(y)) break;
                if (rel) { c1x += b.cur_x; c1y += b.cur_y; c2x += b.cur_x; c2y += b.cur_y; x += b.cur_x; y += b.cur_y; }
                b.cubic_to(c1x, c1y, c2x, c2y, x, y);
                last_cx = c2x; last_cy = c2y; last_cmd = up;
            } else if (up == 'S') {
                float c2x = 0.0F, c2y = 0.0F, x = 0.0F, y = 0.0F;
                if (!read_num(c2x) || !read_num(c2y) || !read_num(x) || !read_num(y)) break;
                if (rel) { c2x += b.cur_x; c2y += b.cur_y; x += b.cur_x; y += b.cur_y; }
                const float c1x = (last_cmd == 'C' || last_cmd == 'S') ? (2.0F * b.cur_x - last_cx) : b.cur_x;
                const float c1y = (last_cmd == 'C' || last_cmd == 'S') ? (2.0F * b.cur_y - last_cy) : b.cur_y;
                b.cubic_to(c1x, c1y, c2x, c2y, x, y);
                last_cx = c2x; last_cy = c2y; last_cmd = up;
            } else if (up == 'A') {
                float rx = 0.0F, ry = 0.0F, rot = 0.0F, x = 0.0F, y = 0.0F;
                bool la = false, sw = false;
                if (!read_num(rx) || !read_num(ry) || !read_num(rot) ||
                    !read_flag(la) || !read_flag(sw) || !read_num(x) || !read_num(y)) break;
                if (rel) { x += b.cur_x; y += b.cur_y; }
                b.arc_to(rx, ry, rot, la, sw, x, y);
                last_cmd = up;
            } else {
                break;
            }
        }
        b.finish_subpath();
    };

    auto add_shape_into_cp = [&](auto& self_fn,
                                 GravityNodeId shape_node,
                                 const Mat2D& base_mat,
                                 float basis_w,
                                 float basis_h,
                                 float font_px,
                                 int depth,
                                 GravityCssClipPath& cp,
                                 bool& out_evenodd) -> void {
        if (depth > kMaxUseDepth || shape_node == GRAVITY_NODE_INVALID ||
            gravity_dom_node_kind(doc, shape_node) != GRAVITY_NODE_ELEMENT) {
            return;
        }
        if (shape_node < tree->styles.size() &&
            tree->styles[shape_node].display == GRAVITY_DISPLAY_NONE) {
            return;
        }
        const GravityStrSpan tsp = gravity_dom_node_tag_name(doc, shape_node);
        if (tsp.data == nullptr || tsp.length == 0U) return;
        const std::string tag = ascii_lower(std::string_view(tsp.data, tsp.length));

        const std::string cr = ascii_lower(trim_sv(get_attr_ci(shape_node, "clip-rule")));
        if (cr == "evenodd") out_evenodd = true;
        else if (cr == "nonzero") out_evenodd = false;
        const std::string st_attr = get_attr_ci(shape_node, "style");
        if (!st_attr.empty()) apply_inline_style_clip_rule(st_attr, out_evenodd);

        const std::string xf_s = get_attr_ci(shape_node, "transform");
        const Mat2D cur_mat = xf_s.empty() ? base_mat : mat_mul(base_mat, parse_svg_transform(xf_s));

        if (tag == "use") {
            std::string href = get_attr_ci(shape_node, "href");
            if (href.empty()) href = get_attr_ci(shape_node, "xlink:href");
            const std::string_view href_sv = trim_sv(href);
            if (href_sv.size() >= 2U && href_sv.front() == '#') {
                const auto eit = elem_by_id.find(std::string(href_sv.substr(1U)));
                if (eit != elem_by_id.end()) {
                    bool ok = false;
                    const float ux = parse_svg_len(get_attr_ci(shape_node, "x"), basis_w, font_px, ok);
                    const float uy = parse_svg_len(get_attr_ci(shape_node, "y"), basis_h, font_px, ok);
                    const Mat2D use_mat = mat_mul(cur_mat, Mat2D{1.0F, 0.0F, 0.0F, 1.0F, ux, uy});
                    self_fn(self_fn, eit->second, use_mat, basis_w, basis_h, font_px, depth + 1, cp, out_evenodd);
                }
            }
            return;
        }

        SvgClipPathBuilder b{cp, cur_mat};
        if (tag == "rect") {
            bool ok_x = false, ok_y = false, ok_w = false, ok_h = false, ok_rx = false, ok_ry = false;
            const float x = parse_svg_len(get_attr_ci(shape_node, "x"), basis_w, font_px, ok_x);
            const float y = parse_svg_len(get_attr_ci(shape_node, "y"), basis_h, font_px, ok_y);
            const float w = parse_svg_len(get_attr_ci(shape_node, "width"), basis_w, font_px, ok_w);
            const float h = parse_svg_len(get_attr_ci(shape_node, "height"), basis_h, font_px, ok_h);
            if (!ok_w || !ok_h || w <= 0.0F || h <= 0.0F) return;
            float rx = parse_svg_len(get_attr_ci(shape_node, "rx"), basis_w, font_px, ok_rx);
            float ry = parse_svg_len(get_attr_ci(shape_node, "ry"), basis_h, font_px, ok_ry);
            if (ok_rx && !ok_ry) ry = rx;
            else if (!ok_rx && ok_ry) rx = ry;
            rx = std::clamp(rx, 0.0F, w * 0.5F);
            ry = std::clamp(ry, 0.0F, h * 0.5F);
            if (rx <= 0.0F && ry <= 0.0F) {
                b.move_to(x, y);
                b.line_to(x + w, y);
                b.line_to(x + w, y + h);
                b.line_to(x, y + h);
                b.close_subpath();
            } else {
                b.move_to(x + rx, y);
                b.line_to(x + w - rx, y);
                b.arc_to(rx, ry, 0.0F, false, true, x + w, y + ry);
                b.line_to(x + w, y + h - ry);
                b.arc_to(rx, ry, 0.0F, false, true, x + w - rx, y + h);
                b.line_to(x + rx, y + h);
                b.arc_to(rx, ry, 0.0F, false, true, x, y + h - ry);
                b.line_to(x, y + ry);
                b.arc_to(rx, ry, 0.0F, false, true, x + rx, y);
                b.close_subpath();
            }
        } else if (tag == "circle" || tag == "ellipse") {
            bool ok_cx = false, ok_cy = false, ok_r = false, ok_rx = false, ok_ry = false;
            const float cx = parse_svg_len(get_attr_ci(shape_node, "cx"), basis_w, font_px, ok_cx);
            const float cy = parse_svg_len(get_attr_ci(shape_node, "cy"), basis_h, font_px, ok_cy);
            float rx = 0.0F, ry = 0.0F;
            if (tag == "circle") {
                const float diag = std::hypot(basis_w, basis_h) / std::sqrt(2.0F);
                rx = ry = parse_svg_len(get_attr_ci(shape_node, "r"), diag, font_px, ok_r);
            } else {
                rx = parse_svg_len(get_attr_ci(shape_node, "rx"), basis_w, font_px, ok_rx);
                ry = parse_svg_len(get_attr_ci(shape_node, "ry"), basis_h, font_px, ok_ry);
            }
            if (rx <= 0.0F || ry <= 0.0F) return;
            for (int si = 0; si < kCircleFallbackSegs; ++si) {
                const double ang = (2.0 * kPiD * static_cast<double>(si)) / static_cast<double>(kCircleFallbackSegs);
                const float px = cx + rx * static_cast<float>(std::cos(ang));
                const float py = cy + ry * static_cast<float>(std::sin(ang));
                if (si == 0) b.move_to(px, py);
                else b.line_to(px, py);
            }
            b.close_subpath();
        } else if (tag == "polygon" || tag == "polyline") {
            const std::string pts = get_attr_ci(shape_node, "points");
            std::vector<float> coords;
            size_t pi = 0U;
            while (pi < pts.size()) {
                while (pi < pts.size() && (pts[pi] == ' ' || pts[pi] == '\t' ||
                                           pts[pi] == '\n' || pts[pi] == '\r' || pts[pi] == ',')) {
                    ++pi;
                }
                if (pi >= pts.size()) break;
                const size_t ns = pi;
                if (pts[pi] == '+' || pts[pi] == '-') ++pi;
                while (pi < pts.size() && pts[pi] >= '0' && pts[pi] <= '9') ++pi;
                if (pi < pts.size() && pts[pi] == '.') {
                    ++pi;
                    while (pi < pts.size() && pts[pi] >= '0' && pts[pi] <= '9') ++pi;
                }
                if (pi < pts.size() && (pts[pi] == 'e' || pts[pi] == 'E')) {
                    const size_t ep = pi++;
                    if (pi < pts.size() && (pts[pi] == '+' || pts[pi] == '-')) ++pi;
                    const size_t d0 = pi;
                    while (pi < pts.size() && pts[pi] >= '0' && pts[pi] <= '9') ++pi;
                    if (pi == d0) pi = ep;
                }
                if (pi == ns) break;
                const std::string nb(pts.substr(ns, pi - ns));
                float fv = 0.0F;
                if (safe_double_to_float(std::strtod(nb.c_str(), nullptr), fv)) coords.push_back(fv);
            }
            for (size_t ci = 0U; ci + 1U < coords.size(); ci += 2U) {
                if (ci == 0U) b.move_to(coords[ci], coords[ci + 1U]);
                else b.line_to(coords[ci], coords[ci + 1U]);
            }
            b.close_subpath();
        } else if (tag == "path") {
            const std::string d = get_attr_ci(shape_node, "d");
            if (!d.empty()) append_svg_path_d(d, b);
        }
    };

    for (const auto& [target_nid, frag_id] : url_clip_nodes) {
        const auto cpit = clip_by_id.find(frag_id);
        if (cpit == clip_by_id.end()) {
            tree->ext_styles[target_nid].clip_path = GravityCssClipPath{};
            continue;
        }
        const GravityNodeId cp_el = cpit->second;
        const bool is_obb =
            (ascii_lower(trim_sv(get_attr_ci(cp_el, "clippathunits"))) == "objectboundingbox");
        const float zoom_sc =
            (tree->ext_styles[target_nid].effective_zoom > 0.0F)
                ? tree->ext_styles[target_nid].effective_zoom
                : 1.0F;
        const float font_px =
            (target_nid < tree->styles.size() && tree->styles[target_nid].font_size_px > 0.0F)
                ? tree->styles[target_nid].font_size_px
                : opts.root_font_px;
        const std::string cp_xf_s = get_attr_ci(cp_el, "transform");
        const Mat2D cp_xf = cp_xf_s.empty() ? Mat2D{} : parse_svg_transform(cp_xf_s);

        std::vector<GravityNodeId> clip_kids;
        for (GravityNodeId ch = gravity_dom_node_first_child(doc, cp_el);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_next_sibling(doc, ch)) {
            if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_ELEMENT) {
                clip_kids.push_back(ch);
            }
        }

        GravityCssClipPath out_cp{};
        out_cp.reference_box = GRAVITY_BOX_AREA_BORDER_BOX;
        bool handled_analytic = false;
        if (clip_kids.size() == 1U && cp_xf.is_identity() &&
            get_attr_ci(clip_kids[0], "transform").empty()) {
            const GravityNodeId k0 = clip_kids[0];
            if (k0 >= tree->styles.size() || tree->styles[k0].display != GRAVITY_DISPLAY_NONE) {
                const GravityStrSpan tsp = gravity_dom_node_tag_name(doc, k0);
                const std::string kt = (tsp.data != nullptr)
                                           ? ascii_lower(std::string_view(tsp.data, tsp.length))
                                           : std::string{};
                if (kt == "circle" || kt == "ellipse") {
                    bool ok_cx = false, ok_cy = false, ok_r = false, ok_rx = false, ok_ry = false;
                    const float bw = is_obb ? 1.0F : opts.viewport_width_px;
                    const float bh = is_obb ? 1.0F : opts.viewport_height_px;
                    const float cx = parse_svg_len(get_attr_ci(k0, "cx"), bw, font_px, ok_cx);
                    const float cy = parse_svg_len(get_attr_ci(k0, "cy"), bh, font_px, ok_cy);
                    if (kt == "circle") {
                        const float diag = is_obb ? 1.0F : (std::hypot(bw, bh) / std::sqrt(2.0F));
                        const float rad = parse_svg_len(get_attr_ci(k0, "r"), diag, font_px, ok_r);
                        if (ok_r && rad > 0.0F) {
                            /* CSS Masking 1 §7.1: objectBoundingBox scales <circle> anisotropically
                               by (bbox.w, bbox.h), producing an ellipse with rx=rad*w, ry=rad*h. */
                            out_cp.kind = is_obb ? GRAVITY_CLIP_PATH_ELLIPSE : GRAVITY_CLIP_PATH_CIRCLE;
                            out_cp.point_count = kClipExtParamsTagLocal;
                            out_cp.poly_xy[kClipIdxCxPct] = is_obb ? cx : 0.0F;
                            out_cp.poly_xy[kClipIdxCxPx] = is_obb ? 0.0F : (cx * zoom_sc);
                            out_cp.poly_xy[kClipIdxCyPct] = is_obb ? cy : 0.0F;
                            out_cp.poly_xy[kClipIdxCyPx] = is_obb ? 0.0F : (cy * zoom_sc);
                            out_cp.poly_xy[kClipIdxRxMode] = 0.0F;
                            out_cp.poly_xy[kClipIdxRxPct] = is_obb ? rad : 0.0F;
                            out_cp.poly_xy[kClipIdxRxPx] = is_obb ? 0.0F : (rad * zoom_sc);
                            if (is_obb) {
                                out_cp.poly_xy[kClipIdxRyMode] = 0.0F;
                                out_cp.poly_xy[kClipIdxRyPct] = rad;
                                out_cp.poly_xy[kClipIdxRyPx] = 0.0F;
                            }
                            handled_analytic = true;
                        }
                    } else {
                        const float rx = parse_svg_len(get_attr_ci(k0, "rx"), bw, font_px, ok_rx);
                        const float ry = parse_svg_len(get_attr_ci(k0, "ry"), bh, font_px, ok_ry);
                        if (ok_rx && ok_ry && rx > 0.0F && ry > 0.0F) {
                            out_cp.kind = GRAVITY_CLIP_PATH_ELLIPSE;
                            out_cp.point_count = kClipExtParamsTagLocal;
                            out_cp.poly_xy[kClipIdxCxPct] = is_obb ? cx : 0.0F;
                            out_cp.poly_xy[kClipIdxCxPx] = is_obb ? 0.0F : (cx * zoom_sc);
                            out_cp.poly_xy[kClipIdxCyPct] = is_obb ? cy : 0.0F;
                            out_cp.poly_xy[kClipIdxCyPx] = is_obb ? 0.0F : (cy * zoom_sc);
                            out_cp.poly_xy[kClipIdxRxMode] = 0.0F;
                            out_cp.poly_xy[kClipIdxRxPct] = is_obb ? rx : 0.0F;
                            out_cp.poly_xy[kClipIdxRxPx] = is_obb ? 0.0F : (rx * zoom_sc);
                            out_cp.poly_xy[kClipIdxRyMode] = 0.0F;
                            out_cp.poly_xy[kClipIdxRyPct] = is_obb ? ry : 0.0F;
                            out_cp.poly_xy[kClipIdxRyPx] = is_obb ? 0.0F : (ry * zoom_sc);
                            handled_analytic = true;
                        }
                    }
                }
            }
        }

        if (!handled_analytic) {
            out_cp.kind = GRAVITY_CLIP_PATH_PATH;
            bool evenodd = (ascii_lower(trim_sv(get_attr_ci(cp_el, "clip-rule"))) == "evenodd");
            const std::string cp_style = get_attr_ci(cp_el, "style");
            if (!cp_style.empty()) apply_inline_style_clip_rule(cp_style, evenodd);
            const Mat2D zoom_mat{zoom_sc, 0.0F, 0.0F, zoom_sc, 0.0F, 0.0F};
            const Mat2D child_base = is_obb ? Mat2D{} : mat_mul(zoom_mat, cp_xf);
            const float basis_w = is_obb ? 1.0F : opts.viewport_width_px;
            const float basis_h = is_obb ? 1.0F : opts.viewport_height_px;
            for (const GravityNodeId ch : clip_kids) {
                add_shape_into_cp(add_shape_into_cp, ch, child_base, basis_w, basis_h,
                                  font_px, 0, out_cp, evenodd);
            }
            out_cp.evenodd = evenodd;
            if (out_cp.path_subpath_count == 0U) {
                out_cp.point_count = kClipPathEmptyTag;
            } else if (is_obb) {
                out_cp.point_count = kClipPathObjectBBoxTag;
                if (!cp_xf.is_identity()) {
                    out_cp.inset_radius = 1.0F;
                    out_cp.params[0] = cp_xf.a;
                    out_cp.params[1] = cp_xf.b;
                    out_cp.params[2] = cp_xf.c;
                    out_cp.params[3] = cp_xf.d;
                    out_cp.inset_radii[0] = cp_xf.e * zoom_sc;
                    out_cp.inset_radii[1] = cp_xf.f * zoom_sc;
                }
            }
        }
        tree->ext_styles[target_nid].clip_path = out_cp;
    }
}

static void apply_meta_color_scheme_override(const GravityDocument* doc,
                                             GravityCssResolveOptions& opts) {
    if (doc == nullptr) return;
    const GravityNodeId root = gravity_document_root(doc);
    if (root == GRAVITY_NODE_INVALID) return;
    const GravityAtomTable* atoms = gravity_document_atoms_const(doc);
    if (atoms == nullptr) return;
    const GravityAtom meta_atom = GRAVITY_ATOM_META;
    const GravityAtom name_atom = GRAVITY_ATOM_ATTR_NAME;
    const GravityAtom content_atom = GRAVITY_ATOM_ATTR_CONTENT;

    bool found_meta = false;
    bool has_light = false;
    bool has_dark = false;
    std::vector<GravityNodeId> stk;
    stk.push_back(root);
    while (!stk.empty() && !found_meta) {
        const GravityNodeId cur = stk.back();
        stk.pop_back();
        const GravityNodeKind kind = gravity_dom_node_kind(doc, cur);
        if (kind == GRAVITY_NODE_ELEMENT || kind == GRAVITY_NODE_DOCUMENT) {
            if (kind == GRAVITY_NODE_ELEMENT &&
                gravity_dom_node_local_name(doc, cur) == meta_atom) {
                GravityStrSpan nm{};
                GravityStrSpan ct{};
                if (gravity_dom_element_get_attr(doc, cur, name_atom, &nm) &&
                    nm.data != nullptr &&
                    ascii_lower(std::string_view(nm.data, nm.length)) == "color-scheme" &&
                    gravity_dom_element_get_attr(doc, cur, content_atom, &ct) &&
                    ct.data != nullptr && ct.length > 0U) {
                    const std::string low = ascii_lower(std::string_view(ct.data, ct.length));
                    size_t i = 0U;
                    while (i < low.size()) {
                        while (i < low.size() && (low[i] == ' ' || low[i] == '\t' || low[i] == '\n' ||
                                                  low[i] == '\r' || low[i] == '\f')) {
                            ++i;
                        }
                        const size_t start = i;
                        while (i < low.size() && low[i] != ' ' && low[i] != '\t' && low[i] != '\n' &&
                               low[i] != '\r' && low[i] != '\f') {
                            ++i;
                        }
                        const std::string_view tok(low.data() + start, i - start);
                        if (tok == "light") has_light = true;
                        else if (tok == "dark") has_dark = true;
                    }
                    if (has_light || has_dark) {
                        found_meta = true;
                        break;
                    }
                }
            }
            for (GravityNodeId ch = gravity_dom_node_last_child(doc, cur);
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_prev_sibling(doc, ch)) {
                if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_ELEMENT) stk.push_back(ch);
            }
        }
    }
    /* CSS Color Adjust 1 §2.2 / w3c/csswg-drafts#13377:
       <meta name="color-scheme" content="dark"> selects dark; "light" selects light;
       "light dark" / "dark light" preserves the user preference. */
    if (found_meta) {
        if (has_dark && !has_light) opts.prefers_dark_color_scheme = true;
        else if (has_light && !has_dark) opts.prefers_dark_color_scheme = false;
    }
}

GravityStatus resolve_styles_core(
    const GravityDocument* doc,
    const GravityCssStylesheet* const* sheets,
    const GravityNodeId* sheet_scopes,
    size_t sheet_count,
    const GravityCssResolveOptions* options,
    const GravityCssContainerSizeEntry* container_sizes,
    size_t container_size_count,
    const GravityAllocator* allocator,
    GravityStyleTree** out_styles,
    GravityStyleTree* reuse_tree = nullptr,
    const GlobalLayerRegistry* prebuilt_layer_reg = nullptr,
    const CombinedSheetRuleIndex* prebuilt_combined_idx = nullptr) {
    if (doc == nullptr || out_styles == nullptr || (sheets == nullptr && sheet_count > 0U) ||
        (container_sizes == nullptr && container_size_count > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    *out_styles = nullptr;

    GravityCssResolveOptions opts =
        options != nullptr ? *options : gravity_css_default_resolve_options();
    apply_meta_color_scheme_override(doc, opts);
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();

    GravityStyleTree* tree = nullptr;
    const bool reusing = (reuse_tree != nullptr && reuse_tree->allocator == alloc);
    const float prev_root_font_px = reusing ? reuse_tree->fallback_style.font_size_px : -1.0F;
    if (reusing) {
        tree = reuse_tree;
        if (tree->cssom_unvisited_tree != nullptr) {
            gravity_css_style_tree_destroy(tree->cssom_unvisited_tree);
            tree->cssom_unvisited_tree = nullptr;
        }
    } else {
        void* mem = gravity_alloc_aligned(alloc, sizeof(GravityStyleTree), alignof(GravityStyleTree));
        if (mem == nullptr) return GRAVITY_ERR_OOM;
        tree = new (mem) GravityStyleTree();
        tree->allocator = alloc;
    }
    tree->fallback_style = gravity_css_initial_computed_style(opts.root_font_px);

    tree->fallback_ext = GravityComputedStyleExt{};
    tree->fallback_ext.justify_items = GRAVITY_ALIGN_STRETCH;
    tree->fallback_ext.align_items_flags = GRAVITY_ALIGN_FLAG_NORMAL;
    tree->fallback_ext.align_self_flags = GRAVITY_ALIGN_FLAG_NORMAL;
    tree->fallback_ext.justify_items_flags = GRAVITY_ALIGN_FLAG_NORMAL;
    tree->fallback_ext.justify_self_flags = GRAVITY_ALIGN_FLAG_NORMAL;
    tree->fallback_ext.justify_content_flags = GRAVITY_ALIGN_FLAG_NORMAL;
    tree->fallback_ext.align_content_flags = GRAVITY_ALIGN_FLAG_NORMAL;
    tree->fallback_ext.outline_color = tree->fallback_style.color;
    tree->fallback_ext.text_decoration_color = tree->fallback_style.color;
    tree->fallback_ext.column_rule_color = tree->fallback_style.color;
    tree->fallback_ext.column_rule_width_px = static_cast<float>(GRAVITY_CSS_BORDER_MEDIUM_PX);
    tree->fallback_ext.gradient_cx_pct = 50.0F;
    tree->fallback_ext.gradient_cy_pct = 50.0F;
    tree->fallback_ext.filter.brightness = 1.0F;
    tree->fallback_ext.filter.contrast = 1.0F;
    tree->fallback_ext.filter.opacity = 1.0F;
    tree->fallback_ext.backdrop_filter.brightness = 1.0F;
    tree->fallback_ext.backdrop_filter.contrast = 1.0F;
    tree->fallback_ext.backdrop_filter.opacity = 1.0F;
    tree->fallback_ext.transform_3d.m[0] = 1.0F;
    tree->fallback_ext.transform_3d.m[5] = 1.0F;
    tree->fallback_ext.transform_3d.m[10] = 1.0F;
    tree->fallback_ext.transform_3d.m[15] = 1.0F;
    tree->fallback_ext.line_height_number = -1.0F;
    tree->fallback_ext.writing_mode = GRAVITY_WM_HORIZONTAL_TB;
    tree->fallback_ext.text_orientation = GRAVITY_TEXT_ORIENT_MIXED;
    tree->fallback_ext.container_type = GRAVITY_CONTAINER_NONE;
    tree->fallback_ext.column_width = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
    tree->fallback_ext.column_gap = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
    tree->fallback_ext.text_wrap = GRAVITY_TEXT_WRAP_WRAP;
    tree->fallback_ext.flex_line_count = 0U;
    tree->fallback_ext.zoom = 1.0F;
    tree->fallback_ext.effective_zoom = 1.0F;

    const size_t node_cap = gravity_document_node_count(doc) + 1U;
    std::vector<GravityNodeId> prev_visited_nodes;
    if (!reusing || prev_root_font_px != tree->fallback_style.font_size_px) {
        tree->styles.assign(node_cap, tree->fallback_style);
        tree->ext_styles.assign(node_cap, tree->fallback_ext);
        tree->has_before.assign(node_cap, false);
        tree->has_after.assign(node_cap, false);
        tree->before_styles.clear();
        tree->after_styles.clear();
        tree->before_texts.clear();
        tree->after_texts.clear();
        tree->before_content_urls.clear();
        tree->after_content_urls.clear();
        tree->visited_nodes.clear();
    } else {
        /* Defer 18 KiB ext_styles reset to detached nodes only; live nodes overwrite in-place. */
        prev_visited_nodes = std::move(tree->visited_nodes);
        tree->visited_nodes.clear();
        for (const GravityNodeId vn : prev_visited_nodes) {
            if (vn < tree->has_before.size() && tree->has_before[vn]) {
                tree->has_before[vn] = false;
                if (vn < tree->before_texts.size()) tree->before_texts[vn].clear();
                if (vn < tree->before_content_urls.size()) tree->before_content_urls[vn].clear();
            }
            if (vn < tree->has_after.size() && tree->has_after[vn]) {
                tree->has_after[vn] = false;
                if (vn < tree->after_texts.size()) tree->after_texts[vn].clear();
                if (vn < tree->after_content_urls.size()) tree->after_content_urls[vn].clear();
            }
        }
        if (node_cap > tree->styles.size()) {
            tree->styles.resize(node_cap, tree->fallback_style);
            tree->ext_styles.resize(node_cap, tree->fallback_ext);
            tree->has_before.resize(node_cap, false);
            tree->has_after.resize(node_cap, false);
            if (!tree->before_styles.empty()) {
                tree->before_styles.resize(node_cap, tree->fallback_style);
                tree->before_texts.resize(node_cap);
                tree->before_content_urls.resize(node_cap);
            }
            if (!tree->after_styles.empty()) {
                tree->after_styles.resize(node_cap, tree->fallback_style);
                tree->after_texts.resize(node_cap);
                tree->after_content_urls.resize(node_cap);
            }
        }
    }
    tree->cached_doc = doc;
    if (reusing) {
        tree->page_info = GravityCssPageRuleInfo{};
        tree->has_container_queries = false;
        tree->active_pseudo_mask = 0U;
        tree->cached_valid = false;
        tree->font_faces.clear();
        tree->grid_tracks.clear();
        tree->grid_auto_tracks.clear();
        if (!tree->before_ext_styles.empty()) tree->before_ext_styles.clear();
        if (!tree->after_ext_styles.empty()) tree->after_ext_styles.clear();
        if (!tree->custom_vars.empty()) tree->custom_vars.clear();
        if (!tree->marker_styles.empty()) tree->marker_styles.clear();
        if (!tree->marker_texts.empty()) tree->marker_texts.clear();
        if (!tree->before_marker_styles.empty()) tree->before_marker_styles.clear();
        if (!tree->after_marker_styles.empty()) tree->after_marker_styles.clear();
        if (!tree->placeholder_styles.empty()) tree->placeholder_styles.clear();
        if (!tree->first_line_styles.empty()) tree->first_line_styles.clear();
        if (!tree->first_line_ext_styles.empty()) tree->first_line_ext_styles.clear();
        if (!tree->first_line_extra_values.empty()) tree->first_line_extra_values.clear();
        if (!tree->first_letter_styles.empty()) tree->first_letter_styles.clear();
        if (!tree->first_letter_ext_styles.empty()) tree->first_letter_ext_styles.clear();
        if (!tree->first_letter_extra_values.empty()) tree->first_letter_extra_values.clear();
        if (!tree->marker_ext_styles.empty()) tree->marker_ext_styles.clear();
        if (!tree->marker_extra_values.empty()) tree->marker_extra_values.clear();
        if (!tree->file_selector_button_styles.empty()) tree->file_selector_button_styles.clear();
        if (!tree->details_content_styles.empty()) tree->details_content_styles.clear();
        if (!tree->backdrop_styles.empty()) tree->backdrop_styles.clear();
        if (!tree->backdrop_ext_styles.empty()) tree->backdrop_ext_styles.clear();
        if (!tree->backdrop_vars.empty()) tree->backdrop_vars.clear();
        if (!tree->pre_anim_styles.empty()) tree->pre_anim_styles.clear();
        if (!tree->content_values.empty()) tree->content_values.clear();
        if (!tree->deferred_calcs.empty()) tree->deferred_calcs.clear();
        if (!tree->starting_styles.empty()) tree->starting_styles.clear();
        if (!tree->starting_ext_styles.empty()) tree->starting_ext_styles.clear();
        if (!tree->extra_css_values.empty()) tree->extra_css_values.clear();
        if (!tree->node_grid_extras.empty()) tree->node_grid_extras.clear();
        if (!tree->node_object_position_canon.empty()) tree->node_object_position_canon.clear();
        if (!tree->calc_size_extras.empty()) tree->calc_size_extras.clear();
        if (!tree->counter_increment_texts.empty()) tree->counter_increment_texts.clear();
        if (!tree->border_radius_pairs.empty()) tree->border_radius_pairs.clear();
    }

    const GravityCssStylesheet* cached_ua_sheet = nullptr;
    std::vector<const GravityCssStylesheet*> merged_sheets;
    std::vector<GravityNodeId> merged_scopes;
    if (opts.apply_ua_stylesheet) {
        struct CachedUaSheetHolder {
            GravityCssStylesheet* ptr = nullptr;
            CachedUaSheetHolder() {
                if (gravity_css_parse_stylesheet(kUserAgentCss, std::strlen(kUserAgentCss),
                                                 GRAVITY_CSS_ORIGIN_USER_AGENT,
                                                 gravity_default_allocator(), &ptr) != GRAVITY_OK) {
                    ptr = nullptr;
                }
            }
            ~CachedUaSheetHolder() {
                if (ptr != nullptr) gravity_css_stylesheet_destroy(ptr);
            }
            CachedUaSheetHolder(const CachedUaSheetHolder&) = delete;
            CachedUaSheetHolder& operator=(const CachedUaSheetHolder&) = delete;
        };
        static const CachedUaSheetHolder s_ua_sheet;
        cached_ua_sheet = s_ua_sheet.ptr;
        if (cached_ua_sheet != nullptr) {
            merged_sheets.push_back(cached_ua_sheet);
            merged_scopes.push_back(GRAVITY_NODE_INVALID);
        }
    }
    GravityCssStylesheet* ua_sheet = nullptr;
    for (size_t i = 0U; i < sheet_count; ++i) {
        if (sheets[i] != nullptr) {
            merged_sheets.push_back(sheets[i]);
            merged_scopes.push_back(sheet_scopes != nullptr ? sheet_scopes[i] : GRAVITY_NODE_INVALID);
        }
    }

    GlobalLayerRegistry local_layer_reg;
    if (prebuilt_layer_reg == nullptr) {
        local_layer_reg.build(merged_sheets);
    }
    const GlobalLayerRegistry& layer_reg =
        (prebuilt_layer_reg != nullptr) ? *prebuilt_layer_reg : local_layer_reg;

    PropertyRuleMap prop_rules;
    std::unordered_map<std::string, uint32_t> prop_rule_ranks;
    std::unordered_map<std::string, uint32_t> fn_rule_ranks;
    std::unordered_map<std::string, uint32_t> pos_try_ranks;
    struct ResolvedFontFaceWinner {
        uint32_t rank = 0U;
        GravityCssFontFaceRule rule{};
        std::string full_src_url;
        uint16_t weight_min = static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_NORMAL);
        uint16_t weight_max = static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_NORMAL);
    };
    std::unordered_map<std::string, ResolvedFontFaceWinner> ff_winners;
    std::vector<std::string> ff_order;
    for (size_t si = 0U; si < merged_sheets.size(); ++si) {
        const GravityCssStylesheet* sh = merged_sheets[si];
        if (sh == nullptr) continue;
        for (const auto& pr : sh->property_rules) {
            uint32_t rank = UINT32_MAX;
            if (!pr.layer.empty() && si < layer_reg.sheet_layer_ranks.size()) {
                auto rit = layer_reg.sheet_layer_ranks[si].find(pr.layer);
                rank = (rit != layer_reg.sheet_layer_ranks[si].end()) ? rit->second : 0U;
            }
            auto prev_it = prop_rule_ranks.find(pr.name);
            if (prev_it == prop_rule_ranks.end() || rank >= prev_it->second) {
                prop_rules[pr.name] = pr;
                prop_rule_ranks[pr.name] = rank;
            }
        }
        for (const auto& fn : sh->custom_functions) {
            uint32_t rank = UINT32_MAX;
            if (!fn.layer.empty() && si < layer_reg.sheet_layer_ranks.size()) {
                auto rit = layer_reg.sheet_layer_ranks[si].find(fn.layer);
                rank = (rit != layer_reg.sheet_layer_ranks[si].end()) ? rit->second : 0U;
            }
            auto prev_it = fn_rule_ranks.find(fn.name);
            if (prev_it == fn_rule_ranks.end() || rank >= prev_it->second) {
                tree->custom_functions[fn.name] = fn;
                fn_rule_ranks[fn.name] = rank;
            }
        }
        for (const auto& pt : sh->position_try_rules) {
            uint32_t rank = UINT32_MAX;
            if (!pt.layer.empty() && si < layer_reg.sheet_layer_ranks.size()) {
                auto rit = layer_reg.sheet_layer_ranks[si].find(pt.layer);
                rank = (rit != layer_reg.sheet_layer_ranks[si].end()) ? rit->second : 0U;
            }
            auto prev_it = pos_try_ranks.find(pt.name);
            if (prev_it == pos_try_ranks.end() || rank >= prev_it->second) {
                tree->position_try_rules[pt.name] = pt;
                pos_try_ranks[pt.name] = rank;
            }
        }
        for (const auto& r : sh->rules) {
            if (!r.container_queries.empty()) {
                tree->has_container_queries = true;
                break;
            }
        }
        for (const auto& pg : sh->page_rules) {
            tree->page_info.has_page_rule = true;
            if (pg.has_size) {
                tree->page_info.width_px = pg.width_px;
                tree->page_info.height_px = pg.height_px;
                tree->page_info.has_size = true;
            }
            if (pg.has_margins) {
                tree->page_info.margin_top = GravityCssLength{GRAVITY_LEN_PX, pg.margin_top_px, 0.0F};
                tree->page_info.margin_right = GravityCssLength{GRAVITY_LEN_PX, pg.margin_right_px, 0.0F};
                tree->page_info.margin_bottom = GravityCssLength{GRAVITY_LEN_PX, pg.margin_bottom_px, 0.0F};
                tree->page_info.margin_left = GravityCssLength{GRAVITY_LEN_PX, pg.margin_left_px, 0.0F};
                tree->page_info.has_margins = true;
            }
        }
        for (const auto& ff : sh->font_faces) {
            if (!ff.has_src || ff.src_url.empty()) continue;
            GravityCssFontFaceRule out_ff{};
            const size_t fn = std::min(ff.font_family.size(), static_cast<size_t>(GRAVITY_CSS_FONT_FAMILY_MAX - 1));
            std::memcpy(out_ff.font_family, ff.font_family.data(), fn);
            out_ff.font_family[fn] = '\0';
            /* CSS Values 4 §4.4: resolve @font-face relative src url() against owning stylesheet base URL. */
            const std::string resolved_src =
                (!ff.src_url.empty() && !sh->base_url.empty() && !ff.src_url.starts_with("data:"))
                    ? resolve_css_relative_url(sh->base_url, ff.src_url)
                    : ff.src_url;
            const size_t un = std::min(resolved_src.size(), static_cast<size_t>(GRAVITY_CSS_URL_MAX - 1));
            std::memcpy(out_ff.src_url, resolved_src.data(), un);
            out_ff.src_url[un] = '\0';
            const size_t in = std::min(ff.integrity.size(),
                                       static_cast<size_t>(GRAVITY_CSS_FONT_FAMILY_MAX - 1));
            std::memcpy(out_ff.integrity, ff.integrity.data(), in);
            out_ff.integrity[in] = '\0';
            const size_t urn = std::min(ff.unicode_range.size(),
                                        static_cast<size_t>(GRAVITY_CSS_FONT_FAMILY_MAX - 1));
            std::memcpy(out_ff.unicode_range, ff.unicode_range.data(), urn);
            out_ff.unicode_range[urn] = '\0';
            out_ff.font_weight = ff.font_weight;
            out_ff.credentials_mode = ff.credentials_mode;
            out_ff.italic = ff.italic;
            out_ff.has_src = ff.has_src;
            uint32_t ff_rank = UINT32_MAX;
            if (!ff.layer.empty() && si < layer_reg.sheet_layer_ranks.size()) {
                auto rit = layer_reg.sheet_layer_ranks[si].find(ff.layer);
                ff_rank = (rit != layer_reg.sheet_layer_ranks[si].end()) ? rit->second : 0U;
            }
            /* Preserve distinct unicode-range subsets (CSS Fonts 4 §4.5) while keeping @layer cascade overrides. */
            const std::string ff_key = ascii_lower(ff.font_family) + "|" +
                                       std::to_string(ff.font_weight_min) + "-" +
                                       std::to_string(ff.font_weight_max) + "|" +
                                       (ff.italic ? "i" : "n") +
                                       (ff.unicode_range.empty() ? std::string{} : ("|" + ascii_lower(ff.unicode_range)));
            auto fit = ff_winners.find(ff_key);
            ResolvedFontFaceWinner win{ff_rank, out_ff, resolved_src, ff.font_weight_min, ff.font_weight_max};
            if (fit == ff_winners.end()) {
                ff_order.push_back(ff_key);
                ff_winners.emplace(ff_key, std::move(win));
            } else if (ff_rank >= fit->second.rank) {
                fit->second = std::move(win);
            }
        }
    }
    tree->font_faces.clear();
    tree->font_face_src_urls.clear();
    tree->font_face_weight_ranges.clear();
    for (const std::string& fk : ff_order) {
        const auto& w = ff_winners[fk];
        tree->font_faces.push_back(w.rule);
        tree->font_face_src_urls.push_back(w.full_src_url);
        tree->font_face_weight_ranges.emplace_back(w.weight_min, w.weight_max);
    }

    std::unordered_map<GravityNodeId, GravityCssContainerSizeEntry> cq_map;
    if (container_sizes != nullptr && container_size_count > 0U) {
        cq_map.reserve(container_size_count);
        for (size_t i = 0U; i < container_size_count; ++i) {
            cq_map[container_sizes[i].container_node] = container_sizes[i];
        }
    }

    uint32_t active_pseudo_mask = 0U;
    bool has_visited_selector = false;
    bool visited_has_sibling_comb = false;
    bool visited_has_pseudo = false;
    auto inspect_visited_sel = [&](const ComplexSelector& sel) {
        if (!selector_contains_visited(sel)) return;
        has_visited_selector = true;
        if (sel.pseudo_element != PseudoElementKind::None) {
            visited_has_pseudo = true;
        }
        for (const auto& pt : sel.parts) {
            if (pt.combinator == Combinator::NextSibling ||
                pt.combinator == Combinator::SubsequentSibling) {
                visited_has_sibling_comb = true;
            }
        }
    };
    for (const GravityCssStylesheet* sh : merged_sheets) {
        if (sh == nullptr) continue;
        for (const auto& r : sh->rules) {
            for (const auto& sel : r.selectors) {
                if (sel.pseudo_element != PseudoElementKind::None) {
                    active_pseudo_mask |= (1U << static_cast<uint32_t>(sel.pseudo_element));
                }
                inspect_visited_sel(sel);
            }
            for (const auto& sb : r.scopes) {
                for (const auto& ss : sb.start_selectors) {
                    inspect_visited_sel(ss);
                }
                for (const auto& ls : sb.limit_selectors) {
                    inspect_visited_sel(ls);
                }
            }
        }
    }
    tree->active_pseudo_mask = active_pseudo_mask;
    tree->has_custom_scrollbar = false;
    tree->custom_scrollbar_w_px = 0.0F;
    tree->custom_scrollbar_h_px = 0.0F;
    for (const GravityCssStylesheet* sh : merged_sheets) {
        if (sh == nullptr) continue;
        for (const StyleRule& rule : sh->rules) {
            bool is_sb_rule = false;
            for (const ComplexSelector& sel : rule.selectors) {
                if (sel.pseudo_element == PseudoElementKind::WebkitUnknown &&
                    !sel.parts.empty() &&
                    sel.parts[0].compound.webkit_pseudo_raw == "-webkit-scrollbar") {
                    is_sb_rule = true;
                    break;
                }
            }
            if (!is_sb_rule) continue;
            for (const Declaration& decl : rule.declarations) {
                if (decl.name_lower == "width" || decl.name_lower == "height") {
                    GravityCssLength len{};
                    const GravityCssCalcContext sb_ctx{
                        opts.viewport_width_px, opts.viewport_height_px, opts.root_font_px,
                        opts.root_font_px, -1.0F, false, false, 1U, 1U, -1.0F, -1.0F, 1.0F};
                    if (parse_length_from_tokens(decl.value_tokens, sb_ctx, false, len) &&
                        len.unit == GRAVITY_LEN_PX && len.value >= 0.0F) {
                        tree->has_custom_scrollbar = true;
                        if (decl.name_lower == "width") tree->custom_scrollbar_w_px = len.value;
                        else tree->custom_scrollbar_h_px = len.value;
                    }
                }
            }
        }
    }

    const GravityComputedStyle initial = tree->fallback_style;
    const GravityComputedStyleExt& initial_ext = tree->fallback_ext;
    CounterTable counters;
    std::vector<std::string> root_counters;
    std::unordered_map<GravityNodeId, SharedVarMap> slot_var_map;
    HasEvalCache has_cache;
    std::shared_ptr<IncrementalDomSigTable> sig_tbl;
    if (prebuilt_combined_idx != nullptr) {
        sig_tbl = std::make_shared<IncrementalDomSigTable>();
        sig_tbl->interaction_hash = hash_interaction_states(opts);
        if (opts.interaction_states != nullptr && opts.interaction_state_count > 0U) {
            sig_tbl->prev_interaction_states.assign(
                opts.interaction_states,
                opts.interaction_states + opts.interaction_state_count);
        }
    }
    resolve_node_iterative(doc, gravity_document_root(doc), initial, initial_ext, layer_reg,
                           prop_rules, counters, root_counters, merged_sheets, merged_scopes,
                           cq_map.empty() ? nullptr : &cq_map, opts, tree, slot_var_map, &has_cache,
                           prebuilt_combined_idx, sig_tbl.get(), !reusing);
    if (sig_tbl) {
        store_dom_sig_table(tree, std::move(sig_tbl));
    } else {
        erase_dom_sig_table(tree);
    }
    if (!prev_visited_nodes.empty()) {
        std::vector<uint8_t> live_mark(tree->styles.size(), 0U);
        for (const GravityNodeId vn : tree->visited_nodes) {
            if (vn < live_mark.size()) live_mark[vn] = 1U;
        }
        for (const GravityNodeId pvn : prev_visited_nodes) {
            if (pvn < live_mark.size() && live_mark[pvn] == 0U) {
                tree->styles[pvn] = tree->fallback_style;
                tree->ext_styles[pvn] = tree->fallback_ext;
            }
        }
    }

    rebuild_sparse_cssom_unvisited_overlay(
        doc, tree, merged_sheets, merged_scopes, layer_reg, prop_rules, cq_map, opts, alloc,
        prebuilt_combined_idx, has_visited_selector, visited_has_sibling_comb, visited_has_pseudo);

    resolve_inline_svg_clip_path_urls(doc, tree, opts);

    /* Compositing 1 / SVG 2: hoist descendant mix-blend-mode from non-isolated <svg> onto its CSS box. */
    {
        const size_t n_nodes = std::min(tree->styles.size(), tree->ext_styles.size());
        for (size_t nid_s = 0U; nid_s < n_nodes; ++nid_s) {
            const GravityNodeId nid = static_cast<GravityNodeId>(nid_s);
            if (gravity_dom_node_kind(doc, nid) != GRAVITY_NODE_ELEMENT ||
                gravity_dom_node_local_name(doc, nid) != GRAVITY_ATOM_SVG) {
                continue;
            }
            const GravityComputedStyle& s_st = tree->styles[nid_s];
            if (s_st.opacity < 1.0F || s_st.has_z_index ||
                s_st.position == GRAVITY_POSITION_STICKY ||
                s_st.position == GRAVITY_POSITION_FIXED) {
                continue;
            }
            GravityComputedStyleExt& s_ext = tree->ext_styles[nid_s];
            const bool has_flt = (s_ext.filter.blur_px > 0.0F || s_ext.filter.has_drop_shadow ||
                                  s_ext.filter.opacity < 1.0F || s_ext.filter.grayscale > 0.0F);
            if (s_ext.isolate || s_ext.mix_blend_mode != GRAVITY_BLEND_NORMAL ||
                s_ext.will_change_cb ||
                (s_ext.contain_flags & GRAVITY_CONTAIN_PAINT) != 0U ||
                s_ext.has_mask_gradient || s_ext.mask_image_url[0] != '\0' ||
                has_flt || s_ext.clip_path.kind != GRAVITY_CLIP_PATH_NONE) {
                continue;
            }
            std::vector<GravityNodeId> stk;
            for (GravityNodeId ch = gravity_dom_node_first_child(doc, nid);
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_next_sibling(doc, ch)) {
                stk.push_back(ch);
            }
            GravityCssBlendMode hoisted = GRAVITY_BLEND_NORMAL;
            while (!stk.empty() && hoisted == GRAVITY_BLEND_NORMAL) {
                const GravityNodeId cn = stk.back();
                stk.pop_back();
                if (cn >= n_nodes || gravity_dom_node_kind(doc, cn) != GRAVITY_NODE_ELEMENT) continue;
                const GravityStrSpan ctag = gravity_dom_node_tag_name(doc, cn);
                if (ctag.data != nullptr &&
                    (gravity_str_eq_ascii_ci(ctag, {"defs", 4U}) ||
                     gravity_str_eq_ascii_ci(ctag, {"pattern", 7U}) ||
                     gravity_str_eq_ascii_ci(ctag, {"clippath", 8U}) ||
                     gravity_str_eq_ascii_ci(ctag, {"mask", 4U}) ||
                     gravity_str_eq_ascii_ci(ctag, {"filter", 6U}) ||
                     gravity_str_eq_ascii_ci(ctag, {"marker", 6U}))) {
                    continue;
                }
                const GravityComputedStyleExt& ce = tree->ext_styles[cn];
                if (ce.mix_blend_mode != GRAVITY_BLEND_NORMAL) {
                    hoisted = ce.mix_blend_mode;
                    break;
                }
                if (ctag.data != nullptr && gravity_str_eq_ascii_ci(ctag, {"foreignobject", 13U})) {
                    /* Compositing 2: <foreignObject> establishes an isolated group for its HTML descendants. */
                    continue;
                }
                if (ce.isolate || tree->styles[cn].opacity < 1.0F) continue;
                for (GravityNodeId ch = gravity_dom_node_first_child(doc, cn);
                     ch != GRAVITY_NODE_INVALID;
                     ch = gravity_dom_node_next_sibling(doc, ch)) {
                    stk.push_back(ch);
                }
            }
            const GravityNodeId svg_par = gravity_dom_node_parent(doc, nid);
            const bool has_opaque_par_bg =
                (svg_par != GRAVITY_NODE_INVALID && svg_par < n_nodes &&
                 tree->styles[svg_par].background_color.a > 0U &&
                 !(gravity_dom_node_local_name(doc, svg_par) == GRAVITY_ATOM_BODY &&
                   tree->styles[svg_par].background_color.r == 255U &&
                   tree->styles[svg_par].background_color.g == 255U &&
                   tree->styles[svg_par].background_color.b == 255U));
            if (hoisted != GRAVITY_BLEND_NORMAL && has_opaque_par_bg) {
                s_ext.mix_blend_mode = hoisted;
            }
        }
    }

    gravity_css_stylesheet_destroy(ua_sheet);
    *out_styles = tree;
    return GRAVITY_OK;
}

const GravityCssStylesheet* get_cached_ua_stylesheet() {
    struct CachedUaSheetHolder {
        GravityCssStylesheet* ptr = nullptr;
        CachedUaSheetHolder() {
            if (gravity_css_parse_stylesheet(kUserAgentCss, std::strlen(kUserAgentCss),
                                             GRAVITY_CSS_ORIGIN_USER_AGENT,
                                             gravity_default_allocator(), &ptr) != GRAVITY_OK) {
                ptr = nullptr;
            }
        }
        ~CachedUaSheetHolder() {
            if (ptr != nullptr) gravity_css_stylesheet_destroy(ptr);
        }
        CachedUaSheetHolder(const CachedUaSheetHolder&) = delete;
        CachedUaSheetHolder& operator=(const CachedUaSheetHolder&) = delete;
    };
    static const CachedUaSheetHolder s_ua_sheet;
    return s_ua_sheet.ptr;
}

bool analyze_selector_for_incremental(const ComplexSelector& sel,
                                      bool& out_can_leaf,
                                      bool& out_has_index_pseudo) noexcept {
    std::vector<const ComplexSelector*> stack{&sel};
    while (!stack.empty()) {
        const ComplexSelector* cur = stack.back();
        stack.pop_back();
        if (cur == nullptr) continue;
        if (cur->has_shadow_scoping_pseudo) {
            out_can_leaf = false;
            return false;
        }
        for (const ComplexPart& part : cur->parts) {
            if (part.combinator == Combinator::NextSibling ||
                part.combinator == Combinator::SubsequentSibling) {
                out_can_leaf = false;
                return false;
            }
            for (const PseudoMatcher& pm : part.compound.pseudos) {
                switch (pm.kind) {
                    case PseudoKind::LastChild:
                    case PseudoKind::OnlyChild:
                    case PseudoKind::LastOfType:
                    case PseudoKind::OnlyOfType:
                    case PseudoKind::NthLastChild:
                    case PseudoKind::NthLastOfType:
                    case PseudoKind::Empty:
                    case PseudoKind::Has:
                    case PseudoKind::Visited:
                    case PseudoKind::Target:
                    case PseudoKind::Scope:
                    case PseudoKind::Host:
                    case PseudoKind::HostFn:
                    case PseudoKind::HostContext:
                    case PseudoKind::SlottedArg:
                    case PseudoKind::HasSlotted:
                    case PseudoKind::FocusWithin:
                    case PseudoKind::Dir:
                    case PseudoKind::Lang:
                    case PseudoKind::Open:
                    case PseudoKind::Modal:
                    case PseudoKind::PopoverOpen:
                        out_can_leaf = false;
                        return false;
                    case PseudoKind::FirstChild:
                    case PseudoKind::FirstOfType:
                    case PseudoKind::NthChild:
                    case PseudoKind::NthOfType:
                        out_has_index_pseudo = true;
                        break;
                    default:
                        break;
                }
                for (const ComplexSelector& sub : pm.sub_selectors) stack.push_back(&sub);
                for (const ComplexSelector& ofs : pm.of_selectors) stack.push_back(&ofs);
            }
        }
    }
    return true;
}

void analyze_sheets_for_incremental(const std::vector<const GravityCssStylesheet*>& merged_sheets,
                                    bool& out_can_leaf,
                                    bool& out_has_index_pseudo,
                                    bool& out_has_custom_props) noexcept {
    out_can_leaf = true;
    out_has_index_pseudo = false;
    out_has_custom_props = false;
    auto tokens_use_tree_counting = [](const std::vector<Token>& toks) noexcept -> bool {
        for (const Token& tk : toks) {
            if (tk.text.size() >= 13U) {
                const std::string lw = ascii_lower(tk.text);
                if (lw.find("sibling-index") != std::string::npos ||
                    lw.find("sibling-count") != std::string::npos) {
                    return true;
                }
            }
        }
        return false;
    };
    for (const GravityCssStylesheet* sh : merged_sheets) {
        if (sh == nullptr) continue;
        if (!sh->property_rules.empty() || !sh->custom_functions.empty()) out_has_custom_props = true;
        for (const auto& kf : sh->keyframes) {
            for (const auto& st : kf.stops) {
                for (const auto& d : st.declarations) {
                    if (tokens_use_tree_counting(d.value_tokens)) {
                        out_has_index_pseudo = true;
                    }
                }
            }
        }
        for (const auto& r : sh->rules) {
            if (!r.container_queries.empty() || !r.scopes.empty()) {
                out_can_leaf = false;
                return;
            }
            for (const auto& sel : r.selectors) {
                if (!analyze_selector_for_incremental(sel, out_can_leaf, out_has_index_pseudo)) {
                    return;
                }
            }
            for (const auto& d : r.declarations) {
                if (d.name_lower.starts_with("--")) {
                    out_has_custom_props = true;
                } else if (d.name_lower == "counter-reset" || d.name_lower == "counter-increment" ||
                           d.name_lower == "counter-set") {
                    out_can_leaf = false;
                    return;
                }
                if (!out_has_index_pseudo && tokens_use_tree_counting(d.value_tokens)) {
                    out_has_index_pseudo = true;
                }
            }
        }
    }
}

uint64_t hash_loaded_fonts(const GravityCssResolveOptions& opts) noexcept {
    static constexpr uint64_t kFnv1aOffset = 14695981039346656037ULL;
    static constexpr uint64_t kFnv1aPrime = 1099511628211ULL;
    uint64_t h = kFnv1aOffset;
    auto mix_u64 = [&](uint64_t v) noexcept {
        h ^= v;
        h *= kFnv1aPrime;
    };
    mix_u64(static_cast<uint64_t>(opts.loaded_font_count));
    for (size_t i = 0U; i < opts.loaded_font_count; ++i) {
        if (opts.loaded_font_families != nullptr) {
            const GravityStrSpan sp = opts.loaded_font_families[i];
            mix_u64(static_cast<uint64_t>(sp.length));
            if (sp.data != nullptr) {
                for (size_t j = 0U; j < sp.length; ++j) {
                    mix_u64(static_cast<uint8_t>(sp.data[j]));
                }
            }
        }
        if (opts.loaded_font_ch_ratios != nullptr) {
            uint32_t bits = 0U;
            std::memcpy(&bits, &opts.loaded_font_ch_ratios[i], sizeof(bits));
            mix_u64(bits);
        }
        if (opts.loaded_font_lh_ratios != nullptr) {
            uint32_t bits = 0U;
            std::memcpy(&bits, &opts.loaded_font_lh_ratios[i], sizeof(bits));
            mix_u64(bits);
        }
    }
    return h;
}

void stamp_style_tree_cache(GravityStyleTree* tree,
                            const GravityDocument* doc,
                            const GravityCssStylesheet* const* sheets,
                            const GravityNodeId* sheet_scopes,
                            size_t sheet_count,
                            uint64_t sheet_cache_epoch,
                            const GravityCssResolveOptions& opts,
                            const std::vector<const GravityCssStylesheet*>& merged_sheets,
                            bool can_leaf,
                            bool has_index_pseudo,
                            bool has_custom_props,
                            bool preserve_indices = false) {
    if (tree == nullptr) return;
    tree->cached_doc = doc;
    tree->cached_doc_style_epoch = gravity_dom_style_epoch(doc);
    tree->cached_sheet_cache_epoch = sheet_cache_epoch;
    tree->cached_sheets.assign(sheets, sheets + sheet_count);
    if (sheet_scopes != nullptr && sheet_count > 0U) {
        tree->cached_scopes.assign(sheet_scopes, sheet_scopes + sheet_count);
    } else {
        tree->cached_scopes.clear();
    }
    tree->cached_apply_ua = opts.apply_ua_stylesheet;
    tree->cached_can_incremental_leaf = can_leaf;
    tree->cached_has_index_pseudo = has_index_pseudo;
    tree->cached_has_any_custom_props = has_custom_props;
    tree->cached_has_measure_ch = (opts.measure_ch_px != nullptr);
    tree->cached_prefers_dark = opts.prefers_dark_color_scheme;
    tree->cached_viewport_w = opts.viewport_width_px;
    tree->cached_viewport_h = opts.viewport_height_px;
    tree->cached_root_font_px = opts.root_font_px;
    tree->cached_animation_time_sec = opts.animation_time_sec;
    tree->cached_base_url.clear();
    if (opts.base_url.data != nullptr && opts.base_url.length > 0U) {
        tree->cached_base_url.assign(opts.base_url.data, opts.base_url.length);
    }
    size_t total_kf = 0U;
    for (const GravityCssStylesheet* sh : merged_sheets) {
        if (sh != nullptr) total_kf += sh->keyframes.size();
    }
    tree->cached_total_kf_count = total_kf;
    tree->cached_loaded_fonts_hash = hash_loaded_fonts(opts);
    if (!preserve_indices) {
        tree->cached_layer_reg.reset();
        tree->cached_combined_idx.reset();
    }
    tree->cached_valid = !tree->has_container_queries;
}

bool style_tree_base_cache_matches(const GravityStyleTree* tree,
                                   const GravityDocument* doc,
                                   const GravityCssStylesheet* const* sheets,
                                   const GravityNodeId* sheet_scopes,
                                   size_t sheet_count,
                                   uint64_t sheet_cache_epoch,
                                   const GravityCssResolveOptions& opts,
                                   bool allow_interaction_states = false,
                                   bool ignore_anim_time = false) noexcept {
    if (tree == nullptr || !tree->cached_valid) return false;
    if (tree->cached_doc != doc || tree->cached_sheet_cache_epoch != sheet_cache_epoch) return false;
    if (!allow_interaction_states &&
        (opts.interaction_state_count != 0U || tree->cssom_unvisited_tree != nullptr)) {
        return false;
    }
    if (tree->cached_loaded_fonts_hash != hash_loaded_fonts(opts)) return false;
    if (tree->cached_apply_ua != opts.apply_ua_stylesheet ||
        tree->cached_has_measure_ch != (opts.measure_ch_px != nullptr) ||
        tree->cached_prefers_dark != opts.prefers_dark_color_scheme ||
        tree->cached_viewport_w != opts.viewport_width_px ||
        tree->cached_viewport_h != opts.viewport_height_px ||
        tree->cached_root_font_px != opts.root_font_px ||
        (!ignore_anim_time && tree->cached_total_kf_count > 0U &&
         tree->cached_animation_time_sec != opts.animation_time_sec)) {
        return false;
    }
    const std::string_view bv(opts.base_url.data != nullptr ? opts.base_url.data : "", opts.base_url.length);
    if (bv != tree->cached_base_url) return false;
    if (tree->cached_sheets.size() != sheet_count) return false;
    for (size_t i = 0U; i < sheet_count; ++i) {
        if (tree->cached_sheets[i] != sheets[i]) return false;
    }
    if (sheet_scopes != nullptr && sheet_count > 0U) {
        if (tree->cached_scopes.size() != sheet_count) return false;
        for (size_t i = 0U; i < sheet_count; ++i) {
            if (tree->cached_scopes[i] != sheet_scopes[i]) return false;
        }
    } else if (!tree->cached_scopes.empty()) {
        return false;
    }
    return true;
}

void clear_node_style_side_maps(GravityStyleTree* tree, GravityNodeId node) {
    tree->before_ext_styles.erase(node);
    tree->after_ext_styles.erase(node);
    tree->custom_vars.erase(node);
    tree->marker_styles.erase(node);
    tree->marker_texts.erase(node);
    tree->before_marker_styles.erase(node);
    tree->after_marker_styles.erase(node);
    tree->placeholder_styles.erase(node);
    tree->first_line_styles.erase(node);
    tree->first_line_ext_styles.erase(node);
    tree->first_line_extra_values.erase(node);
    tree->first_letter_styles.erase(node);
    tree->first_letter_ext_styles.erase(node);
    tree->first_letter_extra_values.erase(node);
    tree->marker_ext_styles.erase(node);
    tree->marker_extra_values.erase(node);
    tree->file_selector_button_styles.erase(node);
    tree->details_content_styles.erase(node);
    tree->backdrop_styles.erase(node);
    tree->backdrop_ext_styles.erase(node);
    tree->backdrop_vars.erase(node);
    tree->pre_anim_styles.erase(node);
    tree->content_values.erase(node);
    tree->deferred_calcs.erase(node);
    tree->starting_styles.erase(node);
    tree->starting_ext_styles.erase(node);
    tree->extra_css_values.erase(node);
    tree->node_grid_extras.erase(node);
    tree->node_object_position_canon.erase(node);
    tree->calc_size_extras.erase(node);
    tree->counter_increment_texts.erase(node);
    tree->border_radius_pairs.erase(node);
    if (node < tree->has_before.size()) tree->has_before[node] = false;
    if (node < tree->has_after.size()) tree->has_after[node] = false;
    if (node < tree->before_texts.size()) tree->before_texts[node].clear();
    if (node < tree->after_texts.size()) tree->after_texts[node].clear();
    if (node < tree->before_content_urls.size()) tree->before_content_urls[node].clear();
    if (node < tree->after_content_urls.size()) tree->after_content_urls[node].clear();
}

} /* namespace */

void build_stylesheet_rule_index(GravityCssStylesheet& sheet) {
    RuleHashIndex& idx = sheet.rule_index;
    idx.by_id.clear();
    idx.by_class.clear();
    idx.by_tag.clear();
    idx.universal.clear();
    idx.built = false;

    const size_t rule_count = sheet.rules.size();
    if (rule_count <= kCssRuleIndexMinRules || rule_count > static_cast<size_t>(UINT32_MAX)) {
        return;
    }

    auto append_unique_asc = [](std::vector<uint32_t>& bucket, uint32_t ri) {
        if (bucket.empty() || bucket.back() != ri) {
            bucket.push_back(ri);
        }
    };

    for (size_t i = 0U; i < rule_count; ++i) {
        const uint32_t ri = static_cast<uint32_t>(i);
        const StyleRule& rule = sheet.rules[i];
        for (const ComplexSelector& sel : rule.selectors) {
            if (sel.parts.empty() || sel.has_shadow_scoping_pseudo ||
                sel.pseudo_element == PseudoElementKind::Slotted ||
                sel.pseudo_element == PseudoElementKind::Part) {
                append_unique_asc(idx.universal, ri);
                continue;
            }
            const CompoundSelector& subj = sel.parts[0].compound;
            if (!subj.ids.empty()) {
                append_unique_asc(idx.by_id[ascii_lower(subj.ids[0])], ri);
            } else if (!subj.classes.empty()) {
                append_unique_asc(idx.by_class[ascii_lower(subj.classes[0])], ri);
            } else if (!subj.type_lower.empty()) {
                append_unique_asc(idx.by_tag[subj.type_lower], ri);
            } else {
                append_unique_asc(idx.universal, ri);
            }
        }
    }
    idx.built = true;
}

void collect_stylesheet_candidate_rules(const GravityCssStylesheet& sheet,
                                        const GravityDocument* doc,
                                        GravityNodeId node,
                                        std::vector<uint32_t>& out_indices) {
    out_indices.clear();
    const RuleHashIndex& idx = sheet.rule_index;
    if (!idx.built) return;
    out_indices.insert(out_indices.end(), idx.universal.begin(), idx.universal.end());

    if (doc != nullptr && node != GRAVITY_NODE_INVALID &&
        gravity_dom_node_kind(doc, node) == GRAVITY_NODE_ELEMENT) {
        std::string key_buf;
        if (!idx.by_id.empty()) {
            GravityStrSpan id_sp{};
            if (gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_ID, &id_sp) &&
                id_sp.data != nullptr && id_sp.length > 0U) {
                key_buf = ascii_lower(std::string_view(id_sp.data, id_sp.length));
                const auto it = idx.by_id.find(key_buf);
                if (it != idx.by_id.end()) {
                    out_indices.insert(out_indices.end(), it->second.begin(), it->second.end());
                }
            }
        }
        if (!idx.by_class.empty()) {
            GravityStrSpan cls_sp{};
            if (gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_CLASS, &cls_sp) &&
                cls_sp.data != nullptr && cls_sp.length > 0U) {
                const std::string_view cls_sv(cls_sp.data, cls_sp.length);
                size_t p = 0U;
                while (p < cls_sv.size()) {
                    while (p < cls_sv.size() &&
                           (cls_sv[p] == ' ' || cls_sv[p] == '\t' || cls_sv[p] == '\n' ||
                            cls_sv[p] == '\r' || cls_sv[p] == '\f')) {
                        ++p;
                    }
                    if (p >= cls_sv.size()) break;
                    const size_t start = p;
                    while (p < cls_sv.size() &&
                           cls_sv[p] != ' ' && cls_sv[p] != '\t' && cls_sv[p] != '\n' &&
                           cls_sv[p] != '\r' && cls_sv[p] != '\f') {
                        ++p;
                    }
                    key_buf = ascii_lower(cls_sv.substr(start, p - start));
                    const auto it = idx.by_class.find(key_buf);
                    if (it != idx.by_class.end()) {
                        out_indices.insert(out_indices.end(), it->second.begin(), it->second.end());
                    }
                }
            }
        }
        if (!idx.by_tag.empty()) {
            const GravityStrSpan tag_sp = gravity_dom_node_tag_name(doc, node);
            if (tag_sp.data != nullptr && tag_sp.length > 0U) {
                key_buf = ascii_lower(std::string_view(tag_sp.data, tag_sp.length));
                const auto it = idx.by_tag.find(key_buf);
                if (it != idx.by_tag.end()) {
                    out_indices.insert(out_indices.end(), it->second.begin(), it->second.end());
                }
            }
        }
    }

    if (out_indices.size() > 1U) {
        std::sort(out_indices.begin(), out_indices.end());
        out_indices.erase(std::unique(out_indices.begin(), out_indices.end()), out_indices.end());
    }
}

} /* namespace gravity::css_internal */


extern "C" {

GravityCssResolveOptions gravity_css_default_resolve_options(void) {
    GravityCssResolveOptions opts{};
    opts.viewport_width_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_WIDTH);
    opts.viewport_height_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT);
    opts.root_font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    opts.prefers_dark_color_scheme = false;
    opts.apply_ua_stylesheet = true;
    opts.max_selector_depth = GRAVITY_DEFAULT_CSS_MAX_SELECTOR_DEPTH;
    opts.max_var_expansions = GRAVITY_DEFAULT_CSS_MAX_VAR_EXPANSIONS;
    return opts;
}

GravityComputedStyle gravity_css_initial_computed_style(float root_font_px) {
    GravityComputedStyle st{};
    const float fs = root_font_px > 0.0F ? root_font_px
                                         : static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    st.display = GRAVITY_DISPLAY_INLINE;
    st.position = GRAVITY_POSITION_STATIC;
    st.box_sizing = GRAVITY_BOX_SIZING_CONTENT_BOX;
    st.visibility = GRAVITY_VISIBILITY_VISIBLE;
    st.width = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
    st.height = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
    st.min_width = GravityCssLength{GRAVITY_LEN_PX, 0.0F, 0.0F};
    st.max_width = GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F};
    st.min_height = GravityCssLength{GRAVITY_LEN_PX, 0.0F, 0.0F};
    st.max_height = GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F};
    st.inset = {GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F}, GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F},
                GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F}, GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F}};
    st.color = GravityCssColor{0, 0, 0, static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX)};
    st.background_color = GravityCssColor{0, 0, 0, 0};
    st.border_top_color = st.color;
    st.border_right_color = st.color;
    st.border_bottom_color = st.color;
    st.border_left_color = st.color;
    st.border_style[0] = GRAVITY_BORDER_NONE;
    st.border_style[1] = GRAVITY_BORDER_NONE;
    st.border_style[2] = GRAVITY_BORDER_NONE;
    st.border_style[3] = GRAVITY_BORDER_NONE;
    st.transform = GravityCssTransform2D{false, 1.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F};
    st.animation_iteration_count = 1.0F;
    st.opacity = 1.0F;
    st.font_size_px = fs;
    st.line_height_px = std::round(fs * static_cast<float>(GRAVITY_CSS_LINE_HEIGHT_SCALE_NUM) /
                                   static_cast<float>(GRAVITY_CSS_LINE_HEIGHT_SCALE_DEN));
    st.font_weight = static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_NORMAL);
    st.flex_shrink = 1.0F;
    st.flex_basis = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
    st.justify_content = GRAVITY_ALIGN_FLEX_START;
    st.align_items = GRAVITY_ALIGN_STRETCH;
    st.align_content = GRAVITY_ALIGN_STRETCH;
    return st;
}

GravityStatus gravity_css_resolve_styles(const GravityDocument* doc,
                                         const GravityCssStylesheet* const* sheets,
                                         size_t sheet_count,
                                         const GravityCssResolveOptions* options,
                                         const GravityAllocator* allocator,
                                         GravityStyleTree** out_styles) {
    return gravity::css_internal::resolve_styles_core(
        doc, sheets, nullptr, sheet_count, options, nullptr, 0U, allocator, out_styles);
}

GravityStatus gravity_css_resolve_styles_scoped(
    const GravityDocument* doc,
    const GravityCssStylesheet* const* sheets,
    const GravityNodeId* sheet_scopes,
    size_t sheet_count,
    const GravityCssResolveOptions* options,
    const GravityCssContainerSizeEntry* container_sizes,
    size_t container_size_count,
    const GravityAllocator* allocator,
    GravityStyleTree** out_styles) {
    return gravity::css_internal::resolve_styles_core(
        doc, sheets, sheet_scopes, sheet_count, options, container_sizes, container_size_count,
        allocator, out_styles);
}

GravityStatus gravity_css_resolve_styles_incremental(
    GravityDocument* doc,
    const GravityCssStylesheet* const* sheets,
    const GravityNodeId* sheet_scopes,
    size_t sheet_count,
    uint64_t sheet_cache_epoch,
    const GravityCssResolveOptions* options,
    const GravityAllocator* allocator,
    GravityStyleTree** inout_styles) {
    if (doc == nullptr || inout_styles == nullptr || (sheets == nullptr && sheet_count > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    GravityCssResolveOptions opts =
        options != nullptr ? *options : gravity_css_default_resolve_options();
    gravity::css_internal::apply_meta_color_scheme_override(doc, opts);
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();

    GravityStyleTree* existing = *inout_styles;
    const uint64_t cur_epoch = gravity_dom_style_epoch(doc);
    size_t dirty_leaf_count = 0U;
    const bool dirty_all = gravity_dom_style_dirty_all(doc);
    const GravityNodeId* dirty_leaves = gravity_dom_style_dirty_leaves(doc, &dirty_leaf_count);

    const auto sig_tbl_top =
        (existing != nullptr) ? gravity::css_internal::lookup_dom_sig_table(existing) : nullptr;
    const uint64_t cur_inter_hash_top = gravity::css_internal::hash_interaction_states(opts);
    const bool ignore_anim_top =
        (sig_tbl_top != nullptr && sig_tbl_top->doc == doc && !sig_tbl_top->any_active_animation);

    /* Fast exact no-op return when DOM style state and interaction states are completely unchanged. */
    if (existing != nullptr && !dirty_all && dirty_leaf_count == 0U &&
        existing->cached_doc_style_epoch == cur_epoch &&
        sig_tbl_top != nullptr && sig_tbl_top->doc == doc &&
        sig_tbl_top->interaction_hash == cur_inter_hash_top &&
        gravity::css_internal::style_tree_base_cache_matches(
            existing, doc, sheets, sheet_scopes, sheet_count, sheet_cache_epoch, opts, true,
            ignore_anim_top)) {
        return GRAVITY_OK;
    }

    if (existing != nullptr && !dirty_all &&
        gravity::css_internal::style_tree_base_cache_matches(
            existing, doc, sheets, sheet_scopes, sheet_count, sheet_cache_epoch, opts, false,
            ignore_anim_top)) {
        if (dirty_leaf_count == 0U && existing->cached_doc_style_epoch == cur_epoch) {
            return GRAVITY_OK;
        }
        if (existing->cached_can_incremental_leaf && dirty_leaf_count > 0U &&
            dirty_leaves != nullptr && !existing->cached_has_any_custom_props) {
            /* Validate every dirty leaf can be resolved from cached ancestor state without custom vars,
             * table rules, or grid-template-areas inheritance. */
            bool ok_all = true;
            const size_t node_cap = gravity_document_node_count(doc) + 1U;
            std::vector<std::vector<GravityNodeId>> anc_paths;
            anc_paths.reserve(dirty_leaf_count);
            for (size_t li = 0U; li < dirty_leaf_count; ++li) {
                const GravityNodeId leaf = dirty_leaves[li];
                if (leaf == GRAVITY_NODE_INVALID || leaf >= node_cap ||
                    gravity_dom_node_kind(doc, leaf) != GRAVITY_NODE_ELEMENT ||
                    gravity_dom_node_first_child(doc, leaf) != GRAVITY_NODE_INVALID ||
                    gravity_dom_shadow_root(doc, leaf) != GRAVITY_NODE_INVALID) {
                    ok_all = false;
                    break;
                }
                std::vector<GravityNodeId> path;
                GravityNodeId anc = gravity_dom_node_parent(doc, leaf);
                if (anc == GRAVITY_NODE_INVALID || anc >= existing->styles.size()) {
                    ok_all = false;
                    break;
                }
                while (anc != GRAVITY_NODE_INVALID && anc < existing->styles.size()) {
                    if (existing->custom_vars.contains(anc)) {
                        ok_all = false;
                        break;
                    }
                    const GravityComputedStyle& ast = existing->styles[anc];
                    if (ast.display == GRAVITY_DISPLAY_TABLE ||
                        ast.display == GRAVITY_DISPLAY_INLINE_TABLE) {
                        ok_all = false;
                        break;
                    }
                    if (const auto ngit = existing->node_grid_extras.find(anc);
                        ngit != existing->node_grid_extras.end() && !ngit->second.area_css_str.empty()) {
                        ok_all = false;
                        break;
                    }
                    path.push_back(anc);
                    anc = gravity_dom_node_parent(doc, anc);
                }
                if (!ok_all || path.empty()) {
                    ok_all = false;
                    break;
                }
                std::reverse(path.begin(), path.end());
                anc_paths.push_back(std::move(path));
            }
            if (ok_all) {
                if (node_cap > existing->styles.size()) {
                    existing->styles.resize(node_cap, existing->fallback_style);
                    existing->ext_styles.resize(node_cap, existing->fallback_ext);
                    existing->has_before.resize(node_cap, false);
                    existing->has_after.resize(node_cap, false);
                    if (!existing->before_styles.empty()) {
                        existing->before_styles.resize(node_cap, existing->fallback_style);
                        existing->before_texts.resize(node_cap);
                        existing->before_content_urls.resize(node_cap);
                    }
                    if (!existing->after_styles.empty()) {
                        existing->after_styles.resize(node_cap, existing->fallback_style);
                        existing->after_texts.resize(node_cap);
                        existing->after_content_urls.resize(node_cap);
                    }
                }
                std::vector<const GravityCssStylesheet*> merged_sheets;
                std::vector<GravityNodeId> merged_scopes;
                if (opts.apply_ua_stylesheet) {
                    if (const GravityCssStylesheet* ua = gravity::css_internal::get_cached_ua_stylesheet()) {
                        merged_sheets.push_back(ua);
                        merged_scopes.push_back(GRAVITY_NODE_INVALID);
                    }
                }
                for (size_t i = 0U; i < sheet_count; ++i) {
                    if (sheets[i] != nullptr) {
                        merged_sheets.push_back(sheets[i]);
                        merged_scopes.push_back(sheet_scopes != nullptr ? sheet_scopes[i] : GRAVITY_NODE_INVALID);
                    }
                }
                size_t cur_total_kf = 0U;
                for (const GravityCssStylesheet* sh : merged_sheets) {
                    if (sh != nullptr) cur_total_kf += sh->keyframes.size();
                }
                if (!existing->cached_layer_reg || existing->cached_total_kf_count != cur_total_kf) {
                    auto lr = std::make_shared<gravity::css_internal::GlobalLayerRegistry>();
                    lr->build(merged_sheets);
                    existing->cached_layer_reg = std::move(lr);
                    existing->cached_total_kf_count = cur_total_kf;
                }
                if (!existing->cached_combined_idx ||
                    !static_cast<const gravity::css_internal::CombinedSheetRuleIndex*>(
                         existing->cached_combined_idx.get())
                         ->matches_media_opts(opts)) {
                    auto ci = std::make_shared<gravity::css_internal::CombinedSheetRuleIndex>();
                    ci->build(merged_sheets, opts);
                    existing->cached_combined_idx = std::move(ci);
                }
                const auto& layer_reg = *static_cast<const gravity::css_internal::GlobalLayerRegistry*>(
                    existing->cached_layer_reg.get());
                const auto& combined_idx = *static_cast<const gravity::css_internal::CombinedSheetRuleIndex*>(
                    existing->cached_combined_idx.get());
                gravity::css_internal::PropertyRuleMap prop_rules;
                gravity::css_internal::CounterTable counters;
                std::vector<std::string> parent_created;
                std::unordered_map<GravityNodeId, gravity::css_internal::SharedVarMap> slot_var_map;
                gravity::css_internal::HasEvalCache has_cache;
                std::vector<uint64_t> scratch_refs;
                std::string scratch_key;
                auto leaf_scratch_pext = std::make_unique<GravityComputedStyleExt>();
                const gravity::css_internal::HtmlTableRulesKind no_rules =
                    gravity::css_internal::HtmlTableRulesKind::Unset;

                for (size_t li = 0U; li < dirty_leaf_count; ++li) {
                    const GravityNodeId leaf = dirty_leaves[li];
                    const std::vector<GravityNodeId>& path = anc_paths[li];
                    uint64_t parent_bloom = 0ULL;
                    bool in_display_none = false;
                    bool in_fg_fc = false;
                    float root_font_px = opts.root_font_px;
                    for (const GravityNodeId anc : path) {
                        const GravityNodeKind ak = gravity_dom_node_kind(doc, anc);
                        if (ak == GRAVITY_NODE_SHADOW_ROOT) {
                            parent_bloom = 0ULL;
                            continue;
                        }
                        if (ak != GRAVITY_NODE_ELEMENT) continue;
                        const GravityStrSpan tag_sp = gravity_dom_node_tag_name(doc, anc);
                        if (tag_sp.data != nullptr && tag_sp.length > 0U) {
                            gravity::css_internal::bloom_add_string(
                                parent_bloom,
                                gravity::css_internal::ascii_lower(
                                    std::string_view(tag_sp.data, tag_sp.length)));
                        }
                        GravityStrSpan id_sp{};
                        if (gravity_dom_element_get_attr(doc, anc, GRAVITY_ATOM_ATTR_ID, &id_sp) &&
                            id_sp.length > 0U) {
                            gravity::css_internal::bloom_add_string(
                                parent_bloom, std::string("#").append(id_sp.data, id_sp.length));
                        }
                        GravityStrSpan cls_sp{};
                        if (gravity_dom_element_get_attr(doc, anc, GRAVITY_ATOM_ATTR_CLASS, &cls_sp) &&
                            cls_sp.length > 0U) {
                            const std::string_view csv(cls_sp.data, cls_sp.length);
                            size_t p = 0U;
                            while (p < csv.size()) {
                                while (p < csv.size() && csv[p] == ' ') ++p;
                                const size_t s = p;
                                while (p < csv.size() && csv[p] != ' ') ++p;
                                if (p > s) {
                                    gravity::css_internal::bloom_add_string(
                                        parent_bloom, std::string(".").append(csv.substr(s, p - s)));
                                }
                            }
                        }
                        const GravityComputedStyle& ast = existing->styles[anc];
                        if (gravity_dom_node_parent(doc, anc) == gravity_document_root(doc)) {
                            root_font_px = ast.font_size_px;
                        }
                        if (in_display_none || ast.display == GRAVITY_DISPLAY_NONE) {
                            in_display_none = true;
                            in_fg_fc = false;
                        } else if (ast.display != GRAVITY_DISPLAY_CONTENTS) {
                            in_display_none = false;
                            in_fg_fc = (ast.display == GRAVITY_DISPLAY_FLEX ||
                                        ast.display == GRAVITY_DISPLAY_INLINE_FLEX ||
                                        ast.display == GRAVITY_DISPLAY_GRID ||
                                        ast.display == GRAVITY_DISPLAY_INLINE_GRID);
                        }
                    }
                    uint32_t sib_idx = 1U;
                    uint32_t sib_cnt = 1U;
                    bool need_sib_counts = existing->cached_has_index_pseudo;
                    if (!need_sib_counts) {
                        GravityStrSpan st_sp{};
                        if (gravity_dom_element_get_attr(doc, leaf, GRAVITY_ATOM_ATTR_STYLE, &st_sp) &&
                            st_sp.data != nullptr && st_sp.length >= 13U) {
                            const std::string st_lw =
                                gravity::css_internal::ascii_lower(std::string_view(st_sp.data, st_sp.length));
                            if (st_lw.find("sibling-index") != std::string::npos ||
                                st_lw.find("sibling-count") != std::string::npos) {
                                need_sib_counts = true;
                            }
                        }
                    }
                    if (need_sib_counts) {
                        uint32_t prev_elems = 0U;
                        for (GravityNodeId pv = gravity_dom_node_prev_sibling(doc, leaf);
                             pv != GRAVITY_NODE_INVALID;
                             pv = gravity_dom_node_prev_sibling(doc, pv)) {
                            if (gravity_dom_node_kind(doc, pv) == GRAVITY_NODE_ELEMENT) ++prev_elems;
                        }
                        uint32_t next_elems = 0U;
                        for (GravityNodeId nx = gravity_dom_node_next_sibling(doc, leaf);
                             nx != GRAVITY_NODE_INVALID;
                             nx = gravity_dom_node_next_sibling(doc, nx)) {
                            if (gravity_dom_node_kind(doc, nx) == GRAVITY_NODE_ELEMENT) ++next_elems;
                        }
                        sib_idx = prev_elems + 1U;
                        sib_cnt = prev_elems + 1U + next_elems;
                    }
                    const GravityNodeId pnode = path.back();
                    gravity::css_internal::clear_node_style_side_maps(existing, leaf);
                    gravity::css_internal::SharedVarMap out_vars = gravity::css_internal::empty_shared_var_map();
                    uint64_t out_bloom = 0ULL;
                    gravity::css_internal::SharedGridAreaMap out_areas =
                        gravity::css_internal::empty_shared_grid_area_map();
                    std::vector<std::string> child_created;
                    bool dummy_bt = false;
                    float dummy_rf = 0.0F;
                    gravity::css_internal::HtmlTableRulesKind dummy_tr = no_rules;
                    float dummy_cp = -1.0F;
                    bool dummy_dn = false;
                    bool dummy_fg = false;
                    parent_created.clear();
                    gravity::css_internal::resolve_single_node_styles(
                        doc, leaf, existing->styles[pnode], existing->ext_styles[pnode],
                        gravity::css_internal::empty_shared_var_map(), parent_bloom,
                        gravity::css_internal::empty_shared_grid_area_map(), layer_reg, prop_rules,
                        counters, parent_created, merged_sheets, merged_scopes, nullptr, opts,
                        existing->fallback_style, existing->fallback_ext, existing, slot_var_map,
                        false, root_font_px, no_rules, -1.0F, in_display_none, in_fg_fc,
                        out_vars, out_bloom, out_areas, child_created, dummy_bt, dummy_rf,
                        dummy_tr, dummy_cp, dummy_dn, dummy_fg, &has_cache, sib_idx, sib_cnt,
                        &existing->cached_doc_base_url,
                        combined_idx.built ? &combined_idx : nullptr,
                        &scratch_refs, &scratch_key, leaf_scratch_pext.get());
                }
                existing->cached_doc_style_epoch = cur_epoch;
                gravity_dom_clear_style_dirty(doc);
                return GRAVITY_OK;
            }
        }
    }

    /* Exact dirty-path incremental subtree cascade when leaf or non-leaf inline/attribute mutations occurred. */
    if (existing != nullptr &&
        gravity::css_internal::style_tree_base_cache_matches(
            existing, doc, sheets, sheet_scopes, sheet_count, sheet_cache_epoch, opts, true,
            ignore_anim_top)) {
        const auto* ci_ptr =
            existing->cached_combined_idx
                ? static_cast<const gravity::css_internal::CombinedSheetRuleIndex*>(
                      existing->cached_combined_idx.get())
                : nullptr;
        const auto& sig_tbl = sig_tbl_top;
        const uint64_t cur_inter_hash = cur_inter_hash_top;
        const GravityNodeId doc_root = gravity_document_root(doc);
        if (!dirty_all && dirty_leaf_count == 0U &&
            sig_tbl != nullptr && sig_tbl->doc == doc &&
            sig_tbl->interaction_hash == cur_inter_hash &&
            (doc_root == GRAVITY_NODE_INVALID ||
             (gravity_dom_node_dirty_flags(doc, doc_root) & GRAVITY_DIRTY_STYLE) == 0U)) {
            existing->cached_doc_style_epoch = cur_epoch;
            return GRAVITY_OK;
        }
        bool has_dirty_root_child = false;
        if (doc_root != GRAVITY_NODE_INVALID &&
            (gravity_dom_node_dirty_flags(doc, doc_root) & GRAVITY_DIRTY_STYLE) != 0U) {
            for (GravityNodeId ch = gravity_dom_node_first_child(doc, doc_root);
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_next_sibling(doc, ch)) {
                if ((gravity_dom_node_dirty_flags(doc, ch) & GRAVITY_DIRTY_STYLE) != 0U) {
                    has_dirty_root_child = true;
                    break;
                }
            }
        }
        const bool unvis_ok =
            (existing->cssom_unvisited_tree == nullptr ||
             existing->cssom_unvisited_tree->styles.empty());
        std::unordered_set<GravityNodeId> inter_dirty_ancs;
        std::unordered_set<GravityNodeId> inter_changed_nodes;
        bool inter_delta_ok = (sig_tbl != nullptr && sig_tbl->doc == doc);
        bool visited_state_changed = false;
        if (inter_delta_ok && sig_tbl->interaction_hash != cur_inter_hash) {
            std::unordered_map<GravityNodeId, uint32_t> prev_im;
            prev_im.reserve(sig_tbl->prev_interaction_states.size());
            for (const auto& s : sig_tbl->prev_interaction_states) {
                prev_im[s.node] |= s.state_bits;
            }
            std::unordered_map<GravityNodeId, uint32_t> cur_im;
            cur_im.reserve(opts.interaction_state_count);
            if (opts.interaction_states != nullptr) {
                for (size_t i = 0U; i < opts.interaction_state_count; ++i) {
                    cur_im[opts.interaction_states[i].node] |= opts.interaction_states[i].state_bits;
                }
            }
            auto record_inter_diff = [&](GravityNodeId n, uint32_t old_b, uint32_t new_b) {
                if (old_b == new_b) return;
                if (((old_b ^ new_b) & GRAVITY_STATE_VISITED) != 0U) {
                    visited_state_changed = true;
                }
                inter_changed_nodes.insert(n);
                for (GravityNodeId anc = n; anc != GRAVITY_NODE_INVALID;
                     anc = gravity_dom_node_parent(doc, anc)) {
                    inter_dirty_ancs.insert(anc);
                }
            };
            for (const auto& [n, ob] : prev_im) {
                const auto it = cur_im.find(n);
                record_inter_diff(n, ob, (it != cur_im.end()) ? it->second : 0U);
            }
            for (const auto& [n, nb] : cur_im) {
                if (!prev_im.contains(n)) record_inter_diff(n, 0U, nb);
            }
        }
        if (!has_dirty_root_child && doc_root != GRAVITY_NODE_INVALID &&
            inter_dirty_ancs.contains(doc_root)) {
            has_dirty_root_child = true;
        }
        if (ci_ptr != nullptr && ci_ptr->matches_media_opts(opts) &&
            !gravity::dom_internal::document_force_full_style_recalc(doc) &&
            !ci_ptr->has_complex_non_subj_has && !ci_ptr->has_scope_rule &&
            !ci_ptr->has_property_rules &&
            !existing->has_container_queries && unvis_ok &&
            existing->custom_functions.empty() && existing->position_try_rules.empty() &&
            inter_delta_ok &&
            doc_root != GRAVITY_NODE_INVALID && doc_root < sig_tbl->child_sig.size() &&
            has_dirty_root_child &&
            gravity::css_internal::compute_node_child_sig(doc, doc_root) ==
                sig_tbl->child_sig[doc_root]) {
            std::vector<const GravityCssStylesheet*> inc_sheets;
            std::vector<GravityNodeId> inc_scopes;
            if (opts.apply_ua_stylesheet) {
                if (const GravityCssStylesheet* ua = gravity::css_internal::get_cached_ua_stylesheet()) {
                    inc_sheets.push_back(ua);
                    inc_scopes.push_back(GRAVITY_NODE_INVALID);
                }
            }
            for (size_t i = 0U; i < sheet_count; ++i) {
                if (sheets[i] != nullptr) {
                    inc_sheets.push_back(sheets[i]);
                    inc_scopes.push_back(sheet_scopes != nullptr ? sheet_scopes[i] : GRAVITY_NODE_INVALID);
                }
            }
            size_t inc_total_kf = 0U;
            for (const GravityCssStylesheet* sh : inc_sheets) {
                if (sh != nullptr) inc_total_kf += sh->keyframes.size();
            }
            if (existing->cached_layer_reg && existing->cached_total_kf_count == inc_total_kf) {
                const auto& layer_reg = *static_cast<const gravity::css_internal::GlobalLayerRegistry*>(
                    existing->cached_layer_reg.get());
                const size_t prev_sig_size = sig_tbl->non_style_sig.size();
                const size_t node_cap = gravity_document_node_count(doc) + 1U;
                if (node_cap > existing->styles.size()) {
                    existing->styles.resize(node_cap, existing->fallback_style);
                    existing->ext_styles.resize(node_cap, existing->fallback_ext);
                    existing->has_before.resize(node_cap, false);
                    existing->has_after.resize(node_cap, false);
                    if (!existing->before_styles.empty()) {
                        existing->before_styles.resize(node_cap, existing->fallback_style);
                        existing->before_texts.resize(node_cap);
                        existing->before_content_urls.resize(node_cap);
                    }
                    if (!existing->after_styles.empty()) {
                        existing->after_styles.resize(node_cap, existing->fallback_style);
                        existing->after_texts.resize(node_cap);
                        existing->after_content_urls.resize(node_cap);
                    }
                }
                if (node_cap > sig_tbl->non_style_sig.size()) {
                    sig_tbl->non_style_sig.resize(node_cap, 0ULL);
                    sig_tbl->child_sig.resize(node_cap, 0ULL);
                    if (!ci_ptr->non_subj_has_checks.empty()) {
                        sig_tbl->has_nonsubj_mask.resize(node_cap, 0ULL);
                    }
                    sig_tbl->counter_op_sig.resize(node_cap, 0ULL);
                    sig_tbl->prev_first_child.resize(node_cap, GRAVITY_NODE_INVALID);
                    sig_tbl->prev_next_sibling.resize(node_cap, GRAVITY_NODE_INVALID);
                }
                const std::string_view inc_target_frag(
                    opts.target_fragment.data != nullptr ? opts.target_fragment.data : "",
                    opts.target_fragment.length);

                struct DirtyWalkFrame {
                    GravityNodeId node = GRAVITY_NODE_INVALID;
                    GravityNodeId style_source_node = GRAVITY_NODE_INVALID;
                    size_t parent_frame_idx = SIZE_MAX;
                    uint64_t parent_bloom = 0ULL;
                    gravity::css_internal::SharedVarMap input_vars =
                        gravity::css_internal::empty_shared_var_map();
                    gravity::css_internal::SharedGridAreaMap input_grid_areas =
                        gravity::css_internal::empty_shared_grid_area_map();
                    std::vector<std::string> child_created_counters;
                    bool in_html_border_table = false;
                    float root_font_px = 0.0F;
                    gravity::css_internal::HtmlTableRulesKind table_rules =
                        gravity::css_internal::HtmlTableRulesKind::Unset;
                    float table_cellpadding_px = -1.0F;
                    bool in_display_none = false;
                    bool in_flex_or_grid_fc = false;
                    bool in_size_container = false;
                    uint32_t sibling_index = 1U;
                    uint32_t sibling_count = 1U;
                    bool force_subtree = false;
                    bool expanded = false;
                };

                gravity::css_internal::PropertyRuleMap prop_rules;
                gravity::css_internal::CounterTable counters;
                std::vector<std::string> root_created;
                std::unordered_map<GravityNodeId, gravity::css_internal::SharedVarMap> slot_var_map;
                gravity::css_internal::HasEvalCache has_cache;
                std::vector<uint64_t> scratch_refs;
                std::string scratch_key;
                gravity::css_internal::ElemMatchKeys scratch_elem_keys;
                gravity::css_internal::PropMap inc_scratch_prop_map;
                auto inc_scratch_pext = std::make_unique<GravityComputedStyleExt>();

                std::vector<DirtyWalkFrame> stk;
                {
                    std::vector<GravityNodeId> root_kids;
                    uint32_t root_elem_tot = 0U;
                    for (GravityNodeId ch = gravity_dom_node_first_child(doc, doc_root);
                         ch != GRAVITY_NODE_INVALID;
                         ch = gravity_dom_node_next_sibling(doc, ch)) {
                        root_kids.push_back(ch);
                        if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_ELEMENT) ++root_elem_tot;
                    }
                    const uint32_t eff_rc = std::max<uint32_t>(1U, root_elem_tot);
                    uint32_t cur_ro = root_elem_tot;
                    for (size_t ri = root_kids.size(); ri-- > 0U;) {
                        const GravityNodeId ch = root_kids[ri];
                        const uint32_t sidx =
                            (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_ELEMENT && cur_ro > 0U)
                                ? cur_ro--
                                : 1U;
                        if ((gravity_dom_node_dirty_flags(doc, ch) & GRAVITY_DIRTY_STYLE) == 0U &&
                            !inter_dirty_ancs.contains(ch) &&
                            ch < prev_sig_size) {
                            continue;
                        }
                        DirtyWalkFrame rf{};
                        rf.node = ch;
                        rf.style_source_node = doc_root;
                        rf.root_font_px = opts.root_font_px;
                        rf.sibling_index = sidx;
                        rf.sibling_count = eff_rc;
                        stk.push_back(std::move(rf));
                    }
                }

                constexpr size_t kMaxIncrementalDirtyElems = 320U;
                size_t inc_visited_elems = 0U;
                bool aborted = false;
                while (!stk.empty()) {
                    const size_t fidx = stk.size() - 1U;
                    if (stk[fidx].expanded) {
                        for (const std::string& cn : stk[fidx].child_created_counters) {
                            auto cit = counters.find(cn);
                            if (cit != counters.end() && !cit->second.empty()) cit->second.pop_back();
                        }
                        stk.pop_back();
                        continue;
                    }
                    DirtyWalkFrame& f = stk[fidx];
                    const GravityNodeId cur_n = f.node;
                    if (cur_n == GRAVITY_NODE_INVALID || cur_n >= existing->styles.size()) {
                        aborted = true;
                        break;
                    }
                    const GravityNodeKind nk = gravity_dom_node_kind(doc, cur_n);
                    if (nk == GRAVITY_NODE_ELEMENT && ++inc_visited_elems > kMaxIncrementalDirtyElems) {
                        /* Large dirty subtree: switch to parallel + style-shared full cascade. */
                        aborted = true;
                        break;
                    }
                    const GravityNodeId cur_sr =
                        (nk == GRAVITY_NODE_ELEMENT)
                            ? gravity_dom_shadow_root(doc, cur_n)
                            : GRAVITY_NODE_INVALID;
                    if (nk == GRAVITY_NODE_SHADOW_ROOT ||
                        (cur_sr != GRAVITY_NODE_INVALID &&
                         (gravity_dom_node_dirty_flags(doc, cur_sr) & GRAVITY_DIRTY_STYLE) != 0U)) {
                        aborted = true;
                        break;
                    }
                    if (existing->cssom_unvisited_tree != nullptr &&
                        existing->cssom_unvisited_tree->starting_styles.contains(cur_n)) {
                        visited_state_changed = true;
                    }
                    const bool is_new_node = (cur_n >= prev_sig_size);
                    const bool is_root_elem =
                        (nk == GRAVITY_NODE_ELEMENT &&
                         gravity_dom_node_parent(doc, cur_n) == doc_root);

                    const GravityComputedStyle old_st =
                        is_new_node ? existing->fallback_style : existing->styles[cur_n];
                    const gravity::css_internal::InheritedExtSnapshot old_ext_snap =
                        gravity::css_internal::InheritedExtSnapshot::capture(
                            is_new_node ? existing->fallback_ext : existing->ext_styles[cur_n]);
                    bool had_old_vars = false;
                    std::unordered_map<std::string, std::string> old_vars_copy;
                    if (!is_new_node) {
                        if (const auto vit = existing->custom_vars.find(cur_n);
                            vit != existing->custom_vars.end()) {
                            had_old_vars = true;
                            old_vars_copy = vit->second;
                        }
                    }
                    bool had_old_extra_inh = false;
                    GravityStyleTree::ExtraCssValues old_extra_copy{};
                    if (!is_new_node) {
                        if (const auto xit = existing->extra_css_values.find(cur_n);
                            xit != existing->extra_css_values.end()) {
                            had_old_extra_inh = true;
                            old_extra_copy = xit->second;
                        }
                    }
                    std::string old_grid_areas_str;
                    if (!is_new_node) {
                        if (const auto git = existing->node_grid_extras.find(cur_n);
                            git != existing->node_grid_extras.end()) {
                            old_grid_areas_str = git->second.area_css_str;
                        }
                    }

                    if (cur_n < existing->has_before.size() && existing->has_before[cur_n]) {
                        existing->has_before[cur_n] = false;
                        if (cur_n < existing->before_texts.size()) existing->before_texts[cur_n].clear();
                        if (cur_n < existing->before_content_urls.size()) {
                            existing->before_content_urls[cur_n].clear();
                        }
                    }
                    if (cur_n < existing->has_after.size() && existing->has_after[cur_n]) {
                        existing->has_after[cur_n] = false;
                        if (cur_n < existing->after_texts.size()) existing->after_texts[cur_n].clear();
                        if (cur_n < existing->after_content_urls.size()) {
                            existing->after_content_urls[cur_n].clear();
                        }
                    }
                    gravity::css_internal::clear_node_style_side_maps(existing, cur_n);

                    const GravityComputedStyle& pstyle =
                        (f.style_source_node != GRAVITY_NODE_INVALID &&
                         f.style_source_node < existing->styles.size())
                            ? existing->styles[f.style_source_node]
                            : existing->fallback_style;
                    const GravityComputedStyleExt& pext =
                        (f.style_source_node != GRAVITY_NODE_INVALID &&
                         f.style_source_node < existing->ext_styles.size())
                            ? existing->ext_styles[f.style_source_node]
                            : existing->fallback_ext;

                    gravity::css_internal::SharedVarMap out_vars =
                        gravity::css_internal::empty_shared_var_map();
                    uint64_t out_bloom = 0ULL;
                    gravity::css_internal::SharedGridAreaMap out_areas =
                        gravity::css_internal::empty_shared_grid_area_map();
                    bool child_bt = false;
                    float child_rf = 0.0F;
                    gravity::css_internal::HtmlTableRulesKind child_tr =
                        gravity::css_internal::HtmlTableRulesKind::Unset;
                    float child_cp = -1.0F;
                    bool child_dn = false;
                    bool child_fg = false;
                    bool child_sc = false;
                    std::vector<std::string>& p_created =
                        (f.parent_frame_idx != SIZE_MAX)
                            ? stk[f.parent_frame_idx].child_created_counters
                            : root_created;
                    uint64_t cur_counter_sig = 0ULL;
                    gravity::css_internal::g_counter_func_read = false;
                    gravity::css_internal::g_counter_func_read_missing = false;
                    gravity::css_internal::resolve_single_node_styles(
                        doc, cur_n, pstyle, pext, f.input_vars, f.parent_bloom, f.input_grid_areas,
                        layer_reg, prop_rules, counters, p_created, inc_sheets, inc_scopes,
                        nullptr, opts, existing->fallback_style, existing->fallback_ext, existing,
                        slot_var_map, f.in_html_border_table, f.root_font_px, f.table_rules,
                        f.table_cellpadding_px, f.in_display_none, f.in_flex_or_grid_fc,
                        out_vars, out_bloom, out_areas, f.child_created_counters, child_bt, child_rf,
                        child_tr, child_cp, child_dn, child_fg, &has_cache, f.sibling_index,
                        f.sibling_count, &existing->cached_doc_base_url, ci_ptr, &scratch_refs,
                        &scratch_key, inc_scratch_pext.get(), ci_ptr->any_sheet_has_keyframes,
                        &scratch_elem_keys, f.in_size_container, &child_sc, false,
                        &inc_scratch_prop_map, &cur_counter_sig);
                    f.input_vars.reset();
                    f.input_grid_areas.reset();
                    f.expanded = true;

                    if (!sig_tbl->any_active_animation && cur_n < existing->styles.size() &&
                        existing->styles[cur_n].animation_name[0] != '\0' &&
                        existing->styles[cur_n].animation_duration_sec > 0.0F) {
                        sig_tbl->any_active_animation = true;
                    }
                    const uint64_t old_counter_sig =
                        (is_new_node || cur_n >= sig_tbl->counter_op_sig.size())
                            ? 0ULL
                            : sig_tbl->counter_op_sig[cur_n];
                    if (cur_n < sig_tbl->counter_op_sig.size()) {
                        sig_tbl->counter_op_sig[cur_n] = cur_counter_sig;
                    }
                    const bool counter_read_unsafe =
                        gravity::css_internal::g_counter_func_read &&
                        (gravity::css_internal::g_counter_func_read_missing || !f.force_subtree);
                    if (counter_read_unsafe || cur_counter_sig != old_counter_sig) {
                        aborted = true;
                        break;
                    }

                    bool has_nonsubj_flipped = false;
                    if (!ci_ptr->non_subj_has_checks.empty() && nk == GRAVITY_NODE_ELEMENT &&
                        cur_n < sig_tbl->has_nonsubj_mask.size()) {
                        scratch_elem_keys.extract(doc, cur_n, false);
                        const uint64_t new_hm = ci_ptr->eval_non_subj_has_mask(
                            doc, cur_n, f.parent_bloom, opts, inc_target_frag, &has_cache,
                            scratch_elem_keys);
                        const uint64_t old_hm = is_new_node ? 0ULL : sig_tbl->has_nonsubj_mask[cur_n];
                        sig_tbl->has_nonsubj_mask[cur_n] = new_hm;
                        const uint64_t diff_hm = old_hm ^ new_hm;
                        if (diff_hm != 0ULL) {
                            has_nonsubj_flipped = true;
                            if (is_root_elem) {
                                aborted = true;
                                break;
                            }
                            const size_t nchk = std::min(ci_ptr->non_subj_has_checks.size(),
                                                         gravity::css_internal::kMaxIncrementalNonSubjHasChecks);
                            for (size_t ci = 0U; ci < nchk; ++ci) {
                                if ((diff_hm & (1ULL << ci)) != 0ULL &&
                                    ci_ptr->non_subj_has_checks[ci].followed_by_sib_comb) {
                                    aborted = true;
                                    break;
                                }
                            }
                            if (aborted) break;
                        }
                    }

                    const uint64_t cur_ns_sig = gravity::css_internal::compute_node_non_style_sig(
                        doc, cur_n, sig_tbl->include_style_in_sig);
                    const uint64_t cur_ch_sig = gravity::css_internal::compute_node_child_sig(doc, cur_n);
                    const bool ns_sig_changed =
                        is_new_node || cur_ns_sig != sig_tbl->non_style_sig[cur_n] ||
                        inter_changed_nodes.contains(cur_n) ||
                        gravity::css_internal::is_dynamic_interactive_tag(doc, cur_n);
                    const bool ch_sig_changed =
                        is_new_node || cur_ch_sig != sig_tbl->child_sig[cur_n];
                    bool selective_child_change = false;
                    size_t child_common_prefix = SIZE_MAX;
                    size_t tail_recompute_from = SIZE_MAX;
                    std::unordered_set<GravityNodeId> old_kids_set;
                    if (ch_sig_changed && !is_new_node) {
                        if (is_root_elem || cur_sr != GRAVITY_NODE_INVALID) {
                            aborted = true;
                            break;
                        }
                        std::vector<GravityNodeId> old_kids;
                        for (GravityNodeId ok = sig_tbl->prev_first_child[cur_n];
                             ok != GRAVITY_NODE_INVALID && ok < sig_tbl->prev_next_sibling.size();
                             ok = sig_tbl->prev_next_sibling[ok]) {
                            old_kids.push_back(ok);
                            if (old_kids.size() > node_cap) {
                                aborted = true;
                                break;
                            }
                        }
                        if (aborted) break;
                        std::vector<GravityNodeId> cur_kids_chk;
                        for (GravityNodeId ck = gravity_dom_node_first_child(doc, cur_n);
                             ck != GRAVITY_NODE_INVALID;
                             ck = gravity_dom_node_next_sibling(doc, ck)) {
                            cur_kids_chk.push_back(ck);
                        }
                        /* Reset detached subtrees so getComputedStyle on removed nodes sees fallback_style. */
                        bool detached_had_counter = false;
                        auto reset_detached_subtree = [&](GravityNodeId det_root) {
                            std::vector<GravityNodeId> dstk{det_root};
                            while (!dstk.empty()) {
                                const GravityNodeId dn = dstk.back();
                                dstk.pop_back();
                                if (dn == GRAVITY_NODE_INVALID || dn >= existing->styles.size()) continue;
                                if (dn < sig_tbl->counter_op_sig.size() &&
                                    sig_tbl->counter_op_sig[dn] != 0ULL) {
                                    detached_had_counter = true;
                                }
                                existing->styles[dn] = existing->fallback_style;
                                existing->ext_styles[dn] = existing->fallback_ext;
                                if (dn < existing->has_before.size()) existing->has_before[dn] = false;
                                if (dn < existing->has_after.size()) existing->has_after[dn] = false;
                                gravity::css_internal::clear_node_style_side_maps(existing, dn);
                                if (dn < sig_tbl->prev_first_child.size()) {
                                    for (GravityNodeId dc = sig_tbl->prev_first_child[dn];
                                         dc != GRAVITY_NODE_INVALID && dc < sig_tbl->prev_next_sibling.size();
                                         dc = sig_tbl->prev_next_sibling[dc]) {
                                        dstk.push_back(dc);
                                    }
                                    sig_tbl->prev_first_child[dn] = GRAVITY_NODE_INVALID;
                                    sig_tbl->prev_next_sibling[dn] = GRAVITY_NODE_INVALID;
                                    sig_tbl->non_style_sig[dn] = 0ULL;
                                    sig_tbl->child_sig[dn] = 0ULL;
                                    if (dn < sig_tbl->has_nonsubj_mask.size()) {
                                        sig_tbl->has_nonsubj_mask[dn] = 0ULL;
                                    }
                                    if (dn < sig_tbl->counter_op_sig.size()) {
                                        sig_tbl->counter_op_sig[dn] = 0ULL;
                                    }
                                }
                            }
                        };
                        old_kids_set.reserve(old_kids.size());
                        for (const GravityNodeId ok : old_kids) {
                            old_kids_set.insert(ok);
                            if (gravity_dom_node_parent(doc, ok) != cur_n &&
                                gravity_dom_tree_root(doc, ok) != doc_root) {
                                reset_detached_subtree(ok);
                            }
                        }
                        if (detached_had_counter) {
                            aborted = true;
                            break;
                        }
                        const size_t min_k = std::min(old_kids.size(), cur_kids_chk.size());
                        size_t common_prefix = 0U;
                        while (common_prefix < min_k && old_kids[common_prefix] == cur_kids_chk[common_prefix]) {
                            ++common_prefix;
                        }
                        selective_child_change = true;
                        child_common_prefix = common_prefix;
                        tail_recompute_from = common_prefix;
                        for (size_t bi = common_prefix; bi-- > 0U;) {
                            if (gravity_dom_node_kind(doc, cur_kids_chk[bi]) == GRAVITY_NODE_ELEMENT) {
                                tail_recompute_from = bi;
                                break;
                            }
                        }
                    }
                    sig_tbl->non_style_sig[cur_n] = cur_ns_sig;
                    sig_tbl->child_sig[cur_n] = cur_ch_sig;
                    sig_tbl->prev_first_child[cur_n] = gravity_dom_node_first_child(doc, cur_n);
                    sig_tbl->prev_next_sibling[cur_n] = gravity_dom_node_next_sibling(doc, cur_n);

                    const gravity::css_internal::InheritedExtSnapshot new_ext_snap =
                        gravity::css_internal::InheritedExtSnapshot::capture(existing->ext_styles[cur_n]);
                    bool vars_changed = false;
                    {
                        const auto vit = existing->custom_vars.find(cur_n);
                        const bool has_new_vars = (vit != existing->custom_vars.end());
                        if (has_new_vars != had_old_vars) {
                            vars_changed = true;
                        } else if (has_new_vars && vit->second != old_vars_copy) {
                            vars_changed = true;
                        }
                    }
                    bool extra_inh_changed = false;
                    {
                        const auto xit = existing->extra_css_values.find(cur_n);
                        const bool has_new_x = (xit != existing->extra_css_values.end());
                        if (has_new_x != had_old_extra_inh) {
                            const auto& chk = has_new_x ? xit->second : old_extra_copy;
                            extra_inh_changed =
                                chk.has_tab_size || chk.has_letter_spacing || chk.has_word_spacing ||
                                chk.orphans != 2 || chk.widows != 2 || chk.has_image_resolution ||
                                !chk.extra_inh_props.empty();
                        } else if (has_new_x) {
                            const auto& a = old_extra_copy;
                            const auto& b = xit->second;
                            extra_inh_changed =
                                a.has_tab_size != b.has_tab_size ||
                                a.tab_size_is_len != b.tab_size_is_len ||
                                a.tab_size_val != b.tab_size_val ||
                                a.has_letter_spacing != b.has_letter_spacing ||
                                a.letter_spacing_len.unit != b.letter_spacing_len.unit ||
                                a.letter_spacing_len.value != b.letter_spacing_len.value ||
                                a.has_word_spacing != b.has_word_spacing ||
                                a.orphans != b.orphans || a.widows != b.widows ||
                                a.has_image_resolution != b.has_image_resolution ||
                                a.image_resolution_dppx != b.image_resolution_dppx ||
                                a.extra_inh_props != b.extra_inh_props;
                        }
                    }
                    std::string new_grid_areas_str;
                    if (const auto git = existing->node_grid_extras.find(cur_n);
                        git != existing->node_grid_extras.end()) {
                        new_grid_areas_str = git->second.area_css_str;
                    }
                    const bool grid_areas_changed = (old_grid_areas_str != new_grid_areas_str);
                    const bool inh_changed =
                        is_new_node ||
                        !gravity::css_internal::inherited_style_unchanged(old_st, existing->styles[cur_n]) ||
                        !old_ext_snap.equals(new_ext_snap) || vars_changed || extra_inh_changed ||
                        grid_areas_changed;

                    if (is_root_elem && (inh_changed || ns_sig_changed || ch_sig_changed)) {
                        aborted = true;
                        break;
                    }
                    if (cur_sr != GRAVITY_NODE_INVALID &&
                        (is_new_node || inh_changed || ns_sig_changed || f.force_subtree)) {
                        aborted = true;
                        break;
                    }
                    if (nk == GRAVITY_NODE_ELEMENT) {
                        const GravityAtom lnm = gravity_dom_node_local_name(doc, cur_n);
                        if (((lnm == GRAVITY_ATOM_BASE || lnm == GRAVITY_ATOM_SLOT) &&
                             (is_new_node || ns_sig_changed || ch_sig_changed)) ||
                            (lnm == GRAVITY_ATOM_STYLE && (is_new_node || ch_sig_changed))) {
                            aborted = true;
                            break;
                        }
                    }

                    const bool child_force_all =
                        f.force_subtree || inh_changed || ns_sig_changed || has_nonsubj_flipped ||
                        (ch_sig_changed && !selective_child_change) || cur_counter_sig != 0ULL;
                    const bool check_prefix_nth_last =
                        selective_child_change && ci_ptr->has_nth_last_pseudo &&
                        !ci_ptr->nth_last_bucket.empty();
                    const bool visit_all_prefix_kids =
                        selective_child_change && ci_ptr->has_sibling_count_fn;
                    const bool has_non_subj_sib_struct = !ci_ptr->non_subj_sib_or_struct_bucket.empty();

                    std::vector<GravityNodeId> kids;
                    std::vector<uint8_t> kid_visit;
                    std::vector<uint8_t> kid_force;
                    uint32_t elem_kid_tot = 0U;
                    bool sib_cascade = false;
                    size_t last_dirty_or_changed_kid = SIZE_MAX;
                    size_t kid_idx = 0U;
                    for (GravityNodeId ch = gravity_dom_node_first_child(doc, cur_n);
                         ch != GRAVITY_NODE_INVALID;
                         ch = gravity_dom_node_next_sibling(doc, ch), ++kid_idx) {
                        kids.push_back(ch);
                        const bool ch_is_elem = (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_ELEMENT);
                        if (ch_is_elem) ++elem_kid_tot;
                        const bool ch_dirty =
                            (gravity_dom_node_dirty_flags(doc, ch) & GRAVITY_DIRTY_STYLE) != 0U ||
                            inter_dirty_ancs.contains(ch);
                        const bool ch_new = (ch >= prev_sig_size);
                        const bool ch_moved_in =
                            selective_child_change && !ch_new && !old_kids_set.contains(ch);
                        const bool ch_inserted = ch_new || ch_moved_in;
                        bool ch_keys_extracted = false;
                        bool ch_prefix_nth_last = false;
                        if (ch_is_elem && kid_idx < tail_recompute_from) {
                            if (visit_all_prefix_kids) {
                                ch_prefix_nth_last = true;
                            } else if (check_prefix_nth_last) {
                                scratch_elem_keys.extract(doc, ch, ci_ptr->has_attr_buckets);
                                ch_keys_extracted = true;
                                ch_prefix_nth_last =
                                    ci_ptr->nth_last_bucket.has_any_candidate(scratch_elem_keys);
                            }
                        }
                        const bool ch_shifted_or_tail =
                            selective_child_change &&
                            (kid_idx >= tail_recompute_from || ch_prefix_nth_last);
                        const bool want =
                            child_force_all || ch_dirty || ch_inserted || ch_shifted_or_tail ||
                            sib_cascade;
                        bool force_k = (child_force_all || ch_inserted);
                        if (!force_k && (ch_shifted_or_tail || sib_cascade) && ch_is_elem &&
                            has_non_subj_sib_struct) {
                            if (!ch_keys_extracted) {
                                scratch_elem_keys.extract(doc, ch, ci_ptr->has_attr_buckets);
                            }
                            if (ci_ptr->non_subj_sib_or_struct_bucket.has_any_candidate(
                                    scratch_elem_keys)) {
                                force_k = true;
                            }
                        }
                        kid_visit.push_back(want ? 1U : 0U);
                        kid_force.push_back(force_k ? 1U : 0U);
                        if (ch_dirty || ch_inserted ||
                            (selective_child_change && kid_idx >= child_common_prefix)) {
                            last_dirty_or_changed_kid = kid_idx;
                        }
                        if (want && ci_ptr->has_sibling_combinator && !sib_cascade) {
                            if (ch_inserted ||
                                inter_changed_nodes.contains(ch) ||
                                gravity::css_internal::compute_node_non_style_sig(
                                    doc, ch, sig_tbl->include_style_in_sig) !=
                                    sig_tbl->non_style_sig[ch] ||
                                gravity::css_internal::is_dynamic_interactive_tag(doc, ch)) {
                                sib_cascade = true;
                            }
                        }
                    }
                    /* CSS Selectors 4 §4.5: :has(+ ...) / :has(~ ...) may depend on any later sibling
                       or its descendants; visit preceding element siblings (without forcing their
                       subtrees unless non_subj_has_checks detects an actual flip). */
                    if (ci_ptr->has_has_sibling_rel && last_dirty_or_changed_kid != SIZE_MAX) {
                        for (size_t pi = 0U; pi < last_dirty_or_changed_kid; ++pi) {
                            if (gravity_dom_node_kind(doc, kids[pi]) == GRAVITY_NODE_ELEMENT) {
                                kid_visit[pi] = 1U;
                            }
                        }
                    }
                    if (selective_child_change) {
                        for (size_t ui = 0U; ui < kids.size(); ++ui) {
                            const GravityNodeId ch = kids[ui];
                            if (ch < sig_tbl->prev_next_sibling.size()) {
                                sig_tbl->prev_next_sibling[ch] =
                                    (ui + 1U < kids.size()) ? kids[ui + 1U] : GRAVITY_NODE_INVALID;
                            }
                        }
                    }
                    const uint32_t eff_sc = std::max<uint32_t>(1U, elem_kid_tot);
                    uint32_t cur_eo = elem_kid_tot;
                    for (size_t ri = kids.size(); ri-- > 0U;) {
                        const GravityNodeId ch = kids[ri];
                        const uint32_t sidx =
                            (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_ELEMENT && cur_eo > 0U)
                                ? cur_eo--
                                : 1U;
                        if (kid_visit[ri] == 0U) continue;
                        DirtyWalkFrame cf{};
                        cf.node = ch;
                        cf.style_source_node = cur_n;
                        cf.parent_frame_idx = fidx;
                        cf.parent_bloom = out_bloom;
                        cf.input_vars = out_vars;
                        cf.input_grid_areas = out_areas;
                        cf.in_html_border_table = child_bt;
                        cf.root_font_px = child_rf;
                        cf.table_rules = child_tr;
                        cf.table_cellpadding_px = child_cp;
                        cf.in_display_none = child_dn;
                        cf.in_flex_or_grid_fc = child_fg;
                        cf.in_size_container = child_sc;
                        cf.sibling_index = sidx;
                        cf.sibling_count = eff_sc;
                        cf.force_subtree = (kid_force[ri] != 0U);
                        stk.push_back(std::move(cf));
                    }
                }
                if (!aborted) {
                    if (visited_state_changed && ci_ptr->has_visited_selector) {
                        const std::unordered_map<GravityNodeId, GravityCssContainerSizeEntry> empty_cq;
                        gravity::css_internal::rebuild_sparse_cssom_unvisited_overlay(
                            doc, existing, inc_sheets, inc_scopes, layer_reg, prop_rules, empty_cq,
                            opts, existing->allocator, ci_ptr, ci_ptr->has_visited_selector,
                            ci_ptr->visited_has_sibling_comb, ci_ptr->visited_has_pseudo);
                    }
                    gravity::css_internal::resolve_inline_svg_clip_path_urls(doc, existing, opts);
                    sig_tbl->interaction_hash = cur_inter_hash;
                    sig_tbl->prev_interaction_states.clear();
                    if (opts.interaction_states != nullptr && opts.interaction_state_count > 0U) {
                        sig_tbl->prev_interaction_states.assign(
                            opts.interaction_states,
                            opts.interaction_states + opts.interaction_state_count);
                    }
                    existing->cached_doc_style_epoch = cur_epoch;
                    gravity_dom_clear_style_dirty(doc);
                    return GRAVITY_OK;
                }
            }
        }
    }

    GravityStyleTree* reuse_ptr = *inout_styles;
    std::vector<const GravityCssStylesheet*> merged_sheets;
    if (opts.apply_ua_stylesheet) {
        if (const GravityCssStylesheet* ua = gravity::css_internal::get_cached_ua_stylesheet()) {
            merged_sheets.push_back(ua);
        }
    }
    for (size_t i = 0U; i < sheet_count; ++i) {
        if (sheets[i] != nullptr) merged_sheets.push_back(sheets[i]);
    }
    size_t cur_total_kf = 0U;
    for (const GravityCssStylesheet* sh : merged_sheets) {
        if (sh != nullptr) cur_total_kf += sh->keyframes.size();
    }
    bool same_sheet_set = (reuse_ptr != nullptr &&
                           reuse_ptr->cached_sheet_cache_epoch == sheet_cache_epoch &&
                           reuse_ptr->cached_apply_ua == opts.apply_ua_stylesheet &&
                           reuse_ptr->cached_total_kf_count == cur_total_kf &&
                           reuse_ptr->cached_sheets.size() == sheet_count);
    if (same_sheet_set) {
        for (size_t i = 0U; i < sheet_count; ++i) {
            if (reuse_ptr->cached_sheets[i] != sheets[i]) {
                same_sheet_set = false;
                break;
            }
        }
    }
    std::shared_ptr<const void> cached_lr = same_sheet_set ? reuse_ptr->cached_layer_reg : nullptr;
    std::shared_ptr<const void> cached_ci = same_sheet_set ? reuse_ptr->cached_combined_idx : nullptr;
    if (cached_ci &&
        !static_cast<const gravity::css_internal::CombinedSheetRuleIndex*>(cached_ci.get())
             ->matches_media_opts(opts)) {
        cached_ci.reset();
    }
    if (!cached_lr) {
        auto lr = std::make_shared<gravity::css_internal::GlobalLayerRegistry>();
        lr->build(merged_sheets);
        cached_lr = std::move(lr);
    }
    if (!cached_ci) {
        auto ci = std::make_shared<gravity::css_internal::CombinedSheetRuleIndex>();
        ci->build(merged_sheets, opts);
        cached_ci = std::move(ci);
    }

    GravityStyleTree* fresh = nullptr;
    const GravityStatus st = gravity::css_internal::resolve_styles_core(
        doc, sheets, sheet_scopes, sheet_count, &opts, nullptr, 0U, alloc, &fresh, reuse_ptr,
        static_cast<const gravity::css_internal::GlobalLayerRegistry*>(cached_lr.get()),
        static_cast<const gravity::css_internal::CombinedSheetRuleIndex*>(cached_ci.get()));
    if (st != GRAVITY_OK) return st;

    bool can_leaf = false;
    bool has_index_pseudo = false;
    bool has_custom_props = false;
    if (same_sheet_set) {
        can_leaf = fresh->cached_can_incremental_leaf;
        has_index_pseudo = fresh->cached_has_index_pseudo;
        has_custom_props = fresh->cached_has_any_custom_props;
    } else {
        gravity::css_internal::analyze_sheets_for_incremental(
            merged_sheets, can_leaf, has_index_pseudo, has_custom_props);
    }
    fresh->cached_layer_reg = std::move(cached_lr);
    fresh->cached_combined_idx = std::move(cached_ci);
    gravity::css_internal::stamp_style_tree_cache(
        fresh, doc, sheets, sheet_scopes, sheet_count, sheet_cache_epoch, opts,
        merged_sheets, can_leaf, has_index_pseudo, has_custom_props, true);
    gravity_dom_clear_style_dirty(doc);
    *inout_styles = fresh;
    return GRAVITY_OK;
}

GravityStatus gravity_css_resolve_styles_with_containers(
    const GravityDocument* doc,
    const GravityCssStylesheet* const* sheets,
    size_t sheet_count,
    const GravityCssResolveOptions* options,
    const GravityCssContainerSizeEntry* container_sizes,
    size_t container_size_count,
    const GravityAllocator* allocator,
    GravityStyleTree** out_styles) {
    if (doc == nullptr || out_styles == nullptr) return GRAVITY_ERR_INVALID_ARG;
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    if (sheets == nullptr && sheet_count == 0U) {
        std::vector<gravity::css_internal::ScopedStyleText> style_texts;
        gravity::css_internal::collect_style_elements_scoped(
            doc, gravity_document_root(doc), GRAVITY_NODE_INVALID, style_texts);
        std::vector<GravityCssStylesheet*> parsed_doc_sheets;
        std::vector<const GravityCssStylesheet*> combined;
        std::vector<GravityNodeId> combined_scopes;
        for (const auto& entry : style_texts) {
            GravityCssStylesheet* s = nullptr;
            if (gravity_css_parse_stylesheet(entry.css.data(), entry.css.size(),
                                             GRAVITY_CSS_ORIGIN_AUTHOR, alloc, &s) == GRAVITY_OK) {
                gravity::css_internal::bind_implicit_scope_roots(s, entry.owner_parent);
                parsed_doc_sheets.push_back(s);
                combined.push_back(s);
                combined_scopes.push_back(entry.shadow_root);
            }
        }
        const GravityStatus st = gravity::css_internal::resolve_styles_core(
            doc, combined.data(), combined_scopes.data(), combined.size(), options,
            container_sizes, container_size_count, alloc, out_styles);
        for (GravityCssStylesheet* s : parsed_doc_sheets) {
            gravity_css_stylesheet_destroy(s);
        }
        return st;
    }
    return gravity::css_internal::resolve_styles_core(
        doc, sheets, nullptr, sheet_count, options, container_sizes, container_size_count, alloc, out_styles);
}

void gravity_css_stylesheet_set_base_url(GravityCssStylesheet* sheet,
                                         const char* base_url_utf8,
                                         size_t base_url_len) {
    if (sheet == nullptr) return;
    if (base_url_utf8 == nullptr || base_url_len == 0U) {
        sheet->base_url.clear();
        return;
    }
    sheet->base_url.assign(base_url_utf8, base_url_len);
}

void gravity_css_stylesheet_set_implicit_scope_root(GravityCssStylesheet* sheet,
                                                    GravityNodeId owner_parent) {
    gravity::css_internal::bind_implicit_scope_roots(sheet, owner_parent);
}

bool gravity_css_stylesheet_is_keyframes_only(const GravityCssStylesheet* sheet) {
    return sheet != nullptr && !sheet->keyframes.empty() &&
           sheet->rules.empty() && sheet->counter_styles.empty() &&
           sheet->imports.empty() && sheet->import_metas.empty() &&
           sheet->layer_order.empty() && sheet->layer_ops.empty() &&
           sheet->property_rules.empty() && sheet->custom_functions.empty() &&
           sheet->position_try_rules.empty() &&
           sheet->font_faces.empty() && sheet->page_rules.empty();
}

bool gravity_css_stylesheet_try_append_keyframes(GravityCssStylesheet* sheet,
                                                 const char* tail_utf8,
                                                 size_t tail_len) {
    if (sheet == nullptr || tail_utf8 == nullptr || tail_len == 0U) return false;
    size_t pos = 0U;
    while (pos < tail_len &&
           (tail_utf8[pos] == ' ' || tail_utf8[pos] == '\t' ||
            tail_utf8[pos] == '\n' || tail_utf8[pos] == '\r' ||
            tail_utf8[pos] == '\f')) {
        ++pos;
    }
    static constexpr std::string_view kKeyframesPrefix = "@keyframes";
    if (tail_len - pos < kKeyframesPrefix.size()) return false;
    const std::string_view tail_sv(tail_utf8 + pos, tail_len - pos);
    for (size_t i = 0U; i < kKeyframesPrefix.size(); ++i) {
        const char ch = tail_sv[i];
        const char lc = (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch + ('a' - 'A')) : ch;
        if (lc != kKeyframesPrefix[i]) return false;
    }
    GravityCssStylesheet* tail_sh = nullptr;
    if (gravity_css_parse_stylesheet(tail_sv.data(), tail_sv.size(), sheet->origin,
                                     sheet->allocator, &tail_sh) != GRAVITY_OK ||
        tail_sh == nullptr) {
        if (tail_sh != nullptr) gravity_css_stylesheet_destroy(tail_sh);
        return false;
    }
    if (!gravity_css_stylesheet_is_keyframes_only(tail_sh)) {
        gravity_css_stylesheet_destroy(tail_sh);
        return false;
    }
    const size_t base_order = sheet->keyframes.size();
    sheet->keyframes.reserve(base_order + tail_sh->keyframes.size());
    for (auto& kf : tail_sh->keyframes) {
        kf.source_order = static_cast<uint32_t>(base_order + kf.source_order + 1U);
        sheet->keyframes.push_back(std::move(kf));
    }
    gravity_css_stylesheet_destroy(tail_sh);
    return true;
}

bool gravity_css_stylesheet_import_has_scope(const GravityCssStylesheet* sheet, size_t index) {
    return sheet != nullptr && index < sheet->import_metas.size() &&
           sheet->import_metas[index].has_scope;
}

GravityCssStylesheet* gravity_css_stylesheet_clone_with_import_scope(
    const GravityCssStylesheet* imported_sheet,
    const GravityCssStylesheet* importer_sheet,
    size_t import_index,
    GravityNodeId implicit_root_node,
    const GravityAllocator* alloc) {
    if (imported_sheet == nullptr || importer_sheet == nullptr ||
        import_index >= importer_sheet->import_metas.size() || alloc == nullptr) {
        return nullptr;
    }
    const auto& meta = importer_sheet->import_metas[import_index];
    if (!meta.has_scope) return nullptr;
    const GravityAllocator* eff_alloc = alloc != nullptr ? alloc : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(eff_alloc, sizeof(GravityCssStylesheet), alignof(GravityCssStylesheet));
    if (mem == nullptr) return nullptr;
    auto* cloned = new (mem) GravityCssStylesheet();
    cloned->allocator = eff_alloc;
    cloned->origin = imported_sheet->origin;
    cloned->base_url = imported_sheet->base_url;
    cloned->rules = imported_sheet->rules;
    cloned->keyframes = imported_sheet->keyframes;
    cloned->imports = imported_sheet->imports;
    cloned->import_metas = imported_sheet->import_metas;
    cloned->layer_order = imported_sheet->layer_order;
    cloned->layer_ops = imported_sheet->layer_ops;
    cloned->property_rules = imported_sheet->property_rules;
    cloned->custom_functions = imported_sheet->custom_functions;
    cloned->font_faces = imported_sheet->font_faces;
    cloned->page_rules = imported_sheet->page_rules;
    gravity::css_internal::ScopeRuleBound bound = meta.scope_bound;
    if (bound.implicit_parent && implicit_root_node != GRAVITY_NODE_INVALID) {
        bound.implicit_root = implicit_root_node;
    }
    for (auto& r : cloned->rules) {
        r.scopes.insert(r.scopes.begin(), bound);
    }
    if (implicit_root_node != GRAVITY_NODE_INVALID) {
        gravity::css_internal::bind_implicit_scope_roots(cloned, implicit_root_node);
    }
    gravity::css_internal::build_stylesheet_rule_index(*cloned);
    return cloned;
}

bool gravity_css_page_rule_info(const GravityStyleTree* tree, GravityCssPageRuleInfo* out_info) {
    if (out_info == nullptr) return false;
    *out_info = GravityCssPageRuleInfo{};
    if (tree == nullptr) return false;
    *out_info = tree->page_info;
    return tree->page_info.has_page_rule;
}

bool gravity_css_has_container_queries(const GravityStyleTree* tree) {
    return tree != nullptr && tree->has_container_queries;
}

GravityStatus gravity_css_resolve_document_styles(const GravityDocument* doc,
                                                  const GravityCssStylesheet* const* extra_sheets,
                                                  size_t extra_sheet_count,
                                                  const GravityCssResolveOptions* options,
                                                  const GravityAllocator* allocator,
                                                  GravityStyleTree** out_styles) {
    if (doc == nullptr || out_styles == nullptr) return GRAVITY_ERR_INVALID_ARG;
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();

    std::vector<gravity::css_internal::ScopedStyleText> style_texts;
    gravity::css_internal::collect_style_elements_scoped(
        doc, gravity_document_root(doc), GRAVITY_NODE_INVALID, style_texts);

    std::vector<GravityCssStylesheet*> parsed_doc_sheets;
    std::vector<const GravityCssStylesheet*> combined;
    std::vector<GravityNodeId> combined_scopes;
    for (const auto& entry : style_texts) {
        GravityCssStylesheet* s = nullptr;
        if (gravity_css_parse_stylesheet(entry.css.data(), entry.css.size(), GRAVITY_CSS_ORIGIN_AUTHOR,
                                         alloc, &s) == GRAVITY_OK) {
            gravity::css_internal::bind_implicit_scope_roots(s, entry.owner_parent);
            parsed_doc_sheets.push_back(s);
            combined.push_back(s);
            combined_scopes.push_back(entry.shadow_root);
        }
    }
    for (size_t i = 0U; i < extra_sheet_count; ++i) {
        if (extra_sheets != nullptr && extra_sheets[i] != nullptr) {
            combined.push_back(extra_sheets[i]);
            combined_scopes.push_back(GRAVITY_NODE_INVALID);
        }
    }

    const GravityStatus st = gravity_css_resolve_styles_scoped(
        doc, combined.data(), combined_scopes.data(), combined.size(), options, nullptr, 0U, alloc,
        out_styles);
    for (GravityCssStylesheet* s : parsed_doc_sheets) {
        gravity_css_stylesheet_destroy(s);
    }
    return st;
}

void gravity_css_style_tree_destroy(GravityStyleTree* tree) {
    if (tree == nullptr) return;
    gravity::css_internal::erase_dom_sig_table(tree);
    if (tree->cssom_unvisited_tree != nullptr) {
        gravity_css_style_tree_destroy(tree->cssom_unvisited_tree);
        tree->cssom_unvisited_tree = nullptr;
    }
    const GravityAllocator* alloc = tree->allocator;
    tree->~GravityStyleTree();
    gravity_free_aligned(alloc, tree, sizeof(GravityStyleTree), alignof(GravityStyleTree));
}

const GravityComputedStyle* gravity_css_style_for_node(const GravityStyleTree* tree,
                                                       GravityNodeId node) {
    if (tree == nullptr) return nullptr;
    if (node == GRAVITY_NODE_INVALID || node >= tree->styles.size()) {
        return &tree->fallback_style;
    }
    return &tree->styles[node];
}


const GravityComputedStyle* gravity_css_before_style_for_node(const GravityStyleTree* tree,
                                                              GravityNodeId node,
                                                              GravityStrSpan* out_content) {
    if (out_content != nullptr) *out_content = GravityStrSpan{nullptr, 0U};
    if (tree == nullptr || node == GRAVITY_NODE_INVALID || node >= tree->has_before.size() ||
        !tree->has_before[node]) {
        return nullptr;
    }
    if (out_content != nullptr) {
        out_content->data = tree->before_texts[node].data();
        out_content->length = tree->before_texts[node].size();
    }
    return &tree->before_styles[node];
}

const GravityComputedStyle* gravity_css_after_style_for_node(const GravityStyleTree* tree,
                                                             GravityNodeId node,
                                                             GravityStrSpan* out_content) {
    if (out_content != nullptr) *out_content = GravityStrSpan{nullptr, 0U};
    if (tree == nullptr || node == GRAVITY_NODE_INVALID || node >= tree->has_after.size() ||
        !tree->has_after[node]) {
        return nullptr;
    }
    if (out_content != nullptr) {
        out_content->data = tree->after_texts[node].data();
        out_content->length = tree->after_texts[node].size();
    }
    return &tree->after_styles[node];
}

const char* gravity_css_before_content_url_for_node(const GravityStyleTree* tree,
                                                    GravityNodeId node) {
    if (tree == nullptr || node == GRAVITY_NODE_INVALID || node >= tree->has_before.size() ||
        !tree->has_before[node] || node >= tree->before_content_urls.size()) {
        return nullptr;
    }
    const std::string& u = tree->before_content_urls[node];
    return u.empty() ? nullptr : u.c_str();
}

const char* gravity_css_after_content_url_for_node(const GravityStyleTree* tree,
                                                   GravityNodeId node) {
    if (tree == nullptr || node == GRAVITY_NODE_INVALID || node >= tree->has_after.size() ||
        !tree->has_after[node] || node >= tree->after_content_urls.size()) {
        return nullptr;
    }
    const std::string& u = tree->after_content_urls[node];
    return u.empty() ? nullptr : u.c_str();
}

GravityStatus gravity_css_tick_animations(const GravityDocument* doc,
                                          const GravityCssStylesheet* const* extra_sheets,
                                          size_t extra_sheet_count,
                                          float time_sec,
                                          const GravityCssResolveOptions* options,
                                          const GravityAllocator* allocator,
                                          GravityStyleTree** out_styles) {
    GravityCssResolveOptions local_opts =
        options != nullptr ? *options : gravity_css_default_resolve_options();
    local_opts.animation_time_sec = time_sec;
    return gravity_css_resolve_document_styles(
        doc, extra_sheets, extra_sheet_count, &local_opts, allocator, out_styles);
}

const GravityComputedStyleExt* gravity_css_style_ext_for_node(const GravityStyleTree* tree,
                                                                GravityNodeId node) {
    if (tree == nullptr) return nullptr;
    if (node == GRAVITY_NODE_INVALID || node >= tree->ext_styles.size()) {
        return &tree->fallback_ext;
    }
    return &tree->ext_styles[node];
}


const GravityComputedStyleExt* gravity_css_before_style_ext_for_node(const GravityStyleTree* tree,
                                                                       GravityNodeId node) {
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return nullptr;
    const auto it = tree->before_ext_styles.find(node);
    return (it != tree->before_ext_styles.end()) ? &it->second : nullptr;
}

const GravityComputedStyleExt* gravity_css_after_style_ext_for_node(const GravityStyleTree* tree,
                                                                      GravityNodeId node) {
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return nullptr;
    const auto it = tree->after_ext_styles.find(node);
    return (it != tree->after_ext_styles.end()) ? &it->second : nullptr;
}


size_t gravity_css_style_tree_font_face_count(const GravityStyleTree* tree) {
    return tree != nullptr ? tree->font_faces.size() : 0U;
}

bool gravity_css_style_tree_font_face_at(const GravityStyleTree* tree,
                                         size_t index,
                                         GravityCssFontFaceRule* out_rule) {
    if (tree == nullptr || out_rule == nullptr || index >= tree->font_faces.size()) {
        return false;
    }
    *out_rule = tree->font_faces[index];
    return true;
}

GravityStrSpan gravity_css_style_tree_font_face_src_url(const GravityStyleTree* tree,
                                                        size_t index) {
    if (tree == nullptr || index >= tree->font_face_src_urls.size()) {
        return GravityStrSpan{nullptr, 0U};
    }
    return GravityStrSpan{tree->font_face_src_urls[index].data(),
                          tree->font_face_src_urls[index].size()};
}

bool gravity_css_style_tree_font_face_weight_range(const GravityStyleTree* tree,
                                                   size_t index,
                                                   uint16_t* out_min_weight,
                                                   uint16_t* out_max_weight) {
    if (tree == nullptr || index >= tree->font_face_weight_ranges.size()) return false;
    if (out_min_weight != nullptr) *out_min_weight = tree->font_face_weight_ranges[index].first;
    if (out_max_weight != nullptr) *out_max_weight = tree->font_face_weight_ranges[index].second;
    return true;
}

bool gravity_css_style_tree_custom_scrollbar_size(const GravityStyleTree* tree,
                                                  float* out_width_px,
                                                  float* out_height_px) {
    if (tree == nullptr || !tree->has_custom_scrollbar) return false;
    if (out_width_px != nullptr) *out_width_px = tree->custom_scrollbar_w_px;
    if (out_height_px != nullptr) *out_height_px = tree->custom_scrollbar_h_px;
    return true;
}

const GravityComputedStyle* gravity_css_marker_style_for_node(const GravityStyleTree* tree,
                                                                GravityNodeId node,
                                                                GravityStrSpan* out_content) {
    if (out_content != nullptr) *out_content = GravityStrSpan{nullptr, 0U};
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return nullptr;
    auto it = tree->marker_styles.find(node);
    if (it == tree->marker_styles.end()) return nullptr;
    if (out_content != nullptr) {
        auto tit = tree->marker_texts.find(node);
        if (tit != tree->marker_texts.end()) {
            out_content->data = tit->second.data();
            out_content->length = tit->second.size();
        }
    }
    return &it->second;
}

const GravityComputedStyle* gravity_css_placeholder_style_for_node(const GravityStyleTree* tree,
                                                                     GravityNodeId node) {
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return nullptr;
    auto it = tree->placeholder_styles.find(node);
    return it != tree->placeholder_styles.end() ? &it->second : nullptr;
}

const GravityComputedStyle* gravity_css_first_line_style_for_node(const GravityStyleTree* tree,
                                                                    GravityNodeId node) {
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return nullptr;
    auto it = tree->first_line_styles.find(node);
    return it != tree->first_line_styles.end() ? &it->second : nullptr;
}

const GravityComputedStyle* gravity_css_first_letter_style_for_node(const GravityStyleTree* tree,
                                                                      GravityNodeId node) {
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return nullptr;
    auto it = tree->first_letter_styles.find(node);
    return it != tree->first_letter_styles.end() ? &it->second : nullptr;
}

bool gravity_css_eval_calc_for_property(const GravityStyleTree* tree,
                                        GravityNodeId node,
                                        const char* prop_name,
                                        size_t prop_len,
                                        const GravityCssCalcContext* ctx,
                                        GravityCssLength* out_result) {
    if (tree == nullptr || prop_name == nullptr || prop_len == 0U ||
        out_result == nullptr || node >= tree->styles.size()) {
        return false;
    }
    const std::string p = gravity::css_internal::ascii_lower(std::string_view(prop_name, prop_len));
    GravityCssCalcContext merged{};
    if (ctx != nullptr) merged = *ctx;
    auto nit = tree->deferred_calcs.find(node);
    if (nit != tree->deferred_calcs.end()) {
        auto pit = nit->second.find(p);
        if (pit != nit->second.end() && !pit->second.tokens.empty()) {
            if (ctx == nullptr) merged = pit->second.ctx;
            else {
                if (merged.font_px <= 0.0F) merged.font_px = pit->second.ctx.font_px;
                if (merged.root_font_px <= 0.0F) merged.root_font_px = pit->second.ctx.root_font_px;
                if (merged.viewport_width_px <= 0.0F) {
                    merged.viewport_width_px = pit->second.ctx.viewport_width_px;
                }
                if (merged.viewport_height_px <= 0.0F) {
                    merged.viewport_height_px = pit->second.ctx.viewport_height_px;
                }
            }
            return gravity::css_internal::evaluate_calc_token_range(
                pit->second.tokens, 0U, pit->second.tokens.size() - 1U, merged, *out_result,
                &pit->second.metric_hint);
        }
    }

    const GravityComputedStyle& st = tree->styles[node];
    GravityCssLength len{};
    bool matched = true;
    if (p == "width") len = st.width;
    else if (p == "height") len = st.height;
    else if (p == "min-width") len = st.min_width;
    else if (p == "max-width") len = st.max_width;
    else if (p == "min-height") len = st.min_height;
    else if (p == "max-height") len = st.max_height;
    else if (p == "margin-top") len = st.margin.top;
    else if (p == "margin-right") len = st.margin.right;
    else if (p == "margin-bottom") len = st.margin.bottom;
    else if (p == "margin-left") len = st.margin.left;
    else if (p == "padding-top") len = st.padding.top;
    else if (p == "padding-right") len = st.padding.right;
    else if (p == "padding-bottom") len = st.padding.bottom;
    else if (p == "padding-left") len = st.padding.left;
    else if (p == "top") len = st.inset.top;
    else if (p == "right") len = st.inset.right;
    else if (p == "bottom") len = st.inset.bottom;
    else if (p == "left") len = st.inset.left;
    else if (p == "flex-basis") len = st.flex_basis;
    else if (p == "text-indent") {
        if (const GravityComputedStyleExt* ext_ro = gravity_css_style_ext_for_node(tree, node)) {
            len = ext_ro->text_indent;
        } else {
            matched = false;
        }
    } else matched = false;
    if (!matched) return false;

    const bool allow_zero_basis = (p == "text-indent");
    if (len.unit == GRAVITY_LEN_CALC &&
        (merged.percentage_basis_px > 0.0F || (allow_zero_basis && merged.percentage_basis_px >= 0.0F))) {
        const float px = len.value + (len.percent / 100.0F) * merged.percentage_basis_px;
        *out_result = GravityCssLength{GRAVITY_LEN_PX, px, 0.0F};
        return true;
    }
    if (len.unit == GRAVITY_LEN_PERCENT &&
        (merged.percentage_basis_px > 0.0F || (allow_zero_basis && merged.percentage_basis_px >= 0.0F))) {
        *out_result = GravityCssLength{GRAVITY_LEN_PX,
                                       (len.value / 100.0F) * merged.percentage_basis_px, 0.0F};
        return true;
    }
    *out_result = len;
    return true;
}

namespace {


GravityStatus serialize_computed_style_impl(const GravityStyleTree* tree,
                                          GravityNodeId node,
                                          const GravityComputedStyle* style,
                                          const GravityComputedStyleExt* ext,
                                          const float* resolved_cols_px,
                                          size_t resolved_col_count,
                                          const float* resolved_rows_px,
                                          size_t resolved_row_count,
                                          float used_width_px,
                                          float used_height_px,
                                          bool has_used_width,
                                          bool has_used_height,
                                          float inset_basis_w_px,
                                          float inset_basis_h_px,
                                          bool has_inset_basis,
                                          char* out_buf,
                                          size_t out_cap,
                                          size_t* out_len,
                                          const std::unordered_map<std::string, std::string>* pseudo_custom_vars = nullptr,
                                          const std::string* override_content = nullptr,
                                          const float* used_margin_trbl_px = nullptr,
                                          const float* used_padding_trbl_px = nullptr,
                                          size_t col_explicit_offset = 0U,
                                          size_t col_explicit_count = 0U,
                                          size_t row_explicit_offset = 0U,
                                          size_t row_explicit_count = 0U,
                                          const GravityStyleTree::ExtraCssValues* override_xtra = nullptr) {
    using namespace gravity::css_internal;
    if (style == nullptr || out_buf == nullptr || out_cap == 0U) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    static constexpr size_t kSerInitialReserve = 3072U;

    const GravityStyleTree::ExtraCssValues* xtra = override_xtra;
    if (xtra == nullptr && tree != nullptr && node != GRAVITY_NODE_INVALID) {
        if (const auto xit = tree->extra_css_values.find(node); xit != tree->extra_css_values.end()) {
            xtra = &xit->second;
        }
    }

    const ComputedStyleSerializeContext sctx{
        tree, node, style, ext, xtra,
        resolved_cols_px, resolved_col_count, resolved_rows_px, resolved_row_count,
        used_width_px, used_height_px, has_used_width, has_used_height,
        inset_basis_w_px, inset_basis_h_px, has_inset_basis,
        override_content, used_margin_trbl_px, used_padding_trbl_px,
        col_explicit_offset, col_explicit_count, row_explicit_offset, row_explicit_count
    };
    auto append_num = ComputedStyleSerializeContext::append_num;
    auto append_kv = ComputedStyleSerializeContext::append_kv;

    std::string ser;
    ser.reserve(kSerInitialReserve);

    serialize_box_layout_display_and_flow(sctx, ser);
    serialize_text_writing_overflow(sctx, ser);
    serialize_visual_fx_color_and_bg(sctx, ser);
    serialize_box_layout_position_area(sctx, ser);
    serialize_visual_fx_bg_image(sctx, ser);
    append_kv(ser, "box-sizing", style->box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX ? "border-box" : "content-box");
    serialize_text_writing_typography(sctx, ser);
    ser.append("opacity: "); append_num(ser, style->opacity); ser.append("; ");
    serialize_box_layout_table_flex_sizing(sctx, ser);
    serialize_visual_fx_borders_and_outline(sctx, ser);
    serialize_box_layout_grid(sctx, ser);
    serialize_visual_fx_transforms_and_shadows(sctx, ser);
    serialize_text_writing_font_shorthand(sctx, ser);
    append_kv(ser, "interpolate-size",
              (ext != nullptr && ext->interpolate_size == GRAVITY_INTERPOLATE_SIZE_ALLOW_KEYWORDS)
                  ? "allow-keywords"
                  : "numeric-only");
    if (tree != nullptr && node != GRAVITY_NODE_INVALID) {
        auto ci_it = tree->counter_increment_texts.find(node);
        append_kv(ser, "counter-increment",
                  (ci_it != tree->counter_increment_texts.end() && !ci_it->second.empty())
                      ? ci_it->second
                      : "none");
        auto op_it = tree->node_object_position_canon.find(node);
        if (op_it != tree->node_object_position_canon.end() && !op_it->second.empty()) {
            std::vector<gravity::css_internal::Token> op_toks;
            gravity::css_internal::tokenize_css(op_it->second, op_toks);
            if (!op_toks.empty() && op_toks.back().kind == gravity::css_internal::TokenKind::Eof) {
                op_toks.pop_back();
            }
            gravity::css_internal::CssPositionValue op_pos{};
            if (gravity::css_internal::parse_css_position_tokens(op_toks, op_pos, nullptr)) {
                append_kv(ser, "object-position",
                          gravity::css_internal::format_css_position_computed(
                              op_pos,
                              ext != nullptr ? ext->writing_mode : GRAVITY_WM_HORIZONTAL_TB,
                              style->direction));
            } else {
                append_kv(ser, "object-position", "50% 50%");
            }
        } else {
            append_kv(ser, "object-position", "50% 50%");
        }
    } else {
        append_kv(ser, "counter-increment", "none");
        append_kv(ser, "object-position", "50% 50%");
    }
    {
        std::string td_s;
        append_num(td_s, ext != nullptr ? ext->transition_delay_s : 0.0F);
        td_s.push_back('s');
        append_kv(ser, "transition-delay", td_s);
        std::string tdur_s;
        append_num(tdur_s, ext != nullptr ? ext->transition_duration_s : 0.0F);
        tdur_s.push_back('s');
        append_kv(ser, "transition-duration", tdur_s);
        append_kv(ser, "transition-property",
                  (ext != nullptr && ext->transition_property[0] != '\0') ? ext->transition_property
                                                                          : "all");
        append_kv(ser, "transition-timing-function",
                  (ext != nullptr && ext->transition_timing_fn[0] != '\0') ? ext->transition_timing_fn
                                                                           : "ease");
        append_kv(ser, "transition-behavior",
                  (ext != nullptr && ext->transition_behavior_discrete) ? "allow-discrete"
                                                                        : "normal");
        {
            const std::string tp_s =
                (ext != nullptr && ext->transition_property[0] != '\0') ? ext->transition_property : "all";
            const std::string tf_s =
                (ext != nullptr && ext->transition_timing_fn[0] != '\0') ? ext->transition_timing_fn : "ease";
            const bool is_default_tf = (tf_s == "ease");
            const bool is_zero_delay = (ext == nullptr || ext->transition_delay_s == 0.0F);
            std::string tr_sh = tp_s + " " + tdur_s;
            if (!is_default_tf || !is_zero_delay) {
                tr_sh += " " + tf_s;
                if (!is_zero_delay) {
                    tr_sh += " " + td_s;
                }
            }
            append_kv(ser, "transition", tr_sh);
        }
        append_kv(ser, "overlay", (ext != nullptr && ext->overlay_auto) ? "auto" : "none");
    }
    {
        std::string cscheme_s;
        if (xtra != nullptr) {
            if (const auto csit = xtra->extra_ser_props.find("color-scheme");
                csit != xtra->extra_ser_props.end() && !csit->second.empty()) {
                cscheme_s = csit->second;
            }
        }
        if (cscheme_s.empty()) {
            const uint8_t csf = (ext != nullptr) ? ext->color_scheme_flags : 0U;
            const bool has_l = (csf & 2U) != 0U;
            const bool has_d = (csf & 4U) != 0U;
            if (has_l && has_d) {
                cscheme_s = "light dark";
            } else if (has_l) {
                cscheme_s = "light";
            } else if (has_d) {
                cscheme_s = "dark";
            } else {
                cscheme_s = "normal";
            }
            if ((csf & 8U) != 0U && cscheme_s != "normal") cscheme_s.append(" only");
        }
        append_kv(ser, "color-scheme", cscheme_s);
    }
    append_kv(ser, "animation-name",
              (style->animation_name[0] != '\0') ? style->animation_name : "none");
    {
        std::string ad_s;
        append_num(ad_s, style->animation_duration_sec);
        ad_s.push_back('s');
        append_kv(ser, "animation-duration", ad_s);
        std::string adly_s;
        append_num(adly_s, ext != nullptr ? ext->animation_delay_s : 0.0F);
        adly_s.push_back('s');
        append_kv(ser, "animation-delay", adly_s);
        append_kv(ser, "animation-timing-function",
                  (ext != nullptr && ext->animation_timing_fn[0] != '\0')
                      ? ext->animation_timing_fn
                      : "ease");
    }
    serialize_visual_fx_bg_pos_and_translate(sctx, ser);
    serialize_text_writing_spacing_and_multicol(sctx, ser);
    if (xtra != nullptr) {
        for (const auto& kv : xtra->extra_inh_props) {
            append_kv(ser, kv.first.c_str(), kv.second);
        }
        for (const auto& kv : xtra->extra_ser_props) {
            if (kv.first == "translate" || kv.first == "text-indent" || kv.first == "flex-basis" ||
                kv.first == "border-top-left-radius" || kv.first == "border-top-right-radius" ||
                kv.first == "border-bottom-left-radius" || kv.first == "border-bottom-right-radius" ||
                kv.first == "background-position" || kv.first == "background-position-x" || kv.first == "background-position-y" ||
                kv.first == "background-size" || kv.first == "display" ||
                kv.first == "aspect-ratio" || kv.first == "transform-origin-z") {
                continue;
            }
            append_kv(ser, kv.first.c_str(), kv.second);
        }
    }
    if (xtra == nullptr || xtra->extra_inh_props.find("font-variant") == xtra->extra_inh_props.end()) {
        append_kv(ser, "font-variant", "normal");
    }
    if (xtra == nullptr || xtra->extra_inh_props.find("cursor") == xtra->extra_inh_props.end()) {
        append_kv(ser, "cursor", "auto");
    }
    if (xtra == nullptr || xtra->extra_inh_props.find("fill-opacity") == xtra->extra_inh_props.end()) {
        append_kv(ser, "fill-opacity", "1");
    }
    if (xtra == nullptr || xtra->extra_inh_props.find("font-feature-settings") == xtra->extra_inh_props.end()) {
        append_kv(ser, "font-feature-settings", "normal");
    }
    if (xtra == nullptr || xtra->extra_inh_props.find("font-palette") == xtra->extra_inh_props.end()) {
        append_kv(ser, "font-palette", "normal");
    }
    if (xtra == nullptr || xtra->extra_inh_props.find("font-size-adjust") == xtra->extra_inh_props.end()) {
        append_kv(ser, "font-size-adjust", "none");
    }
    if (xtra == nullptr || xtra->extra_inh_props.find("font-variant-alternates") == xtra->extra_inh_props.end()) {
        append_kv(ser, "font-variant-alternates", "normal");
    }
    if (xtra == nullptr || xtra->extra_inh_props.find("font-variation-settings") == xtra->extra_inh_props.end()) {
        append_kv(ser, "font-variation-settings", "normal");
    }
    if (xtra == nullptr || xtra->extra_inh_props.find("font-width") == xtra->extra_inh_props.end()) {
        append_kv(ser, "font-width", "100%");
    }
    serialize_text_writing_column_rule(sctx, ser);
    serialize_visual_fx_transform_origin(sctx, ser);
    if (xtra == nullptr || xtra->extra_ser_props.find("view-transition-name") == xtra->extra_ser_props.end()) {
        append_kv(ser, "view-transition-name", "none");
    }
    static constexpr std::array<std::pair<const char*, const char*>, 18> kExtraSerDefaults = {{
        {"animation-iteration-count", "1"},
        {"animation-timeline", "auto"},
        {"border-image-slice", "100%"},
        {"corner-shape", "round"},
        {"filter", "none"},
        {"offset-distance", "0px"},
        {"offset-path", "none"},
        {"shape-margin", "0px"},
        {"scroll-padding-top", "auto"},
        {"scroll-padding-bottom", "auto"},
        {"scroll-padding-left", "auto"},
        {"scroll-padding-right", "auto"},
        {"cx", "0px"},
        {"cy", "0px"},
        {"rx", "auto"},
        {"ry", "auto"},
        {"x", "0px"},
        {"y", "0px"}
    }};
    for (const auto& [dk, dv] : kExtraSerDefaults) {
        if (xtra == nullptr || xtra->extra_ser_props.find(dk) == xtra->extra_ser_props.end()) {
            append_kv(ser, dk, dv);
        }
    }
    static constexpr std::array<std::pair<const char*, const char*>, 7> kExtraInhDefaults = {{
        {"math-depth", "0"},
        {"stroke-dasharray", "none"},
        {"stroke-dashoffset", "0px"},
        {"stroke-width", "1px"},
        {"text-autospace", "normal"},
        {"print-color-adjust", "economy"},
        {"color-adjust", "economy"}
    }};
    for (const auto& [dk, dv] : kExtraInhDefaults) {
        if (xtra == nullptr || xtra->extra_inh_props.find(dk) == xtra->extra_inh_props.end()) {
            append_kv(ser, dk, dv);
        }
    }
    const std::unordered_map<std::string, std::string>* cv_map_ptr = pseudo_custom_vars;
    if (cv_map_ptr == nullptr && tree != nullptr && node != GRAVITY_NODE_INVALID) {
        cv_map_ptr = find_effective_custom_vars(tree, tree->cached_doc, node);
    }
    if (cv_map_ptr != nullptr) {
        for (const auto& [cv_name, cv_val] : *cv_map_ptr) {
            append_kv(ser, cv_name.c_str(), cv_val);
        }
    }

    const size_t copy_n = std::min(ser.size(), out_cap - 1U);
    std::memcpy(out_buf, ser.data(), copy_n);
    out_buf[copy_n] = '\0';
    if (out_len != nullptr) *out_len = ser.size();
    return (ser.size() >= out_cap) ? GRAVITY_ERR_OVERFLOW : GRAVITY_OK;
}

} /* namespace */

GravityStatus gravity_css_serialize_computed_style(const GravityComputedStyle* style,
                                                   const GravityComputedStyleExt* ext,
                                                   char* out_buf,
                                                   size_t out_cap,
                                                   size_t* out_len) {
    return serialize_computed_style_impl(nullptr, GRAVITY_NODE_INVALID, style, ext,
                                         nullptr, 0U, nullptr, 0U, 0.0F, 0.0F, false, false,
                                         0.0F, 0.0F, false, out_buf, out_cap, out_len);
}

GravityStatus gravity_css_serialize_node_computed_style(const GravityStyleTree* tree,
                                                        GravityNodeId node,
                                                        char* out_buf,
                                                        size_t out_cap,
                                                        size_t* out_len) {
    return gravity_css_serialize_node_computed_style_ex(tree, node, nullptr, 0U, nullptr, 0U,
                                                        out_buf, out_cap, out_len);
}

GravityStatus gravity_css_serialize_node_computed_style_ex(const GravityStyleTree* tree,
                                                           GravityNodeId node,
                                                           const float* resolved_cols_px,
                                                           size_t resolved_col_count,
                                                           const float* resolved_rows_px,
                                                           size_t resolved_row_count,
                                                           char* out_buf,
                                                           size_t out_cap,
                                                           size_t* out_len) {
    return gravity_css_serialize_node_computed_style_full(tree, node, resolved_cols_px,
                                                            resolved_col_count, resolved_rows_px,
                                                            resolved_row_count, 0.0F, 0.0F,
                                                            false, false, out_buf, out_cap,
                                                            out_len);
}

GravityStatus gravity_css_serialize_node_computed_style_full(const GravityStyleTree* tree,
                                                             GravityNodeId node,
                                                             const float* resolved_cols_px,
                                                             size_t resolved_col_count,
                                                             const float* resolved_rows_px,
                                                             size_t resolved_row_count,
                                                             float used_width_px,
                                                             float used_height_px,
                                                             bool has_used_width,
                                                             bool has_used_height,
                                                             char* out_buf,
                                                             size_t out_cap,
                                                             size_t* out_len) {
    return gravity_css_serialize_node_computed_style_with_insets(
        tree, node, resolved_cols_px, resolved_col_count, resolved_rows_px, resolved_row_count,
        used_width_px, used_height_px, has_used_width, has_used_height, 0.0F, 0.0F, false,
        out_buf, out_cap, out_len);
}

GravityStatus gravity_css_serialize_node_computed_style_with_insets(const GravityStyleTree* tree,
                                                                    GravityNodeId node,
                                                                    const float* resolved_cols_px,
                                                                    size_t resolved_col_count,
                                                                    const float* resolved_rows_px,
                                                                    size_t resolved_row_count,
                                                                    float used_width_px,
                                                                    float used_height_px,
                                                                    bool has_used_width,
                                                                    bool has_used_height,
                                                                    float inset_basis_w_px,
                                                                    float inset_basis_h_px,
                                                                    bool has_inset_basis,
                                                                    char* out_buf,
                                                                    size_t out_cap,
                                                                    size_t* out_len) {
    if (tree == nullptr) return GRAVITY_ERR_INVALID_ARG;
    const GravityComputedStyle* st = gravity_css_style_for_node(tree, node);
    const GravityComputedStyleExt* ext = gravity_css_style_ext_for_node(tree, node);
    return serialize_computed_style_impl(tree, node, st, ext,
                                         resolved_cols_px, resolved_col_count,
                                         resolved_rows_px, resolved_row_count,
                                         used_width_px, used_height_px,
                                         has_used_width, has_used_height,
                                         inset_basis_w_px, inset_basis_h_px, has_inset_basis,
                                         out_buf, out_cap, out_len);
}

GravityStatus gravity_css_serialize_node_pre_anim_computed_style_with_insets(
    const GravityStyleTree* tree,
    GravityNodeId node,
    const float* resolved_cols_px,
    size_t resolved_col_count,
    const float* resolved_rows_px,
    size_t resolved_row_count,
    float used_width_px,
    float used_height_px,
    bool has_used_width,
    bool has_used_height,
    float inset_basis_w_px,
    float inset_basis_h_px,
    bool has_inset_basis,
    char* out_buf,
    size_t out_cap,
    size_t* out_len) {
    return gravity_css_serialize_node_pre_anim_computed_style_with_box_metrics(
        tree, node, resolved_cols_px, resolved_col_count, resolved_rows_px, resolved_row_count,
        used_width_px, used_height_px, has_used_width, has_used_height,
        inset_basis_w_px, inset_basis_h_px, has_inset_basis,
        nullptr, nullptr, out_buf, out_cap, out_len);
}

GravityStatus gravity_css_serialize_node_pre_anim_computed_style_with_grid_bounds(
    const GravityStyleTree* tree,
    GravityNodeId node,
    const float* resolved_cols_px,
    size_t resolved_col_count,
    const float* resolved_rows_px,
    size_t resolved_row_count,
    size_t col_explicit_offset,
    size_t col_explicit_count,
    size_t row_explicit_offset,
    size_t row_explicit_count,
    float used_width_px,
    float used_height_px,
    bool has_used_width,
    bool has_used_height,
    float inset_basis_w_px,
    float inset_basis_h_px,
    bool has_inset_basis,
    const float* used_margin_trbl_px,
    const float* used_padding_trbl_px,
    char* out_buf,
    size_t out_cap,
    size_t* out_len) {
    if (tree == nullptr) return GRAVITY_ERR_INVALID_ARG;
    const GravityStyleTree* eff_tree = tree;
    const GravityComputedStyle* st = nullptr;
    const GravityComputedStyleExt* ext = nullptr;
    if (tree->cssom_unvisited_tree != nullptr) {
        const GravityStyleTree* uv = tree->cssom_unvisited_tree;
        if (uv->styles.empty()) {
            /* Sparse O(|affected|) unvisited CSSOM overlay */
            if (const auto uit = uv->starting_styles.find(node); uit != uv->starting_styles.end()) {
                eff_tree = uv;
                st = &uit->second;
                if (const auto pit = uv->pre_anim_styles.find(node); pit != uv->pre_anim_styles.end()) {
                    st = &pit->second;
                }
                if (const auto xit = uv->starting_ext_styles.find(node);
                    xit != uv->starting_ext_styles.end()) {
                    ext = &xit->second;
                } else {
                    ext = &uv->fallback_ext;
                }
            }
        } else {
            eff_tree = uv;
        }
    }
    if (st == nullptr) {
        st = gravity_css_style_for_node(eff_tree, node);
        if (auto it = eff_tree->pre_anim_styles.find(node); it != eff_tree->pre_anim_styles.end()) {
            st = &it->second;
        }
        ext = gravity_css_style_ext_for_node(eff_tree, node);
    }
    const std::unordered_map<std::string, std::string>* override_cv = nullptr;
    if (eff_tree != tree && eff_tree != nullptr && eff_tree->styles.empty()) {
        override_cv = gravity::css_internal::find_effective_custom_vars(eff_tree, eff_tree->cached_doc, node);
        if (override_cv == nullptr) {
            override_cv = gravity::css_internal::find_effective_custom_vars(tree, tree->cached_doc, node);
        }
    }
    return serialize_computed_style_impl(eff_tree, node, st, ext,
                                         resolved_cols_px, resolved_col_count,
                                         resolved_rows_px, resolved_row_count,
                                         used_width_px, used_height_px,
                                         has_used_width, has_used_height,
                                         inset_basis_w_px, inset_basis_h_px, has_inset_basis,
                                         out_buf, out_cap, out_len,
                                         override_cv, nullptr, used_margin_trbl_px, used_padding_trbl_px,
                                         col_explicit_offset, col_explicit_count,
                                         row_explicit_offset, row_explicit_count);
}

GravityStatus gravity_css_serialize_node_pre_anim_computed_style_with_box_metrics(
    const GravityStyleTree* tree,
    GravityNodeId node,
    const float* resolved_cols_px,
    size_t resolved_col_count,
    const float* resolved_rows_px,
    size_t resolved_row_count,
    float used_width_px,
    float used_height_px,
    bool has_used_width,
    bool has_used_height,
    float inset_basis_w_px,
    float inset_basis_h_px,
    bool has_inset_basis,
    const float* used_margin_trbl_px,
    const float* used_padding_trbl_px,
    char* out_buf,
    size_t out_cap,
    size_t* out_len) {
    return gravity_css_serialize_node_pre_anim_computed_style_with_grid_bounds(
        tree, node, resolved_cols_px, resolved_col_count, resolved_rows_px, resolved_row_count,
        0U, 0U, 0U, 0U, used_width_px, used_height_px, has_used_width, has_used_height,
        inset_basis_w_px, inset_basis_h_px, has_inset_basis, used_margin_trbl_px,
        used_padding_trbl_px, out_buf, out_cap, out_len);
}


GravityStatus gravity_css_serialize_pseudo_computed_style(const GravityStyleTree* tree,
                                                          GravityNodeId node,
                                                          const char* pseudo_utf8,
                                                          size_t pseudo_len,
                                                          char* out_buf,
                                                          size_t out_cap,
                                                          size_t* out_len) {
    if (tree == nullptr || node == GRAVITY_NODE_INVALID || out_len == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    if (pseudo_utf8 == nullptr || pseudo_len == 0U) {
        return gravity_css_serialize_node_pre_anim_computed_style_with_grid_bounds(
            tree, node, nullptr, 0U, nullptr, 0U, 0U, 0U, 0U, 0U,
            0.0F, 0.0F, false, false, 0.0F, 0.0F, false, nullptr, nullptr,
            out_buf, out_cap, out_len);
    }
    const GravityStyleTree* const primary_tree = tree;
    const GravityStyleTree* const uv_tree =
        (primary_tree->cssom_unvisited_tree != nullptr &&
         (!primary_tree->cssom_unvisited_tree->styles.empty() ||
          primary_tree->cssom_unvisited_tree->starting_styles.contains(node)))
            ? primary_tree->cssom_unvisited_tree
            : nullptr;
    const GravityStyleTree* const lookup_tree = (uv_tree != nullptr) ? uv_tree : primary_tree;

    std::string p;
    p.reserve(pseudo_len);
    for (size_t i = 0U; i < pseudo_len; ++i) {
        const unsigned char c = static_cast<unsigned char>(pseudo_utf8[i]);
        p.push_back(static_cast<char>(std::tolower(c)));
    }
    while (!p.empty() && p.front() == ':') p.erase(p.begin());
    const GravityComputedStyle* pst = nullptr;
    const GravityComputedStyleExt* pext = nullptr;
    const std::unordered_map<std::string, std::string>* pvars = nullptr;
    const GravityStyleTree::ExtraCssValues* pxtra = nullptr;
    std::string pseudo_content_str;
    bool has_pseudo_content = false;
    auto set_quoted_content = [&](std::string_view raw) {
        pseudo_content_str.clear();
        pseudo_content_str.push_back('"');
        for (const char ch : raw) {
            if (ch == '"' || ch == '\\') pseudo_content_str.push_back('\\');
            pseudo_content_str.push_back(ch);
        }
        pseudo_content_str.push_back('"');
        has_pseudo_content = true;
    };
    if (p == "before") {
        auto beit = lookup_tree->before_ext_styles.find(node);
        if (beit != lookup_tree->before_ext_styles.end()) pext = &beit->second;
        if (node < lookup_tree->has_before.size() && lookup_tree->has_before[node] &&
            node < lookup_tree->before_styles.size()) {
            pst = &lookup_tree->before_styles[node];
            if (node < lookup_tree->before_texts.size() && !lookup_tree->before_texts[node].empty()) {
                set_quoted_content(lookup_tree->before_texts[node]);
            }
        }
    } else if (p == "after") {
        auto aeit = lookup_tree->after_ext_styles.find(node);
        if (aeit != lookup_tree->after_ext_styles.end()) pext = &aeit->second;
        if (node < lookup_tree->has_after.size() && lookup_tree->has_after[node] &&
            node < lookup_tree->after_styles.size()) {
            pst = &lookup_tree->after_styles[node];
            if (node < lookup_tree->after_texts.size() && !lookup_tree->after_texts[node].empty()) {
                set_quoted_content(lookup_tree->after_texts[node]);
            }
        }
    } else if (p == "before::marker") {
        auto bmit = lookup_tree->before_marker_styles.find(node);
        if (bmit != lookup_tree->before_marker_styles.end()) pst = &bmit->second;
    } else if (p == "after::marker") {
        auto amit = lookup_tree->after_marker_styles.find(node);
        if (amit != lookup_tree->after_marker_styles.end()) pst = &amit->second;
    } else if (p == "marker") {
        auto mit = lookup_tree->marker_styles.find(node);
        if (mit != lookup_tree->marker_styles.end()) pst = &mit->second;
        auto meit = lookup_tree->marker_ext_styles.find(node);
        if (meit != lookup_tree->marker_ext_styles.end()) pext = &meit->second;
        auto mxit = lookup_tree->marker_extra_values.find(node);
        if (mxit != lookup_tree->marker_extra_values.end()) pxtra = &mxit->second;
        auto mtit = lookup_tree->marker_texts.find(node);
        if (mtit != lookup_tree->marker_texts.end() && !mtit->second.empty()) {
            set_quoted_content(mtit->second);
        }
    } else if (p == "placeholder") {
        auto pit = lookup_tree->placeholder_styles.find(node);
        if (pit != lookup_tree->placeholder_styles.end()) pst = &pit->second;
    } else if (p == "file-selector-button") {
        auto fsbit = lookup_tree->file_selector_button_styles.find(node);
        if (fsbit != lookup_tree->file_selector_button_styles.end()) pst = &fsbit->second;
    } else if (p == "details-content") {
        auto dcit = lookup_tree->details_content_styles.find(node);
        if (dcit != lookup_tree->details_content_styles.end()) pst = &dcit->second;
    } else if (p == "first-line") {
        auto flit = lookup_tree->first_line_styles.find(node);
        if (flit != lookup_tree->first_line_styles.end()) pst = &flit->second;
        auto fleit = lookup_tree->first_line_ext_styles.find(node);
        if (fleit != lookup_tree->first_line_ext_styles.end()) pext = &fleit->second;
        auto flxit = lookup_tree->first_line_extra_values.find(node);
        if (flxit != lookup_tree->first_line_extra_values.end()) pxtra = &flxit->second;
    } else if (p == "first-letter") {
        auto flet = lookup_tree->first_letter_styles.find(node);
        if (flet != lookup_tree->first_letter_styles.end()) pst = &flet->second;
        auto fleteit = lookup_tree->first_letter_ext_styles.find(node);
        if (fleteit != lookup_tree->first_letter_ext_styles.end()) pext = &fleteit->second;
        auto fletxit = lookup_tree->first_letter_extra_values.find(node);
        if (fletxit != lookup_tree->first_letter_extra_values.end()) pxtra = &fletxit->second;
    } else if (p == "backdrop") {
        auto bdit = lookup_tree->backdrop_styles.find(node);
        if (bdit != lookup_tree->backdrop_styles.end()) pst = &bdit->second;
        auto bdeit = lookup_tree->backdrop_ext_styles.find(node);
        if (bdeit != lookup_tree->backdrop_ext_styles.end()) pext = &bdeit->second;
        auto bdvit = lookup_tree->backdrop_vars.find(node);
        if (bdvit != lookup_tree->backdrop_vars.end()) pvars = &bdvit->second;
    }
    const GravityComputedStyle* orig_st = nullptr;
    const GravityComputedStyleExt* orig_ext = nullptr;
    if (uv_tree != nullptr && uv_tree->styles.empty()) {
        if (const auto uit = uv_tree->starting_styles.find(node);
            uit != uv_tree->starting_styles.end()) {
            orig_st = &uit->second;
        }
        if (const auto xit = uv_tree->starting_ext_styles.find(node);
            xit != uv_tree->starting_ext_styles.end()) {
            orig_ext = &xit->second;
        }
    } else {
        orig_st = gravity_css_style_for_node(lookup_tree, node);
        orig_ext = gravity_css_style_ext_for_node(lookup_tree, node);
    }
    GravityComputedStyle fallback_pseudo = lookup_tree->fallback_style;
    if (pst == nullptr && p == "backdrop") {
        fallback_pseudo.position = GRAVITY_POSITION_FIXED;
        fallback_pseudo.inset.top = GravityCssLength{GRAVITY_LEN_PX, 0.0F, 0.0F};
        fallback_pseudo.inset.right = GravityCssLength{GRAVITY_LEN_PX, 0.0F, 0.0F};
        fallback_pseudo.inset.bottom = GravityCssLength{GRAVITY_LEN_PX, 0.0F, 0.0F};
        fallback_pseudo.inset.left = GravityCssLength{GRAVITY_LEN_PX, 0.0F, 0.0F};
        if (orig_st != nullptr) {
            fallback_pseudo.color = orig_st->color;
            fallback_pseudo.font_size_px = orig_st->font_size_px;
            fallback_pseudo.line_height_px = orig_st->line_height_px;
            fallback_pseudo.font_weight = orig_st->font_weight;
            fallback_pseudo.direction = orig_st->direction;
        }
        pst = &fallback_pseudo;
    } else if (pst == nullptr) {
        const GravityComputedStyle* inh_st = orig_st;
        if (p == "before::marker" && node < lookup_tree->has_before.size() &&
            lookup_tree->has_before[node] && node < lookup_tree->before_styles.size()) {
            inh_st = &lookup_tree->before_styles[node];
        } else if (p == "after::marker" && node < lookup_tree->has_after.size() &&
                   lookup_tree->has_after[node] && node < lookup_tree->after_styles.size()) {
            inh_st = &lookup_tree->after_styles[node];
        }
        if (inh_st != nullptr) {
            fallback_pseudo.color = inh_st->color;
            fallback_pseudo.font_size_px = inh_st->font_size_px;
            fallback_pseudo.line_height_px = inh_st->line_height_px;
            fallback_pseudo.font_weight = inh_st->font_weight;
            fallback_pseudo.direction = inh_st->direction;
            pst = &fallback_pseudo;
        }
    }
    if (pst == nullptr) pst = &lookup_tree->fallback_style;
    if (pext == nullptr) pext = (orig_ext != nullptr) ? orig_ext : &lookup_tree->fallback_ext;
    GravityComputedStyle marker_display_override{};
    if (p == "marker" && orig_ext != nullptr && !orig_ext->list_style_inside) {
        /* CSS Pseudo 4 §3.1 / CSS Lists 3: outside ::marker generates an inline-block/block container. */
        marker_display_override = *pst;
        marker_display_override.display = GRAVITY_DISPLAY_INLINE_BLOCK;
        pst = &marker_display_override;
    }
    return serialize_computed_style_impl(nullptr, GRAVITY_NODE_INVALID, pst, pext,
                                         nullptr, 0U, nullptr, 0U, 0.0F, 0.0F, false, false,
                                         0.0F, 0.0F, false, out_buf, out_cap, out_len, pvars,
                                         has_pseudo_content ? &pseudo_content_str : nullptr,
                                         nullptr, nullptr, 0U, 0U, 0U, 0U, pxtra);
}


} /* extern "C" */
