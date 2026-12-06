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
            case TokenKind::Whitespace:
                if (!out.empty() && out.back() != ' ') {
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
        "counter-increment", "counter-reset", "direction", "display", "flex",
        "flex-basis", "flex-direction", "flex-flow", "flex-grow", "flex-line-count", "flex-shrink",
        "flex-wrap", "float", "font", "font-family", "font-size", "font-style",
        "font-weight", "gap", "grid", "grid-area", "grid-auto-columns",
        "grid-auto-flow", "grid-auto-rows", "grid-column", "grid-column-gap", "grid-row",
        "grid-row-gap", "grid-template", "grid-template-areas", "grid-template-columns",
        "grid-template-rows", "height", "inset", "justify-content", "justify-items",
        "justify-self", "left", "letter-spacing", "line-height", "list-style",
        "list-style-position", "list-style-type"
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
        "row-gap", "table-layout", "text-align", "text-decoration",
        "text-decoration-color", "text-decoration-line", "text-orientation", "text-overflow", "text-wrap",
        "text-wrap-mode", "top", "transform", "vertical-align", "visibility",
        "white-space", "word-spacing", "writing-mode",
        "-webkit-box-align", "-webkit-box-direction", "-webkit-box-orient", "-webkit-box-pack"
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
    return prop == "width" || prop == "z-index" || prop == "unicode-bidi";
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
    for (const Token& t : val_toks) {
        if (t.kind == TokenKind::Function && ascii_lower(t.text) == "var") {
            return true;
        }
    }
    if (val_toks.size() == 1U && val_toks[0].kind == TokenKind::Ident) {
        const std::string kw = ascii_lower(val_toks[0].text);
        if (kw == "inherit" || kw == "initial" || kw == "unset" ||
            kw == "revert" || kw == "revert-layer") {
            return true;
        }
    }
    if (prop == "display" && val_toks.size() == 1U && val_toks[0].kind == TokenKind::Ident) {
        const std::string kw = ascii_lower(val_toks[0].text);
        return kw == "none" || kw == "block" || kw == "inline" || kw == "inline-block" ||
               kw == "flex" || kw == "inline-flex" || kw == "grid" || kw == "inline-grid" ||
               kw == "list-item" || kw == "table" || kw == "inline-table" ||
               kw == "table-row" || kw == "table-cell" || kw == "table-header-group" ||
               kw == "table-row-group" || kw == "table-footer-group" ||
               kw == "table-caption" || kw == "flow-root" || kw == "contents" ||
               kw == "table-column" || kw == "table-column-group";
    }
    if (prop == "position" && val_toks.size() == 1U && val_toks[0].kind == TokenKind::Ident) {
        const std::string kw = ascii_lower(val_toks[0].text);
        return kw == "static" || kw == "relative" || kw == "absolute" ||
               kw == "fixed" || kw == "sticky";
    }
    if (prop == "color" || prop == "background-color") {
        GravityCssColor dummy{};
        return parse_color_from_tokens(val_toks, GravityCssColor{0, 0, 0, 255}, dummy);
    }
    if (prop == "width" || prop == "height" || prop == "min-width" || prop == "max-width" ||
        prop == "min-height" || prop == "max-height") {
        GravityCssCalcContext ctx{};
        ctx.viewport_width_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_WIDTH);
        ctx.viewport_height_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT);
        ctx.root_font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
        ctx.font_px = ctx.root_font_px;
        GravityCssLength dummy{};
        const bool allow_auto = (prop == "width" || prop == "height");
        return parse_length_from_tokens(val_toks, ctx, allow_auto, dummy);
    }
    return true;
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
    auto flush = [&]() {
        if (!cur.empty()) {
            out.push_back(cur);
            cur.clear();
        }
    };
    for (size_t i = start; i < end && tokens[i].kind != TokenKind::Eof; ++i) {
        const Token& t = tokens[i];
        if (t.kind == TokenKind::Ident) {
            cur.append(t.text);
        } else if (t.kind == TokenKind::Delim && t.delim == '.') {
            if (!cur.empty()) cur.push_back('.');
        } else if (t.kind == TokenKind::Comma) {
            flush();
        } else if (t.kind == TokenKind::Whitespace) {
            /* tolerate around dots/commas */
        }
    }
    flush();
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
    auto flush_if_nested = [&]() {
        if (nested_parent_sels != nullptr) {
            flush_pending_declarations(pending_decl_tokens, *nested_parent_sels, origin,
                                       rule_state, sink);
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
                                              sink.property_rules);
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
                        if ((tokens[k].kind == TokenKind::String || tokens[k].kind == TokenKind::Url) &&
                            !tokens[k].text.empty()) {
                            bool supports_ok = true;
                            size_t pos = k + 1U;
                            while (pos < j && tokens[pos].kind == TokenKind::Whitespace) ++pos;
                            if (pos < j && tokens[pos].kind == TokenKind::Ident &&
                                ascii_lower(tokens[pos].text) == "layer") {
                                ++pos;
                                while (pos < j && tokens[pos].kind == TokenKind::Whitespace) ++pos;
                            } else if (pos < j && tokens[pos].kind == TokenKind::Function &&
                                       ascii_lower(tokens[pos].text) == "layer") {
                                size_t pd = 1U;
                                ++pos;
                                while (pos < j && pd > 0U) {
                                    if (tokens[pos].kind == TokenKind::Function ||
                                        tokens[pos].kind == TokenKind::LeftParen) {
                                        ++pd;
                                    } else if (tokens[pos].kind == TokenKind::RightParen) {
                                        --pd;
                                    }
                                    ++pos;
                                }
                                while (pos < j && tokens[pos].kind == TokenKind::Whitespace) ++pos;
                            }
                            if (pos < j && tokens[pos].kind == TokenKind::Function &&
                                ascii_lower(tokens[pos].text) == "supports") {
                                const size_t open_p = pos;
                                size_t pd = 1U;
                                size_t close_p = pos + 1U;
                                while (close_p < j && pd > 0U) {
                                    if (tokens[close_p].kind == TokenKind::Function ||
                                        tokens[close_p].kind == TokenKind::LeftParen) {
                                        ++pd;
                                    } else if (tokens[close_p].kind == TokenKind::RightParen) {
                                        --pd;
                                    }
                                    ++close_p;
                                }
                                if (pd == 0U && close_p > open_p + 1U) {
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
                            sink.imports.push_back(tokens[k].text);
                            sink.import_metas.push_back(ImportEntry{tokens[k].text, mq, supports_ok});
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
                     (tk == TokenKind::LeftCurly || (nested_parent_sels != nullptr && tk == TokenKind::Semicolon))) {
                break;
            }
            ++j;
        }
        if (nested_parent_sels != nullptr && (j >= end || tokens[j].kind != TokenKind::LeftCurly)) {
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

} /* extern "C" */
