#include "css_color.hpp"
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

constexpr double kPercentToUnitDivisor = 100.0;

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
                           std::string_view active_layer,
                           uint32_t source_order,
                           std::vector<KeyframeRule>& out_keyframes) {
    if (anim_name.empty()) return;
    KeyframeRule rule;
    rule.name = std::string(anim_name);
    rule.layer_name = std::string(active_layer);
    rule.source_order = source_order;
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
    std::vector<CounterStyleRule>& counter_styles;
    std::vector<std::string>& imports;
    std::vector<ImportEntry>& import_metas;
    std::vector<PropertyRule>& property_rules;
    std::vector<CustomFunctionRule>& custom_functions;
    std::vector<PositionTryRule>& position_try_rules;
    std::vector<FontFaceEntry>& font_faces;
    std::vector<PageRule>& page_rules;
    uint32_t anon_seq = 0U;
    CssNamespaceTable namespaces;
};

struct ParseRuleState {
    std::string active_media;
    std::string active_layer;
    std::vector<ContainerConditionClause> active_containers;
    std::vector<ScopeRuleBound> active_scopes;
    bool in_starting_style = false;
};

bool is_supported_css_property(std::string_view prop) noexcept {
    const std::string_view canonical_view = resolve_css_property_alias(prop);
    if (canonical_view.starts_with("--")) return true;
    static constexpr auto kProps = std::to_array<std::string_view>({
        "align-content", "align-items", "align-self", "all", "anchor-name", "animation",
        "animation-delay", "animation-duration", "animation-iteration-count",
        "animation-name", "animation-timeline", "animation-timing-function", "aspect-ratio",
        "backdrop-filter", "background",
        "background-color", "background-image", "background-position",
        "background-position-x", "background-position-y",
        "background-repeat", "background-size", "border", "border-bottom",
        "border-bottom-color", "border-bottom-left-radius",
        "border-bottom-right-radius", "border-bottom-style", "border-bottom-width",
        "border-collapse", "border-color", "border-image-slice", "border-left", "border-left-color",
        "border-left-style", "border-left-width", "border-radius", "border-right",
        "border-right-color", "border-right-style", "border-right-width",
        "border-spacing", "border-style", "border-top", "border-top-color",
        "border-top-left-radius", "border-top-right-radius", "border-top-style",
        "border-top-width", "border-width", "bottom", "box-shadow", "box-sizing",
        "caption-side", "clear", "color", "color-scheme", "column-count", "column-fill", "column-gap", "column-rule",
        "column-rule-color", "column-rule-style", "column-rule-width", "column-width",
        "columns", "contain", "container", "container-name", "container-type", "content",
        "counter-increment", "counter-reset", "counter-set", "corner-shape", "cursor", "cx", "cy", "direction", "display", "empty-cells", "fill-opacity", "filter", "flex",
        "flex-basis", "flex-direction", "flex-flow", "flex-grow", "flex-line-count", "flex-shrink",
        "flex-wrap", "float", "fit-tolerance", "font", "font-family", "font-feature-settings",
        "font-palette", "font-size", "font-size-adjust", "font-style", "font-variant",
        "font-variant-alternates", "font-variation-settings", "font-weight", "font-width",
        "gap", "grid", "grid-area", "grid-auto-columns",
        "grid-auto-flow", "grid-auto-rows", "grid-column", "grid-column-end", "grid-column-gap",
        "grid-column-start", "grid-lanes", "grid-lanes-direction", "grid-lanes-pack",
        "grid-row", "grid-row-end", "grid-row-gap", "grid-row-start", "grid-gap",
        "grid-template", "grid-template-areas", "grid-template-columns",
        "grid-template-rows", "height", "image-resolution", "initial-letter", "inline-size", "inset", "inset-block", "inset-block-end",
        "inset-block-start", "inset-inline", "inset-inline-end", "inset-inline-start", "interpolate-size",
        "justify-content", "justify-items", "justify-self", "left", "letter-spacing", "line-clamp",
        "line-height", "list-style", "list-style-image", "list-style-position", "list-style-type",
        "block-size", "min-inline-size", "max-inline-size", "min-block-size", "max-block-size"
    });
    static constexpr auto kProps2 = std::to_array<std::string_view>({
        "margin", "margin-block", "margin-block-end", "margin-block-start",
        "margin-bottom", "margin-inline", "margin-inline-end", "margin-inline-start",
        "margin-left", "margin-right", "margin-top",
        "math-depth", "math-style", "max-height", "max-width", "min-height", "min-width", "object-position", "offset-distance", "offset-path", "offset-rotate", "opacity", "order", "orphans",
        "outline", "outline-color", "outline-offset", "outline-style",
        "outline-width", "overflow", "overflow-block", "overflow-inline", "overflow-x", "overflow-y", "overlay", "padding",
        "padding-bottom", "padding-left", "padding-right", "padding-top",
        "place-content", "place-items", "place-self", "position", "position-anchor", "position-area", "right"
    });
    static constexpr auto kProps3 = std::to_array<std::string_view>({
        "row-gap", "rotate", "rx", "ry", "scale", "resize", "appearance",
        "scroll-padding-bottom", "scroll-padding-left", "scroll-padding-right", "scroll-padding-top",
        "scroll-margin", "scroll-snap-align", "scroll-snap-stop", "scroll-snap-type", "scrollbar-gutter",
        "shape-margin", "shape-outside",
        "stroke-dasharray", "stroke-dashoffset", "stroke-width",
        "tab-size", "table-layout", "text-align", "text-box-edge", "text-decoration",
        "text-decoration-color", "text-decoration-line", "text-decoration-skip-ink",
        "text-emphasis", "text-emphasis-color", "text-emphasis-position", "text-emphasis-style",
        "text-indent", "text-orientation", "text-overflow", "text-shadow",
        "text-size-adjust", "text-wrap", "text-autospace", "line-break",
        "text-wrap-mode", "top", "transform", "transform-origin", "transition", "transition-behavior", "transition-delay",
        "transition-duration", "transition-property", "transition-timing-function", "translate",
        "vertical-align", "view-transition-class", "view-transition-name", "visibility", "white-space", "widows", "will-change", "word-break", "word-spacing",
        "writing-mode", "x", "y", "zoom", "-webkit-box-align", "-webkit-box-direction", "-webkit-box-orient", "-webkit-line-clamp",
        "-webkit-box-pack", "-webkit-box-flex", "-webkit-appearance", "-webkit-text-fill-color",
        "-webkit-text-stroke", "-webkit-text-stroke-color", "-webkit-text-stroke-width",
        "transform-style", "appearance"
    });
    static constexpr auto kPropsAnim = std::to_array<std::string_view>({
        "animation-composition", "animation-direction", "animation-fill-mode", "animation-play-state"
    });
    static constexpr auto kPropsMasking = std::to_array<std::string_view>({
        "clip", "clip-path", "mask", "mask-border", "mask-border-mode",
        "mask-border-outset", "mask-border-repeat", "mask-border-slice",
        "mask-border-source", "mask-border-width", "mask-clip", "mask-composite",
        "mask-image", "mask-mode", "mask-origin", "mask-position", "mask-repeat",
        "mask-size", "mask-type",
        "position-try", "position-try-fallbacks", "position-try-order",
        "column-height",
        "contain-intrinsic-size", "contain-intrinsic-width", "contain-intrinsic-height",
        "contain-intrinsic-inline-size", "contain-intrinsic-block-size",
        "font-stretch", "font-kerning", "font-optical-sizing",
        "font-synthesis", "font-synthesis-small-caps", "font-synthesis-style",
        "font-synthesis-weight", "font-synthesis-position",
        "font-variant-caps", "font-variant-east-asian", "font-variant-ligatures",
        "font-variant-numeric", "font-variant-position",
        "hyphens", "hyphenate-character", "hyphenate-limit-chars", "hyphenate-limit-lines",
        "text-justify", "text-align-last", "perspective", "perspective-origin",
        "column-span", "column-wrap", "image-orientation", "image-rendering",
        "text-transform", "content-visibility",
        "background-attachment", "background-blend-mode", "background-clip",
        "background-origin", "border-image-repeat", "border-image-source",
        "text-combine-upright", "quotes", "animation-range",
        "animation-range-start", "animation-range-end",
        "forced-color-adjust", "print-color-adjust", "color-adjust", "text-wrap-style",
        "border-block", "border-block-start", "border-block-end",
        "border-inline", "border-inline-start", "border-inline-end",
        "border-block-color", "border-block-start-color", "border-block-end-color",
        "border-inline-color", "border-inline-start-color", "border-inline-end-color",
        "border-block-style", "border-block-start-style", "border-block-end-style",
        "border-inline-style", "border-inline-start-style", "border-inline-end-style",
        "border-block-width", "border-block-start-width", "border-block-end-width",
        "border-inline-width", "border-inline-start-width", "border-inline-end-width",
        "border-start-start-radius", "border-start-end-radius",
        "border-end-start-radius", "border-end-end-radius",
        "padding-block", "padding-block-start", "padding-block-end",
        "padding-inline", "padding-inline-start", "padding-inline-end",
        "object-view-box", "clip-rule", "overflow-clip-margin",
        "scroll-axis-lock", "backface-visibility",
        "alignment-baseline", "baseline-shift", "color-interpolation",
        "color-interpolation-filters", "d", "dominant-baseline", "fill", "fill-rule",
        "flood-color", "flood-opacity", "lighting-color", "marker", "marker-end",
        "marker-mid", "marker-start", "paint-order", "pointer-events", "r",
        "shape-rendering", "stop-color", "stop-opacity", "stroke", "stroke-linecap",
        "stroke-linejoin", "stroke-miterlimit", "stroke-opacity", "text-anchor",
        "text-rendering", "vector-effect",
        "position-visibility", "anchor-scope", "hanging-punctuation",
        "text-spacing", "text-spacing-trim", "text-autospace-size", "text-fit",
        "text-group-align", "white-space-collapse", "white-space-trim",
        "wrap-inside", "word-space-transform", "text-align-all",
        "word-wrap", "overflow-wrap", "block-ellipsis", "continue", "max-lines",
        "scroll-marker-group", "scroll-target-group",
        "reading-flow", "reading-order", "margin-trim", "object-fit",
        "font-language-override", "font-variant-emoji", "transform-box",
        "border-image-outset", "border-image-width", "border-image",
        "size", "min-size", "max-size", "frame-sizing"
    });
    for (std::string_view p : kProps) {
        if (p == canonical_view) return true;
    }
    for (std::string_view p : kProps2) {
        if (p == canonical_view) return true;
    }
    for (std::string_view p : kProps3) {
        if (p == canonical_view) return true;
    }
    for (std::string_view p : kPropsAnim) {
        if (p == canonical_view) return true;
    }
    for (std::string_view p : kPropsMasking) {
        if (p == canonical_view) return true;
    }
    return canonical_view == "width" || canonical_view == "z-index" || canonical_view == "unicode-bidi";
}

bool contains_var_or_env(const std::vector<Token>& toks) noexcept {
    for (const Token& t : toks) {
        if (t.kind == TokenKind::Function) {
            const std::string lf = ascii_lower(t.text);
            if (lf == "var" || lf == "env" || lf == "attr" || lf == "if" ||
                lf == "inherit" || lf == "ident" || lf == "random-item" ||
                lf == "random") {
                return true;
            }
        }
    }
    return false;
}

bool validate_arbitrary_substitution_functions(const std::vector<Token>& toks) {
    /* Verify balanced {}, [] and validate CSS Values 5 arbitrary substitution arg syntax. */
    std::vector<TokenKind> bracket_stack;
    for (size_t i = 0U; i < toks.size(); ++i) {
        const Token& t = toks[i];
        if (t.kind == TokenKind::LeftCurly || t.kind == TokenKind::LeftSquare ||
            t.kind == TokenKind::LeftParen || t.kind == TokenKind::Function) {
            bracket_stack.push_back(t.kind);
        } else if (t.kind == TokenKind::RightCurly) {
            if (bracket_stack.empty() || bracket_stack.back() != TokenKind::LeftCurly) return false;
            bracket_stack.pop_back();
        } else if (t.kind == TokenKind::RightSquare) {
            if (bracket_stack.empty() || bracket_stack.back() != TokenKind::LeftSquare) return false;
            bracket_stack.pop_back();
        } else if (t.kind == TokenKind::RightParen) {
            if (!bracket_stack.empty() &&
                (bracket_stack.back() == TokenKind::LeftParen ||
                 bracket_stack.back() == TokenKind::Function)) {
                bracket_stack.pop_back();
            }
        }
        if (t.kind != TokenKind::Function) continue;
        const std::string fn = ascii_lower(t.text);
        if (fn != "ident" && fn != "inherit" && fn != "var" && fn != "attr" &&
            fn != "random-item") continue;

        size_t j = i + 1U;
        size_t pd = 1U;
        while (j < toks.size() && pd > 0U) {
            if (toks[j].kind == TokenKind::Function || toks[j].kind == TokenKind::LeftParen) ++pd;
            else if (toks[j].kind == TokenKind::RightParen) {
                --pd;
                if (pd == 0U) break;
            }
            ++j;
        }
        const std::vector<Token> inner(toks.begin() + static_cast<ptrdiff_t>(i + 1U),
                                       toks.begin() + static_cast<ptrdiff_t>(j));

        if (fn == "random-item") {
            /* CSS Values 5 #funcdef-random-item:
             * random-item( <declaration-value>, [ <declaration-value>? ]# ) */
            std::vector<std::vector<Token>> ri_args;
            std::vector<Token> cur_arg;
            size_t bd_ri = 0U;
            bool ok_ri = true;
            for (const Token& it : inner) {
                if (it.kind == TokenKind::Function || it.kind == TokenKind::LeftParen ||
                    it.kind == TokenKind::LeftSquare || it.kind == TokenKind::LeftCurly) {
                    ++bd_ri;
                } else if (it.kind == TokenKind::RightParen || it.kind == TokenKind::RightSquare ||
                           it.kind == TokenKind::RightCurly) {
                    if (bd_ri == 0U) { ok_ri = false; break; }
                    --bd_ri;
                } else if (bd_ri == 0U) {
                    if (it.kind == TokenKind::Semicolon ||
                        (it.kind == TokenKind::Delim && it.delim == '!')) {
                        ok_ri = false;
                        break;
                    }
                    if (it.kind == TokenKind::Comma) {
                        ri_args.push_back(std::move(cur_arg));
                        cur_arg.clear();
                        continue;
                    }
                }
                cur_arg.push_back(it);
            }
            if (!ok_ri || bd_ri != 0U) return false;
            ri_args.push_back(std::move(cur_arg));
            if (ri_args.size() < 2U) return false;

            auto check_ri_slice = [](const std::vector<Token>& slice, bool allow_empty) -> bool {
                size_t fs = 0U;
                size_t fe = slice.size();
                while (fs < fe && slice[fs].kind == TokenKind::Whitespace) ++fs;
                while (fe > fs && slice[fe - 1U].kind == TokenKind::Whitespace) --fe;
                if (fs == fe) return allow_empty;
                if (slice[fs].kind == TokenKind::LeftCurly) {
                    size_t cd = 1U;
                    size_t k = fs + 1U;
                    for (; k < fe; ++k) {
                        if (slice[k].kind == TokenKind::LeftCurly) ++cd;
                        else if (slice[k].kind == TokenKind::RightCurly) {
                            --cd;
                            if (cd == 0U) break;
                        }
                    }
                    if (cd != 0U || k != fe - 1U) return false;
                } else {
                    size_t p_in = 0U;
                    for (size_t k = fs; k < fe; ++k) {
                        if (slice[k].kind == TokenKind::Function ||
                            slice[k].kind == TokenKind::LeftParen) {
                            ++p_in;
                        } else if (slice[k].kind == TokenKind::RightParen && p_in > 0U) {
                            --p_in;
                        } else if (p_in == 0U &&
                                   (slice[k].kind == TokenKind::LeftCurly ||
                                    slice[k].kind == TokenKind::RightCurly)) {
                            return false;
                        }
                    }
                }
                return true;
            };
            if (!check_ri_slice(ri_args[0], false)) return false;
            for (size_t ai = 1U; ai < ri_args.size(); ++ai) {
                if (!check_ri_slice(ri_args[ai], true)) return false;
            }
            if (!validate_arbitrary_substitution_functions(inner)) return false;
            continue;
        }

        if (fn == "ident") {
            /* CSS Values 5 #ident: ident( <declaration-value> ) with no {} blocks, no top-level comma/; /! */
            bool has_non_ws = false;
            size_t bd = 0U;
            for (const Token& it : inner) {
                if (it.kind == TokenKind::LeftCurly || it.kind == TokenKind::RightCurly) return false;
                if (it.kind == TokenKind::Function || it.kind == TokenKind::LeftParen ||
                    it.kind == TokenKind::LeftSquare) {
                    ++bd;
                } else if (it.kind == TokenKind::RightParen || it.kind == TokenKind::RightSquare) {
                    if (bd > 0U) --bd;
                } else if (bd == 0U) {
                    if (it.kind == TokenKind::Comma || it.kind == TokenKind::Semicolon ||
                        (it.kind == TokenKind::Delim && it.delim == '!')) {
                        return false;
                    }
                }
                if (it.kind != TokenKind::Whitespace && it.kind != TokenKind::Eof) has_non_ws = true;
            }
            if (!has_non_ws) return false;
            if (!validate_arbitrary_substitution_functions(inner)) return false;
            continue;
        }

        /* Find first top-level comma inside inner */
        size_t first_comma = SIZE_MAX;
        size_t bd = 0U;
        for (size_t k = 0U; k < inner.size(); ++k) {
            const Token& it = inner[k];
            if (it.kind == TokenKind::Function || it.kind == TokenKind::LeftParen ||
                it.kind == TokenKind::LeftSquare || it.kind == TokenKind::LeftCurly) {
                ++bd;
            } else if (it.kind == TokenKind::RightParen || it.kind == TokenKind::RightSquare ||
                       it.kind == TokenKind::RightCurly) {
                if (bd > 0U) --bd;
            } else if (bd == 0U && it.kind == TokenKind::Comma) {
                first_comma = k;
                break;
            }
        }
        if (fn == "var" || fn == "inherit") {
            const size_t head_end = (first_comma == SIZE_MAX) ? inner.size() : first_comma;
            size_t ident_cnt = 0U;
            size_t func_cnt = 0U;
            bool ok_head = true;
            for (size_t k = 0U; k < head_end; ++k) {
                if (inner[k].kind == TokenKind::Whitespace) continue;
                if (inner[k].kind == TokenKind::Ident && inner[k].text.starts_with("--")) {
                    ++ident_cnt;
                } else if (fn == "var" && inner[k].kind == TokenKind::Function) {
                    const std::string sub_fn = ascii_lower(inner[k].text);
                    if (sub_fn == "ident" || sub_fn == "var" || sub_fn == "if" ||
                        sub_fn == "inherit") {
                        size_t kd = 1U;
                        ++k;
                        while (k < head_end && kd > 0U) {
                            if (inner[k].kind == TokenKind::Function ||
                                inner[k].kind == TokenKind::LeftParen) {
                                ++kd;
                            } else if (inner[k].kind == TokenKind::RightParen) {
                                --kd;
                                if (kd == 0U) break;
                            }
                            ++k;
                        }
                        if (kd != 0U) { ok_head = false; break; }
                        ++func_cnt;
                    } else {
                        ok_head = false;
                        break;
                    }
                } else {
                    ok_head = false;
                    break;
                }
            }
            if (!ok_head || (ident_cnt + func_cnt) != 1U) return false;
        }
        if (first_comma != SIZE_MAX) {
            /* #component-function-commas: if fallback begins with '{', matching '}' must close the entire fallback. */
            size_t fs = first_comma + 1U;
            size_t fe = inner.size();
            while (fs < fe && inner[fs].kind == TokenKind::Whitespace) ++fs;
            while (fe > fs && inner[fe - 1U].kind == TokenKind::Whitespace) --fe;
            if (fs < fe && inner[fs].kind == TokenKind::LeftCurly) {
                size_t cd = 1U;
                size_t k = fs + 1U;
                for (; k < fe; ++k) {
                    if (inner[k].kind == TokenKind::LeftCurly) ++cd;
                    else if (inner[k].kind == TokenKind::RightCurly) {
                        --cd;
                        if (cd == 0U) break;
                    }
                }
                if (cd != 0U || k != fe - 1U) return false;
            } else {
                size_t p_in = 0U;
                for (size_t k = fs; k < fe; ++k) {
                    if (inner[k].kind == TokenKind::Function || inner[k].kind == TokenKind::LeftParen) ++p_in;
                    else if (inner[k].kind == TokenKind::RightParen && p_in > 0U) --p_in;
                    else if (p_in == 0U &&
                             (inner[k].kind == TokenKind::LeftCurly ||
                              inner[k].kind == TokenKind::RightCurly)) {
                        return false;
                    }
                }
            }
        }
        if (!validate_arbitrary_substitution_functions(inner)) return false;
    }
    return true;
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
        kw == "revert" || kw == "revert-layer" || kw == "revert-rule") {
        if (out_kw != nullptr) *out_kw = std::move(kw);
        return true;
    }
    return false;
}

/* token_slice_is_calc moved to gravity::css_internal */

bool validate_scalar_or_math(const std::vector<Token>& toks,
                             bool require_angle,
                             std::string* out_canon,
                             bool allow_pct = false) {
    if (!token_slice_is_calc(toks)) return false;
    std::string canon;
    const CalcValueDomain dom = require_angle ? CalcValueDomain::Angle : CalcValueDomain::Number;
    if (!canonicalize_css_math_value(toks, dom, allow_pct, true, canon)) return false;
    if (out_canon != nullptr) *out_canon = std::move(canon);
    return true;
}

bool canonicalize_length_or_pct_tok(const std::vector<Token>& toks,
                                    bool allow_pct,
                                    bool allow_neg,
                                    bool allow_auto,
                                    std::string* out_canon) {
    if (toks.empty()) return false;
    if (toks.size() == 1U) {
        const Token& t = toks[0];
        if (t.kind == TokenKind::Ident) {
            const std::string lw = ascii_lower(t.text);
            if (allow_auto && lw == "auto") {
                if (out_canon != nullptr) *out_canon = "auto";
                return true;
            }
            return false;
        }
        if (t.kind == TokenKind::Number) {
            if (t.number_value != 0.0) return false;
            if (out_canon != nullptr) *out_canon = "0px";
            return true;
        }
        if (t.kind == TokenKind::Percentage) {
            if (!allow_pct) return false;
            if (!allow_neg && t.number_value < 0.0) return false;
            if (out_canon != nullptr) *out_canon = serialize_token_slice(toks, 0U, toks.size());
            return true;
        }
        if (t.kind == TokenKind::Dimension) {
            if (!allow_neg && t.number_value < 0.0) return false;
            const std::string u = ascii_lower(t.unit);
            static constexpr std::array<std::string_view, 50> kLenUnits = {{
                "px", "cm", "mm", "in", "pt", "pc", "q",
                "em", "rem", "vw", "vh", "vmin", "vmax", "vi", "vb",
                "ch", "ex", "ic", "cap", "lh", "rlh",
                "rcap", "rch", "rex", "ric",
                "cqw", "cqh", "cqi", "cqb", "cqmin", "cqmax",
                "dvw", "dvh", "dvi", "dvb", "dvmin", "dvmax",
                "svw", "svh", "svi", "svb", "svmin", "svmax",
                "lvw", "lvh", "lvi", "lvb", "lvmin", "lvmax",
                ""
            }};
            bool unit_ok = false;
            for (std::string_view lu : kLenUnits) {
                if (!lu.empty() && u == lu) { unit_ok = true; break; }
            }
            if (!unit_ok) return false;
            if (out_canon != nullptr) *out_canon = serialize_token_slice(toks, 0U, toks.size());
            return true;
        }
        return false;
    }
    if (token_slice_is_calc(toks)) {
        std::string canon;
        const CalcValueDomain dom =
            allow_pct ? CalcValueDomain::LengthPercentage : CalcValueDomain::Length;
        if (!canonicalize_css_math_value(toks, dom, allow_pct, allow_neg, canon)) return false;
        if (out_canon != nullptr) *out_canon = std::move(canon);
        return true;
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
    if (out_canon != nullptr) *out_canon = serialize_token_slice(toks, 0U, toks.size());
    return true;
}

bool parse_nonneg_length_or_pct_tok(const std::vector<Token>& toks,
                                    bool allow_pct,
                                    bool allow_neg,
                                    bool allow_auto) {
    return canonicalize_length_or_pct_tok(toks, allow_pct, allow_neg, allow_auto, nullptr);
}

std::string format_canon_number(double dv);

bool is_angle_unit_str(std::string_view u) noexcept {
    return u == "deg" || u == "rad" || u == "grad" || u == "turn";
}

std::string canonicalize_transform_str(const std::vector<Token>& toks) {
    /* CSS Transforms 2 §11: scale* accepts <number-percentage> (% -> /100),
       rotate/skew* accept unitless 0 as 0deg. */
    constexpr double kTransformPctToFactor = 0.01;
    constexpr size_t kMinFuncTokenCount = 3U;
    constexpr size_t kRotate3dAngleIndex = 3U;
    const auto fns = split_tokens_by_space(toks);
    std::string out;
    for (size_t fi = 0U; fi < fns.size(); ++fi) {
        const auto& grp = fns[fi];
        if (fi > 0U) out.push_back(' ');
        if (grp.size() >= kMinFuncTokenCount && grp[0].kind == TokenKind::Function &&
            grp.back().kind == TokenKind::RightParen) {
            const std::string fn_lw = ascii_lower(grp[0].text);
            std::string fn = fn_lw;
            if (fn_lw == "translatex") fn = "translateX";
            else if (fn_lw == "translatey") fn = "translateY";
            else if (fn_lw == "translatez") fn = "translateZ";
            else if (fn_lw == "rotatex") fn = "rotateX";
            else if (fn_lw == "rotatey") fn = "rotateY";
            else if (fn_lw == "rotatez") fn = "rotateZ";
            /* WPT css-transforms/parsing/transform-valid.html: scale[xyz]/skew[xy] stay lowercase. */
            const bool is_scale_fn = (fn_lw == "scale" || fn_lw == "scalex" || fn_lw == "scaley" ||
                                      fn_lw == "scalez" || fn_lw == "scale3d");
            const bool is_angle_fn = (fn_lw == "rotate" || fn_lw == "rotatex" || fn_lw == "rotatey" ||
                                      fn_lw == "rotatez" || fn_lw == "skew" || fn_lw == "skewx" ||
                                      fn_lw == "skewy");
            std::vector<Token> inner(grp.begin() + 1U, grp.end() - 1U);
            const auto args = split_tokens_by_comma(inner);
            out.append(fn);
            out.push_back('(');
            for (size_t ai = 0U; ai < args.size(); ++ai) {
                if (ai > 0U) out.append(", ");
                size_t as = 0U, ae = args[ai].size();
                while (as < ae && args[ai][as].kind == TokenKind::Whitespace) ++as;
                while (ae > as && args[ai][ae - 1U].kind == TokenKind::Whitespace) --ae;
                std::vector<Token> arg_t(args[ai].begin() + static_cast<ptrdiff_t>(as),
                                         args[ai].begin() + static_cast<ptrdiff_t>(ae));
                std::string ac;
                if (token_slice_is_calc(arg_t)) {
                    const bool is_ang = (is_angle_fn || (fn_lw == "rotate3d" && ai == kRotate3dAngleIndex));
                    const bool is_num = (is_scale_fn || fn_lw == "matrix" ||
                                         fn_lw == "matrix3d" || (fn_lw == "rotate3d" && ai < kRotate3dAngleIndex));
                    const CalcValueDomain dom =
                        is_ang ? CalcValueDomain::Angle
                               : (is_num ? CalcValueDomain::Number : CalcValueDomain::LengthPercentage);
                    if (canonicalize_css_math_value(arg_t, dom, !is_ang && !is_num, true, ac)) {
                        out.append(ac);
                        continue;
                    }
                }
                if (arg_t.size() == 1U && arg_t[0].kind == TokenKind::Dimension) {
                    out.append(format_canon_number(arg_t[0].number_value));
                    out.append(ascii_lower(arg_t[0].unit));
                    continue;
                }
                if (arg_t.size() == 1U && arg_t[0].kind == TokenKind::Percentage) {
                    if (is_scale_fn) {
                        out.append(format_canon_number(arg_t[0].number_value * kTransformPctToFactor));
                    } else {
                        out.append(format_canon_number(arg_t[0].number_value));
                        out.push_back('%');
                    }
                    continue;
                }
                if (arg_t.size() == 1U && arg_t[0].kind == TokenKind::Number) {
                    if ((is_angle_fn || (fn_lw == "rotate3d" && ai == kRotate3dAngleIndex)) &&
                        arg_t[0].number_value == 0.0) {
                        out.append("0deg");
                    } else {
                        out.append(format_canon_number(arg_t[0].number_value));
                    }
                    continue;
                }
                out.append(serialize_token_slice(arg_t, 0U, arg_t.size()));
            }
            out.push_back(')');
        } else {
            out.append(serialize_token_slice(grp, 0U, grp.size()));
        }
    }
    return out;
}

bool validate_grid_breadth_tokens(const std::vector<Token>& raw_toks,
                                  bool allow_flex,
                                  std::string* out_canon = nullptr) {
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
            if (lw == "auto" || lw == "min-content" || lw == "max-content") {
                if (out_canon != nullptr) *out_canon = lw;
                return true;
            }
            return false;
        }
        if (t.kind == TokenKind::Dimension && allow_flex && ascii_lower(t.unit) == "fr") {
            if (t.number_value < 0.0) return false;
            if (out_canon != nullptr) *out_canon = serialize_token_slice(toks, 0U, toks.size());
            return true;
        }
    }
    if (allow_flex && token_slice_is_calc(toks)) {
        std::string flex_canon;
        bool is_const_fr = false;
        if (canonicalize_css_math_value(toks, CalcValueDomain::Flex, false, true, flex_canon,
                                        &is_const_fr)) {
            if (out_canon != nullptr) {
                *out_canon = is_const_fr ? std::move(flex_canon)
                                         : serialize_token_slice(toks, 0U, toks.size());
            }
            return true;
        }
    }
    if (!parse_nonneg_length_or_pct_tok(toks, true, false, false)) return false;
    if (out_canon != nullptr) {
        if (toks[0].kind == TokenKind::Function &&
            is_css_math_function_name(ascii_lower(toks[0].text))) {
            std::string math_canon;
            if (canonicalize_css_math_value(toks, CalcValueDomain::LengthPercentage, true, true,
                                            math_canon)) {
                *out_canon = std::move(math_canon);
                return true;
            }
        }
        *out_canon = serialize_token_slice(toks, 0U, toks.size());
    }
    return true;
}

bool validate_grid_track_item(const std::vector<Token>& grp,
                              bool allow_flex_top,
                              std::string* out_canon = nullptr) {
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
                if (!parse_nonneg_length_or_pct_tok(inner, true, false, false)) return false;
                if (out_canon != nullptr) {
                    std::string inner_c;
                    if (!inner.empty() && inner[0].kind == TokenKind::Function &&
                        is_css_math_function_name(ascii_lower(inner[0].text)) &&
                        canonicalize_css_math_value(inner, CalcValueDomain::LengthPercentage, true,
                                                    true, inner_c)) {
                        *out_canon = "fit-content(" + inner_c + ")";
                    } else {
                        *out_canon = "fit-content(" + serialize_token_slice(inner, 0U, inner.size()) + ")";
                    }
                }
                return true;
            }
            const auto comma_args = split_tokens_by_comma(inner);
            if (comma_args.size() != 2U) return false;
            std::string c0, c1;
            if (!validate_grid_breadth_tokens(comma_args[0], false, out_canon ? &c0 : nullptr) ||
                !validate_grid_breadth_tokens(comma_args[1], true, out_canon ? &c1 : nullptr)) {
                return false;
            }
            if (out_canon != nullptr) *out_canon = "minmax(" + c0 + ", " + c1 + ")";
            return true;
        }
    }
    return validate_grid_breadth_tokens(grp, allow_flex_top, out_canon);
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
                       lw == "revert-rule" || lw == "default") {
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
        } else if (t.kind == TokenKind::Function && is_css_math_function_name(ascii_lower(t.text))) {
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
            const std::vector<Token> math_toks(clean.begin() + static_cast<ptrdiff_t>(i),
                                               clean.begin() + static_cast<ptrdiff_t>(cp + 1U));
            if (!canonicalize_css_math_value(math_toks, CalcValueDomain::Integer, false, true, calc_canon)) {
                return false;
            }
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

bool validate_align_clause(const std::vector<Token>& grp,
                           bool is_content,
                           bool allow_auto,
                           bool allow_left_right = true,
                           bool allow_baseline = true,
                           bool allow_legacy = false,
                           std::string* out_canon = nullptr) {
    if (grp.empty()) return false;
    std::vector<std::string> idents;
    for (const Token& t : grp) {
        if (t.kind == TokenKind::Whitespace) continue;
        if (t.kind != TokenKind::Ident) return false;
        idents.push_back(ascii_lower(t.text));
    }
    if (idents.empty() || idents.size() > 2U) return false;
    auto set_out = [&](std::string s) {
        if (out_canon != nullptr) *out_canon = std::move(s);
        return true;
    };
    if (idents.size() == 1U) {
        const std::string& w = idents[0];
        if (w == "normal" || w == "center" || w == "start" || w == "end" ||
            w == "flex-start" || w == "flex-end" || w == "flow-start" || w == "flow-end" ||
            w == "stretch") {
            return set_out(w);
        }
        if (allow_left_right && (w == "left" || w == "right")) return set_out(w);
        if (allow_baseline && w == "baseline") return set_out(w);
        if (allow_legacy && w == "legacy") return set_out(w);
        if (allow_auto && (w == "auto" || w == "anchor-center")) return set_out(w);
        if (is_content && (w == "space-between" || w == "space-around" || w == "space-evenly")) {
            return set_out(w);
        }
        if (!is_content && (w == "self-start" || w == "self-end")) return set_out(w);
        return false;
    }
    if (allow_baseline && (idents[0] == "first" || idents[0] == "last") && idents[1] == "baseline") {
        return set_out(idents[0] == "first" ? "baseline" : "last baseline");
    }
    if (allow_legacy) {
        if (idents[0] == "legacy" &&
            (idents[1] == "left" || idents[1] == "right" || idents[1] == "center")) {
            return set_out("legacy " + idents[1]);
        }
        if (idents[1] == "legacy" &&
            (idents[0] == "left" || idents[0] == "right" || idents[0] == "center")) {
            return set_out("legacy " + idents[0]);
        }
    }
    if (idents[0] == "safe" || idents[0] == "unsafe") {
        const std::string& w = idents[1];
        if (w == "center" || w == "start" || w == "end" ||
            w == "flex-start" || w == "flex-end" || w == "flow-start" || w == "flow-end") {
            return set_out(idents[0] + " " + w);
        }
        if (allow_left_right && (w == "left" || w == "right")) {
            return set_out(idents[0] + " " + w);
        }
        if (allow_auto && w == "anchor-center") {
            return set_out(idents[0] + " " + w);
        }
        if (!is_content && (w == "self-start" || w == "self-end" || w == "normal")) {
            return set_out(idents[0] + " " + w);
        }
    }
    return false;
}

std::string format_canon_number(double dv) {
    constexpr double kIntSnapEps = 1e-6;
    constexpr double kIntSnapMax = 1e15;
    if (std::abs(dv - std::round(dv)) < kIntSnapEps && std::abs(dv) < kIntSnapMax) {
        return std::to_string(static_cast<long long>(std::llround(dv)));
    }
    char buf[48];
    const int n = std::snprintf(buf, sizeof(buf), "%.6g", dv);
    return (n > 0) ? std::string(buf, static_cast<size_t>(n)) : std::string("0");
}

bool validate_flex_number_group(const std::vector<Token>& grp, std::string* out_canon) {
    if (grp.size() == 1U && grp[0].kind == TokenKind::Number && grp[0].number_value >= 0.0) {
        if (out_canon != nullptr) *out_canon = format_canon_number(grp[0].number_value);
        return true;
    }
    if (token_slice_is_calc(grp)) {
        return validate_scalar_or_math(grp, false, out_canon);
    }
    return false;
}

bool validate_flex_basis_group(const std::vector<Token>& grp,
                               bool allow_unitless_zero,
                               std::string* out_canon) {
    if (grp.size() == 1U && grp[0].kind == TokenKind::Ident) {
        const std::string lw = ascii_lower(grp[0].text);
        if (lw == "auto" || lw == "content" || lw == "min-content" ||
            lw == "max-content" || lw == "fit-content" || lw == "stretch") {
            if (out_canon != nullptr) *out_canon = lw;
            return true;
        }
        return false;
    }
    if (grp.size() == 1U && grp[0].kind == TokenKind::Number) {
        if (!allow_unitless_zero || grp[0].number_value != 0.0) return false;
        if (out_canon != nullptr) *out_canon = "0px";
        return true;
    }
    if (grp.size() >= 4U && grp[0].kind == TokenKind::Function &&
        ascii_lower(grp[0].text) == "calc-size" && grp.back().kind == TokenKind::RightParen) {
        std::string cs_canon;
        if (!canonicalize_calc_size_value(grp, true, true, true, cs_canon)) return false;
        if (out_canon != nullptr) *out_canon = std::move(cs_canon);
        return true;
    }
    if (grp.size() >= 2U && grp[0].kind == TokenKind::Function &&
        grp.back().kind == TokenKind::RightParen) {
        const std::string fn = ascii_lower(grp[0].text);
        if (fn == "fit-content" || fn == "stretch") {
            size_t is = 1U;
            size_t ie = grp.size() - 1U;
            while (is < ie && grp[is].kind == TokenKind::Whitespace) ++is;
            while (ie > is && grp[ie - 1U].kind == TokenKind::Whitespace) --ie;
            if (is >= ie) return false;
            std::vector<Token> inner(grp.begin() + static_cast<ptrdiff_t>(is),
                                     grp.begin() + static_cast<ptrdiff_t>(ie));
            if (!parse_nonneg_length_or_pct_tok(inner, true, false, false)) return false;
            if (out_canon != nullptr) {
                if (inner.size() == 1U && inner[0].kind == TokenKind::Number &&
                    inner[0].number_value == 0.0) {
                    *out_canon = fn + "(0px)";
                } else {
                    *out_canon = fn + "(" + serialize_token_slice(inner, 0U, inner.size()) + ")";
                }
            }
            return true;
        }
    }
    if (canonicalize_length_or_pct_tok(grp, true, false, false, out_canon)) {
        return true;
    }
    return false;
}

bool parse_css_position_tokens_impl(const std::vector<Token>& toks,
                                    CssPositionValue& out_pos,
                                    std::string* out_canonical_specified,
                                    bool allow_three_value = false) {
    static constexpr size_t kPositionMaxTerms = 4U;
    static constexpr size_t kPositionThreeTerms = 3U;
    static constexpr size_t kPositionTwoTerms = 2U;
    static constexpr size_t kPositionOneTerm = 1U;
    struct PosItem {
        bool is_kw = false;
        std::string kw;
        std::string len_s;
        bool is_len = false;
        bool is_pct = false;
        double pct_val = 0.0;
        bool is_zero = false;
        bool is_neg = false;
    };
    auto is_x_kw = [](std::string_view k) noexcept {
        return k == "left" || k == "right" || k == "x-start" || k == "x-end";
    };
    auto is_y_kw = [](std::string_view k) noexcept {
        return k == "top" || k == "bottom" || k == "y-start" || k == "y-end";
    };
    const auto parts = split_tokens_by_space(toks);
    if (parts.empty() || parts.size() > kPositionMaxTerms) return false;
    std::vector<PosItem> items;
    items.reserve(parts.size());
    for (const auto& part : parts) {
        if (part.size() == 1U && part[0].kind == TokenKind::Ident) {
            const std::string lw = ascii_lower(part[0].text);
            if (!is_x_kw(lw) && !is_y_kw(lw) && lw != "center") return false;
            PosItem it{};
            it.is_kw = true;
            it.kw = lw;
            items.push_back(std::move(it));
            continue;
        }
        std::string canon;
        if (!canonicalize_length_or_pct_tok(part, true, true, false, &canon)) return false;
        PosItem it{};
        it.is_len = true;
        it.len_s = std::move(canon);
        if (part.size() == 1U) {
            const Token& tk = part[0];
            if (tk.kind == TokenKind::Percentage) {
                it.is_pct = true;
                it.pct_val = tk.number_value;
                it.is_zero = (tk.number_value == 0.0);
                it.is_neg = (tk.number_value < 0.0);
            } else if (tk.kind == TokenKind::Number) {
                it.is_zero = (tk.number_value == 0.0);
            } else if (tk.kind == TokenKind::Dimension) {
                it.is_zero = (tk.number_value == 0.0);
                it.is_neg = (tk.number_value < 0.0);
            }
        }
        items.push_back(std::move(it));
    }

    auto set_kw = [](CssPositionAxis& ax, const std::string& kw) {
        ax = CssPositionAxis{kw, {}, false, false, 0.0, false, false};
    };
    auto set_off = [](CssPositionAxis& ax, const std::string& kw, const PosItem& off) {
        ax = CssPositionAxis{kw, off.len_s, true, off.is_pct, off.pct_val, off.is_zero, off.is_neg};
    };

    CssPositionValue res{};
    if (items.size() == kPositionOneTerm) {
        const auto& a = items[0];
        if (a.is_kw) {
            if (is_y_kw(a.kw)) set_kw(res.y, a.kw);
            else set_kw(res.x, a.kw);
        } else {
            set_off(res.x, "center", a);
        }
    } else if (items.size() == kPositionTwoTerms) {
        const auto& a = items[0];
        const auto& b = items[1];
        if (a.is_kw && is_y_kw(a.kw) && b.is_kw && (is_x_kw(b.kw) || b.kw == "center")) {
            set_kw(res.x, b.kw);
            set_kw(res.y, a.kw);
        } else if (a.is_kw && a.kw == "center" && b.is_kw && is_x_kw(b.kw)) {
            set_kw(res.x, b.kw);
            set_kw(res.y, "center");
        } else if (a.is_kw && (is_x_kw(a.kw) || a.kw == "center") &&
                   b.is_kw && (is_y_kw(b.kw) || b.kw == "center")) {
            set_kw(res.x, a.kw);
            set_kw(res.y, b.kw);
        } else if (a.is_kw && (is_x_kw(a.kw) || a.kw == "center") && b.is_len) {
            /* CSS Values <position> 2-value grammar: x-keyword y-length-percentage. */
            set_kw(res.x, a.kw);
            set_off(res.y, "center", b);
        } else if (a.is_len && b.is_kw && (is_y_kw(b.kw) || b.kw == "center")) {
            set_off(res.x, "center", a);
            set_kw(res.y, b.kw);
        } else if (a.is_len && b.is_len) {
            set_off(res.x, "center", a);
            set_off(res.y, "center", b);
        } else {
            return false;
        }
    } else if (items.size() == kPositionThreeTerms) {
        /* CSS Backgrounds 3 <bg-position> supports 3-value syntax; CSS Values 5 <position> drops it. */
        if (!allow_three_value) return false;
        const auto& a = items[0];
        const auto& b = items[1];
        const auto& c = items[2];
        if (a.is_kw && b.is_len && c.is_kw) {
            if (is_x_kw(a.kw) && (is_y_kw(c.kw) || c.kw == "center")) {
                set_off(res.x, a.kw, b);
                set_kw(res.y, c.kw);
            } else if (is_y_kw(a.kw) && (is_x_kw(c.kw) || c.kw == "center")) {
                set_kw(res.x, c.kw);
                set_off(res.y, a.kw, b);
            } else {
                return false;
            }
        } else if (a.is_kw && b.is_kw && c.is_len) {
            if ((is_x_kw(a.kw) || a.kw == "center") && is_y_kw(b.kw)) {
                set_kw(res.x, a.kw);
                set_off(res.y, b.kw, c);
            } else if ((is_y_kw(a.kw) || a.kw == "center") && is_x_kw(b.kw)) {
                set_off(res.x, b.kw, c);
                set_kw(res.y, a.kw);
            } else {
                return false;
            }
        } else {
            return false;
        }
    } else {
        if (!(items[0].is_kw && items[1].is_len && items[2].is_kw && items[3].is_len)) return false;
        if (is_x_kw(items[0].kw) && is_y_kw(items[2].kw)) {
            set_off(res.x, items[0].kw, items[1]);
            set_off(res.y, items[2].kw, items[3]);
        } else if (is_y_kw(items[0].kw) && is_x_kw(items[2].kw)) {
            set_off(res.y, items[0].kw, items[1]);
            set_off(res.x, items[2].kw, items[3]);
        } else {
            return false;
        }
    }

    if (out_canonical_specified != nullptr) {
        auto fmt_axis = [](const CssPositionAxis& ax, std::string& dst) {
            if (ax.has_offset && ax.keyword == "center") {
                dst.append(ax.offset);
            } else if (ax.has_offset) {
                dst.append(ax.keyword);
                dst.push_back(' ');
                dst.append(ax.offset);
            } else {
                dst.append(ax.keyword);
            }
        };
        std::string s;
        fmt_axis(res.x, s);
        s.push_back(' ');
        fmt_axis(res.y, s);
        *out_canonical_specified = std::move(s);
    }
    out_pos = std::move(res);
    return true;
}

std::string format_css_position_computed_impl(const CssPositionValue& pos,
                                              GravityCssWritingMode writing_mode,
                                              GravityCssDirection direction) {
    static constexpr double kFullPercent = 100.0;
    const bool is_rtl = (direction == GRAVITY_DIRECTION_RTL);
    const bool x_start_is_right =
        (writing_mode == GRAVITY_WM_VERTICAL_RL || writing_mode == GRAVITY_WM_SIDEWAYS_RL) ||
        (writing_mode == GRAVITY_WM_HORIZONTAL_TB && is_rtl);
    const bool y_start_is_bottom =
        (writing_mode == GRAVITY_WM_SIDEWAYS_LR)
            ? !is_rtl
            : (writing_mode != GRAVITY_WM_HORIZONTAL_TB && is_rtl);

    auto fmt_pct = [](double v, std::string& dst) {
        if (v == 0.0) v = 0.0;
        char buf[64];
        const int n = std::snprintf(buf, sizeof(buf), "%.6g", v);
        if (n > 0) dst.append(buf, static_cast<size_t>(n));
        dst.push_back('%');
    };

    auto fmt_axis = [&](const CssPositionAxis& ax, bool is_x, std::string& dst) {
        if (ax.has_offset && ax.keyword == "center") {
            dst.append(ax.offset);
            return;
        }
        bool from_end = false;
        if (ax.keyword == "center") {
            dst.append("50%");
            return;
        }
        if (is_x) {
            if (ax.keyword == "left") from_end = false;
            else if (ax.keyword == "right") from_end = true;
            else if (ax.keyword == "x-start") from_end = x_start_is_right;
            else if (ax.keyword == "x-end") from_end = !x_start_is_right;
        } else {
            if (ax.keyword == "top") from_end = false;
            else if (ax.keyword == "bottom") from_end = true;
            else if (ax.keyword == "y-start") from_end = y_start_is_bottom;
            else if (ax.keyword == "y-end") from_end = !y_start_is_bottom;
        }
        if (!ax.has_offset) {
            dst.append(from_end ? "100%" : "0%");
            return;
        }
        if (!from_end) {
            dst.append(ax.offset);
            return;
        }
        if (ax.offset_is_pct) {
            fmt_pct(kFullPercent - ax.offset_pct, dst);
        } else if (ax.offset_is_zero) {
            dst.append("100%");
        } else if (ax.offset_is_neg && !ax.offset.empty() && ax.offset.front() == '-') {
            dst.append("calc(100% + ");
            dst.append(ax.offset.data() + 1U, ax.offset.size() - 1U);
            dst.push_back(')');
        } else {
            dst.append("calc(100% - ");
            dst.append(ax.offset);
            dst.push_back(')');
        }
    };

    std::string out;
    fmt_axis(pos.x, true, out);
    out.push_back(' ');
    fmt_axis(pos.y, false, out);
    return out;
}

/* -------------------------------------------------------------------------- */
/* CSS Anchor Positioning 1: anchor(), anchor-size(), position-area           */
/* -------------------------------------------------------------------------- */

constexpr size_t kMaxAnchorExprDepth = 16U;

bool tokens_have_anchor_fn(const std::vector<Token>& toks) noexcept {
    for (const Token& t : toks) {
        if (t.kind == TokenKind::Function) {
            const std::string lw = ascii_lower(t.text);
            if (lw == "anchor" || lw == "anchor-size") return true;
        }
    }
    return false;
}

bool canonicalize_anchor_expr_tok(const std::vector<Token>& toks,
                                  bool allow_anchor,
                                  bool allow_anchor_size,
                                  std::string& out_canon,
                                  size_t depth = 0U);

bool canonicalize_anchor_or_len_tok(const std::vector<Token>& toks,
                                    bool allow_pct,
                                    bool allow_neg,
                                    bool allow_auto,
                                    bool allow_anchor,
                                    bool allow_anchor_size,
                                    std::string* out_canon,
                                    size_t depth = 0U) {
    if ((allow_anchor || allow_anchor_size) && tokens_have_anchor_fn(toks)) {
        std::string c;
        if (!canonicalize_anchor_expr_tok(toks, allow_anchor, allow_anchor_size, c, depth)) {
            return false;
        }
        if (out_canon != nullptr) *out_canon = std::move(c);
        return true;
    }
    return canonicalize_length_or_pct_tok(toks, allow_pct, allow_neg, allow_auto, out_canon);
}

bool canonicalize_anchor_math_inner(const std::vector<Token>& toks,
                                    bool allow_anchor,
                                    bool allow_anchor_size,
                                    std::string& out_canon,
                                    size_t depth) {
    if (depth > kMaxAnchorExprDepth || toks.empty()) return false;
    std::vector<Token> trimmed = toks;
    while (!trimmed.empty() && trimmed.front().kind == TokenKind::Whitespace) trimmed.erase(trimmed.begin());
    while (!trimmed.empty() && trimmed.back().kind == TokenKind::Whitespace) trimmed.pop_back();
    if (trimmed.empty()) return false;

    /* Split on top-level '+' / '-' (CSS Values 4 §10.10 additive terms). */
    std::vector<std::pair<char, std::vector<Token>>> add_terms;
    {
        size_t pd = 0U;
        char cur_sign = '+';
        size_t start = 0U;
        for (size_t i = 0U; i < trimmed.size(); ++i) {
            const Token& t = trimmed[i];
            if (t.kind == TokenKind::Function || t.kind == TokenKind::LeftParen ||
                t.kind == TokenKind::LeftSquare || t.kind == TokenKind::LeftCurly) {
                ++pd;
            } else if (t.kind == TokenKind::RightParen || t.kind == TokenKind::RightSquare ||
                       t.kind == TokenKind::RightCurly) {
                if (pd == 0U) return false;
                --pd;
            } else if (pd == 0U && t.kind == TokenKind::Delim &&
                       (t.text == "+" || t.text == "-") && i > start) {
                /* Must be surrounded by whitespace per CSS Values 4 §10.1. */
                if (i == 0U || trimmed[i - 1U].kind != TokenKind::Whitespace ||
                    i + 1U >= trimmed.size() || trimmed[i + 1U].kind != TokenKind::Whitespace) {
                    return false;
                }
                std::vector<Token> seg(trimmed.begin() + static_cast<ptrdiff_t>(start),
                                       trimmed.begin() + static_cast<ptrdiff_t>(i));
                while (!seg.empty() && seg.back().kind == TokenKind::Whitespace) seg.pop_back();
                if (seg.empty()) return false;
                add_terms.emplace_back(cur_sign, std::move(seg));
                cur_sign = t.text[0];
                start = i + 1U;
                while (start < trimmed.size() && trimmed[start].kind == TokenKind::Whitespace) ++start;
                i = start - 1U;
            }
        }
        if (pd != 0U) return false;
        std::vector<Token> tail(trimmed.begin() + static_cast<ptrdiff_t>(start), trimmed.end());
        while (!tail.empty() && tail.front().kind == TokenKind::Whitespace) tail.erase(tail.begin());
        if (tail.empty()) return false;
        add_terms.emplace_back(cur_sign, std::move(tail));
    }

    auto canonicalize_prod = [&](const std::vector<Token>& expr, std::string& out_p) -> bool {
        /* Handle top-level '*' and '/' factors. */
        std::vector<std::pair<char, std::vector<Token>>> factors;
        size_t pd = 0U;
        char cur_op = '*';
        size_t start = 0U;
        for (size_t i = 0U; i < expr.size(); ++i) {
            const Token& t = expr[i];
            if (t.kind == TokenKind::Function || t.kind == TokenKind::LeftParen ||
                t.kind == TokenKind::LeftSquare || t.kind == TokenKind::LeftCurly) {
                ++pd;
            } else if (t.kind == TokenKind::RightParen || t.kind == TokenKind::RightSquare ||
                       t.kind == TokenKind::RightCurly) {
                if (pd == 0U) return false;
                --pd;
            } else if (pd == 0U && t.kind == TokenKind::Delim && (t.text == "*" || t.text == "/")) {
                std::vector<Token> seg(expr.begin() + static_cast<ptrdiff_t>(start),
                                       expr.begin() + static_cast<ptrdiff_t>(i));
                while (!seg.empty() && seg.front().kind == TokenKind::Whitespace) seg.erase(seg.begin());
                while (!seg.empty() && seg.back().kind == TokenKind::Whitespace) seg.pop_back();
                if (seg.empty()) return false;
                factors.emplace_back(cur_op, std::move(seg));
                cur_op = t.text[0];
                start = i + 1U;
            }
        }
        if (pd != 0U) return false;
        std::vector<Token> tail(expr.begin() + static_cast<ptrdiff_t>(start), expr.end());
        while (!tail.empty() && tail.front().kind == TokenKind::Whitespace) tail.erase(tail.begin());
        while (!tail.empty() && tail.back().kind == TokenKind::Whitespace) tail.pop_back();
        if (tail.empty()) return false;
        factors.emplace_back(cur_op, std::move(tail));

        if (factors.size() == 1U) {
            const auto& f = factors[0].second;
            if (f.size() >= 2U && f.front().kind == TokenKind::LeftParen &&
                f.back().kind == TokenKind::RightParen) {
                size_t pchk = 0U;
                bool wraps_all = true;
                for (size_t i = 0U; i + 1U < f.size(); ++i) {
                    if (f[i].kind == TokenKind::Function || f[i].kind == TokenKind::LeftParen) ++pchk;
                    else if (f[i].kind == TokenKind::RightParen) {
                        if (pchk == 0U) return false;
                        --pchk;
                        if (pchk == 0U) { wraps_all = false; break; }
                    }
                }
                if (wraps_all) {
                    std::vector<Token> sub(f.begin() + 1U, f.end() - 1U);
                    std::string sc;
                    if (!canonicalize_anchor_math_inner(sub, allow_anchor, allow_anchor_size, sc, depth + 1U)) {
                        return false;
                    }
                    out_p = "(" + sc + ")";
                    return true;
                }
            }
            if (f.size() == 1U && f[0].kind == TokenKind::Number) {
                out_p = format_canon_number(f[0].number_value);
                return true;
            }
            return canonicalize_anchor_or_len_tok(f, true, true, false, allow_anchor,
                                                  allow_anchor_size, &out_p, depth + 1U);
        }

        /* Fold numeric scalar multipliers/divisors to the front (e.g., (a + b) / 2 -> 0.5 * (a + b)). */
        double num_scale = 1.0;
        bool has_num_scale = false;
        std::vector<std::string> dim_factors;
        for (const auto& [op, ft] : factors) {
            if (ft.size() == 1U && ft[0].kind == TokenKind::Number) {
                if (op == '/') {
                    if (ft[0].number_value == 0.0 || !std::isfinite(ft[0].number_value)) return false;
                    num_scale /= ft[0].number_value;
                } else {
                    num_scale *= ft[0].number_value;
                }
                has_num_scale = true;
            } else {
                if (op == '/') return false;
                std::string fc;
                if (ft.size() >= 2U && ft.front().kind == TokenKind::LeftParen &&
                    ft.back().kind == TokenKind::RightParen) {
                    std::vector<Token> sub(ft.begin() + 1U, ft.end() - 1U);
                    std::string sc;
                    if (!canonicalize_anchor_math_inner(sub, allow_anchor, allow_anchor_size, sc, depth + 1U)) {
                        return false;
                    }
                    fc = "(" + sc + ")";
                } else if (!canonicalize_anchor_or_len_tok(ft, true, true, false, allow_anchor,
                                                           allow_anchor_size, &fc, depth + 1U)) {
                    return false;
                }
                dim_factors.push_back(std::move(fc));
            }
        }
        if (dim_factors.empty()) {
            out_p = format_canon_number(num_scale);
            return true;
        }
        out_p.clear();
        if (has_num_scale) {
            out_p = format_canon_number(num_scale);
            for (const std::string& df : dim_factors) out_p.append(" * ").append(df);
        } else {
            for (size_t i = 0U; i < dim_factors.size(); ++i) {
                if (i > 0U) out_p.append(" * ");
                out_p.append(dim_factors[i]);
            }
        }
        return true;
    };

    /* Canonicalize each additive term and sort per CSS Values 4 §10.10 (pct before fn/other). */
    struct SumItem {
        int rank = 2; /* 0 = length/px, 1 = pct, 2 = anchor/fn/other */
        char sign = '+';
        std::string text;
    };
    std::vector<SumItem> items;
    items.reserve(add_terms.size());
    for (const auto& [sgn, term_toks] : add_terms) {
        std::string pc;
        if (!canonicalize_prod(term_toks, pc)) return false;
        int rank = 2;
        if (term_toks.size() == 1U && term_toks[0].kind == TokenKind::Percentage) rank = 1;
        else if (term_toks.size() == 1U && term_toks[0].kind == TokenKind::Dimension) rank = 0;
        items.push_back(SumItem{rank, sgn, std::move(pc)});
    }
    if (items.size() > 1U) {
        std::stable_sort(items.begin(), items.end(),
                         [](const SumItem& a, const SumItem& b) { return a.rank < b.rank; });
    }
    out_canon.clear();
    for (size_t i = 0U; i < items.size(); ++i) {
        if (i == 0U) {
            if (items[i].sign == '-') out_canon.push_back('-');
            out_canon.append(items[i].text);
        } else {
            out_canon.push_back(' ');
            out_canon.push_back(items[i].sign);
            out_canon.push_back(' ');
            out_canon.append(items[i].text);
        }
    }
    return true;
}

bool canonicalize_anchor_expr_tok(const std::vector<Token>& toks,
                                  bool allow_anchor,
                                  bool allow_anchor_size,
                                  std::string& out_canon,
                                  size_t depth) {
    if (depth > kMaxAnchorExprDepth || toks.size() < 2U) return false;
    if (toks.front().kind != TokenKind::Function || toks.back().kind != TokenKind::RightParen) {
        return false;
    }
    /* Ensure the opening function matches the closing ')' at the very end. */
    {
        size_t pd = 0U;
        for (size_t i = 0U; i < toks.size(); ++i) {
            if (toks[i].kind == TokenKind::Function || toks[i].kind == TokenKind::LeftParen ||
                toks[i].kind == TokenKind::LeftSquare || toks[i].kind == TokenKind::LeftCurly) {
                ++pd;
            } else if (toks[i].kind == TokenKind::RightParen || toks[i].kind == TokenKind::RightSquare ||
                       toks[i].kind == TokenKind::RightCurly) {
                if (pd == 0U) return false;
                --pd;
                if (pd == 0U && i + 1U != toks.size()) return false;
            }
        }
        if (pd != 0U) return false;
    }

    const std::string fn = ascii_lower(toks.front().text);
    const std::vector<Token> inner(toks.begin() + 1U, toks.end() - 1U);

    if (fn == "anchor-size" || fn == "anchor") {
        const bool is_size = (fn == "anchor-size");
        if (is_size && !allow_anchor_size) return false;
        if (!is_size && !allow_anchor) return false;

        std::vector<std::vector<Token>> comma_parts;
        {
            std::vector<Token> cur;
            size_t pd = 0U;
            for (const Token& it : inner) {
                if (it.kind == TokenKind::Function || it.kind == TokenKind::LeftParen) ++pd;
                else if (it.kind == TokenKind::RightParen) { if (pd == 0U) return false; --pd; }
                else if (pd == 0U && it.kind == TokenKind::Comma) {
                    while (!cur.empty() && cur.front().kind == TokenKind::Whitespace) cur.erase(cur.begin());
                    while (!cur.empty() && cur.back().kind == TokenKind::Whitespace) cur.pop_back();
                    comma_parts.push_back(std::move(cur));
                    cur.clear();
                    continue;
                }
                cur.push_back(it);
            }
            if (pd != 0U) return false;
            while (!cur.empty() && cur.front().kind == TokenKind::Whitespace) cur.erase(cur.begin());
            while (!cur.empty() && cur.back().kind == TokenKind::Whitespace) cur.pop_back();
            comma_parts.push_back(std::move(cur));
        }
        if (comma_parts.size() > 2U) return false;

        std::vector<std::vector<Token>> head_parts;
        if (!comma_parts[0].empty()) {
            head_parts = split_tokens_by_space(comma_parts[0]);
        }
        if (head_parts.size() > 2U) return false;

        auto is_dashed_ident = [](const std::vector<Token>& pt) -> bool {
            return pt.size() == 1U && pt[0].kind == TokenKind::Ident &&
                   pt[0].text.size() >= 3U && pt[0].text.starts_with("--");
        };
        auto parse_anchor_kw = [&](const std::vector<Token>& pt, std::string& out_k) -> bool {
            if (is_size) {
                if (pt.size() != 1U || pt[0].kind != TokenKind::Ident) return false;
                const std::string lw = ascii_lower(pt[0].text);
                if (lw == "width" || lw == "height" || lw == "block" ||
                    lw == "inline" || lw == "self-block" || lw == "self-inline") {
                    out_k = lw;
                    return true;
                }
                return false;
            }
            if (pt.size() == 1U && pt[0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(pt[0].text);
                if (lw == "inside" || lw == "outside" || lw == "left" || lw == "right" ||
                    lw == "top" || lw == "bottom" || lw == "start" || lw == "end" ||
                    lw == "self-start" || lw == "self-end" || lw == "center") {
                    out_k = lw;
                    return true;
                }
                return false;
            }
            if (pt.size() == 1U && pt[0].kind == TokenKind::Percentage) {
                out_k = serialize_token_slice(pt, 0U, pt.size());
                return true;
            }
            if (!pt.empty() && pt[0].kind == TokenKind::Function &&
                is_css_math_function_name(ascii_lower(pt[0].text))) {
                return canonicalize_css_math_value(pt, CalcValueDomain::Percentage, true, true, out_k);
            }
            return false;
        };

        std::string name_s;
        std::string kw_s;
        std::string fb_s;
        if (comma_parts.size() == 2U && comma_parts[0].empty()) {
            return false; /* Reject leading comma like anchor-size(, 10px). */
        }
        if (head_parts.empty()) {
            /* anchor-size() allows implicit name & size; anchor() requires <anchor-side>. */
            if (!is_size) return false;
        } else if (head_parts.size() == 1U) {
            if (is_dashed_ident(head_parts[0])) {
                if (!is_size) return false;
                name_s = head_parts[0][0].text;
            } else if (!parse_anchor_kw(head_parts[0], kw_s)) {
                /* CSS Anchor 1 §6.2: anchor-size(<length-percentage>) treats sole arg as fallback. */
                if (!is_size || comma_parts.size() != 1U ||
                    !canonicalize_anchor_or_len_tok(head_parts[0], true, true, false,
                                                    allow_anchor, allow_anchor_size, &fb_s, depth + 1U)) {
                    return false;
                }
            }
        } else {
            if (is_dashed_ident(head_parts[0]) && parse_anchor_kw(head_parts[1], kw_s)) {
                name_s = head_parts[0][0].text;
            } else if (is_dashed_ident(head_parts[1]) && parse_anchor_kw(head_parts[0], kw_s)) {
                name_s = head_parts[1][0].text;
            } else {
                return false;
            }
        }

        if (comma_parts.size() == 2U) {
            if (comma_parts[1].empty()) return false;
            if (!canonicalize_anchor_or_len_tok(comma_parts[1], true, true, false,
                                                 allow_anchor, allow_anchor_size, &fb_s, depth + 1U)) {
                return false;
            }
        }

        out_canon = fn;
        out_canon.push_back('(');
        if (!name_s.empty()) {
            out_canon.append(name_s);
            if (!kw_s.empty()) {
                out_canon.push_back(' ');
                out_canon.append(kw_s);
            }
        } else if (!kw_s.empty()) {
            out_canon.append(kw_s);
        }
        if (!fb_s.empty()) {
            if (!name_s.empty() || !kw_s.empty()) out_canon.append(", ");
            out_canon.append(fb_s);
        }
        out_canon.push_back(')');
        return true;
    }

    if (fn == "calc") {
        std::string inner_c;
        if (!canonicalize_anchor_math_inner(inner, allow_anchor, allow_anchor_size, inner_c, depth + 1U)) {
            return false;
        }
        /* Unwrap calc(anchor(...)) / calc(anchor-size(...)) when the entire inner expr is one call. */
        if (inner_c.starts_with("anchor(") || inner_c.starts_with("anchor-size(")) {
            size_t pd = 0U;
            bool single_call = true;
            for (size_t i = 0U; i < inner_c.size(); ++i) {
                if (inner_c[i] == '(') ++pd;
                else if (inner_c[i] == ')') {
                    if (pd == 0U) { single_call = false; break; }
                    --pd;
                    if (pd == 0U && i + 1U != inner_c.size()) { single_call = false; break; }
                }
            }
            if (single_call && pd == 0U) {
                out_canon = std::move(inner_c);
                return true;
            }
        }
        out_canon = "calc(" + inner_c + ")";
        return true;
    }

    if (fn == "min" || fn == "max" || fn == "clamp") {
        std::vector<std::vector<Token>> args;
        std::vector<Token> cur;
        size_t pd = 0U;
        for (const Token& it : inner) {
            if (it.kind == TokenKind::Function || it.kind == TokenKind::LeftParen) ++pd;
            else if (it.kind == TokenKind::RightParen) { if (pd == 0U) return false; --pd; }
            else if (pd == 0U && it.kind == TokenKind::Comma) {
                while (!cur.empty() && cur.front().kind == TokenKind::Whitespace) cur.erase(cur.begin());
                while (!cur.empty() && cur.back().kind == TokenKind::Whitespace) cur.pop_back();
                args.push_back(std::move(cur));
                cur.clear();
                continue;
            }
            cur.push_back(it);
        }
        if (pd != 0U) return false;
        while (!cur.empty() && cur.front().kind == TokenKind::Whitespace) cur.erase(cur.begin());
        while (!cur.empty() && cur.back().kind == TokenKind::Whitespace) cur.pop_back();
        args.push_back(std::move(cur));
        if (args.empty() || (fn == "clamp" && args.size() != 3U)) return false;
        out_canon = fn + "(";
        for (size_t i = 0U; i < args.size(); ++i) {
            std::string ac;
            if (!canonicalize_anchor_math_inner(args[i], allow_anchor, allow_anchor_size, ac, depth + 1U)) {
                return false;
            }
            if (i > 0U) out_canon.append(", ");
            out_canon.append(ac);
        }
        out_canon.push_back(')');
        return true;
    }

    return false;
}

bool canonicalize_position_area_tok(const std::vector<Token>& toks, std::string* out_canon) {
    const auto parts = split_tokens_by_space(toks);
    if (parts.empty() || parts.size() > 2U) return false;
    enum class PaGroup { None, SpanAll, Center, Horiz, Vert, Block, Inline, SelfBlock, SelfInline, StartEnd, SelfStartEnd };
    auto classify = [](std::string_view kw) -> PaGroup {
        if (kw == "none") return PaGroup::None;
        if (kw == "span-all") return PaGroup::SpanAll;
        if (kw == "center") return PaGroup::Center;
        if (kw == "left" || kw == "right" || kw == "span-left" || kw == "span-right" ||
            kw == "x-start" || kw == "x-end" || kw == "span-x-start" || kw == "span-x-end" ||
            kw == "self-x-start" || kw == "self-x-end" || kw == "span-self-x-start" || kw == "span-self-x-end") {
            return PaGroup::Horiz;
        }
        if (kw == "top" || kw == "bottom" || kw == "span-top" || kw == "span-bottom" ||
            kw == "y-start" || kw == "y-end" || kw == "span-y-start" || kw == "span-y-end" ||
            kw == "self-y-start" || kw == "self-y-end" || kw == "span-self-y-start" || kw == "span-self-y-end") {
            return PaGroup::Vert;
        }
        if (kw == "block-start" || kw == "block-end" || kw == "span-block-start" || kw == "span-block-end") {
            return PaGroup::Block;
        }
        if (kw == "inline-start" || kw == "inline-end" || kw == "span-inline-start" || kw == "span-inline-end") {
            return PaGroup::Inline;
        }
        if (kw == "self-block-start" || kw == "self-block-end" ||
            kw == "span-self-block-start" || kw == "span-self-block-end") {
            return PaGroup::SelfBlock;
        }
        if (kw == "self-inline-start" || kw == "self-inline-end" ||
            kw == "span-self-inline-start" || kw == "span-self-inline-end") {
            return PaGroup::SelfInline;
        }
        if (kw == "start" || kw == "end" || kw == "span-start" || kw == "span-end") {
            return PaGroup::StartEnd;
        }
        if (kw == "self-start" || kw == "self-end" || kw == "span-self-start" || kw == "span-self-end") {
            return PaGroup::SelfStartEnd;
        }
        return static_cast<PaGroup>(-1);
    };
    if (parts[0].size() != 1U || parts[0][0].kind != TokenKind::Ident) return false;
    const std::string k0 = ascii_lower(parts[0][0].text);
    const PaGroup g0 = classify(k0);
    if (static_cast<int>(g0) < 0) return false;
    if (parts.size() == 1U) {
        if (out_canon != nullptr) *out_canon = k0;
        return true;
    }
    if (parts[1].size() != 1U || parts[1][0].kind != TokenKind::Ident) return false;
    const std::string k1 = ascii_lower(parts[1][0].text);
    const PaGroup g1 = classify(k1);
    if (static_cast<int>(g1) < 0 || g0 == PaGroup::None || g1 == PaGroup::None) return false;

    auto set_out = [&](std::string s) {
        if (out_canon != nullptr) *out_canon = std::move(s);
        return true;
    };
    if (g0 == PaGroup::SpanAll && g1 == PaGroup::SpanAll) return set_out("span-all");
    if (g0 == PaGroup::Center && g1 == PaGroup::Center) return set_out("center");
    if ((g0 == PaGroup::Center && g1 == PaGroup::SpanAll) ||
        (g0 == PaGroup::SpanAll && g1 == PaGroup::Center)) {
        return set_out(k0 + " " + k1);
    }
    if (g0 == PaGroup::Horiz && g1 == PaGroup::Vert) return set_out(k0 + " " + k1);
    if (g0 == PaGroup::Vert && g1 == PaGroup::Horiz) return set_out(k1 + " " + k0);
    if (g0 == PaGroup::Block && g1 == PaGroup::Inline) return set_out(k0 + " " + k1);
    if (g0 == PaGroup::Inline && g1 == PaGroup::Block) return set_out(k1 + " " + k0);
    if (g0 == PaGroup::SelfBlock && g1 == PaGroup::SelfInline) return set_out(k0 + " " + k1);
    if (g0 == PaGroup::SelfInline && g1 == PaGroup::SelfBlock) return set_out(k1 + " " + k0);
    if ((g0 == PaGroup::StartEnd && g1 == PaGroup::StartEnd) ||
        (g0 == PaGroup::SelfStartEnd && g1 == PaGroup::SelfStartEnd)) {
        return set_out((k0 == k1) ? k0 : (k0 + " " + k1));
    }
    if (g1 == PaGroup::SpanAll) {
        if (g0 == PaGroup::StartEnd || g0 == PaGroup::SelfStartEnd) return set_out(k0 + " span-all");
        return set_out(k0);
    }
    if (g0 == PaGroup::SpanAll) {
        if (g1 == PaGroup::StartEnd || g1 == PaGroup::SelfStartEnd) return set_out("span-all " + k1);
        return set_out(k1);
    }
    if (g1 == PaGroup::Center) {
        if (g0 == PaGroup::Vert || g0 == PaGroup::Inline || g0 == PaGroup::SelfInline) {
            return set_out("center " + k0);
        }
        return set_out(k0 + " center");
    }
    if (g0 == PaGroup::Center) {
        if (g1 == PaGroup::Horiz || g1 == PaGroup::Block || g1 == PaGroup::SelfBlock) {
            return set_out(k1 + " center");
        }
        return set_out("center " + k1);
    }
    return false;
}

bool has_edge_or_empty_comma(const std::vector<Token>& v) noexcept {
    bool prev_comma = true;
    size_t paren_depth = 0U;
    for (const Token& tk : v) {
        if (tk.kind == TokenKind::Whitespace) continue;
        if (tk.kind == TokenKind::Function || tk.kind == TokenKind::LeftParen ||
            tk.kind == TokenKind::LeftSquare || tk.kind == TokenKind::LeftCurly) {
            ++paren_depth;
            prev_comma = false;
        } else if (tk.kind == TokenKind::RightParen || tk.kind == TokenKind::RightSquare ||
                   tk.kind == TokenKind::RightCurly) {
            if (paren_depth > 0U) --paren_depth;
            prev_comma = false;
        } else if (paren_depth == 0U && tk.kind == TokenKind::Comma) {
            if (prev_comma) return true;
            prev_comma = true;
        } else {
            prev_comma = false;
        }
    }
    return prev_comma;
}

bool validate_css_image_property_tokens(std::string_view prop,
                                        const std::vector<Token>& raw_toks,
                                        std::string* out_canonical,
                                        size_t recursion_depth = 0U) {
    if (recursion_depth >= static_cast<size_t>(GRAVITY_CSS_MAX_NESTING_DEPTH)) {
        return false;
    }
    size_t vs = 0U;
    size_t ve = raw_toks.size();
    while (vs < ve && raw_toks[vs].kind == TokenKind::Whitespace) ++vs;
    while (ve > vs && raw_toks[ve - 1U].kind == TokenKind::Whitespace) --ve;
    if (vs >= ve) return false;
    const std::vector<Token> toks(raw_toks.begin() + static_cast<ptrdiff_t>(vs),
                                  raw_toks.begin() + static_cast<ptrdiff_t>(ve));
    auto set_canon_default = [&]() {
        if (out_canonical != nullptr) *out_canonical = serialize_token_slice(toks, 0U, toks.size());
    };
    auto canon_one_image_set = [&](const std::vector<Token>& fn_toks,
                                   std::string& out_is,
                                   bool& changed) -> bool {
        if (fn_toks.size() < 2U || fn_toks[0].kind != TokenKind::Function ||
            fn_toks.back().kind != TokenKind::RightParen) {
            return false;
        }
        const std::string lf = ascii_lower(fn_toks[0].text);
        if (lf != "image-set" && lf != "-webkit-image-set") return false;
        const std::vector<Token> inner_is(fn_toks.begin() + 1U, fn_toks.end() - 1U);
        const auto items = split_tokens_by_comma(inner_is);
        if (items.empty()) return false;
        auto contains_nested_image_set = [](const std::vector<Token>& toks_in) noexcept -> bool {
            for (const Token& tk : toks_in) {
                if (tk.kind == TokenKind::Function) {
                    const std::string nm = ascii_lower(tk.text);
                    if (nm == "image-set" || nm == "-webkit-image-set") return true;
                }
            }
            return false;
        };
        auto is_gradient_fn = [](const std::string& nm) noexcept -> bool {
            return nm == "linear-gradient" || nm == "repeating-linear-gradient" ||
                   nm == "radial-gradient" || nm == "repeating-radial-gradient" ||
                   nm == "conic-gradient" || nm == "repeating-conic-gradient";
        };
        std::string is_canon = "image-set(";
        if (lf == "-webkit-image-set") changed = true;
        for (size_t ii = 0U; ii < items.size(); ++ii) {
            const auto parts = split_tokens_by_space(items[ii]);
            if (parts.empty()) return false;
            if (ii > 0U) is_canon.append(", ");
            bool saw_img = false;
            bool saw_res = false;
            bool saw_type = false;
            std::string img_s;
            std::string res_s;
            std::string type_s;
            for (size_t pi = 0U; pi < parts.size(); ++pi) {
                const auto& p = parts[pi];
                if (p.empty()) continue;
                if (contains_nested_image_set(p)) return false;
                if (token_slice_is_calc(p)) {
                    if (!saw_img || saw_res) return false;
                    std::string rc;
                    if (!canonicalize_css_math_value(
                            p, CalcValueDomain::Resolution, false, true, rc)) {
                        return false;
                    }
                    res_s = std::move(rc);
                    changed = true;
                    saw_res = true;
                } else if (p.size() >= 2U && p[0].kind == TokenKind::Function &&
                           ascii_lower(p[0].text) == "url" &&
                           p.back().kind == TokenKind::RightParen) {
                    if (saw_img) return false;
                    std::string u_canon;
                    if (!parse_and_serialize_url_call(p, u_canon)) return false;
                    img_s = std::move(u_canon);
                    changed = true;
                    saw_img = true;
                } else if (p.size() == 1U && p[0].kind == TokenKind::Url) {
                    if (saw_img) return false;
                    img_s = serialize_token_slice(p, 0U, 1U);
                    saw_img = true;
                } else if (p.size() == 1U && p[0].kind == TokenKind::String) {
                    if (saw_img) return false;
                    /* CSS Images 4 §2.2: string in image-set() serializes as url("..."). */
                    img_s = "url(" + serialize_token_slice(p, 0U, 1U) + ")";
                    changed = true;
                    saw_img = true;
                } else if (p.size() >= 2U && p[0].kind == TokenKind::Function &&
                           is_gradient_fn(ascii_lower(p[0].text)) &&
                           p.back().kind == TokenKind::RightParen) {
                    if (saw_img || prop == "cursor") return false;
                    img_s = serialize_token_slice(p, 0U, p.size());
                    saw_img = true;
                } else if (p.size() >= 2U && p[0].kind == TokenKind::Function &&
                           ascii_lower(p[0].text) == "type" &&
                           p.back().kind == TokenKind::RightParen) {
                    /* CSS Images 4 §2.2: type(<string>) must follow image and occur at most once. */
                    if (!saw_img || saw_type) return false;
                    size_t ts = 1U;
                    size_t te = p.size() - 1U;
                    while (ts < te && p[ts].kind == TokenKind::Whitespace) ++ts;
                    while (te > ts && p[te - 1U].kind == TokenKind::Whitespace) --te;
                    if (te - ts != 1U || p[ts].kind != TokenKind::String) return false;
                    type_s = "type(\"";
                    for (char tc : p[ts].text) {
                        if (tc == '"' || tc == '\\') type_s.push_back('\\');
                        type_s.push_back(tc);
                    }
                    type_s.append("\")");
                    changed = true;
                    saw_type = true;
                } else if (p.size() == 1U && p[0].kind == TokenKind::Dimension) {
                    if (!saw_img || saw_res) return false;
                    const std::string ru = ascii_lower(p[0].unit);
                    if (ru != "x" && ru != "dppx" && ru != "dpi" && ru != "dpcm") {
                        return false;
                    }
                    if (!std::isfinite(p[0].number_value) || p[0].number_value < 0.0) {
                        return false;
                    }
                    if (saw_type) changed = true;
                    res_s = serialize_token_slice(p, 0U, 1U);
                    saw_res = true;
                } else {
                    return false;
                }
            }
            if (!saw_img) return false;
            if (!saw_res) {
                res_s = "1x";
                changed = true;
            }
            is_canon.append(img_s);
            is_canon.push_back(' ');
            is_canon.append(res_s);
            if (saw_type) {
                is_canon.push_back(' ');
                is_canon.append(type_s);
            }
        }
        is_canon.push_back(')');
        out_is = std::move(is_canon);
        return true;
    };
    auto canon_one_image_fn = [&](const std::vector<Token>& fn_toks,
                                  std::string& out_img) -> bool {
        /* CSS Images 4/5 §2.3: image( <image-tags>? [ <image-src>? , <color>? ]! ) */
        if (fn_toks.size() < 2U || fn_toks[0].kind != TokenKind::Function ||
            ascii_lower(fn_toks[0].text) != "image" ||
            fn_toks.back().kind != TokenKind::RightParen) {
            return false;
        }
        const std::vector<Token> inner(fn_toks.begin() + 1U, fn_toks.end() - 1U);
        if (inner.empty() || has_edge_or_empty_comma(inner)) return false;
        const auto args = split_tokens_by_comma(inner);
        if (args.empty()) return false;
        std::string res = "image(";
        for (size_t ai = 0U; ai < args.size(); ++ai) {
            auto sp = split_tokens_by_space(args[ai]);
            if (sp.empty()) return false;
            const bool is_last = (ai + 1U == args.size());
            std::string entry;
            std::string tag_prefix;
            size_t part_idx = 0U;
            if (ai == 0U && sp.size() >= 2U && sp[0].size() == 1U && sp[0][0].kind == TokenKind::Ident) {
                const std::string tag_kw = ascii_lower(sp[0][0].text);
                if (tag_kw == "ltr" || tag_kw == "rtl") {
                    tag_prefix = tag_kw + " ";
                    part_idx = 1U;
                }
            }
            const size_t rem_parts = sp.size() - part_idx;
            if (rem_parts == 1U && sp[part_idx].size() == 1U && sp[part_idx][0].kind == TokenKind::Url) {
                entry = tag_prefix + "url(\"" + sp[part_idx][0].text + "\")";
            } else if (rem_parts == 1U && sp[part_idx].size() == 1U && sp[part_idx][0].kind == TokenKind::String) {
                entry = tag_prefix + serialize_token_slice(sp[part_idx], 0U, 1U);
            } else if (rem_parts == 1U && sp[part_idx].size() >= 2U && sp[part_idx][0].kind == TokenKind::Function &&
                       ascii_lower(sp[part_idx][0].text) == "url" && sp[part_idx].back().kind == TokenKind::RightParen) {
                std::string u_canon;
                if (!parse_and_serialize_url_call(sp[part_idx], u_canon)) return false;
                entry = tag_prefix + u_canon;
            } else if (rem_parts == 1U && sp[part_idx].size() >= 2U && sp[part_idx][0].kind == TokenKind::Function &&
                       sp[part_idx].back().kind == TokenKind::RightParen &&
                       (ascii_lower(sp[part_idx][0].text) == "linear-gradient" ||
                        ascii_lower(sp[part_idx][0].text) == "repeating-linear-gradient" ||
                        ascii_lower(sp[part_idx][0].text) == "radial-gradient" ||
                        ascii_lower(sp[part_idx][0].text) == "repeating-radial-gradient" ||
                        ascii_lower(sp[part_idx][0].text) == "conic-gradient" ||
                        ascii_lower(sp[part_idx][0].text) == "repeating-conic-gradient" ||
                        ascii_lower(sp[part_idx][0].text) == "-webkit-linear-gradient" ||
                        ascii_lower(sp[part_idx][0].text) == "-webkit-radial-gradient" ||
                        ascii_lower(sp[part_idx][0].text) == "image-set" ||
                        ascii_lower(sp[part_idx][0].text) == "-webkit-image-set" ||
                        ascii_lower(sp[part_idx][0].text) == "cross-fade")) {
                std::string nested_canon;
                if (!validate_css_image_property_tokens("background-image", sp[part_idx],
                                                        &nested_canon, recursion_depth + 1U)) {
                    return false;
                }
                entry = tag_prefix + nested_canon;
            } else if (is_last && part_idx == 0U && format_specified_css_color(args[ai], entry)) {
                /* Valid fallback <color> as final argument only */
            } else {
                return false;
            }
            if (ai > 0U) res.append(", ");
            res.append(entry);
        }
        res.push_back(')');
        out_img = std::move(res);
        return true;
    };
    if (prop != "background" && prop != "background-image") {
        bool has_is = false;
        bool changed = false;
        std::string rebuilt;
        size_t ti = 0U;
        while (ti < toks.size()) {
            if (toks[ti].kind == TokenKind::Function) {
                const std::string lf = ascii_lower(toks[ti].text);
                if (lf == "image-set" || lf == "-webkit-image-set" || lf == "image") {
                    size_t j = ti + 1U;
                    size_t pd = 1U;
                    while (j < toks.size() && pd > 0U) {
                        if (toks[j].kind == TokenKind::Function ||
                            toks[j].kind == TokenKind::LeftParen) ++pd;
                        else if (toks[j].kind == TokenKind::RightParen) --pd;
                        ++j;
                    }
                    if (pd != 0U) return false;
                    const std::vector<Token> fn_slice(
                        toks.begin() + static_cast<ptrdiff_t>(ti),
                        toks.begin() + static_cast<ptrdiff_t>(j));
                    std::string is_canon;
                    if (lf == "image") {
                        if (!canon_one_image_fn(fn_slice, is_canon)) return false;
                    } else {
                        if (!canon_one_image_set(fn_slice, is_canon, changed)) return false;
                    }
                    rebuilt.append(is_canon);
                    has_is = true;
                    ti = j;
                    continue;
                }
            }
            rebuilt.append(serialize_token_slice(toks, ti, ti + 1U));
            ++ti;
        }
        if (has_is) {
            if (out_canonical != nullptr) *out_canonical = std::move(rebuilt);
        } else {
            set_canon_default();
        }
        return true;
    }
    auto find_matching_fn_end = [](const std::vector<Token>& v, size_t fn_idx, size_t limit) noexcept -> size_t {
        if (fn_idx >= limit || v[fn_idx].kind != TokenKind::Function) return 0U;
        size_t j = fn_idx + 1U;
        size_t pd = 1U;
        while (j < limit && pd > 0U) {
            if (v[j].kind == TokenKind::Function || v[j].kind == TokenKind::LeftParen) {
                ++pd;
            } else if (v[j].kind == TokenKind::RightParen) {
                --pd;
            }
            ++j;
        }
        return (pd == 0U) ? j : 0U;
    };
    const auto layers = split_tokens_by_comma(toks);
    if (prop == "background") {
        /* CSS Backgrounds 3 §3.10: <bg-color> is ONLY valid in the final layer, and '/'
           introducing <bg-size> MUST immediately follow a <bg-position> token. */
        for (size_t li = 0U; li < layers.size(); ++li) {
            const auto sp = split_tokens_by_space(layers[li]);
            if (sp.empty()) return false;
            const bool is_last_layer = (li + 1U == layers.size());
            bool prev_is_pos = false;
            bool saw_color_in_layer = false;
            for (size_t pi = 0U; pi < sp.size(); ++pi) {
                const auto& pt = sp[pi];
                if (pt.size() == 1U && pt[0].kind == TokenKind::Delim && pt[0].delim == '/') {
                    if (!prev_is_pos || pi + 1U >= sp.size()) return false;
                    prev_is_pos = false;
                    continue;
                }
                if (pt.size() == 1U && pt[0].kind == TokenKind::Ident) {
                    const std::string lw = ascii_lower(pt[0].text);
                    if (lw == "left" || lw == "right" || lw == "top" || lw == "bottom" || lw == "center") {
                        prev_is_pos = true;
                        continue;
                    }
                    if (lw == "none" || lw == "repeat" || lw == "repeat-x" || lw == "repeat-y" ||
                        lw == "space" || lw == "round" || lw == "no-repeat" ||
                        lw == "scroll" || lw == "fixed" || lw == "local" ||
                        lw == "border-box" || lw == "padding-box" || lw == "content-box" ||
                        lw == "border-area" || lw == "text" || lw == "cover" || lw == "contain" || lw == "auto") {
                        prev_is_pos = false;
                        continue;
                    }
                    std::string dummy_c;
                    if (format_specified_css_color(pt, dummy_c)) {
                        if (!is_last_layer || saw_color_in_layer) return false;
                        saw_color_in_layer = true;
                        prev_is_pos = false;
                        continue;
                    }
                    return false;
                }
                if (pt.size() == 1U && pt[0].kind == TokenKind::Hash) {
                    if (!is_last_layer || saw_color_in_layer) return false;
                    saw_color_in_layer = true;
                    prev_is_pos = false;
                    continue;
                }
                if (canonicalize_length_or_pct_tok(pt, true, true, false, nullptr)) {
                    prev_is_pos = true;
                    continue;
                }
                std::string dummy_c;
                if (pt[0].kind == TokenKind::Function) {
                    const std::string fn = ascii_lower(pt[0].text);
                    if (fn == "rgb" || fn == "rgba" || fn == "hsl" || fn == "hsla" ||
                        fn == "hwb" || fn == "lab" || fn == "lch" || fn == "oklab" ||
                        fn == "oklch" || fn == "color" || fn == "color-mix" || fn == "light-dark") {
                        if (!is_last_layer || saw_color_in_layer) return false;
                        saw_color_in_layer = true;
                        prev_is_pos = false;
                        continue;
                    }
                }
                prev_is_pos = false;
            }
        }
    }
    bool has_custom_canon = false;
    std::string canon_all;
    for (size_t li = 0U; li < layers.size(); ++li) {
        const auto& layer = layers[li];
        if (li > 0U) canon_all.append(", ");
        const size_t canon_layer_start = canon_all.size();
        bool layer_done = false;
        size_t ls = 0U;
        size_t le = layer.size();
        while (ls < le && layer[ls].kind == TokenKind::Whitespace) ++ls;
        while (le > ls && layer[le - 1U].kind == TokenKind::Whitespace) --le;
        if (ls < le && layer[ls].kind == TokenKind::Function &&
            find_matching_fn_end(layer, ls, le) == le) {
            const std::string lf = ascii_lower(layer[ls].text);
            if (lf == "image-set" || lf == "-webkit-image-set") {
                const std::vector<Token> fn_slice(
                    layer.begin() + static_cast<ptrdiff_t>(ls),
                    layer.begin() + static_cast<ptrdiff_t>(le));
                std::string is_canon;
                if (!canon_one_image_set(fn_slice, is_canon, has_custom_canon)) return false;
                canon_all.append(is_canon);
                layer_done = true;
            } else if (lf == "image") {
                const std::vector<Token> fn_slice(
                    layer.begin() + static_cast<ptrdiff_t>(ls),
                    layer.begin() + static_cast<ptrdiff_t>(le));
                std::string im_canon;
                if (!canon_one_image_fn(fn_slice, im_canon)) return false;
                canon_all.append(im_canon);
                has_custom_canon = true;
                layer_done = true;
            } else if (lf == "light-dark" && prop != "background") {
                /* CSS Color 5 §9.1: light-dark(<image> | none, <image> | none) */
                static constexpr size_t kLightDarkArgCount = 2U;
                const std::vector<Token> ld_inner(
                    layer.begin() + static_cast<ptrdiff_t>(ls + 1U),
                    layer.begin() + static_cast<ptrdiff_t>(le - 1U));
                if (has_edge_or_empty_comma(ld_inner)) return false;
                const auto ld_args = split_tokens_by_comma(ld_inner);
                if (ld_args.size() != kLightDarkArgCount) return false;
                std::string c0, c1;
                auto check_ld_img = [&](const std::vector<Token>& ag, std::string& out_c) -> bool {
                    if (ag.empty()) return false;
                    size_t as = 0U, ae = ag.size();
                    while (as < ae && ag[as].kind == TokenKind::Whitespace) ++as;
                    while (ae > as && ag[ae - 1U].kind == TokenKind::Whitespace) --ae;
                    if (as >= ae) return false;
                    if (ae - as == 1U && ag[as].kind == TokenKind::Ident) {
                        if (ascii_lower(ag[as].text) == "none") { out_c = "none"; return true; }
                        return false;
                    }
                    if (ae - as == 1U && ag[as].kind == TokenKind::Url) {
                        out_c = "url(\"" + ag[as].text + "\")";
                        return true;
                    }
                    if (ag[as].kind != TokenKind::Function || find_matching_fn_end(ag, as, ae) != ae) {
                        return false;
                    }
                    const std::string afn = ascii_lower(ag[as].text);
                    if (afn != "url" && afn != "linear-gradient" && afn != "repeating-linear-gradient" &&
                        afn != "radial-gradient" && afn != "repeating-radial-gradient" &&
                        afn != "conic-gradient" && afn != "repeating-conic-gradient" &&
                        afn != "image-set" && afn != "-webkit-image-set" && afn != "cross-fade" &&
                        afn != "image" && afn != "light-dark") {
                        return false;
                    }
                    return validate_css_image_property_tokens("background-image", ag, &out_c, recursion_depth + 1U);
                };
                if (!check_ld_img(ld_args[0], c0) || !check_ld_img(ld_args[1], c1)) return false;
                canon_all.append("light-dark(");
                canon_all.append(c0);
                canon_all.append(", ");
                canon_all.append(c1);
                canon_all.push_back(')');
                has_custom_canon = true;
                layer_done = true;
            }
        }
        if (!layer_done) {
            std::string layer_out;
            bool used_layer_canon = false;
            size_t seg_start = ls;
            size_t paren_depth = 0U;
            auto flush_plain_segment = [&](size_t seg_end, bool emit_trailing_ws) {
                if (seg_end <= seg_start) return;
                const bool leading_ws = (layer[seg_start].kind == TokenKind::Whitespace);
                const bool trailing_ws = (layer[seg_end - 1U].kind == TokenKind::Whitespace);
                const std::string chunk = serialize_token_slice(layer, seg_start, seg_end);
                if (!chunk.empty()) {
                    if (leading_ws && !layer_out.empty() && layer_out.back() != ' ' &&
                        layer_out.back() != '(' && layer_out.back() != '[' &&
                        chunk[0] != ')' && chunk[0] != ']' && chunk[0] != ',') {
                        layer_out.push_back(' ');
                    }
                    layer_out.append(chunk);
                }
                if (emit_trailing_ws && trailing_ws && !layer_out.empty() &&
                    layer_out.back() != ' ' && layer_out.back() != '(' && layer_out.back() != '[') {
                    layer_out.push_back(' ');
                }
            };
            for (size_t ti = ls; ti < le;) {
                const Token& tk = layer[ti];
                if (tk.kind == TokenKind::Function) {
                    const std::string lf = ascii_lower(tk.text);
                    const bool is_std_grad =
                        (lf == "linear-gradient" || lf == "repeating-linear-gradient" ||
                         lf == "radial-gradient" || lf == "repeating-radial-gradient" ||
                         lf == "conic-gradient" || lf == "repeating-conic-gradient");
                    const bool is_cf = (lf == "cross-fade");
                    const bool is_wk_rad =
                        (lf == "-webkit-radial-gradient" || lf == "-webkit-repeating-radial-gradient");
                    const bool is_img_set = (lf == "image-set" || lf == "-webkit-image-set");
                    if (is_std_grad || is_cf || is_wk_rad || is_img_set) {
                        const size_t fn_end = find_matching_fn_end(layer, ti, le);
                        if (fn_end == 0U) return false;
                        if (prop == "background-image" && paren_depth == 0U &&
                            (ti != ls || fn_end != le)) {
                            return false;
                        }
                        const std::vector<Token> fn_slice(
                            layer.begin() + static_cast<ptrdiff_t>(ti),
                            layer.begin() + static_cast<ptrdiff_t>(fn_end));
                        if (is_img_set) {
                            std::string is_canon;
                            bool is_changed = false;
                            if (!canon_one_image_set(fn_slice, is_canon, is_changed)) return false;
                            flush_plain_segment(ti, true);
                            layer_out.append(is_canon);
                            used_layer_canon = used_layer_canon || is_changed;
                            ti = fn_end;
                            seg_start = fn_end;
                            continue;
                        }
                        if (is_std_grad) {
                            /* CSS Images 3/4: validate gradient header grammar (non-negative
                               radial radii, valid circle/ellipse sizes, valid linear directions). */
                            const std::vector<Token> g_in(
                                layer.begin() + static_cast<ptrdiff_t>(ti + 1U),
                                layer.begin() + static_cast<ptrdiff_t>(fn_end - 1U));
                            if (has_edge_or_empty_comma(g_in)) return false;
                            const auto g_args = split_tokens_by_comma(g_in);
                            if (g_args.empty()) return false;
                            const bool is_lin_g =
                                (lf == "linear-gradient" || lf == "repeating-linear-gradient");
                            const bool is_rad_g =
                                (lf == "radial-gradient" || lf == "repeating-radial-gradient");
                            if (is_lin_g || is_rad_g) {
                                const auto a0p = split_tokens_by_space(g_args[0]);
                                if (a0p.empty()) return false;
                                std::string dummy_col;
                                const bool a0_is_stop = format_specified_css_color(a0p[0], dummy_col);
                                if (is_lin_g && !a0_is_stop) {
                                    constexpr size_t kMinLinGradWithDirArgs = 2U;
                                    if (g_args.size() < kMinLinGradWithDirArgs) return false;
                                    /* Must be angle, 'to <side> [<side>]', or color-interpolation-method. */
                                    size_t idx = 0U;
                                    bool saw_dir = false, saw_in = false;
                                    while (idx < a0p.size()) {
                                        if (a0p[idx].size() == 1U && a0p[idx][0].kind == TokenKind::Ident) {
                                            const std::string lw = ascii_lower(a0p[idx][0].text);
                                            if (lw == "in" && !saw_in) {
                                                saw_in = true;
                                                ++idx;
                                                while (idx < a0p.size()) {
                                                    if (a0p[idx].size() == 1U &&
                                                        a0p[idx][0].kind == TokenKind::Ident) {
                                                        const std::string w = ascii_lower(a0p[idx][0].text);
                                                        if (w == "to") break;
                                                        ++idx;
                                                        continue;
                                                    }
                                                    break;
                                                }
                                                continue;
                                            }
                                            if (lw == "to" && !saw_dir) {
                                                saw_dir = true;
                                                ++idx;
                                                bool saw_h = false, saw_v = false;
                                                size_t cnt = 0U;
                                                while (idx < a0p.size() && a0p[idx].size() == 1U &&
                                                       a0p[idx][0].kind == TokenKind::Ident) {
                                                    const std::string sw = ascii_lower(a0p[idx][0].text);
                                                    if ((sw == "left" || sw == "right") && !saw_h) {
                                                        saw_h = true; ++cnt; ++idx;
                                                    } else if ((sw == "top" || sw == "bottom") && !saw_v) {
                                                        saw_v = true; ++cnt; ++idx;
                                                    } else if (sw == "in") {
                                                        break;
                                                    } else {
                                                        return false;
                                                    }
                                                }
                                                if (cnt == 0U) return false;
                                                continue;
                                            }
                                            return false;
                                        }
                                        if (!saw_dir &&
                                            ((a0p[idx].size() == 1U && a0p[idx][0].kind == TokenKind::Dimension &&
                                              is_angle_unit_str(ascii_lower(a0p[idx][0].unit))) ||
                                             (a0p[idx].size() == 1U && a0p[idx][0].kind == TokenKind::Number &&
                                              a0p[idx][0].number_value == 0.0) ||
                                             token_slice_is_calc(a0p[idx]))) {
                                            saw_dir = true;
                                            ++idx;
                                            continue;
                                        }
                                        return false;
                                    }
                                    if (!saw_dir && !saw_in) return false;
                                }
                                if (is_rad_g && !a0_is_stop) {
                                    /* Validate explicit radial-gradient shape & radii before 'at'/'in'. */
                                    std::string shape_kw;
                                    bool saw_ext = false;
                                    size_t rad_cnt = 0U;
                                    bool rad_has_pct = false;
                                    for (size_t pi = 0U; pi < a0p.size(); ++pi) {
                                        if (a0p[pi].size() == 1U && a0p[pi][0].kind == TokenKind::Ident) {
                                            const std::string lw = ascii_lower(a0p[pi][0].text);
                                            if (lw == "at" || lw == "in") break;
                                            if (lw == "circle" || lw == "ellipse") {
                                                if (!shape_kw.empty()) return false;
                                                shape_kw = lw;
                                            } else if (lw == "closest-side" || lw == "closest-corner" ||
                                                       lw == "farthest-side" || lw == "farthest-corner") {
                                                if (saw_ext || rad_cnt > 0U) return false;
                                                saw_ext = true;
                                            } else {
                                                return false;
                                            }
                                            continue;
                                        }
                                        if (saw_ext) return false;
                                        if (a0p[pi].size() == 1U &&
                                            (a0p[pi][0].kind == TokenKind::Dimension ||
                                             a0p[pi][0].kind == TokenKind::Percentage ||
                                             a0p[pi][0].kind == TokenKind::Number)) {
                                            if (!std::isfinite(a0p[pi][0].number_value) ||
                                                a0p[pi][0].number_value < 0.0) {
                                                return false;
                                            }
                                            if (a0p[pi][0].kind == TokenKind::Percentage) rad_has_pct = true;
                                            ++rad_cnt;
                                            continue;
                                        }
                                        if (token_slice_is_calc(a0p[pi])) {
                                            ++rad_cnt;
                                            continue;
                                        }
                                        return false;
                                    }
                                    constexpr size_t kCircleRadiusCount = 1U;
                                    constexpr size_t kEllipseRadiusCount = 2U;
                                    if (shape_kw == "circle") {
                                        if (rad_cnt > kCircleRadiusCount ||
                                            (rad_cnt == kCircleRadiusCount && rad_has_pct)) {
                                            return false;
                                        }
                                    } else if (shape_kw == "ellipse") {
                                        if (rad_cnt != 0U && rad_cnt != kEllipseRadiusCount) return false;
                                    } else if (rad_cnt == kCircleRadiusCount && rad_has_pct) {
                                        return false;
                                    } else if (rad_cnt > kEllipseRadiusCount) {
                                        return false;
                                    }
                                }
                            }
                            std::string grad_canon;
                            constexpr uint8_t kOpaqueAlpha = 255U;
                            if (!format_gradient_specified_string(
                                    fn_slice, GravityCssColor{0U, 0U, 0U, kOpaqueAlpha}, grad_canon)) {
                                return false;
                            }
                            /* CSS Images 3/4 specified canonicalization: unitless 0 stop -> 0px
                               (linear/radial only), to top/bottom left/right -> to left/right top/bottom,
                               omit default ellipse / farthest-corner in radial-gradient. */
                            auto replace_all_str = [](std::string& dst, std::string_view from, std::string_view to) {
                                size_t p = 0U;
                                while ((p = dst.find(from, p)) != std::string::npos) {
                                    dst.replace(p, from.size(), to);
                                    p += to.size();
                                }
                            };
                            if (is_lin_g) {
                                replace_all_str(grad_canon, "(to top left,", "(to left top,");
                                replace_all_str(grad_canon, "(to top right,", "(to right top,");
                                replace_all_str(grad_canon, "(to bottom left,", "(to left bottom,");
                                replace_all_str(grad_canon, "(to bottom right,", "(to right bottom,");
                            } else if (is_rad_g) {
                                replace_all_str(grad_canon, "(ellipse farthest-corner, ", "(");
                                replace_all_str(grad_canon, "(farthest-corner, ", "(");
                                replace_all_str(grad_canon, "(ellipse, ", "(");
                                replace_all_str(grad_canon, "(ellipse closest-side, ", "(closest-side, ");
                                replace_all_str(grad_canon, "(ellipse closest-corner, ", "(closest-corner, ");
                                replace_all_str(grad_canon, "(ellipse farthest-side, ", "(farthest-side, ");
                                replace_all_str(grad_canon, "(circle farthest-corner, ", "(circle, ");
                                replace_all_str(grad_canon, "(ellipse ", "(");
                                /* Omit 'circle ' before a single explicit radius: circle 10px -> 10px */
                                constexpr std::string_view kCirclePrefix = "(circle ";
                                constexpr std::string_view kCalcPrefix = "calc(";
                                constexpr size_t kCircleWordLen = 7U;
                                const size_t cp = grad_canon.find(kCirclePrefix);
                                if (cp != std::string::npos) {
                                    const size_t after = cp + kCirclePrefix.size();
                                    if (after < grad_canon.size() &&
                                        ((grad_canon[after] >= '0' && grad_canon[after] <= '9') ||
                                         grad_canon[after] == '.' ||
                                         grad_canon.compare(after, kCalcPrefix.size(), kCalcPrefix) == 0)) {
                                        grad_canon.erase(cp + 1U, kCircleWordLen);
                                    }
                                }
                            }
                            if (is_lin_g || is_rad_g) {
                                /* Normalize bare unitless ' 0,' or ' 0)' color stop lengths to ' 0px'
                                   ONLY for linear/radial gradients at top-level gradient paren depth
                                   (never conic-gradient <angle-percentage> nor inside rgb()/color()/calc()). */
                                constexpr size_t kInsertedPxAdvance = 3U;
                                int g_depth = 0;
                                for (size_t ci = 0U; ci < grad_canon.size(); ++ci) {
                                    const char ch = grad_canon[ci];
                                    if (ch == '(') {
                                        ++g_depth;
                                    } else if (ch == ')') {
                                        if (g_depth > 0) --g_depth;
                                    } else if (g_depth == 1 && ch == ' ' && ci + 2U < grad_canon.size() &&
                                               grad_canon[ci + 1U] == '0' &&
                                               (grad_canon[ci + 2U] == ',' || grad_canon[ci + 2U] == ')')) {
                                        grad_canon.insert(ci + 2U, "px");
                                        ci += kInsertedPxAdvance;
                                    }
                                }
                            }
                            flush_plain_segment(ti, true);
                            layer_out.append(grad_canon);
                            used_layer_canon = true;
                            ti = fn_end;
                            seg_start = fn_end;
                            continue;
                        }
                        if (is_cf) {
                            /* CSS Images 4 §4.3: cross-fade( [ <cf-image> ]# ) */
                            constexpr double kCrossFadeMinPct = 0.0;
                            constexpr double kCrossFadeMaxPct = 100.0;
                            const std::vector<Token> c_in(
                                layer.begin() + static_cast<ptrdiff_t>(ti + 1U),
                                layer.begin() + static_cast<ptrdiff_t>(fn_end - 1U));
                            if (has_edge_or_empty_comma(c_in)) return false;
                            const auto c_args = split_tokens_by_comma(c_in);
                            if (c_args.empty()) return false;
                            std::string cf_out = "cross-fade(";
                            for (size_t ai = 0U; ai < c_args.size(); ++ai) {
                                const auto sp = split_tokens_by_space(c_args[ai]);
                                constexpr size_t kMaxCfParts = 2U;
                                if (sp.empty() || sp.size() > kMaxCfParts) return false;
                                std::string pct_s, img_s;
                                for (const auto& pt : sp) {
                                    if (pt.size() == 1U && pt[0].kind == TokenKind::Percentage) {
                                        if (!pct_s.empty()) return false;
                                        if (!std::isfinite(pt[0].number_value) ||
                                            pt[0].number_value < kCrossFadeMinPct ||
                                            pt[0].number_value > kCrossFadeMaxPct) {
                                            return false;
                                        }
                                        pct_s = format_canon_number(pt[0].number_value) + "%";
                                        continue;
                                    }
                                    if (pt.size() == 1U && pt[0].kind == TokenKind::Dimension) return false;
                                    if (token_slice_is_calc(pt)) {
                                        std::string pc;
                                        if (canonicalize_css_math_value(pt, CalcValueDomain::Percentage, true, true, pc)) {
                                            if (!pct_s.empty()) return false;
                                            pct_s = std::move(pc);
                                            continue;
                                        }
                                        return false;
                                    }
                                    if (!img_s.empty()) return false;
                                    std::string col_c;
                                    if (format_specified_css_color(pt, col_c)) {
                                        img_s = std::move(col_c);
                                        continue;
                                    }
                                    std::string im_c;
                                    if ((pt.size() == 1U && pt[0].kind == TokenKind::Url) ||
                                        (pt.size() >= 2U && pt[0].kind == TokenKind::Function)) {
                                        if (validate_css_image_property_tokens("background-image", pt, &im_c, recursion_depth + 1U)) {
                                            img_s = std::move(im_c);
                                            continue;
                                        }
                                    }
                                    return false;
                                }
                                if (img_s.empty()) return false;
                                if (ai > 0U) cf_out.append(", ");
                                cf_out.append(img_s);
                                if (!pct_s.empty()) {
                                    cf_out.push_back(' ');
                                    cf_out.append(pct_s);
                                }
                            }
                            cf_out.push_back(')');
                            flush_plain_segment(ti, true);
                            layer_out.append(cf_out);
                            used_layer_canon = true;
                            ti = fn_end;
                            seg_start = fn_end;
                            continue;
                        }
                        /* WHATWG Compat §3.4: validate -webkit-[repeating-]radial-gradient
                           comma separation and non-negative explicit radii. */
                        const std::vector<Token> g_inner(
                            layer.begin() + static_cast<ptrdiff_t>(ti + 1U),
                            layer.begin() + static_cast<ptrdiff_t>(fn_end - 1U));
                        if (has_edge_or_empty_comma(g_inner)) return false;
                        const auto g_args = split_tokens_by_comma(g_inner);
                        constexpr size_t kMinWebkitGradStops = 2U;
                        if (g_args.size() < kMinWebkitGradStops) return false;
                        auto is_len_pct_tok = [&](const std::vector<Token>& part,
                                                  bool require_nonneg) -> bool {
                            return canonicalize_length_or_pct_tok(
                                part, true, !require_nonneg, false, nullptr);
                        };
                        auto is_pos_arg = [&](const std::vector<Token>& arg) -> bool {
                            const auto parts = split_tokens_by_space(arg);
                            constexpr size_t kMaxPosParts = 4U;
                            if (parts.empty() || parts.size() > kMaxPosParts) return false;
                            for (const auto& p : parts) {
                                if (p.size() == 1U && p[0].kind == TokenKind::Ident) {
                                    const std::string lw = ascii_lower(p[0].text);
                                    if (lw == "left" || lw == "right" || lw == "top" ||
                                        lw == "bottom" || lw == "center") {
                                        continue;
                                    }
                                    return false;
                                }
                                if (!is_len_pct_tok(p, false)) return false;
                            }
                            return true;
                        };
                        auto is_shape_or_radii_arg = [&](const std::vector<Token>& arg) -> bool {
                            const auto parts = split_tokens_by_space(arg);
                            constexpr size_t kRadiiCount = 2U;
                            if (parts.empty() || parts.size() > kRadiiCount) return false;
                            bool saw_shape = false;
                            bool saw_size = false;
                            bool all_shape_size = true;
                            for (const auto& p : parts) {
                                if (p.size() == 1U && p[0].kind == TokenKind::Ident) {
                                    const std::string lw = ascii_lower(p[0].text);
                                    if ((lw == "circle" || lw == "ellipse") && !saw_shape) {
                                        saw_shape = true;
                                        continue;
                                    }
                                    if ((lw == "closest-side" || lw == "closest-corner" ||
                                         lw == "farthest-side" || lw == "farthest-corner" ||
                                         lw == "contain" || lw == "cover") && !saw_size) {
                                        saw_size = true;
                                        continue;
                                    }
                                }
                                all_shape_size = false;
                                break;
                            }
                            if (all_shape_size && (saw_shape || saw_size)) return true;
                            if (parts.size() == kRadiiCount &&
                                is_len_pct_tok(parts[0], true) &&
                                is_len_pct_tok(parts[1], true)) {
                                return true;
                            }
                            return false;
                        };
                        auto is_color_stop_arg = [&](const std::vector<Token>& arg) -> bool {
                            const auto parts = split_tokens_by_space(arg);
                            constexpr size_t kMaxStopParts = 3U;
                            if (parts.empty() || parts.size() > kMaxStopParts) return false;
                            std::string dummy_col;
                            if (!format_specified_css_color(parts[0], dummy_col)) return false;
                            for (size_t si = 1U; si < parts.size(); ++si) {
                                if (!is_len_pct_tok(parts[si], false)) return false;
                            }
                            return true;
                        };
                        size_t stop_idx = 0U;
                        if (stop_idx < g_args.size() && !is_color_stop_arg(g_args[stop_idx])) {
                            if (is_pos_arg(g_args[stop_idx])) {
                                ++stop_idx;
                                if (stop_idx < g_args.size() &&
                                    !is_color_stop_arg(g_args[stop_idx])) {
                                    if (!is_shape_or_radii_arg(g_args[stop_idx])) return false;
                                    ++stop_idx;
                                }
                            } else if (is_shape_or_radii_arg(g_args[stop_idx])) {
                                ++stop_idx;
                            } else {
                                return false;
                            }
                        }
                        if (g_args.size() - stop_idx < kMinWebkitGradStops) return false;
                        for (size_t si = stop_idx; si < g_args.size(); ++si) {
                            if (!is_color_stop_arg(g_args[si])) return false;
                        }
                        ti = fn_end;
                        continue;
                    }
                    ++paren_depth;
                } else if (tk.kind == TokenKind::LeftParen) {
                    ++paren_depth;
                } else if (tk.kind == TokenKind::RightParen && paren_depth > 0U) {
                    --paren_depth;
                }
                ++ti;
            }
            if (used_layer_canon) {
                flush_plain_segment(le, false);
                canon_all.append(layer_out);
                has_custom_canon = true;
            } else {
                canon_all.append(serialize_token_slice(layer, 0U, layer.size()));
            }
        }
        if (!layer_done) {
            size_t lps = 0U;
            size_t lpe = layer.size();
            while (lps < lpe && layer[lps].kind == TokenKind::Whitespace) ++lps;
            while (lpe > lps && layer[lpe - 1U].kind == TokenKind::Whitespace) --lpe;
            if (lps < lpe && layer[lps].kind == TokenKind::Function &&
                ascii_lower(layer[lps].text) == "url" &&
                find_matching_fn_end(layer, lps, lpe) == lpe) {
                const std::vector<Token> u_toks(
                    layer.begin() + static_cast<ptrdiff_t>(lps),
                    layer.begin() + static_cast<ptrdiff_t>(lpe));
                std::string u_canon;
                if (!parse_and_serialize_url_call(u_toks, u_canon)) return false;
                canon_all.resize(canon_layer_start);
                canon_all.append(u_canon);
                has_custom_canon = true;
            } else if (lps < lpe && prop == "background-image") {
                if (lpe - lps == 1U && layer[lps].kind == TokenKind::Ident &&
                    ascii_lower(layer[lps].text) != "none") {
                    return false;
                }
                for (size_t k = lps; k < lpe; ++k) {
                    if (layer[k].kind == TokenKind::String) return false;
                }
            }
        }
    }
    if (has_custom_canon && out_canonical != nullptr) {
        *out_canonical = std::move(canon_all);
    } else {
        set_canon_default();
    }
    return true;
}

bool parse_strict_double_sv(std::string_view sv, double& out_v) noexcept {
    if (sv.empty()) return false;
    std::string tmp(sv);
    char* end = nullptr;
    const double val = std::strtod(tmp.c_str(), &end);
    if (end != tmp.c_str() + tmp.size() || !std::isfinite(val)) return false;
    out_v = val;
    return true;
}

/* CSS Values 4 §10.9.1 + CSS Color 4 §15: sort calc() product operands (number/dim before ident/fn)
   and normalize legacy comma-separated rgb/rgba/hsl/hsla with unresolved calc() to modern space syntax. */
void canonicalize_color_calc_str(std::string& cs) {
    if (cs.find("calc(") == std::string::npos) return;
    /* CSS Values 4 §10.9.1: normalize leading-dot numeric literals (.5 -> 0.5) inside calc(). */
    {
        constexpr size_t kLeadDotReservePad = 8U;
        std::string norm;
        norm.reserve(cs.size() + kLeadDotReservePad);
        for (size_t i = 0U; i < cs.size(); ++i) {
            if (cs[i] == '.' && i + 1U < cs.size() && cs[i + 1U] >= '0' && cs[i + 1U] <= '9') {
                const bool after_digit = (i > 0U && cs[i - 1U] >= '0' && cs[i - 1U] <= '9');
                const bool after_ident = (i > 0U && ((cs[i - 1U] >= 'a' && cs[i - 1U] <= 'z') ||
                                                     (cs[i - 1U] >= 'A' && cs[i - 1U] <= 'Z') ||
                                                     cs[i - 1U] == '_'));
                if (!after_digit && !after_ident) norm.push_back('0');
            }
            norm.push_back(cs[i]);
        }
        cs.swap(norm);
    }
    auto is_lit_factor = [](std::string_view s) noexcept -> bool {
        if (s.empty()) return false;
        size_t i = 0U;
        if (s[i] == '+' || s[i] == '-') ++i;
        if (i >= s.size() || !((s[i] >= '0' && s[i] <= '9') || s[i] == '.')) return false;
        while (i < s.size() && ((s[i] >= '0' && s[i] <= '9') || s[i] == '.')) ++i;
        if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
            ++i;
            if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
            while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
        }
        if (i == s.size()) return true;
        if (s[i] == '%' && i + 1U == s.size()) return true;
        while (i < s.size() && ((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z'))) ++i;
        return i == s.size();
    };
    constexpr size_t kMaxSwapPasses = 8U;
    constexpr size_t kMulOpLen = 3U;
    for (size_t pass = 0U; pass < kMaxSwapPasses; ++pass) {
        bool changed = false;
        size_t pos = 0U;
        while ((pos = cs.find(" * ", pos)) != std::string::npos) {
            size_t ls = pos;
            int pd = 0;
            while (ls > 0U) {
                const char c = cs[ls - 1U];
                if (c == ')') { ++pd; --ls; }
                else if (c == '(') {
                    if (pd > 0) { --pd; --ls; }
                    else break;
                } else if (pd == 0 && (c == ' ' || c == ',' || c == '/')) {
                    break;
                } else {
                    --ls;
                }
            }
            size_t re = pos + kMulOpLen;
            pd = 0;
            while (re < cs.size()) {
                const char c = cs[re];
                if (c == '(') { ++pd; ++re; }
                else if (c == ')') {
                    if (pd > 0) { --pd; ++re; }
                    else break;
                } else if (pd == 0 && (c == ' ' || c == ',' || c == '/')) {
                    break;
                } else {
                    ++re;
                }
            }
            const std::string_view lhs(cs.data() + ls, pos - ls);
            const std::string_view rhs(cs.data() + pos + kMulOpLen, re - (pos + kMulOpLen));
            if (!lhs.empty() && !rhs.empty() && !is_lit_factor(lhs) && is_lit_factor(rhs)) {
                std::string repl;
                repl.reserve(lhs.size() + rhs.size() + kMulOpLen);
                repl.append(rhs);
                repl.append(" * ");
                repl.append(lhs);
                cs.replace(ls, re - ls, repl);
                pos = ls + repl.size();
                changed = true;
            } else {
                pos += kMulOpLen;
            }
        }
        if (!changed) break;
    }
    /* CSS Values 4 §10.10.2: sort additive calc terms with number literals before keyword idents (e.g., calc(0.1 + alpha)). */
    constexpr size_t kAddOpLen = 3U;
    constexpr int kMaxAddSwapPasses = 4;
    for (int pass = 0; pass < kMaxAddSwapPasses; ++pass) {
        bool changed = false;
        size_t pos = 0U;
        while ((pos = cs.find(" + ", pos)) != std::string::npos) {
            size_t ls = pos;
            while (ls > 0U && cs[ls - 1U] != '(' && cs[ls - 1U] != ',' && cs[ls - 1U] != ' ') --ls;
            size_t re = pos + kAddOpLen;
            while (re < cs.size() && cs[re] != ')' && cs[re] != ',' && cs[re] != ' ') ++re;
            const bool lhs_ok = (ls == 0U || cs[ls - 1U] == '(' ||
                                 (ls >= kAddOpLen && std::string_view(cs.data() + ls - kAddOpLen, kAddOpLen) == " + "));
            const bool rhs_ok = (re == cs.size() || cs[re] == ')' ||
                                 (re + kAddOpLen <= cs.size() && std::string_view(cs.data() + re, kAddOpLen) == " + "));
            const std::string_view lhs(cs.data() + ls, pos - ls);
            const std::string_view rhs(cs.data() + pos + kAddOpLen, re - (pos + kAddOpLen));
            if (lhs_ok && rhs_ok && !lhs.empty() && !rhs.empty() && !is_lit_factor(lhs) && is_lit_factor(rhs)) {
                std::string repl;
                repl.reserve(lhs.size() + rhs.size() + kAddOpLen);
                repl.append(rhs);
                repl.append(" + ");
                repl.append(lhs);
                cs.replace(ls, re - ls, repl);
                pos = ls + repl.size();
                changed = true;
            } else {
                pos += kAddOpLen;
            }
        }
        if (!changed) break;
    }
    /* CSS Values 4 §10.9.1: serialize product/quotient children of calc sums wrapped in parens
       when unresolved channel identifiers remain (relative color syntax). */
    if (cs.find("from ") != std::string::npos) {
        constexpr size_t kCalcPrefixLen = 5U;
        constexpr size_t kBinOpLen = 3U;
        size_t scan = 0U;
        while ((scan = cs.find("calc(", scan)) != std::string::npos) {
            const size_t inner_start = scan + kCalcPrefixLen;
            size_t j = inner_start;
            int pd = 1;
            while (j < cs.size() && pd > 0) {
                if (cs[j] == '(') ++pd;
                else if (cs[j] == ')') --pd;
                if (pd > 0) ++j;
            }
            if (pd != 0) break;
            const std::string_view inner(cs.data() + inner_start, j - inner_start);
            struct AddSeg { size_t start; size_t len; char op; };
            std::vector<AddSeg> segs;
            size_t seg_start = 0U;
            int d = 0;
            for (size_t k = 0U; k < inner.size(); ++k) {
                if (inner[k] == '(') ++d;
                else if (inner[k] == ')' && d > 0) --d;
                else if (d == 0 && k + kBinOpLen <= inner.size() &&
                         inner[k] == ' ' && (inner[k + 1U] == '+' || inner[k + 1U] == '-') &&
                         inner[k + 2U] == ' ') {
                    segs.push_back(AddSeg{seg_start, k - seg_start, inner[k + 1U]});
                    seg_start = k + kBinOpLen;
                    k += 2U;
                }
            }
            if (!segs.empty()) {
                segs.push_back(AddSeg{seg_start, inner.size() - seg_start, '\0'});
                bool need_wrap = false;
                auto has_top_mul_div = [](std::string_view sv) noexcept -> bool {
                    int td = 0;
                    for (size_t k = 0U; k + kBinOpLen <= sv.size(); ++k) {
                        if (sv[k] == '(') ++td;
                        else if (sv[k] == ')' && td > 0) --td;
                        else if (td == 0 && sv[k] == ' ' &&
                                 (sv[k + 1U] == '*' || sv[k + 1U] == '/') && sv[k + 2U] == ' ') {
                            return true;
                        }
                    }
                    return false;
                };
                for (const AddSeg& sg : segs) {
                    if (has_top_mul_div(inner.substr(sg.start, sg.len))) {
                        need_wrap = true;
                        break;
                    }
                }
                if (need_wrap) {
                    constexpr size_t kParenPairChars = 2U;
                    std::string rebuilt;
                    rebuilt.reserve(inner.size() + segs.size() * kParenPairChars);
                    for (size_t si = 0U; si < segs.size(); ++si) {
                        const std::string_view term = inner.substr(segs[si].start, segs[si].len);
                        const bool wrap = has_top_mul_div(term);
                        if (wrap) rebuilt.push_back('(');
                        rebuilt.append(term);
                        if (wrap) rebuilt.push_back(')');
                        if (segs[si].op != '\0') {
                            rebuilt.push_back(' ');
                            rebuilt.push_back(segs[si].op);
                            rebuilt.push_back(' ');
                        }
                    }
                    cs.replace(inner_start, inner.size(), rebuilt);
                    scan = inner_start + rebuilt.size() + 1U;
                    continue;
                }
            }
            scan = j + 1U;
        }
    }
    const bool is_rgb = cs.starts_with("rgb(") || cs.starts_with("rgba(");
    const bool is_hsl = cs.starts_with("hsl(") || cs.starts_with("hsla(");
    const bool is_hwb = cs.starts_with("hwb(");
    if ((is_rgb || is_hsl || is_hwb) && cs.back() == ')' && cs.find("from ") == std::string::npos) {
        const size_t lp = cs.find('(');
        const std::string_view inner(cs.data() + lp + 1U, cs.size() - lp - 2U);
        constexpr double kPctScale = 100.0;
        constexpr double kRgbPctScale = 2.55;
        constexpr size_t kMinColorChans = 3U;
        constexpr size_t kMaxColorChans = 4U;
        constexpr size_t kAlphaChanIdx = 3U;
        constexpr size_t kDegSuffixLen = 3U;
        constexpr size_t kLegacyAlphaPrefixLen = 5U;
        constexpr size_t kSlashSepLen = 3U;
        constexpr double kRgbChanMin = 0.0;
        constexpr double kRgbChanMax = 255.0;
        constexpr double kHslChanMin = 0.0;
        constexpr double kAlphaChanMin = 0.0;
        constexpr double kAlphaChanMax = 1.0;
        auto norm_chan = [&](const std::string& p, size_t idx) -> std::string {
            if (p.find("calc(") != std::string::npos) return p;
            if (idx == kAlphaChanIdx) {
                if (!p.empty() && p.back() == '%') {
                    double v = 0.0;
                    if (parse_strict_double_sv(std::string_view(p).substr(0U, p.size() - 1U), v)) {
                        return format_canon_number(std::clamp(v / kPctScale, kAlphaChanMin, kAlphaChanMax));
                    }
                } else {
                    double v = 0.0;
                    if (parse_strict_double_sv(p, v)) {
                        return format_canon_number(std::clamp(v, kAlphaChanMin, kAlphaChanMax));
                    }
                }
            }
            if (is_rgb && idx < kAlphaChanIdx) {
                if (!p.empty() && p.back() == '%') {
                    double v = 0.0;
                    if (parse_strict_double_sv(std::string_view(p).substr(0U, p.size() - 1U), v)) {
                        return format_canon_number(std::clamp(v * kRgbPctScale, kRgbChanMin, kRgbChanMax));
                    }
                } else {
                    double v = 0.0;
                    if (parse_strict_double_sv(p, v)) {
                        return format_canon_number(std::clamp(v, kRgbChanMin, kRgbChanMax));
                    }
                }
            }
            if ((is_hsl || is_hwb) && idx == 0U && p.size() > kDegSuffixLen && p.ends_with("deg")) {
                double v = 0.0;
                if (parse_strict_double_sv(std::string_view(p).substr(0U, p.size() - kDegSuffixLen), v)) {
                    return format_canon_number(v);
                }
            }
            if ((is_hsl || is_hwb) && (idx == 1U || idx == 2U)) {
                /* CSS Color 4 §7/§15: specified hsl() clamps saturation >= 0 (no upper clamp) and keeps lightness unclamped. */
                if (!p.empty() && p.back() == '%') {
                    double v = 0.0;
                    if (parse_strict_double_sv(std::string_view(p).substr(0U, p.size() - 1U), v)) {
                        return format_canon_number((is_hsl && idx == 1U) ? std::max(kHslChanMin, v) : v);
                    }
                } else if (is_hsl) {
                    double v = 0.0;
                    if (parse_strict_double_sv(p, v)) {
                        return format_canon_number((idx == 1U) ? std::max(kHslChanMin, v) : v);
                    }
                }
            }
            return p;
        };
        if (inner.find(',') != std::string_view::npos && !is_hwb) {
            std::vector<std::string> parts;
            int pd = 0;
            size_t st = 0U;
            for (size_t i = 0U; i <= inner.size(); ++i) {
                const char c = (i < inner.size()) ? inner[i] : ',';
                if (c == '(') ++pd;
                else if (c == ')' && pd > 0) --pd;
                else if (c == ',' && pd == 0) {
                    std::string p(inner.substr(st, i - st));
                    while (!p.empty() && p.front() == ' ') p.erase(p.begin());
                    while (!p.empty() && p.back() == ' ') p.pop_back();
                    parts.push_back(std::move(p));
                    st = i + 1U;
                }
            }
            if (parts.size() == kMinColorChans || parts.size() == kMaxColorChans) {
                std::string rebuilt = is_rgb ? "rgb(" : "hsl(";
                rebuilt.append(norm_chan(parts[0], 0U)).push_back(' ');
                rebuilt.append(norm_chan(parts[1], 1U)).push_back(' ');
                rebuilt.append(norm_chan(parts[2], 2U));
                if (parts.size() == kMaxColorChans) {
                    const std::string a = norm_chan(parts[kAlphaChanIdx], kAlphaChanIdx);
                    if (a != "1") {
                        rebuilt.append(" / ").append(a);
                    }
                }
                rebuilt.push_back(')');
                cs = std::move(rebuilt);
            }
        } else {
            const std::string prefix = is_rgb ? "rgb(" : (is_hsl ? "hsl(" : "hwb(");
            if (cs.starts_with("rgba(") || cs.starts_with("hsla(")) {
                cs.replace(0U, kLegacyAlphaPrefixLen, prefix);
            }
            if (cs.find("calc(") != std::string::npos) {
                const size_t lp2 = cs.find('(');
                const std::string_view inn2(cs.data() + lp2 + 1U, cs.size() - lp2 - 2U);
                std::vector<std::string> ch_parts;
                std::string alpha_part;
                bool in_alpha = false;
                int pd = 0;
                size_t st = 0U;
                for (size_t i = 0U; i <= inn2.size(); ++i) {
                    const char c = (i < inn2.size()) ? inn2[i] : ' ';
                    if (c == '(') ++pd;
                    else if (c == ')' && pd > 0) --pd;
                    else if ((c == ' ' || c == '/') && pd == 0) {
                        if (i > st) {
                            std::string tok(inn2.substr(st, i - st));
                            if (in_alpha) alpha_part = std::move(tok);
                            else ch_parts.push_back(std::move(tok));
                        }
                        if (c == '/') in_alpha = true;
                        st = i + 1U;
                    }
                }
                if (ch_parts.size() == kMinColorChans) {
                    std::string rebuilt = prefix;
                    rebuilt.append(norm_chan(ch_parts[0], 0U)).push_back(' ');
                    rebuilt.append(norm_chan(ch_parts[1], 1U)).push_back(' ');
                    rebuilt.append(norm_chan(ch_parts[2], 2U));
                    if (in_alpha && !alpha_part.empty()) {
                        rebuilt.append(" / ").append(norm_chan(alpha_part, kAlphaChanIdx));
                    }
                    rebuilt.push_back(')');
                    cs = std::move(rebuilt);
                }
            } else {
                const size_t sl = cs.find(" / ");
                if (sl != std::string::npos) {
                    const std::string a_str = cs.substr(sl + kSlashSepLen, cs.size() - sl - kSlashSepLen - 1U);
                    if (!a_str.empty() && a_str.back() == '%' && a_str.find("calc(") == std::string::npos) {
                        double v = 0.0;
                        if (parse_strict_double_sv(std::string_view(a_str).substr(0U, a_str.size() - 1U), v)) {
                            cs.replace(sl + kSlashSepLen, a_str.size(), format_canon_number(v / kPctScale));
                        }
                    }
                }
            }
        }
    }
}

bool validate_property_value_tokens(std::string_view raw_prop,
                                    const std::vector<Token>& raw_tokens,
                                    std::string* out_canonical,
                                    size_t recursion_depth = 0U) {
    if (recursion_depth >= static_cast<size_t>(GRAVITY_CSS_MAX_NESTING_DEPTH)) {
        return false;
    }
    const std::string_view prop = resolve_css_property_alias(raw_prop);
    if (prop == "link-parameters" ||
        prop == "cx" || prop == "cy" || prop == "r" || prop == "rx" || prop == "ry" ||
        prop == "d" || prop == "path-length" || prop == "paint-order" ||
        prop == "vector-effect" || prop == "dominant-baseline" || prop == "text-anchor" ||
        prop == "fill" || prop == "stroke" || prop == "fill-opacity" || prop == "stroke-opacity" ||
        prop == "fill-rule" || prop == "stroke-width" ||
        prop == "stroke-linecap" || prop == "stroke-linejoin" || prop == "stroke-miterlimit" ||
        prop == "stroke-dasharray" || prop == "stroke-dashoffset" ||
        prop == "marker" || prop == "marker-start" || prop == "marker-mid" || prop == "marker-end" ||
        prop == "stop-color" || prop == "stop-opacity" || prop == "color-interpolation" ||
        prop == "color-interpolation-filters" || prop == "shape-rendering" ||
        prop == "alignment-baseline" || prop == "baseline-shift" ||
        prop == "flood-color" || prop == "flood-opacity" ||
        prop == "lighting-color" || prop == "pointer-events" ||
        prop == "text-rendering") {
        /* SVG 2 geometry/presentation & CSS Link Parameters properties: accept valid token streams. */
        if (has_bad_css_tokens(raw_tokens)) return false;
        size_t lvs = 0U, lve = raw_tokens.size();
        while (lvs < lve && raw_tokens[lvs].kind == TokenKind::Whitespace) ++lvs;
        while (lve > lvs && raw_tokens[lve - 1U].kind == TokenKind::Whitespace) --lve;
        if (lvs >= lve) return false;
        auto is_svg_css_wide = [](std::string_view lw) -> bool {
            return lw == "initial" || lw == "inherit" || lw == "unset" ||
                   lw == "revert" || lw == "revert-layer";
        };
        if (prop == "vector-effect") {
            /* SVG 2 §3.7 (w3c/svgwg#582): vector-effect accepts only 'none' or 'non-scaling-stroke' (plus CSS-wide keywords). */
            if (lve - lvs != 1U || raw_tokens[lvs].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(raw_tokens[lvs].text);
            if (!is_svg_css_wide(lw) && lw != "none" && lw != "non-scaling-stroke") return false;
            if (out_canonical != nullptr) *out_canonical = lw;
            return true;
        }
        if (prop == "dominant-baseline") {
            /* SVG 2 §11.8: SVG 1.1 values 'use-script', 'no-change', 'reset-size' were removed. */
            if (lve - lvs != 1U || raw_tokens[lvs].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(raw_tokens[lvs].text);
            const bool ok = is_svg_css_wide(lw) || lw == "auto" || lw == "text-bottom" ||
                            lw == "alphabetic" || lw == "ideographic" || lw == "middle" ||
                            lw == "central" || lw == "mathematical" || lw == "hanging" ||
                            lw == "text-top";
            if (!ok) return false;
            if (out_canonical != nullptr) *out_canonical = lw;
            return true;
        }
        if (prop == "fill" || prop == "stroke") {
            /* SVG 2 §13.2 <paint>: none | context-fill | context-stroke | <color> | <url> [none | <color>]? */
            std::vector<Token> ptoks(raw_tokens.begin() + static_cast<ptrdiff_t>(lvs),
                                     raw_tokens.begin() + static_cast<ptrdiff_t>(lve));
            bool has_var_like = false;
            for (const Token& tk : ptoks) {
                if (tk.kind == TokenKind::Function) {
                    const std::string fn = ascii_lower(tk.text);
                    if (fn == "var" || fn == "env" || fn == "attr" || fn == "if") {
                        has_var_like = true;
                        break;
                    }
                }
            }
            if (has_var_like) {
                if (out_canonical != nullptr) *out_canonical = serialize_token_slice_verbatim(raw_tokens, lvs, lve);
                return true;
            }
            const auto pparts = split_tokens_by_space(ptoks);
            if (pparts.empty() || pparts.size() > 2U) return false;
            if (pparts.size() == 1U && pparts[0].size() == 1U && pparts[0][0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(pparts[0][0].text);
                if (is_svg_css_wide(lw) || lw == "none" || lw == "context-fill" ||
                    lw == "context-stroke" || lw == "child") {
                    if (out_canonical != nullptr) *out_canonical = lw;
                    return true;
                }
            }
            auto is_paint_url = [](const std::vector<Token>& t) -> bool {
                if (t.size() == 1U && t[0].kind == TokenKind::Url) return true;
                return t.size() >= 2U && t[0].kind == TokenKind::Function &&
                       ascii_lower(t[0].text) == "url" && t.back().kind == TokenKind::RightParen;
            };
            if (is_paint_url(pparts[0])) {
                std::string u = serialize_token_slice_verbatim(pparts[0], 0U, pparts[0].size());
                if (pparts.size() == 1U) {
                    if (out_canonical != nullptr) *out_canonical = std::move(u);
                    return true;
                }
                if (pparts[1].size() == 1U && pparts[1][0].kind == TokenKind::Ident &&
                    ascii_lower(pparts[1][0].text) == "none") {
                    if (out_canonical != nullptr) *out_canonical = u + " none";
                    return true;
                }
                std::string fc;
                if (!format_specified_css_color(pparts[1], fc)) return false;
                canonicalize_color_calc_str(fc);
                if (out_canonical != nullptr) *out_canonical = u + " " + fc;
                return true;
            }
            if (pparts.size() != 1U) return false;
            std::string cc;
            if (!format_specified_css_color(ptoks, cc)) return false;
            canonicalize_color_calc_str(cc);
            if (out_canonical != nullptr) *out_canonical = std::move(cc);
            return true;
        }
        if (out_canonical != nullptr) {
            *out_canonical = serialize_token_slice_verbatim(raw_tokens, lvs, lve);
        }
        return true;
    }
    if (!is_supported_css_property(prop) || has_bad_css_tokens(raw_tokens)) return false;
    if (prop.starts_with("--")) {
        if (out_canonical != nullptr) *out_canonical = serialize_token_slice_verbatim(raw_tokens, 0U, raw_tokens.size());
        return true;
    }
    /* Trim leading/trailing whitespace & reject !important in property value API */
    size_t vs = 0U, ve = raw_tokens.size();
    while (vs < ve && raw_tokens[vs].kind == TokenKind::Whitespace) ++vs;
    while (ve > vs && raw_tokens[ve - 1U].kind == TokenKind::Whitespace) --ve;
    if (vs >= ve) return false;
    std::vector<Token> toks(raw_tokens.begin() + static_cast<ptrdiff_t>(vs),
                            raw_tokens.begin() + static_cast<ptrdiff_t>(ve));
    auto trim_slice = [](const std::vector<Token>& src) -> std::vector<Token> {
        size_t s = 0U;
        size_t e = src.size();
        while (s < e && src[s].kind == TokenKind::Whitespace) ++s;
        while (e > s && src[e - 1U].kind == TokenKind::Whitespace) --e;
        return std::vector<Token>(src.begin() + static_cast<ptrdiff_t>(s),
                                  src.begin() + static_cast<ptrdiff_t>(e));
    };
    auto split_top_commas = [&](const std::vector<Token>& inner,
                                std::vector<std::vector<Token>>& out_args) -> bool {
        out_args.clear();
        std::vector<Token> cur;
        size_t pd = 0U;
        for (const Token& it : inner) {
            if (it.kind == TokenKind::Function || it.kind == TokenKind::LeftParen ||
                it.kind == TokenKind::LeftSquare || it.kind == TokenKind::LeftCurly) {
                ++pd;
            } else if (it.kind == TokenKind::RightParen || it.kind == TokenKind::RightSquare ||
                       it.kind == TokenKind::RightCurly) {
                if (pd == 0U) return false;
                --pd;
            } else if (pd == 0U && it.kind == TokenKind::Comma) {
                out_args.push_back(trim_slice(cur));
                cur.clear();
                continue;
            }
            cur.push_back(it);
        }
        if (pd != 0U) return false;
        out_args.push_back(trim_slice(cur));
        return true;
    };
    auto random_domain_for_prop = [&](std::string_view p, CalcValueDomain& dom, bool& allow_pct) noexcept {
        allow_pct = false;
        dom = CalcValueDomain::Any;
        if (p == "width" || p == "height" || p == "min-width" || p == "max-width" ||
            p == "min-height" || p == "max-height" || p == "left" || p == "right" ||
            p == "top" || p == "bottom" || p == "font-size" || p == "text-indent" ||
            p == "flex-basis" || p == "gap" || p == "row-gap" || p == "column-gap" ||
            p == "translate" || p == "offset-distance" || p == "shape-margin" ||
            p == "stroke-dasharray" || p == "stroke-dashoffset" || p == "stroke-width" ||
            p == "background-position-x" || p == "background-position-y" ||
            p == "cx" || p == "cy" || p == "rx" || p == "ry" || p == "x" || p == "y" ||
            p.starts_with("scroll-padding-") || p.starts_with("margin-") ||
            p.starts_with("padding-") ||
            (p.starts_with("border-") && p.ends_with("-radius"))) {
            dom = CalcValueDomain::LengthPercentage;
            allow_pct = true;
        } else if (p == "z-index" || p == "order" || p == "math-depth" ||
                   p == "flex-grow" || p == "flex-shrink" || p == "opacity" ||
                   p == "scale" || p == "line-height") {
            dom = CalcValueDomain::Number;
            allow_pct = (p == "scale" || p == "line-height");
        } else if (p == "font-palette" || p == "border-image-slice" ||
                   p == "color" || p == "background-color" || p == "background-image" ||
                   p == "rotate") {
            dom = CalcValueDomain::Any;
            allow_pct = (p != "rotate");
        } else if (p == "transition-delay" || p == "transition-duration" ||
                   p == "animation-delay" || p == "animation-duration") {
            dom = CalcValueDomain::Time;
        }
    };
    auto canonicalize_random_math_arg = [&](const std::vector<Token>& arg,
                                            CalcValueDomain dom,
                                            bool allow_pct,
                                            std::string& out_c,
                                            bool* out_is_const = nullptr,
                                            double* out_val = nullptr) -> bool {
        if (arg.empty()) return false;
        /* If arg is already a single valid math token, check domain directly; else wrap in calc(). */
        std::vector<Token> wrapped;
        wrapped.reserve(arg.size() + 2U);
        wrapped.push_back(Token{TokenKind::Function, "calc", {}, 0.0, false, false, '\0'});
        for (const Token& at : arg) wrapped.push_back(at);
        wrapped.push_back(Token{TokenKind::RightParen, {}, {}, 0.0, false, false, '\0'});
        std::string tmp;
        if (!canonicalize_css_math_value(wrapped, dom, allow_pct, true, tmp, out_is_const, out_val)) {
            return false;
        }
        /* Strip outer calc(...) when simplified to a single literal value inside random(). */
        constexpr std::string_view kCalcPrefix = "calc(";
        if (tmp.size() > kCalcPrefix.size() + 1U &&
            tmp.starts_with(kCalcPrefix) && tmp.back() == ')') {
            const std::string inner_c = tmp.substr(kCalcPrefix.size(), tmp.size() - kCalcPrefix.size() - 1U);
            if (inner_c.find('(') == std::string::npos && inner_c.find(' ') == std::string::npos) {
                out_c = inner_c;
                return true;
            }
        }
        out_c = std::move(tmp);
        return true;
    };
    auto validate_and_canon_random = [&](const std::vector<Token>& r_inner,
                                         std::string_view prop_name,
                                         uint32_t& ua_counter,
                                         std::string& out_r) -> bool {
        std::vector<std::vector<Token>> args;
        if (!split_top_commas(r_inner, args) || args.size() < 2U || args.size() > 4U) return false;
        for (const auto& a : args) {
            if (a.empty()) return false;
        }
        auto is_math_const_ident = [](std::string_view s) noexcept -> bool {
            const std::string lw = ascii_lower(s);
            return lw == "nan" || lw == "infinity" || lw == "-infinity" ||
                   lw == "pi" || lw == "-pi" || lw == "e" || lw == "-e";
        };
        auto is_random_opt_arg = [&](const std::vector<Token>& a) -> bool {
            for (const Token& tk : a) {
                if (tk.kind == TokenKind::Whitespace) continue;
                if (tk.kind == TokenKind::Ident && !is_math_const_ident(tk.text)) return true;
                return false;
            }
            return false;
        };
        const bool has_opt = is_random_opt_arg(args[0]);
        if (has_opt && (args.size() < 3U || args.size() > 4U)) return false;
        if (!has_opt && args.size() > 3U) return false;

        bool is_fixed = false;
        bool fixed_is_literal = false;
        double fixed_val = 0.0;
        std::string opt_canon;
        if (has_opt) {
            const auto& a0 = args[0];
            size_t fi = 0U;
            while (fi < a0.size() && a0[fi].kind == TokenKind::Whitespace) ++fi;
            if (fi >= a0.size()) return false;
            if (a0[fi].kind == TokenKind::Ident && ascii_lower(a0[fi].text) == "fixed") {
                is_fixed = true;
                std::vector<Token> f_toks(a0.begin() + static_cast<ptrdiff_t>(fi + 1U), a0.end());
                f_toks = trim_slice(f_toks);
                if (f_toks.empty()) return false;
                if (f_toks.size() == 1U && f_toks[0].kind == TokenKind::Number) {
                    const double fv = f_toks[0].number_value;
                    if (!std::isfinite(fv) || fv < 0.0 || fv > 1.0) return false;
                    fixed_is_literal = true;
                    fixed_val = fv;
                } else if (f_toks[0].kind == TokenKind::Function &&
                           is_css_math_function_name(ascii_lower(f_toks[0].text))) {
                    std::string fc;
                    bool is_c = false;
                    double fv = 0.0;
                    if (!canonicalize_css_math_value(f_toks, CalcValueDomain::Number, false, true, fc,
                                                     &is_c, &fv)) {
                        return false;
                    }
                    if (is_c && (!std::isfinite(fv) || fv < 0.0 || fv > 1.0)) return false;
                    opt_canon = "fixed " + fc;
                } else if (f_toks[0].kind == TokenKind::Function &&
                           ascii_lower(f_toks[0].text) == "random" &&
                           f_toks.back().kind == TokenKind::RightParen) {
                    opt_canon = "fixed " + serialize_token_slice(f_toks, 0U, f_toks.size());
                } else {
                    return false;
                }
            } else {
                bool has_auto = false;
                bool has_elem = false;
                bool has_prop = false;
                bool has_idx = false;
                bool has_dashed = false;
                bool has_ua = false;
                std::string dashed_ser;
                std::string ua_ser;
                for (const Token& kt : a0) {
                    if (kt.kind == TokenKind::Whitespace) continue;
                    if (kt.kind != TokenKind::Ident) return false;
                    if (kt.text.starts_with("--")) {
                        if (has_dashed) return false;
                        has_dashed = true;
                        std::vector<Token> one{kt};
                        dashed_ser = serialize_token_slice(one, 0U, 1U);
                    } else if (kt.text.starts_with("ua-")) {
                        if (has_ua || has_prop || has_idx) return false;
                        has_ua = true;
                        std::vector<Token> one{kt};
                        ua_ser = serialize_token_slice(one, 0U, 1U);
                    } else {
                        const std::string kw = ascii_lower(kt.text);
                        if (kw == "auto") {
                            if (has_auto) return false;
                            has_auto = true;
                        } else if (kw == "element-scoped") {
                            if (has_elem) return false;
                            has_elem = true;
                        } else if (kw == "property-scoped") {
                            if (has_prop || has_idx || has_ua) return false;
                            has_prop = true;
                        } else if (kw == "property-index-scoped") {
                            if (has_idx || has_prop || has_ua) return false;
                            has_idx = true;
                        } else {
                            return false;
                        }
                    }
                }
                if (has_auto && (has_elem || has_prop || has_idx || has_dashed || has_ua)) {
                    return false;
                }
                if (has_auto) {
                    opt_canon = "element-scoped ua-" + std::string(prop_name) + "-" +
                                std::to_string(++ua_counter);
                } else {
                    if (has_dashed) opt_canon = dashed_ser;
                    if (has_elem) {
                        if (!opt_canon.empty()) opt_canon.push_back(' ');
                        opt_canon.append("element-scoped");
                    }
                    if (has_ua) {
                        if (!opt_canon.empty()) opt_canon.push_back(' ');
                        opt_canon.append(ua_ser);
                    } else if (has_prop) {
                        if (!opt_canon.empty()) opt_canon.push_back(' ');
                        opt_canon.append("ua-");
                        opt_canon.append(prop_name);
                    } else if (has_idx) {
                        if (!opt_canon.empty()) opt_canon.push_back(' ');
                        opt_canon.append("ua-");
                        opt_canon.append(prop_name);
                        opt_canon.push_back('-');
                        opt_canon.append(std::to_string(++ua_counter));
                    }
                }
            }
        } else {
            opt_canon = "element-scoped ua-" + std::string(prop_name) + "-" +
                        std::to_string(++ua_counter);
        }

        const size_t val_i = has_opt ? 1U : 0U;
        const bool has_step = (val_i + 2U < args.size());
        CalcValueDomain dom = CalcValueDomain::Any;
        bool allow_pct = false;
        random_domain_for_prop(prop_name, dom, allow_pct);

        std::string c_min, c_max, c_step;
        bool min_const = false, max_const = false, step_const = false;
        double min_v = 0.0, max_v = 0.0, step_v = 0.0;
        if (!canonicalize_random_math_arg(args[val_i], dom, allow_pct, c_min, &min_const, &min_v) ||
            !canonicalize_random_math_arg(args[val_i + 1U], dom, allow_pct, c_max, &max_const, &max_v) ||
            (has_step && !canonicalize_random_math_arg(args[val_i + 2U], dom, allow_pct, c_step,
                                                       &step_const, &step_v))) {
            return false;
        }
        if (is_fixed && fixed_is_literal && min_const && max_const && (!has_step || step_const)) {
            const auto extract_unit = [](const std::string& s) -> std::string {
                size_t p = s.size();
                while (p > 0U && ((s[p - 1U] >= 'a' && s[p - 1U] <= 'z') || s[p - 1U] == '%')) --p;
                return s.substr(p);
            };
            const std::string u_min = extract_unit(c_min);
            const std::string u_max = extract_unit(c_max);
            const std::string u_step = has_step ? extract_unit(c_step) : u_min;
            if (u_min == u_max && u_min == u_step) {
                double res = min_v;
                if (max_v > min_v) {
                    const double span = max_v - min_v;
                    if (has_step && step_v > 0.0) {
                        const double nsteps = std::floor(span / step_v);
                        double k = std::floor(fixed_val * (nsteps + 1.0));
                        if (k > nsteps) k = nsteps;
                        res = min_v + k * step_v;
                    } else {
                        res = min_v + fixed_val * span;
                    }
                }
                std::vector<Token> res_toks;
                res_toks.push_back(Token{TokenKind::Function, "calc", {}, 0.0, false, false, '\0'});
                if (u_min.empty()) {
                    res_toks.push_back(Token{TokenKind::Number, {}, {}, res, false, false, '\0'});
                } else if (u_min == "%") {
                    res_toks.push_back(Token{TokenKind::Percentage, {}, "%", res, false, false, '\0'});
                } else {
                    res_toks.push_back(Token{TokenKind::Dimension, {}, u_min, res, false, false, '\0'});
                }
                res_toks.push_back(Token{TokenKind::RightParen, {}, {}, 0.0, false, false, '\0'});
                return canonicalize_css_math_value(res_toks, dom, allow_pct, true, out_r);
            }
        }
        out_r = "random(" + opt_canon + ", " + c_min + ", " + c_max;
        if (has_step) {
            out_r.append(", ");
            out_r.append(c_step);
        }
        out_r.push_back(')');
        return true;
    };
    if (contains_var_or_env(toks)) {
        if (!validate_arbitrary_substitution_functions(toks)) return false;
        bool has_non_random_subst = false;
        bool has_random = false;
        for (const Token& tk : toks) {
            if (tk.kind != TokenKind::Function) continue;
            const std::string lf = ascii_lower(tk.text);
            if (lf == "random") has_random = true;
            else if (lf == "var" || lf == "env" || lf == "attr" || lf == "if" ||
                     lf == "inherit" || lf == "ident" || lf == "random-item") {
                has_non_random_subst = true;
            }
        }
        if (has_random && !has_non_random_subst) {
            /* Top-level single random(...) gets full CSS Values 5 validation + canonicalization. */
            if (toks[0].kind == TokenKind::Function && ascii_lower(toks[0].text) == "random" &&
                toks.back().kind == TokenKind::RightParen) {
                size_t j = 1U;
                size_t pd = 1U;
                while (j < toks.size() && pd > 0U) {
                    if (toks[j].kind == TokenKind::Function || toks[j].kind == TokenKind::LeftParen) ++pd;
                    else if (toks[j].kind == TokenKind::RightParen) {
                        --pd;
                        if (pd == 0U) break;
                    }
                    ++j;
                }
                if (j == toks.size() - 1U) {
                    const std::vector<Token> r_inner(toks.begin() + 1U, toks.end() - 1U);
                    uint32_t ua_counter = 0U;
                    std::string r_canon;
                    if (!validate_and_canon_random(r_inner, prop, ua_counter, r_canon)) {
                        return false;
                    }
                    if (out_canonical != nullptr) *out_canonical = std::move(r_canon);
                    return true;
                }
            }
            /* Validate nested random(...) calls too. */
            uint32_t ua_counter = 0U;
            for (size_t i = 0U; i < toks.size(); ++i) {
                if (toks[i].kind != TokenKind::Function || ascii_lower(toks[i].text) != "random") {
                    continue;
                }
                size_t j = i + 1U;
                size_t pd = 1U;
                while (j < toks.size() && pd > 0U) {
                    if (toks[j].kind == TokenKind::Function || toks[j].kind == TokenKind::LeftParen) ++pd;
                    else if (toks[j].kind == TokenKind::RightParen) {
                        --pd;
                        if (pd == 0U) break;
                    }
                    ++j;
                }
                if (pd != 0U) return false;
                const std::vector<Token> r_inner(toks.begin() + static_cast<ptrdiff_t>(i + 1U),
                                                 toks.begin() + static_cast<ptrdiff_t>(j));
                const bool is_color_prop =
                    (prop == "color" || prop == "background-color" || prop == "border-color" ||
                     prop == "fill" || prop == "stroke" || prop == "outline-color");
                if (is_color_prop) continue;
                std::string dummy;
                if (!validate_and_canon_random(r_inner, prop, ua_counter, dummy)) return false;
            }
        }
        if (out_canonical != nullptr) *out_canonical = serialize_token_slice_verbatim(toks, 0U, toks.size());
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
        if (check_single_kw({"none", "contents", "block", "inline", "inline-block", "flex", "inline-flex",
                             "grid", "inline-grid", "grid-lanes", "inline-grid-lanes",
                             "list-item", "table", "inline-table", "run-in",
                             "table-row", "table-cell", "table-header-group", "table-row-group",
                             "table-footer-group", "table-caption", "flow-root",
                             "table-column", "table-column-group",
                             "ruby", "ruby-base", "ruby-text", "ruby-base-container", "ruby-text-container",
                             "math",
                             "-webkit-box", "-webkit-inline-box",
                             "-webkit-flex", "-webkit-inline-flex"})) {
            return true;
        }
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 3U) return false;
        std::string outside, inside;
        bool has_list_item = false;
        for (const auto& pt : parts) {
            if (pt.size() != 1U || pt[0].kind != TokenKind::Ident) return false;
            const std::string w = ascii_lower(pt[0].text);
            if (w == "block" || w == "inline" || w == "run-in") {
                if (!outside.empty()) return false;
                outside = w;
            } else if (w == "flow" || w == "flow-root" || w == "flex" || w == "grid" ||
                       w == "grid-lanes" || w == "table" || w == "ruby" || w == "math") {
                if (!inside.empty()) return false;
                inside = w;
            } else if (w == "list-item") {
                if (has_list_item) return false;
                has_list_item = true;
            } else {
                return false;
            }
        }
        /* CSS Display 3 §2: list-item only combines with flow or flow-root */
        if (has_list_item && !inside.empty() && inside != "flow" && inside != "flow-root") {
            return false;
        }
        const std::string eff_out = outside.empty() ? "block" : outside;
        const std::string eff_in = inside.empty() ? "flow" : inside;
        std::string canon;
        if (!has_list_item) {
            if (eff_out == "block" && eff_in == "flow") canon = "block";
            else if (eff_out == "block" && eff_in == "flow-root") canon = "flow-root";
            else if (eff_out == "block" && (eff_in == "flex" || eff_in == "grid" || eff_in == "grid-lanes" || eff_in == "table")) canon = eff_in;
            else if (eff_out == "block" && eff_in == "ruby") canon = "block ruby";
            else if (eff_out == "block" && eff_in == "math") canon = "block math";
            else if (eff_out == "inline" && eff_in == "flow") canon = "inline";
            else if (eff_out == "inline" && eff_in == "flow-root") canon = "inline-block";
            else if (eff_out == "inline" && (eff_in == "flex" || eff_in == "grid" || eff_in == "table")) canon = "inline-" + eff_in;
            else if (eff_out == "inline" && eff_in == "ruby") canon = "ruby";
            else if (eff_out == "inline" && eff_in == "math") canon = "math";
            else if (eff_out == "run-in" && eff_in == "flow") canon = "run-in";
            else canon = eff_out + " " + eff_in;
        } else {
            if (eff_out == "block" && eff_in == "flow") canon = "list-item";
            else if (eff_out == "block" && eff_in == "flow-root") canon = "flow-root list-item";
            else if (eff_in == "flow") canon = eff_out + " list-item";
            else canon = eff_out + " " + eff_in + " list-item";
        }
        if (out_canonical != nullptr) *out_canonical = std::move(canon);
        return true;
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
    if (prop == "writing-mode") {
        if (check_single_kw({"horizontal-tb", "vertical-rl", "vertical-lr", "sideways-rl", "sideways-lr"})) return true;
        if (toks.size() == 1U && toks[0].kind == TokenKind::Ident) {
            const std::string lw = ascii_lower(toks[0].text);
            if (lw == "lr" || lw == "lr-tb" || lw == "rl" || lw == "rl-tb") {
                if (out_canonical != nullptr) *out_canonical = "horizontal-tb";
                return true;
            }
            if (lw == "tb" || lw == "tb-rl") {
                if (out_canonical != nullptr) *out_canonical = "vertical-rl";
                return true;
            }
        }
        return false;
    }
    if (prop == "resize") {
        return check_single_kw({"none", "both", "horizontal", "vertical", "block", "inline"});
    }
    if (prop == "appearance") {
        return check_single_kw({"none", "auto", "base-select", "textfield", "menulist-button",
                                "button", "checkbox", "listbox", "menulist", "meter",
                                "progress-bar", "push-button", "radio", "searchfield",
                                "slider-horizontal", "square-button", "textarea"});
    }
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
                            if (deg == 0.0) {
                                *out_canonical = "normal";
                            } else {
                                *out_canonical = "oblique " + serialize_token_slice(parts[1], 0U, parts[1].size());
                            }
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
            cctx.percentage_basis_px = -1.0F;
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
    if (prop == "text-align") {
        return check_single_kw({"left", "right", "center", "justify", "justify-all", "start", "end", "match-parent"});
    }
    if (prop == "column-span") return check_single_kw({"none", "all", "auto"});
    if (prop == "column-fill") return check_single_kw({"auto", "balance", "balance-all"});
    if (prop == "column-rule-style") {
        return check_single_kw({"none", "hidden", "dotted", "dashed", "solid",
                                "double", "groove", "ridge", "inset", "outset"});
    }
    if (prop == "column-rule-width") {
        if (check_single_kw({"thin", "medium", "thick"})) return true;
        return canonicalize_length_or_pct_tok(toks, false, false, false, out_canonical);
    }
    if (prop == "column-rule-color") {
        std::string color_canon;
        if (!format_specified_css_color(toks, color_canon)) return false;
        canonicalize_color_calc_str(color_canon);
        if (out_canonical != nullptr) *out_canonical = std::move(color_canon);
        return true;
    }
    if (prop == "column-rule") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 3U) return false;
        bool saw_w = false, saw_s = false, saw_c = false;
        std::string ws, ss, cs;
        for (const auto& pt : parts) {
            std::string tmp;
            if (!saw_s && pt.size() == 1U && pt[0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(pt[0].text);
                if (lw == "none" || lw == "hidden" || lw == "dotted" || lw == "dashed" ||
                    lw == "solid" || lw == "double" || lw == "groove" || lw == "ridge" ||
                    lw == "inset" || lw == "outset") {
                    saw_s = true; ss = lw; continue;
                }
            }
            if (!saw_w && ((pt.size() == 1U && pt[0].kind == TokenKind::Ident &&
                            (ascii_lower(pt[0].text) == "thin" || ascii_lower(pt[0].text) == "medium" ||
                             ascii_lower(pt[0].text) == "thick")) ||
                           canonicalize_length_or_pct_tok(pt, false, false, false, &tmp))) {
                saw_w = true;
                ws = tmp.empty() ? ascii_lower(pt[0].text) : tmp;
                continue;
            }
            if (!saw_c && format_specified_css_color(pt, tmp)) {
                saw_c = true; cs = std::move(tmp); continue;
            }
            return false;
        }
        if (out_canonical != nullptr) {
            std::string r;
            auto add = [&](std::string_view sv) { if (!r.empty()) r.push_back(' '); r.append(sv); };
            if (saw_w) add(ws);
            if (saw_s) add(ss);
            if (saw_c) add(cs);
            *out_canonical = std::move(r);
        }
        return true;
    }
    if (prop == "column-width") {
        if (check_single_kw({"auto"})) return true;
        return canonicalize_length_or_pct_tok(toks, false, false, false, out_canonical);
    }
    if (prop == "content-visibility") return check_single_kw({"visible", "auto", "hidden"});
    if (prop == "font-kerning") return check_single_kw({"auto", "normal", "none"});
    if (prop == "font-optical-sizing") return check_single_kw({"auto", "none"});
    if (prop == "font-synthesis-weight" || prop == "font-synthesis-small-caps" ||
        prop == "font-synthesis-position") {
        return check_single_kw({"auto", "none"});
    }
    if (prop == "font-synthesis-style") return check_single_kw({"auto", "none", "oblique-only"});
    if (prop == "font-variant-caps") {
        return check_single_kw({"normal", "small-caps", "all-small-caps", "petite-caps",
                                "all-petite-caps", "unicase", "titling-caps"});
    }
    if (prop == "font-variant-position") return check_single_kw({"normal", "sub", "super"});
    if (prop == "font-size") {
        if (check_single_kw({"xx-small", "x-small", "small", "medium", "large", "x-large",
                             "xx-large", "xxx-large", "smaller", "larger", "math"})) {
            return true;
        }
        return canonicalize_length_or_pct_tok(toks, true, false, false, out_canonical);
    }
    if (prop == "hyphens") return check_single_kw({"none", "manual", "auto"});
    if (prop == "text-align-last") {
        return check_single_kw({"auto", "start", "end", "left", "right", "center", "justify", "match-parent"});
    }
    if (prop == "text-justify") {
        if (!check_single_kw({"auto", "none", "inter-word", "inter-character", "distribute"})) return false;
        if (out_canonical != nullptr && *out_canonical == "distribute") {
            *out_canonical = "inter-character";
        }
        return true;
    }
    if (prop == "text-orientation") return check_single_kw({"mixed", "upright", "sideways", "sideways-right"});
    if (prop == "math-style") return check_single_kw({"normal", "compact"});
    if (prop == "unicode-bidi") {
        return check_single_kw({"normal", "embed", "isolate", "bidi-override", "isolate-override", "plaintext"});
    }
    if (prop == "text-overflow") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 2U) return false;
        std::string r;
        for (size_t i = 0U; i < parts.size(); ++i) {
            if (parts[i].size() != 1U) return false;
            std::string entry;
            if (parts[i][0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(parts[i][0].text);
                if (lw != "clip" && lw != "ellipsis") return false;
                entry = lw;
            } else if (parts[i][0].kind == TokenKind::String) {
                entry = serialize_token_slice(parts[i], 0U, 1U);
            } else {
                return false;
            }
            if (i > 0U) r.push_back(' ');
            r.append(entry);
        }
        if (out_canonical != nullptr) *out_canonical = std::move(r);
        return true;
    }
    if (prop == "continue") {
        return check_single_kw({"normal", "discard", "collapse", "-webkit-legacy"});
    }
    if (prop == "max-lines") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 2U) return false;
        bool has_auto = false, has_int = false;
        std::string int_s;
        for (const auto& pt : parts) {
            if (pt.size() == 1U && pt[0].kind == TokenKind::Ident && ascii_lower(pt[0].text) == "auto") {
                if (has_auto) return false;
                has_auto = true;
            } else if (pt.size() == 1U && pt[0].kind == TokenKind::Number &&
                       pt[0].number_is_int && std::isfinite(pt[0].number_value) &&
                       pt[0].number_value >= 1.0) {
                if (has_int) return false;
                has_int = true;
                int_s = format_canon_number(pt[0].number_value);
            } else if (token_slice_is_calc(pt)) {
                if (has_int) return false;
                std::string mc;
                bool is_const = false;
                double dv = 0.0;
                if (!canonicalize_css_math_value(pt, CalcValueDomain::Integer, true, true, mc, &is_const, &dv)) {
                    return false;
                }
                has_int = true;
                if (is_const && std::isfinite(dv)) {
                    int_s = format_canon_number(std::max(1.0, std::round(dv)));
                } else {
                    int_s = std::move(mc);
                }
            } else {
                return false;
            }
        }
        if (out_canonical != nullptr) {
            if (has_int && has_auto) *out_canonical = int_s + " auto";
            else if (has_int) *out_canonical = int_s;
            else *out_canonical = "auto";
        }
        return true;
    }
    if (prop == "perspective") {
        if (check_single_kw({"none"})) return true;
        if (raw_prop == "-webkit-perspective" && toks.size() == 1U &&
            toks[0].kind == TokenKind::Number && std::isfinite(toks[0].number_value) &&
            toks[0].number_value >= 0.0) {
            if (out_canonical != nullptr) {
                *out_canonical = format_canon_number(toks[0].number_value) + "px";
            }
            return true;
        }
        return canonicalize_length_or_pct_tok(toks, false, false, false, out_canonical);
    }
    if (prop == "background-attachment") {
        if (has_edge_or_empty_comma(toks)) return false;
        const auto layers = split_tokens_by_comma(toks);
        if (layers.empty()) return false;
        std::string all;
        for (size_t li = 0U; li < layers.size(); ++li) {
            const auto sp = split_tokens_by_space(layers[li]);
            if (sp.size() != 1U || sp[0].size() != 1U || sp[0][0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(sp[0][0].text);
            if (lw != "scroll" && lw != "fixed" && lw != "local") return false;
            if (li > 0U) all.append(", ");
            all.append(lw);
        }
        if (out_canonical != nullptr) *out_canonical = std::move(all);
        return true;
    }
    if (prop == "background-origin") {
        if (has_edge_or_empty_comma(toks)) return false;
        const auto layers = split_tokens_by_comma(toks);
        if (layers.empty()) return false;
        std::string all;
        for (size_t li = 0U; li < layers.size(); ++li) {
            const auto sp = split_tokens_by_space(layers[li]);
            if (sp.size() != 1U || sp[0].size() != 1U || sp[0][0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(sp[0][0].text);
            if (lw != "border-box" && lw != "padding-box" && lw != "content-box") return false;
            if (li > 0U) all.append(", ");
            all.append(lw);
        }
        if (out_canonical != nullptr) *out_canonical = std::move(all);
        return true;
    }
    if (prop == "background-repeat") {
        if (has_edge_or_empty_comma(toks)) return false;
        const auto layers = split_tokens_by_comma(toks);
        if (layers.empty()) return false;
        std::string all;
        for (size_t li = 0U; li < layers.size(); ++li) {
            const auto sp = split_tokens_by_space(layers[li]);
            if (sp.empty() || sp.size() > 2U) return false;
            std::string layer_c;
            if (sp.size() == 1U) {
                if (sp[0].size() != 1U || sp[0][0].kind != TokenKind::Ident) return false;
                const std::string lw = ascii_lower(sp[0][0].text);
                if (lw != "repeat-x" && lw != "repeat-y" && lw != "repeat" &&
                    lw != "space" && lw != "round" && lw != "no-repeat") return false;
                layer_c = lw;
            } else {
                if (sp[0].size() != 1U || sp[0][0].kind != TokenKind::Ident ||
                    sp[1].size() != 1U || sp[1][0].kind != TokenKind::Ident) return false;
                const std::string a = ascii_lower(sp[0][0].text);
                const std::string b = ascii_lower(sp[1][0].text);
                auto ok_r = [](std::string_view w) noexcept {
                    return w == "repeat" || w == "space" || w == "round" || w == "no-repeat";
                };
                if (!ok_r(a) || !ok_r(b)) return false;
                if (a == b) layer_c = a;
                else if (a == "repeat" && b == "no-repeat") layer_c = "repeat-x";
                else if (a == "no-repeat" && b == "repeat") layer_c = "repeat-y";
                else layer_c = a + " " + b;
            }
            if (li > 0U) all.append(", ");
            all.append(layer_c);
        }
        if (out_canonical != nullptr) *out_canonical = std::move(all);
        return true;
    }
    if (prop == "background-size") {
        if (has_edge_or_empty_comma(toks)) return false;
        const auto layers = split_tokens_by_comma(toks);
        if (layers.empty()) return false;
        std::string all;
        for (size_t li = 0U; li < layers.size(); ++li) {
            const auto sp = split_tokens_by_space(layers[li]);
            if (sp.empty() || sp.size() > 2U) return false;
            std::string layer_c;
            if (sp.size() == 1U && sp[0].size() == 1U && sp[0][0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(sp[0][0].text);
                if (lw != "cover" && lw != "contain" && lw != "auto") return false;
                layer_c = lw;
            } else {
                std::vector<std::string> vals;
                for (const auto& pt : sp) {
                    if (pt.size() == 1U && pt[0].kind == TokenKind::Ident &&
                        ascii_lower(pt[0].text) == "auto") {
                        vals.emplace_back("auto");
                    } else {
                        std::string vc;
                        if (!canonicalize_length_or_pct_tok(pt, true, false, false, &vc)) return false;
                        vals.push_back(std::move(vc));
                    }
                }
                if (vals.size() == 1U) {
                    layer_c = vals[0] + " auto";
                } else if (vals[0] == "auto" && vals[1] == "auto") {
                    layer_c = "auto";
                } else {
                    layer_c = vals[0] + " " + vals[1];
                }
            }
            if (li > 0U) all.append(", ");
            all.append(layer_c);
        }
        if (out_canonical != nullptr) *out_canonical = std::move(all);
        return true;
    }
    if (prop == "column-wrap") return check_single_kw({"nowrap", "wrap"});
    if (prop == "image-orientation") return check_single_kw({"from-image", "none"});
    if (prop == "image-rendering") return check_single_kw({"auto", "smooth", "high-quality", "crisp-edges", "pixelated"});
    if (prop == "text-transform") {
        if (check_single_kw({"none", "math-auto"})) return true;
        constexpr size_t kMaxTextTransformParts = 3U;
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > kMaxTextTransformParts) return false;
        std::string case_kw;
        bool full_w = false, full_kana = false;
        for (const auto& pt : parts) {
            if (pt.size() != 1U || pt[0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(pt[0].text);
            if ((lw == "capitalize" || lw == "uppercase" || lw == "lowercase") && case_kw.empty()) {
                case_kw = lw;
            } else if (lw == "full-width" && !full_w) {
                full_w = true;
            } else if (lw == "full-size-kana" && !full_kana) {
                full_kana = true;
            } else {
                return false;
            }
        }
        if (out_canonical != nullptr) {
            std::string res;
            auto add = [&](std::string_view sv) { if (!res.empty()) res.push_back(' '); res.append(sv); };
            if (!case_kw.empty()) add(case_kw);
            if (full_w) add("full-width");
            if (full_kana) add("full-size-kana");
            *out_canonical = std::move(res);
        }
        return true;
    }
    if (prop == "perspective-origin") {
        CssPositionValue pv{};
        return parse_css_position_tokens_impl(toks, pv, out_canonical);
    }
    if (prop == "white-space") {
        std::string canon;
        if (!canonicalize_css_white_space_tokens(toks, canon)) return false;
        if (out_canonical != nullptr) *out_canonical = std::move(canon);
        return true;
    }
    if (prop == "overflow-x" || prop == "overflow-y" ||
        prop == "overflow-block" || prop == "overflow-inline") {
        return check_single_kw({"visible", "hidden", "clip", "scroll", "auto"});
    }
    if (prop == "scrollbar-gutter") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.size() == 1U && parts[0].size() == 1U && parts[0][0].kind == TokenKind::Ident) {
            const std::string kw = ascii_lower(parts[0][0].text);
            if (kw == "auto" || kw == "stable") {
                if (out_canonical != nullptr) *out_canonical = kw;
                return true;
            }
        }
        if (parts.size() == 2U && parts[0].size() == 1U && parts[0][0].kind == TokenKind::Ident &&
            parts[1].size() == 1U && parts[1][0].kind == TokenKind::Ident) {
            const std::string a = ascii_lower(parts[0][0].text);
            const std::string b = ascii_lower(parts[1][0].text);
            if ((a == "stable" && b == "both-edges") || (a == "both-edges" && b == "stable")) {
                if (out_canonical != nullptr) *out_canonical = "stable both-edges";
                return true;
            }
        }
        return false;
    }
    if (prop == "overflow") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 2U) return false;
        std::string a, b;
        for (size_t i = 0U; i < parts.size(); ++i) {
            if (parts[i].size() != 1U || parts[i][0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(parts[i][0].text);
            if (lw != "visible" && lw != "hidden" && lw != "clip" && lw != "scroll" && lw != "auto") return false;
            if (i == 0U) a = lw; else b = lw;
        }
        if (out_canonical != nullptr) *out_canonical = (b.empty() || a == b) ? a : (a + " " + b);
        return true;
    }
    if (prop == "flex-wrap") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 2U) return false;
        bool has_nowrap = false;
        bool has_wrap = false;
        bool has_wrap_rev = false;
        bool has_balance = false;
        for (const auto& part : parts) {
            if (part.size() != 1U || part[0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(part[0].text);
            if (lw == "nowrap" && !has_nowrap && !has_wrap && !has_wrap_rev && !has_balance) {
                has_nowrap = true;
            } else if (lw == "wrap" && !has_nowrap && !has_wrap && !has_wrap_rev) {
                has_wrap = true;
            } else if (lw == "wrap-reverse" && !has_nowrap && !has_wrap && !has_wrap_rev) {
                has_wrap_rev = true;
            } else if (lw == "balance" && !has_nowrap && !has_balance) {
                has_balance = true;
            } else {
                return false;
            }
        }
        if (out_canonical != nullptr) {
            if (has_nowrap) *out_canonical = "nowrap";
            else if (has_wrap_rev && has_balance) *out_canonical = "wrap-reverse balance";
            else if (has_balance) *out_canonical = "balance";
            else if (has_wrap_rev) *out_canonical = "wrap-reverse";
            else *out_canonical = "wrap";
        }
        return true;
    }
    if (prop == "flex-flow") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 3U) return false;
        std::string dir;
        bool has_nowrap = false;
        bool has_wrap = false;
        bool has_wrap_rev = false;
        bool has_balance = false;
        for (size_t i = 0U; i < parts.size(); ++i) {
            const auto& part = parts[i];
            if (part.size() != 1U || part[0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(part[0].text);
            if ((lw == "row" || lw == "row-reverse" || lw == "column" || lw == "column-reverse") &&
                dir.empty()) {
                if (i != 0U && i + 1U != parts.size()) return false;
                dir = lw;
            } else if (lw == "nowrap" && !has_nowrap && !has_wrap && !has_wrap_rev && !has_balance) {
                has_nowrap = true;
            } else if (lw == "wrap" && !has_nowrap && !has_wrap && !has_wrap_rev) {
                has_wrap = true;
            } else if (lw == "wrap-reverse" && !has_nowrap && !has_wrap && !has_wrap_rev) {
                has_wrap_rev = true;
            } else if (lw == "balance" && !has_nowrap && !has_balance) {
                has_balance = true;
            } else {
                return false;
            }
        }
        if (out_canonical != nullptr) {
            std::string wrap_str;
            if (has_wrap_rev && has_balance) wrap_str = "wrap-reverse balance";
            else if (has_balance) wrap_str = "balance";
            else if (has_wrap_rev) wrap_str = "wrap-reverse";
            else if (has_wrap) wrap_str = "wrap";

            const bool non_default_dir = (!dir.empty() && dir != "row");
            if (wrap_str.empty()) {
                *out_canonical = non_default_dir ? dir : std::string("row");
            } else if (non_default_dir) {
                *out_canonical = dir + " " + wrap_str;
            } else {
                *out_canonical = wrap_str;
            }
        }
        return true;
    }
    if (prop == "flex") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 3U) return false;
        if (parts.size() == 1U && parts[0].size() == 1U && parts[0][0].kind == TokenKind::Ident &&
            ascii_lower(parts[0][0].text) == "none") {
            if (out_canonical != nullptr) *out_canonical = "0 0 auto";
            return true;
        }
        std::string g_str = "1";
        std::string s_str = "1";
        std::string b_str = "0%";
        if (parts.size() == 1U) {
            if (validate_flex_number_group(parts[0], &g_str)) {
                b_str = "0%";
            } else if (validate_flex_basis_group(parts[0], false, &b_str)) {
                g_str = "1";
                s_str = "1";
            } else {
                return false;
            }
        } else if (parts.size() == 2U) {
            if (validate_flex_number_group(parts[0], &g_str)) {
                if (validate_flex_number_group(parts[1], &s_str)) {
                    b_str = "0%";
                } else if (validate_flex_basis_group(parts[1], true, &b_str)) {
                    s_str = "1";
                } else {
                    return false;
                }
            } else if (validate_flex_basis_group(parts[0], false, &b_str) &&
                       validate_flex_number_group(parts[1], &g_str)) {
                s_str = "1";
            } else {
                return false;
            }
        } else {
            if (validate_flex_number_group(parts[0], &g_str) &&
                validate_flex_number_group(parts[1], &s_str) &&
                validate_flex_basis_group(parts[2], true, &b_str)) {
                /* grow shrink basis */
            } else if (validate_flex_basis_group(parts[0], false, &b_str) &&
                       validate_flex_number_group(parts[1], &g_str) &&
                       validate_flex_number_group(parts[2], &s_str)) {
                /* basis grow shrink */
            } else {
                return false;
            }
        }
        if (out_canonical != nullptr) {
            *out_canonical = g_str + " " + s_str + " " + b_str;
        }
        return true;
    }
    if (prop == "flex-grow" || prop == "flex-shrink") {
        return validate_flex_number_group(toks, out_canonical);
    }
    if (prop == "flex-basis") {
        return validate_flex_basis_group(toks, true, out_canonical);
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
    if (prop == "opacity" || prop == "fill-opacity") {
        if (toks.size() == 1U && toks[0].kind == TokenKind::Number) {
            if (out_canonical != nullptr) *out_canonical = format_canon_number(toks[0].number_value);
            return true;
        }
        if (toks.size() == 1U && toks[0].kind == TokenKind::Percentage) {
            if (out_canonical != nullptr) {
                *out_canonical = format_canon_number(toks[0].number_value / kPercentToUnitDivisor);
            }
            return true;
        }
        if (validate_scalar_or_math(toks, false, out_canonical, true)) return true;
        std::string tmp_canon;
        if (!canonicalize_css_math_value(toks, CalcValueDomain::Percentage, true, true, tmp_canon)) {
            return false;
        }
        if (out_canonical != nullptr) *out_canonical = std::move(tmp_canon);
        return true;
    }
    if (prop == "scale") {
        if (check_single_kw({"none"})) return true;
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 3U) return false;
        std::vector<std::string> vals;
        vals.reserve(parts.size());
        for (size_t i = 0U; i < parts.size(); ++i) {
            const auto& p = parts[i];
            std::string item_c;
            if (p.size() == 1U && p[0].kind == TokenKind::Number) {
                item_c = format_canon_number(p[0].number_value);
            } else if (p.size() == 1U && p[0].kind == TokenKind::Percentage) {
                item_c = format_canon_number(p[0].number_value / kPercentToUnitDivisor);
            } else if (!validate_scalar_or_math(p, false, &item_c, false)) {
                if (!token_slice_is_calc(p) ||
                    !canonicalize_css_math_value(p, CalcValueDomain::Percentage, true, true, item_c)) {
                    return false;
                }
            }
            vals.push_back(std::move(item_c));
        }
        constexpr size_t kScaleAxisCount = 3U;
        if (vals.size() == kScaleAxisCount && vals[2] == "1") vals.pop_back();
        if (vals.size() == 2U && vals[0] == vals[1]) vals.pop_back();
        if (out_canonical != nullptr) {
            std::string canon;
            for (size_t i = 0U; i < vals.size(); ++i) {
                if (i > 0U) canon.push_back(' ');
                canon.append(vals[i]);
            }
            *out_canonical = std::move(canon);
        }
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
                if (!std::isfinite(p[0].number_value)) return false;
                const std::string u = ascii_lower(p[0].unit);
                if (u == "deg" || u == "rad" || u == "grad" || u == "turn") {
                    out_c = format_canon_number(p[0].number_value) + u;
                    return true;
                }
                return false;
            }
            if (p.size() == 1U && p[0].kind == TokenKind::Number && p[0].number_value == 0.0) {
                out_c = "0deg";
                return true;
            }
            return validate_scalar_or_math(p, true, &out_c);
        };
        auto check_num_part = [&](const std::vector<Token>& p, std::string& out_c, double& out_v, bool& is_lit) -> bool {
            is_lit = false;
            if (p.size() == 1U && p[0].kind == TokenKind::Number) {
                if (!std::isfinite(p[0].number_value)) return false;
                out_v = p[0].number_value;
                out_c = format_canon_number(out_v);
                is_lit = true;
                return true;
            }
            return validate_scalar_or_math(p, false, &out_c);
        };
        std::string ang_c;
        if (parts.size() == 1U) {
            if (!check_angle_part(parts[0], ang_c)) return false;
            if (out_canonical != nullptr) *out_canonical = std::move(ang_c);
            return true;
        }
        if (parts.size() == 2U) {
            std::string ax;
            if (is_axis_kw(parts[0]) && check_angle_part(parts[1], ang_c)) {
                ax = ascii_lower(parts[0][0].text);
            } else if (check_angle_part(parts[0], ang_c) && is_axis_kw(parts[1])) {
                ax = ascii_lower(parts[1][0].text);
            } else {
                return false;
            }
            if (out_canonical != nullptr) {
                *out_canonical = (ax == "z") ? ang_c : (ax + " " + ang_c);
            }
            return true;
        }
        constexpr size_t kRotateAxisVecDim = 3U;
        constexpr size_t kRotateAngleLastIdx = 3U;
        constexpr size_t kRotateVecTotalParts = 4U;
        if (parts.size() == kRotateVecTotalParts) {
            std::array<std::string, kRotateAxisVecDim> nc{};
            std::array<double, kRotateAxisVecDim> nv{0.0, 0.0, 0.0};
            bool all_lit = true;
            auto try_rotate_vec = [&](size_t ang_idx, size_t num_start) -> bool {
                std::string candidate_ang;
                if (!check_angle_part(parts[ang_idx], candidate_ang)) return false;
                std::array<std::string, kRotateAxisVecDim> cand_nc{};
                std::array<double, kRotateAxisVecDim> cand_nv{0.0, 0.0, 0.0};
                bool cand_lit = true;
                for (size_t i = 0U; i < kRotateAxisVecDim; ++i) {
                    bool lit = false;
                    if (!check_num_part(parts[num_start + i], cand_nc[i], cand_nv[i], lit)) return false;
                    cand_lit = cand_lit && lit;
                }
                ang_c = std::move(candidate_ang);
                nc = std::move(cand_nc);
                nv = cand_nv;
                all_lit = cand_lit;
                return true;
            };
            if (!try_rotate_vec(kRotateAngleLastIdx, 0U) && !try_rotate_vec(0U, 1U)) {
                return false;
            }
            if (out_canonical != nullptr) {
                auto negate_angle_str = [](const std::string& s) -> std::string {
                    if (s.empty()) return s;
                    if (s[0] == '-') return s.substr(1U);
                    if (s == "0deg" || s == "0rad" || s == "0grad" || s == "0turn") return s;
                    return "-" + s;
                };
                if (all_lit && nv[0] != 0.0 && nv[1] == 0.0 && nv[2] == 0.0) {
                    *out_canonical = "x " + (nv[0] > 0.0 ? ang_c : negate_angle_str(ang_c));
                } else if (all_lit && nv[0] == 0.0 && nv[1] != 0.0 && nv[2] == 0.0) {
                    *out_canonical = "y " + (nv[1] > 0.0 ? ang_c : negate_angle_str(ang_c));
                } else if (all_lit && nv[0] == 0.0 && nv[1] == 0.0 && nv[2] != 0.0) {
                    *out_canonical = (nv[2] > 0.0 ? ang_c : negate_angle_str(ang_c));
                } else {
                    *out_canonical = nc[0] + " " + nc[1] + " " + nc[2] + " " + ang_c;
                }
            }
            return true;
        }
        return false;
    }
    if (prop == "transform") {
        if (check_single_kw({"none"})) return true;
        /* CSS Transforms 2 §11: normalize scale*(%) -> number and rotate/skew*(0) -> 0deg
           before invoking the transform matrix parser. Top-level bare idents (e.g. 'none'
           mixed with functions) are invalid per CSS Transforms 1 §2. */
        constexpr double kScalePctToNumber = 0.01;
        constexpr size_t kRotate3dAngleArgIdx = 3U;
        std::vector<Token> norm_toks = toks;
        int depth = 0;
        size_t arg_idx = 0U;
        std::string cur_fn;
        for (Token& tk : norm_toks) {
            if (depth == 0 && tk.kind == TokenKind::Ident) return false;
            if (tk.kind == TokenKind::Function) {
                if (depth == 0) {
                    cur_fn = ascii_lower(tk.text);
                    arg_idx = 0U;
                }
                ++depth;
            } else if (tk.kind == TokenKind::LeftParen) {
                ++depth;
            } else if (tk.kind == TokenKind::RightParen) {
                if (depth > 0) --depth;
                if (depth == 0) {
                    cur_fn.clear();
                    arg_idx = 0U;
                }
            } else if (depth == 1 && tk.kind == TokenKind::Comma) {
                ++arg_idx;
            } else if (depth == 1 && tk.kind == TokenKind::Percentage &&
                       (cur_fn == "scale" || cur_fn == "scalex" || cur_fn == "scaley" ||
                        cur_fn == "scalez" || cur_fn == "scale3d")) {
                tk.kind = TokenKind::Number;
                tk.number_value *= kScalePctToNumber;
                tk.unit.clear();
                tk.text = format_canon_number(tk.number_value);
            } else if (depth == 1 && tk.kind == TokenKind::Number &&
                       cur_fn == "perspective" && raw_prop == "-webkit-transform" &&
                       std::isfinite(tk.number_value) && tk.number_value >= 0.0) {
                tk.kind = TokenKind::Dimension;
                tk.unit = "px";
                tk.text = format_canon_number(tk.number_value);
            } else if (depth == 1 && tk.kind == TokenKind::Number && tk.number_value == 0.0 &&
                       (cur_fn == "rotate" || cur_fn == "rotatex" || cur_fn == "rotatey" ||
                        cur_fn == "rotatez" || cur_fn == "skew" || cur_fn == "skewx" ||
                        cur_fn == "skewy" ||
                        (cur_fn == "rotate3d" && arg_idx == kRotate3dAngleArgIdx))) {
                tk.kind = TokenKind::Dimension;
                tk.unit = "deg";
                tk.text = "0";
            }
        }
        GravityCssTransform2D xf2{};
        GravityCssTransform3D xf3{};
        if (!parse_transform_ex_from_tokens(
                norm_toks, static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX), xf2, xf3, nullptr)) {
            return false;
        }
        if (out_canonical != nullptr) *out_canonical = canonicalize_transform_str(norm_toks);
        return true;
    }
    if (prop == "aspect-ratio") {
        float dummy_ratio = 0.0F;
        if (!parse_aspect_ratio_tokens(toks, dummy_ratio)) return false;
        if (out_canonical != nullptr) {
            bool has_auto = false, has_slash = false;
            std::vector<std::string> nums;
            for (const Token& t : toks) {
                if (t.kind == TokenKind::Whitespace || t.kind == TokenKind::Eof) continue;
                if (t.kind == TokenKind::Ident && ascii_lower(t.text) == "auto") { has_auto = true; continue; }
                if (t.kind == TokenKind::Delim && t.delim == '/') { has_slash = true; continue; }
                if (t.kind == TokenKind::Number) { nums.push_back(format_canon_number(t.number_value)); continue; }
                set_canon_default();
                return true;
            }
            if (nums.empty() && has_auto) {
                *out_canonical = "auto";
            } else if (nums.size() == 1U && !has_slash) {
                *out_canonical = (has_auto ? "auto " : "") + nums[0] + " / 1";
            } else if (nums.size() == 2U && has_slash) {
                *out_canonical = (has_auto ? "auto " : "") + nums[0] + " / " + nums[1];
            } else {
                set_canon_default();
            }
        }
        return true;
    }
    if (prop == "align-items" || prop == "justify-items" || prop == "align-self" || prop == "justify-self") {
        const bool allow_auto = (prop == "align-self" || prop == "justify-self");
        const bool allow_lr = (prop == "justify-items" || prop == "justify-self");
        const bool allow_legacy = (prop == "justify-items");
        return validate_align_clause(toks, false, allow_auto, allow_lr, true, allow_legacy, out_canonical);
    }
    if (prop == "align-content" || prop == "justify-content") {
        const bool is_justify = (prop == "justify-content");
        return validate_align_clause(toks, true, false, is_justify, !is_justify, false, out_canonical);
    }
    if (prop == "place-self" || prop == "place-items" || prop == "place-content") {
        const bool is_content = (prop == "place-content");
        const bool allow_auto = (prop == "place-self");
        std::vector<std::string> idents;
        for (const Token& t : toks) {
            if (t.kind == TokenKind::Whitespace) continue;
            if (t.kind != TokenKind::Ident) return false;
            idents.push_back(ascii_lower(t.text));
        }
        if (idents.empty() || idents.size() > 4U) return false;
        auto split_clause = [&](size_t& idx, bool is_second, std::string& out_cl) -> bool {
            if (idx >= idents.size()) return false;
            const bool allow_lr = is_second;
            const bool allow_bl = (!is_content || !is_second);
            const bool allow_leg = (prop == "place-items" && is_second);
            if (idx + 1U < idents.size()) {
                const std::vector<Token> pair_toks{
                    Token{TokenKind::Ident, idents[idx], {}, 0.0, false, false, '\0'},
                    Token{TokenKind::Ident, idents[idx + 1U], {}, 0.0, false, false, '\0'}};
                if (validate_align_clause(pair_toks, is_content, allow_auto, allow_lr, allow_bl, allow_leg, &out_cl)) {
                    idx += 2U;
                    return true;
                }
            }
            const std::vector<Token> single_tok{Token{TokenKind::Ident, idents[idx], {}, 0.0, false, false, '\0'}};
            if (!validate_align_clause(single_tok, is_content, allow_auto, allow_lr, allow_bl, allow_leg, &out_cl)) {
                return false;
            }
            idx += 1U;
            return true;
        };
        size_t idx = 0U;
        std::string c1, c2;
        if (!split_clause(idx, false, c1)) return false;
        if (idx < idents.size()) {
            if (!split_clause(idx, true, c2) || idx != idents.size()) return false;
        }
        if (out_canonical != nullptr) {
            if (c2.empty()) {
                if (is_content && (c1 == "baseline" || c1 == "last baseline")) {
                    *out_canonical = c1 + " start";
                } else {
                    *out_canonical = c1;
                }
            } else if (c1 == c2) {
                *out_canonical = c1;
            } else {
                *out_canonical = c1 + " " + c2;
            }
        }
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
        std::string canon;
        for (const auto& g : groups) {
            std::string gc;
            if (!validate_grid_track_item(g, true, out_canonical ? &gc : nullptr)) return false;
            if (out_canonical != nullptr) {
                if (!canon.empty()) canon.push_back(' ');
                canon.append(gc);
            }
        }
        if (out_canonical != nullptr) *out_canonical = std::move(canon);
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
        std::string canon_out = is_subgrid ? "subgrid" : "";
        auto append_brackets_canon = [&](const std::vector<Token>& br) {
            if (out_canonical == nullptr) return;
            std::string names;
            for (size_t k = 1U; k + 1U < br.size(); ++k) {
                if (br[k].kind == TokenKind::Ident) {
                    if (!names.empty()) names.push_back(' ');
                    names.append(br[k].text);
                }
            }
            if (!is_subgrid && names.empty()) return;
            if (!canon_out.empty()) canon_out.push_back(' ');
            canon_out.push_back('[');
            canon_out.append(names);
            canon_out.push_back(']');
        };
        auto is_valid_grid_line_name = [](std::string_view name) noexcept -> bool {
            const std::string lw = ascii_lower(name);
            return lw != "span" && lw != "auto" && lw != "default" && lw != "initial" &&
                   lw != "inherit" && lw != "unset" && lw != "revert" &&
                   lw != "revert-layer" && lw != "revert-rule";
        };
        for (size_t i = start_i; i < groups.size(); ++i) {
            const auto& g = groups[i];
            if (g.empty()) return false;
            if (g[0].kind == TokenKind::LeftSquare && g.back().kind == TokenKind::RightSquare) {
                for (size_t k = 1U; k + 1U < g.size(); ++k) {
                    if (g[k].kind == TokenKind::Whitespace) continue;
                    if (g[k].kind != TokenKind::Ident || !is_valid_grid_line_name(g[k].text)) {
                        return false;
                    }
                }
                append_brackets_canon(g);
                continue;
            }
            if (!is_subgrid && g[0].kind == TokenKind::Function &&
                ascii_lower(g[0].text) == "repeat" && g.back().kind == TokenKind::RightParen) {
                if (g.size() < 4U) return false;
                size_t comma = 1U;
                while (comma + 1U < g.size() && g[comma].kind != TokenKind::Comma) ++comma;
                if (comma + 1U >= g.size() || g[comma].kind != TokenKind::Comma) return false;
                bool rep_ok = false;
                std::string rep_head_c;
                for (size_t k = 1U; k < comma; ++k) {
                    if (g[k].kind == TokenKind::Whitespace) continue;
                    if (rep_ok) return false;
                    if (g[k].kind == TokenKind::Number && g[k].number_is_int && g[k].number_value >= 1.0) {
                        rep_head_c = serialize_token_slice(g, k, k + 1U);
                        rep_ok = true;
                    } else if (g[k].kind == TokenKind::Ident) {
                        const std::string rk = ascii_lower(g[k].text);
                        if (rk == "auto-fill" || rk == "auto-fit") {
                            rep_head_c = rk;
                            rep_ok = true;
                        } else {
                            return false;
                        }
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
                        if (!validate_scalar_or_math(fn_toks, false, out_canonical ? &rep_head_c : nullptr)) {
                            return false;
                        }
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
                std::string rep_body_c;
                for (const auto& rg : rep_groups) {
                    if (rg.empty()) return false;
                    if (rg[0].kind == TokenKind::LeftSquare && rg.back().kind == TokenKind::RightSquare) {
                        std::string bnames;
                        for (size_t k = 1U; k + 1U < rg.size(); ++k) {
                            if (rg[k].kind == TokenKind::Ident) {
                                if (!is_valid_grid_line_name(rg[k].text)) return false;
                                if (!bnames.empty()) bnames.push_back(' ');
                                bnames.append(rg[k].text);
                            } else if (rg[k].kind != TokenKind::Whitespace) {
                                return false;
                            }
                        }
                        if (out_canonical != nullptr && !bnames.empty()) {
                            if (!rep_body_c.empty()) rep_body_c.push_back(' ');
                            rep_body_c.push_back('[');
                            rep_body_c.append(bnames);
                            rep_body_c.push_back(']');
                        }
                        continue;
                    }
                    std::string rtrack_c;
                    if (!validate_grid_track_item(rg, true, out_canonical ? &rtrack_c : nullptr)) {
                        return false;
                    }
                    if (out_canonical != nullptr) {
                        if (!rep_body_c.empty()) rep_body_c.push_back(' ');
                        rep_body_c.append(rtrack_c);
                    }
                    saw_rep_track = true;
                }
                if (!saw_rep_track) return false;
                if (out_canonical != nullptr) {
                    if (!canon_out.empty()) canon_out.push_back(' ');
                    canon_out.append("repeat(");
                    canon_out.append(rep_head_c);
                    canon_out.append(", ");
                    canon_out.append(rep_body_c);
                    canon_out.push_back(')');
                }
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
                if (out_canonical != nullptr) {
                    if (!canon_out.empty()) canon_out.push_back(' ');
                    canon_out.append(serialize_token_slice(g, 0U, g.size()));
                }
                continue;
            }
            std::string track_c;
            if (!validate_grid_track_item(g, true, out_canonical ? &track_c : nullptr)) return false;
            if (out_canonical != nullptr) {
                if (!canon_out.empty()) canon_out.push_back(' ');
                canon_out.append(track_c);
            }
            saw_track = true;
        }
        if (!is_subgrid && !saw_track) return false;
        if (out_canonical != nullptr) {
            *out_canonical = std::move(canon_out);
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
            if ((l_none || validate_property_value_tokens("grid-template-rows", left_toks, nullptr, recursion_depth + 1U) ||
                 [&]() {
                     bool any_str = false;
                     for (const Token& tk : left_toks) {
                         if (tk.kind == TokenKind::String) any_str = true;
                     }
                     return any_str;
                 }()) &&
                (r_none || validate_property_value_tokens("grid-template-columns", right_toks, nullptr, recursion_depth + 1U))) {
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
    if (prop == "object-position") {
        CssPositionValue pos{};
        return parse_css_position_tokens_impl(toks, pos, out_canonical);
    }
    if (prop == "grid-lanes-pack") {
        return check_single_kw({"normal", "dense"});
    }
    if (prop == "grid-lanes-direction") {
        std::string axis;
        bool saw_normal = false;
        bool fill_rev = false;
        bool track_rev = false;
        std::string rev_order;
        for (const Token& t : toks) {
            if (t.kind == TokenKind::Whitespace) continue;
            if (t.kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(t.text);
            if (lw == "normal") {
                if (saw_normal || !axis.empty() || fill_rev || track_rev) return false;
                saw_normal = true;
            } else if (lw == "row" || lw == "column") {
                if (saw_normal || !axis.empty()) return false;
                axis = lw;
            } else if (lw == "fill-reverse") {
                if (saw_normal || fill_rev) return false;
                fill_rev = true;
                rev_order.append(" fill-reverse");
            } else if (lw == "track-reverse") {
                if (saw_normal || track_rev) return false;
                track_rev = true;
                rev_order.append(" track-reverse");
            } else {
                return false;
            }
        }
        if (!saw_normal && axis.empty()) return false;
        if (out_canonical != nullptr) {
            *out_canonical = saw_normal ? std::string("normal") : (axis + rev_order);
        }
        return true;
    }
    if (prop == "grid-lanes") {
        if (check_single_kw({"none"})) return true;
        std::string axis;
        bool saw_normal = false;
        bool fill_rev = false;
        bool track_rev = false;
        bool has_area = false;
        std::string area_str;
        std::vector<Token> tr_toks;
        for (const Token& t : toks) {
            if (t.kind == TokenKind::Whitespace) {
                if (!tr_toks.empty() && tr_toks.back().kind != TokenKind::Whitespace) tr_toks.push_back(t);
                continue;
            }
            if (t.kind == TokenKind::String && !has_area) {
                has_area = true;
                area_str = t.text;
                continue;
            }
            if (t.kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(t.text);
                if (lw == "normal" && axis.empty() && !fill_rev && !track_rev && !saw_normal) {
                    saw_normal = true;
                    continue;
                }
                if ((lw == "row" || lw == "column") && axis.empty() && !saw_normal) {
                    axis = lw;
                    continue;
                }
                if (lw == "fill-reverse" && !fill_rev && !saw_normal) {
                    fill_rev = true;
                    continue;
                }
                if (lw == "track-reverse" && !track_rev && !saw_normal) {
                    track_rev = true;
                    continue;
                }
            }
            tr_toks.push_back(t);
        }
        while (!tr_toks.empty() && tr_toks.back().kind == TokenKind::Whitespace) tr_toks.pop_back();
        if ((fill_rev || track_rev) && axis.empty()) return false;
        std::string tr_canon;
        if (!tr_toks.empty() &&
            !validate_property_value_tokens("grid-template-columns", tr_toks, &tr_canon, recursion_depth + 1U)) {
            return false;
        }
        if (out_canonical != nullptr) {
            std::string res;
            if (has_area) {
                res.push_back('"');
                res.append(area_str);
                res.push_back('"');
            }
            if (!tr_canon.empty()) {
                if (!res.empty()) res.push_back(' ');
                res.append(tr_canon);
            }
            if (!res.empty()) res.push_back(' ');
            if (saw_normal) {
                res.append("normal");
            } else {
                res.append(axis.empty() ? "column" : axis);
                if (fill_rev) res.append(" fill-reverse");
                if (track_rev) res.append(" track-reverse");
            }
            *out_canonical = std::move(res);
        }
        return true;
    }
    if (prop == "grid-template-areas") {
        if (check_single_kw({"none"})) return true;
        struct AreaBox {
            int32_t min_r = 0, max_r = 0, min_c = 0, max_c = 0, count = 0;
        };
        std::unordered_map<std::string, AreaBox> area_boxes;
        int32_t expected_cols = -1;
        int32_t row_idx = 0;
        std::string canon_rows;
        for (const Token& t : toks) {
            if (t.kind == TokenKind::Whitespace) continue;
            if (t.kind != TokenKind::String || t.text.empty()) return false;
            int32_t cols = 0;
            std::string norm_row;
            size_t i = 0U;
            auto is_area_ws = [](unsigned char ch) noexcept {
                return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f';
            };
            auto is_area_name_ch = [](unsigned char ch) noexcept {
                return (ch >= 0x80U) || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                       (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
            };
            while (i < t.text.size()) {
                while (i < t.text.size() && is_area_ws(static_cast<unsigned char>(t.text[i]))) ++i;
                if (i >= t.text.size()) break;
                if (t.text[i] == '.') {
                    while (i < t.text.size() && t.text[i] == '.') ++i;
                    if (!norm_row.empty()) norm_row.push_back(' ');
                    norm_row.push_back('.');
                    ++cols;
                } else if (is_area_name_ch(static_cast<unsigned char>(t.text[i]))) {
                    const size_t s = i;
                    while (i < t.text.size() && is_area_name_ch(static_cast<unsigned char>(t.text[i]))) ++i;
                    const std::string cell = t.text.substr(s, i - s);
                    auto it = area_boxes.find(cell);
                    if (it == area_boxes.end()) {
                        area_boxes.emplace(cell, AreaBox{row_idx, row_idx, cols, cols, 1});
                    } else {
                        it->second.min_r = std::min(it->second.min_r, row_idx);
                        it->second.max_r = std::max(it->second.max_r, row_idx);
                        it->second.min_c = std::min(it->second.min_c, cols);
                        it->second.max_c = std::max(it->second.max_c, cols);
                        ++it->second.count;
                    }
                    if (!norm_row.empty()) norm_row.push_back(' ');
                    norm_row.append(cell);
                    ++cols;
                } else {
                    return false;
                }
            }
            if (cols <= 0) return false;
            if (expected_cols < 0) expected_cols = cols;
            else if (cols != expected_cols) return false;
            if (out_canonical != nullptr) {
                if (!canon_rows.empty()) canon_rows.push_back(' ');
                canon_rows.push_back('"');
                canon_rows.append(norm_row);
                canon_rows.push_back('"');
            }
            ++row_idx;
        }
        if (expected_cols <= 0 || row_idx <= 0) return false;
        /* CSS Grid §7.3: Every named area must form a solid single rectangle. */
        for (const auto& [name, ab] : area_boxes) {
            (void)name;
            const int64_t expected_cells =
                static_cast<int64_t>(ab.max_r - ab.min_r + 1) *
                static_cast<int64_t>(ab.max_c - ab.min_c + 1);
            if (static_cast<int64_t>(ab.count) != expected_cells) return false;
        }
        if (out_canonical != nullptr) *out_canonical = std::move(canon_rows);
        return true;
    }
    if (prop == "color" || prop == "background-color" || prop == "outline-color" ||
        prop == "text-decoration-color" || prop == "-webkit-text-fill-color" ||
        prop == "-webkit-text-stroke-color" ||
        prop == "border-top-color" || prop == "border-right-color" ||
        prop == "border-bottom-color" || prop == "border-left-color" ||
        prop == "border-block-start-color" || prop == "border-block-end-color" ||
        prop == "border-inline-start-color" || prop == "border-inline-end-color") {
        /* CSS Values 5 §10.10: preserve sibling-index()/sibling-count() inside color()/oklch()/oklab()/lab()/lch() channels. */
        if (toks.size() >= 3U && toks[0].kind == TokenKind::Function &&
            toks.back().kind == TokenKind::RightParen) {
            const std::string cfn = ascii_lower(toks[0].text);
            bool has_sib = false;
            for (size_t ci = 1U; ci + 1U < toks.size(); ++ci) {
                if (toks[ci].kind == TokenKind::Function) {
                    const std::string sfn = ascii_lower(toks[ci].text);
                    if (sfn == "sibling-index" || sfn == "sibling-count") {
                        has_sib = true;
                        break;
                    }
                }
            }
            if (has_sib && (cfn == "color" || cfn == "oklch" || cfn == "oklab" || cfn == "lab" || cfn == "lch")) {
                const std::vector<Token> inner_t(toks.begin() + 1, toks.end() - 1);
                const auto sp = split_tokens_by_space(inner_t);
                constexpr size_t kColorMinChanCount = 3U;
                constexpr size_t kColorMaxChanCount = 4U;
                std::vector<std::string> rebuilt_parts;
                size_t part_idx = 0U;
                bool ok_sib_col = true;
                if (cfn == "color") {
                    if (sp.empty() || sp[0].size() != 1U || sp[0][0].kind != TokenKind::Ident) {
                        ok_sib_col = false;
                    } else {
                        const std::string sp_nm = ascii_lower(sp[0][0].text);
                        if (sp_nm != "srgb" && sp_nm != "srgb-linear" && sp_nm != "display-p3" &&
                            sp_nm != "a98-rgb" && sp_nm != "prophoto-rgb" && sp_nm != "rec2020" &&
                            sp_nm != "xyz" && sp_nm != "xyz-d50" && sp_nm != "xyz-d65") {
                            ok_sib_col = false;
                        } else {
                            rebuilt_parts.push_back(sp_nm == "xyz" ? "xyz-d65" : sp_nm);
                            part_idx = 1U;
                        }
                    }
                }
                size_t chan_idx = 0U;
                bool saw_slash = false;
                for (; ok_sib_col && part_idx < sp.size(); ++part_idx) {
                    const auto& pt = sp[part_idx];
                    if (pt.size() == 1U && pt[0].kind == TokenKind::Delim && pt[0].delim == '/') {
                        if (saw_slash || chan_idx != kColorMinChanCount) { ok_sib_col = false; break; }
                        saw_slash = true;
                        rebuilt_parts.emplace_back("/");
                        continue;
                    }
                    if (!saw_slash && chan_idx >= kColorMinChanCount) { ok_sib_col = false; break; }
                    if (saw_slash && chan_idx >= kColorMaxChanCount) { ok_sib_col = false; break; }
                    constexpr size_t kHueChannelIndex = 2U;
                    const bool is_hue = (!saw_slash && chan_idx == kHueChannelIndex && (cfn == "oklch" || cfn == "lch"));
                    if (pt.size() == 1U && pt[0].kind == TokenKind::Ident && ascii_lower(pt[0].text) == "none") {
                        rebuilt_parts.emplace_back("none");
                    } else if (pt.size() == 1U && (pt[0].kind == TokenKind::Number || pt[0].kind == TokenKind::Percentage)) {
                        rebuilt_parts.push_back(serialize_token_slice(pt, 0U, pt.size()));
                    } else if (is_hue && pt.size() == 1U && pt[0].kind == TokenKind::Dimension &&
                               is_angle_unit_str(ascii_lower(pt[0].unit))) {
                        rebuilt_parts.push_back(serialize_token_slice(pt, 0U, pt.size()));
                    } else if (token_slice_is_calc(pt)) {
                        std::string mc;
                        const bool ok_m = is_hue
                            ? (canonicalize_css_math_value(pt, CalcValueDomain::Angle, false, true, mc) ||
                               canonicalize_css_math_value(pt, CalcValueDomain::Number, false, true, mc))
                            : (canonicalize_css_math_value(pt, CalcValueDomain::Number, false, true, mc) ||
                               canonicalize_css_math_value(pt, CalcValueDomain::Percentage, true, true, mc));
                        if (!ok_m) { ok_sib_col = false; break; }
                        rebuilt_parts.push_back(std::move(mc));
                    } else {
                        ok_sib_col = false;
                        break;
                    }
                    ++chan_idx;
                }
                if (ok_sib_col && (chan_idx == kColorMinChanCount || (saw_slash && chan_idx == kColorMaxChanCount))) {
                    std::string out_sc = cfn + "(";
                    for (size_t ri = 0U; ri < rebuilt_parts.size(); ++ri) {
                        if (ri > 0U) out_sc.push_back(' ');
                        out_sc.append(rebuilt_parts[ri]);
                    }
                    out_sc.push_back(')');
                    if (out_canonical != nullptr) *out_canonical = std::move(out_sc);
                    return true;
                }
                return false;
            }
        }
        std::string color_canon;
        if (!format_specified_css_color(toks, color_canon)) {
            /* CSS Values 4 §10.2: rgb()/rgba() with clamp(..., none, ...) fallback via CalcParser. */
            if (toks.size() >= 3U && toks[0].kind == TokenKind::Function &&
                toks.back().kind == TokenKind::RightParen) {
                const std::string cfn = ascii_lower(toks[0].text);
                if (cfn == "rgb" || cfn == "rgba") {
                    GravityCssColor parsed_c{};
                    if (parse_color_with_scheme(toks, GravityCssColor{0, 0, 0, GRAVITY_CSS_CHANNEL_MAX},
                                                false, parsed_c, nullptr)) {
                        if (out_canonical != nullptr) {
                            if (parsed_c.a == GRAVITY_CSS_CHANNEL_MAX) {
                                *out_canonical = "rgb(" + std::to_string(parsed_c.r) + ", " +
                                                 std::to_string(parsed_c.g) + ", " +
                                                 std::to_string(parsed_c.b) + ")";
                            } else {
                                *out_canonical = "rgba(" + std::to_string(parsed_c.r) + ", " +
                                                 std::to_string(parsed_c.g) + ", " +
                                                 std::to_string(parsed_c.b) + ", " +
                                                 format_canon_number(static_cast<double>(parsed_c.a) /
                                                                     static_cast<double>(GRAVITY_CSS_CHANNEL_MAX)) +
                                                 ")";
                            }
                        }
                        return true;
                    }
                }
            }
            return false;
        }
        canonicalize_color_calc_str(color_canon);
        if (out_canonical != nullptr) *out_canonical = std::move(color_canon);
        return true;
    }
    if (prop == "border-block-color" || prop == "border-inline-color") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 2U) return false;
        std::string c1, c2;
        if (!format_specified_css_color(parts[0], c1)) return false;
        if (parts.size() == 2U && !format_specified_css_color(parts[1], c2)) return false;
        if (out_canonical != nullptr) {
            *out_canonical = (c2.empty() || c1 == c2) ? c1 : (c1 + " " + c2);
        }
        return true;
    }
    if (prop == "color-scheme") {
        /* CSS Color Adjust 1 §2.1: normal | [ light | dark | <custom-ident> ]+ && only? */
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty()) return false;
        if (parts.size() == 1U && parts[0].size() == 1U && parts[0][0].kind == TokenKind::Ident &&
            ascii_lower(parts[0][0].text) == "normal") {
            if (out_canonical != nullptr) *out_canonical = "normal";
            return true;
        }
        bool saw_only = false;
        size_t only_idx = 0U;
        std::string canon;
        for (size_t i = 0U; i < parts.size(); ++i) {
            if (parts[i].size() != 1U || parts[i][0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(parts[i][0].text);
            if (lw == "normal" || lw == "default" || lw == "inherit" || lw == "initial" ||
                lw == "unset" || lw == "revert" || lw == "revert-layer") {
                return false;
            }
            if (lw == "only") {
                if (saw_only) return false;
                saw_only = true;
                only_idx = i;
            }
            if (!canon.empty()) canon.push_back(' ');
            canon.append((lw == "light" || lw == "dark" || lw == "only") ? lw : parts[i][0].text);
        }
        if (saw_only && (parts.size() < 2U || (only_idx != 0U && only_idx != parts.size() - 1U))) {
            return false;
        }
        /* CSS Color Adjust 1 §2.1: serialize scheme idents in author order, with `only` trailing. */
        if (out_canonical != nullptr) {
            std::string ser;
            for (size_t i = 0U; i < parts.size(); ++i) {
                const std::string lw = ascii_lower(parts[i][0].text);
                if (lw == "only") continue;
                if (!ser.empty()) ser.push_back(' ');
                ser.append((lw == "light" || lw == "dark") ? lw : parts[i][0].text);
            }
            if (saw_only) ser.append(" only");
            *out_canonical = std::move(ser);
        }
        return true;
    }
    if (prop == "print-color-adjust" || prop == "color-adjust") {
        return check_single_kw({"economy", "exact"});
    }
    if (prop == "line-break") {
        return check_single_kw({"auto", "loose", "normal", "strict", "anywhere"});
    }
    if (prop == "text-autospace") {
        /* CSS Text 4 §6.5: normal | no-autospace | auto |
           [ [ ideograph-alpha || ideograph-numeric || punctuation ] && [ insert | replace ]? ] */
        if (check_single_kw({"normal", "no-autospace", "auto"})) return true;
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 4U) return false;
        bool has_ia = false, has_in = false, has_p = false, has_ins = false, has_rep = false;
        for (const auto& pt : parts) {
            if (pt.size() != 1U || pt[0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(pt[0].text);
            if (lw == "ideograph-alpha" && !has_ia) has_ia = true;
            else if (lw == "ideograph-numeric" && !has_in) has_in = true;
            else if (lw == "punctuation" && !has_p) has_p = true;
            else if (lw == "insert" && !has_ins && !has_rep) has_ins = true;
            else if (lw == "replace" && !has_ins && !has_rep) has_rep = true;
            else return false;
        }
        if (!has_ia && !has_in && !has_p) return false;
        if (out_canonical != nullptr) {
            std::string ser;
            auto add = [&](const char* s) {
                if (!ser.empty()) ser.push_back(' ');
                ser.append(s);
            };
            if (has_ia) add("ideograph-alpha");
            if (has_in) add("ideograph-numeric");
            if (has_p) add("punctuation");
            if (has_ins) add("insert");
            if (has_rep) add("replace");
            *out_canonical = std::move(ser);
        }
        return true;
    }
    if (prop == "contain-intrinsic-width" || prop == "contain-intrinsic-height" ||
        prop == "contain-intrinsic-inline-size" || prop == "contain-intrinsic-block-size" ||
        prop == "contain-intrinsic-size") {
        /* CSS Sizing 4 §6.1: none | <length [0,∞]> | [auto && <length [0,∞]>] (single axis);
           {1,2} items for contain-intrinsic-size shorthand. */
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty()) return false;
        auto parse_cis_len = [&](const std::vector<Token>& pt, std::string& out_s) -> bool {
            if (pt.size() == 1U && pt[0].kind == TokenKind::Dimension) {
                if (pt[0].number_value < 0.0) return false;
                static constexpr std::string_view kLenUnits[] = {
                    "px", "em", "rem", "ex", "rex", "ch", "rch", "ic", "ric", "cap", "rcap",
                    "lh", "rlh", "vw", "vh", "vi", "vb", "vmin", "vmax",
                    "svw", "svh", "svi", "svb", "svmin", "svmax",
                    "lvw", "lvh", "lvi", "lvb", "lvmin", "lvmax",
                    "dvw", "dvh", "dvi", "dvb", "dvmin", "dvmax",
                    "cqw", "cqh", "cqi", "cqb", "cqmin", "cqmax",
                    "cm", "mm", "q", "in", "pt", "pc"
                };
                const std::string ul = ascii_lower(pt[0].unit);
                bool ok_u = false;
                for (const std::string_view lu : kLenUnits) {
                    if (ul == lu) { ok_u = true; break; }
                }
                if (!ok_u) return false;
                out_s = serialize_token_slice(pt, 0U, pt.size());
                return true;
            }
            if (pt.size() == 1U && pt[0].kind == TokenKind::Number && pt[0].number_value == 0.0) {
                out_s = "0px";
                return true;
            }
            if (!pt.empty() && pt[0].kind == TokenKind::Function &&
                is_css_math_function_name(ascii_lower(pt[0].text))) {
                return canonicalize_css_math_value(pt, CalcValueDomain::Length, false, false, out_s);
            }
            return false;
        };
        auto parse_one_axis = [&](size_t& idx, std::string& out_axis) -> bool {
            if (idx >= parts.size()) return false;
            if (parts[idx].size() == 1U && parts[idx][0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(parts[idx][0].text);
                if (lw == "none") {
                    out_axis = "none";
                    ++idx;
                    return true;
                }
                if (lw == "auto") {
                    ++idx;
                    if (idx >= parts.size()) return false;
                    if (parts[idx].size() == 1U && parts[idx][0].kind == TokenKind::Ident &&
                        ascii_lower(parts[idx][0].text) == "none") {
                        out_axis = "auto none";
                        ++idx;
                        return true;
                    }
                    std::string ls;
                    if (!parse_cis_len(parts[idx], ls)) return false;
                    out_axis = "auto " + ls;
                    ++idx;
                    return true;
                }
                return false;
            }
            std::string ls;
            if (!parse_cis_len(parts[idx], ls)) return false;
            out_axis = std::move(ls);
            ++idx;
            return true;
        };
        size_t idx = 0U;
        std::string a1;
        if (!parse_one_axis(idx, a1)) return false;
        if (prop != "contain-intrinsic-size") {
            if (idx != parts.size()) return false;
            if (out_canonical != nullptr) *out_canonical = std::move(a1);
            return true;
        }
        if (idx == parts.size()) {
            if (out_canonical != nullptr) *out_canonical = std::move(a1);
            return true;
        }
        std::string a2;
        if (!parse_one_axis(idx, a2) || idx != parts.size()) return false;
        if (out_canonical != nullptr) {
            *out_canonical = (a1 == a2) ? a1 : (a1 + " " + a2);
        }
        return true;
    }
    if (prop == "forced-color-adjust") {
        return check_single_kw({"auto", "none", "preserve-parent-color"});
    }
    if (prop == "font-synthesis") {
        if (check_single_kw({"none"})) return true;
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 4U) return false;
        bool w = false, s = false, ob = false, sc = false, pos = false;
        for (const auto& p : parts) {
            if (p.size() != 1U || p[0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(p[0].text);
            if (lw == "weight" && !w) w = true;
            else if (lw == "style" && !s && !ob) s = true;
            else if (lw == "oblique-only" && !s && !ob) ob = true;
            else if (lw == "small-caps" && !sc) sc = true;
            else if (lw == "position" && !pos) pos = true;
            else return false;
        }
        if (out_canonical != nullptr) {
            std::string res;
            auto add = [&](const char* kw) {
                if (!res.empty()) res.push_back(' ');
                res.append(kw);
            };
            if (w) add("weight");
            if (s) add("style");
            if (ob) add("oblique-only");
            if (sc) add("small-caps");
            if (pos) add("position");
            *out_canonical = std::move(res);
        }
        return true;
    }
    if (prop == "text-wrap-style") {
        return check_single_kw({"auto", "balance", "stable", "pretty"});
    }
    if (prop == "text-wrap") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 2U) return false;
        std::string mode, style;
        for (const auto& p : parts) {
            if (p.size() != 1U || p[0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(p[0].text);
            if ((lw == "wrap" || lw == "nowrap") && mode.empty()) mode = lw;
            else if ((lw == "auto" || lw == "balance" || lw == "stable" || lw == "pretty") && style.empty()) style = lw;
            else return false;
        }
        if (out_canonical != nullptr) {
            if (!mode.empty() && !style.empty()) {
                if (style == "auto") *out_canonical = mode;
                else if (mode == "wrap") *out_canonical = style;
                else *out_canonical = mode + " " + style;
            } else if (!mode.empty()) {
                *out_canonical = mode;
            } else {
                *out_canonical = (style == "auto") ? "wrap" : style;
            }
        }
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
        std::string canon_all;
        for (size_t ii = 0U; ii < items.size(); ++ii) {
            const auto& item = items[ii];
            std::vector<Token> trimmed;
            for (const Token& t : item) {
                if (t.kind != TokenKind::Whitespace && t.kind != TokenKind::Eof) trimmed.push_back(t);
            }
            if (trimmed.empty()) return false;
            std::string item_c;
            if (token_slice_is_calc(trimmed)) {
                if (!canonicalize_css_math_value(trimmed, CalcValueDomain::Time, false, !nonneg, item_c)) {
                    return false;
                }
            } else {
                double sec = 0.0;
                if (!evaluate_time_calc_sec(item, 0U, item.size(), ctx, sec)) return false;
                if (nonneg && !std::isnan(sec) && sec < 0.0) return false;
                item_c = serialize_token_slice(trimmed, 0U, trimmed.size());
            }
            if (ii > 0U) canon_all.append(", ");
            canon_all.append(item_c);
        }
        if (out_canonical != nullptr) *out_canonical = std::move(canon_all);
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
            std::string cs_canon;
            if (!canonicalize_calc_size_value(toks, true, false, !is_max, cs_canon)) return false;
            if (out_canonical != nullptr) *out_canonical = std::move(cs_canon);
            return true;
        }
        if (toks.size() >= 2U && toks[0].kind == TokenKind::Function && toks.back().kind == TokenKind::RightParen) {
            const std::string sz_fn = ascii_lower(toks[0].text);
            if (sz_fn == "fit-content" || sz_fn == "stretch") {
                std::vector<Token> inner(toks.begin() + 1U, toks.end() - 1U);
                std::string in_c;
                if (!canonicalize_length_or_pct_tok(inner, true, false, false, &in_c)) return false;
                if (out_canonical != nullptr) *out_canonical = sz_fn + "(" + in_c + ")";
                return true;
            }
        }
        return canonicalize_anchor_or_len_tok(toks, true, false, false, false, true, out_canonical);
    }
    if (prop == "position-area") {
        return canonicalize_position_area_tok(toks, out_canonical);
    }
    if (prop == "position-try-order") {
        return check_single_kw({"normal", "most-width", "most-height",
                                "most-block-size", "most-inline-size"});
    }
    if (prop == "column-height") {
        if (check_single_kw({"auto"})) return true;
        return canonicalize_length_or_pct_tok(toks, false, false, false, out_canonical);
    }
    if (prop == "position-try") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty()) return false;
        std::string ord_s;
        size_t fb_start = 0U;
        if (parts[0].size() == 1U && parts[0][0].kind == TokenKind::Ident) {
            const std::string lw = ascii_lower(parts[0][0].text);
            if (lw == "normal" || lw == "most-width" || lw == "most-height" ||
                lw == "most-block-size" || lw == "most-inline-size") {
                ord_s = lw;
                fb_start = 1U;
            }
        }
        if (fb_start >= parts.size()) return false;
        std::vector<Token> fb_toks;
        for (size_t pi = fb_start; pi < parts.size(); ++pi) {
            if (!fb_toks.empty()) fb_toks.push_back(Token{TokenKind::Whitespace, " ", {}, 0.0, false, false, '\0'});
            fb_toks.insert(fb_toks.end(), parts[pi].begin(), parts[pi].end());
        }
        std::string fb_c;
        if (!validate_property_value_tokens("position-try-fallbacks", fb_toks, &fb_c, recursion_depth + 1U)) return false;
        if (out_canonical != nullptr) {
            *out_canonical = (ord_s.empty() || ord_s == "normal") ? fb_c : (ord_s + " " + fb_c);
        }
        return true;
    }
    if (prop == "position-try-fallbacks") {
        if (check_single_kw({"none"})) return true;
        const auto items = split_tokens_by_comma(toks);
        if (items.empty()) return false;
        auto is_tactic = [](std::string_view lw) noexcept -> bool {
            return lw == "flip-block" || lw == "flip-inline" || lw == "flip-start" ||
                   lw == "flip-x" || lw == "flip-y";
        };
        std::string out_list;
        for (const auto& item : items) {
            const auto parts = split_tokens_by_space(item);
            if (parts.empty()) return false;
            std::string pa_c;
            if (canonicalize_position_area_tok(item, &pa_c) && pa_c != "none") {
                if (!out_list.empty()) out_list.append(", ");
                out_list.append(pa_c);
                continue;
            }
            bool saw_name = false;
            size_t name_idx = 0U;
            uint8_t tactic_mask = 0U;
            std::string name_s;
            std::vector<std::string> tactics;
            for (size_t pi = 0U; pi < parts.size(); ++pi) {
                const auto& pt = parts[pi];
                if (pt.size() != 1U || pt[0].kind != TokenKind::Ident) return false;
                if (pt[0].text.starts_with("--")) {
                    if (saw_name) return false;
                    saw_name = true;
                    name_idx = pi;
                    name_s = pt[0].text;
                    continue;
                }
                const std::string lw = ascii_lower(pt[0].text);
                if (!is_tactic(lw)) return false;
                const uint8_t bit =
                    (lw == "flip-block") ? 1U : (lw == "flip-inline") ? 2U :
                    (lw == "flip-start") ? 4U : (lw == "flip-x") ? 8U : 16U;
                if ((tactic_mask & bit) != 0U) return false;
                tactic_mask |= bit;
                tactics.push_back(lw);
            }
            if (!saw_name && tactics.empty()) return false;
            /* CSS Anchor Positioning §4.2: <dashed-ident> || <try-tactic>+ requires
               tactics to be contiguous (dashed-ident cannot sit between two tactics). */
            if (saw_name && !tactics.empty() && name_idx != 0U && name_idx + 1U != parts.size()) {
                return false;
            }
            if (!out_list.empty()) out_list.append(", ");
            if (saw_name) {
                out_list.append(name_s);
                for (const std::string& tc : tactics) { out_list.push_back(' '); out_list.append(tc); }
            } else {
                for (size_t ti = 0U; ti < tactics.size(); ++ti) {
                    if (ti > 0U) out_list.push_back(' ');
                    out_list.append(tactics[ti]);
                }
            }
        }
        if (out_canonical != nullptr) *out_canonical = std::move(out_list);
        return true;
    }
    if (prop == "clip-rule") {
        return check_single_kw({"nonzero", "evenodd"});
    }
    if (prop == "backface-visibility") {
        return check_single_kw({"visible", "hidden"});
    }
    if (prop == "scroll-axis-lock") {
        return check_single_kw({"auto", "none", "x", "y"});
    }
    if (prop == "overflow-clip-margin") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 2U) return false;
        bool saw_box = false;
        bool saw_len = false;
        std::string box_s;
        std::string len_s;
        for (const auto& pt : parts) {
            if (pt.size() == 1U && pt[0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(pt[0].text);
                if (!saw_box && (lw == "content-box" || lw == "padding-box" || lw == "border-box")) {
                    saw_box = true;
                    box_s = lw;
                    continue;
                }
                return false;
            }
            /* CSS Overflow 4 (WPT overflow-clip-margin.html): signed <length> allowed (e.g. -10px). */
            if (!saw_len && canonicalize_length_or_pct_tok(pt, false, true, false, &len_s)) {
                saw_len = true;
                continue;
            }
            return false;
        }
        if (!saw_box && !saw_len) return false;
        if (out_canonical != nullptr) {
            const bool is_def_box = (!saw_box || box_s == "padding-box");
            const bool is_zero_lit_len = (saw_len && len_s == "0px");
            if (is_def_box) {
                *out_canonical = saw_len ? len_s : std::string("0px");
            } else if (!saw_len || is_zero_lit_len) {
                *out_canonical = box_s;
            } else {
                *out_canonical = box_s + " " + len_s;
            }
        }
        return true;
    }
    if (prop == "object-view-box") {
        if (check_single_kw({"none"})) return true;
        if (toks.size() >= 2U && toks[0].kind == TokenKind::Function &&
            toks.back().kind == TokenKind::RightParen) {
            const std::string fn = ascii_lower(toks[0].text);
            if (fn == "inset" || fn == "rect" || fn == "xywh") {
                std::string shape_canon;
                if (!validate_property_value_tokens("clip-path", toks, &shape_canon, recursion_depth + 1U)) {
                    return false;
                }
                if (out_canonical != nullptr) {
                    *out_canonical = std::move(shape_canon);
                }
                return true;
            }
        }
        return false;
    }
    if (prop == "container-type") {
        if (check_single_kw({"normal"})) return true;
        const auto parts = split_tokens_by_space(toks);
        constexpr size_t kMaxContainerTypeParts = 3U;
        if (parts.empty() || parts.size() > kMaxContainerTypeParts) return false;
        std::string size_kw;
        bool has_scroll = false, has_anchored = false;
        for (const auto& pt : parts) {
            if (pt.size() != 1U || pt[0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(pt[0].text);
            if ((lw == "size" || lw == "inline-size") && size_kw.empty()) size_kw = lw;
            else if (lw == "scroll-state" && !has_scroll) has_scroll = true;
            else if (lw == "anchored" && !has_anchored) has_anchored = true;
            else return false;
        }
        if (out_canonical != nullptr) {
            std::string r;
            if (!size_kw.empty()) r = size_kw;
            if (has_scroll) { if (!r.empty()) r.push_back(' '); r.append("scroll-state"); }
            if (has_anchored) { if (!r.empty()) r.push_back(' '); r.append("anchored"); }
            *out_canonical = std::move(r);
        }
        return true;
    }
    if (prop == "margin-top" || prop == "margin-right" || prop == "margin-bottom" || prop == "margin-left" ||
        prop == "margin-block-start" || prop == "margin-block-end" ||
        prop == "margin-inline-start" || prop == "margin-inline-end") {
        return canonicalize_anchor_or_len_tok(toks, true, true, true, false, true, out_canonical);
    }
    if (prop == "top" || prop == "right" || prop == "bottom" || prop == "left") {
        return canonicalize_anchor_or_len_tok(toks, true, true, true, true, true, out_canonical);
    }
    if (prop == "inset-block-start" || prop == "inset-block-end" ||
        prop == "inset-inline-start" || prop == "inset-inline-end") {
        return canonicalize_anchor_or_len_tok(toks, true, true, true, true, true, out_canonical);
    }
    if (prop == "margin-block" || prop == "margin-inline") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 2U) return false;
        std::string c0;
        std::string c1;
        if (!canonicalize_anchor_or_len_tok(parts[0], true, true, true, false, true, &c0)) return false;
        if (parts.size() == 2U &&
            !canonicalize_anchor_or_len_tok(parts[1], true, true, true, false, true, &c1)) {
            return false;
        }
        if (out_canonical != nullptr) {
            *out_canonical = (parts.size() == 1U || c0 == c1) ? c0 : (c0 + " " + c1);
        }
        return true;
    }
    if (prop == "inset-block" || prop == "inset-inline") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 2U) return false;
        std::string c0;
        std::string c1;
        if (!canonicalize_anchor_or_len_tok(parts[0], true, true, true, true, true, &c0)) return false;
        if (parts.size() == 2U &&
            !canonicalize_anchor_or_len_tok(parts[1], true, true, true, true, true, &c1)) {
            return false;
        }
        if (out_canonical != nullptr) {
            *out_canonical = (parts.size() == 1U || c0 == c1) ? c0 : (c0 + " " + c1);
        }
        return true;
    }
    if (prop == "padding-top" || prop == "padding-right" || prop == "padding-bottom" || prop == "padding-left" ||
        prop == "padding-block-start" || prop == "padding-block-end" ||
        prop == "padding-inline-start" || prop == "padding-inline-end") {
        return canonicalize_length_or_pct_tok(toks, true, false, false, out_canonical);
    }
    if (prop == "padding-block" || prop == "padding-inline") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 2U) return false;
        std::string c1, c2;
        if (!canonicalize_length_or_pct_tok(parts[0], true, false, false, &c1)) return false;
        if (parts.size() == 2U && !canonicalize_length_or_pct_tok(parts[1], true, false, false, &c2)) return false;
        if (out_canonical != nullptr) *out_canonical = (c2.empty() || c1 == c2) ? c1 : (c1 + " " + c2);
        return true;
    }
    if (prop == "text-indent") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 3U) return false;
        bool saw_len = false, saw_hanging = false, saw_each_line = false;
        std::string len_c;
        for (const auto& p : parts) {
            if (p.size() == 1U && p[0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(p[0].text);
                if (lw == "hanging" && !saw_hanging) { saw_hanging = true; continue; }
                if (lw == "each-line" && !saw_each_line) { saw_each_line = true; continue; }
            }
            if (!saw_len && canonicalize_length_or_pct_tok(p, true, true, false, &len_c)) {
                saw_len = true;
                continue;
            }
            return false;
        }
        if (!saw_len) return false;
        if (out_canonical != nullptr) {
            *out_canonical = len_c + (saw_hanging ? " hanging" : "") + (saw_each_line ? " each-line" : "");
        }
        return true;
    }
    if (prop == "line-clamp" || prop == "-webkit-line-clamp") {
        if (check_single_kw({"none"})) return true;
        if (prop == "-webkit-line-clamp") {
            if (toks.size() == 1U && toks[0].kind == TokenKind::Number &&
                toks[0].number_is_int && std::isfinite(toks[0].number_value) &&
                toks[0].number_value >= 1.0) {
                if (out_canonical != nullptr) *out_canonical = format_canon_number(toks[0].number_value);
                return true;
            }
            return false;
        }
        /* CSS Overflow 4: none | [ <integer [1,∞]> || auto || <'block-ellipsis'> ] -webkit-legacy? */
        constexpr size_t kMaxLineClampParts = 4U;
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > kMaxLineClampParts) return false;
        bool has_legacy = false;
        size_t end_p = parts.size();
        if (parts.back().size() == 1U && parts.back()[0].kind == TokenKind::Ident &&
            ascii_lower(parts.back()[0].text) == "-webkit-legacy") {
            has_legacy = true;
            --end_p;
        }
        if (end_p == 0U) return false;
        bool has_int = false, has_auto = false, has_ell = false;
        std::string int_s, ell_s;
        for (size_t i = 0U; i < end_p; ++i) {
            const auto& pt = parts[i];
            if (pt.size() != 1U) return false;
            if (pt[0].kind == TokenKind::Number && pt[0].number_is_int &&
                std::isfinite(pt[0].number_value) && pt[0].number_value >= 1.0) {
                if (has_int) return false;
                has_int = true;
                int_s = format_canon_number(pt[0].number_value);
            } else if (pt[0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(pt[0].text);
                if (lw == "auto") {
                    if (has_auto) return false;
                    has_auto = true;
                } else if (lw == "no-ellipsis" || lw == "ellipsis") {
                    if (has_ell) return false;
                    has_ell = true;
                    ell_s = lw;
                } else {
                    return false;
                }
            } else if (pt[0].kind == TokenKind::String) {
                if (has_ell) return false;
                has_ell = true;
                ell_s = serialize_token_slice(pt, 0U, 1U);
            } else {
                return false;
            }
        }
        if (out_canonical != nullptr) {
            std::string res;
            auto add = [&](std::string_view sv) { if (!res.empty()) res.push_back(' '); res.append(sv); };
            if (has_int) add(int_s);
            if (has_auto || (!has_int && has_ell && ell_s != "no-ellipsis")) add("auto");
            if (has_ell && ell_s != "ellipsis") add(ell_s);
            if (has_legacy) add("-webkit-legacy");
            *out_canonical = std::move(res);
        }
        return true;
    }
    if (prop == "letter-spacing" || prop == "word-spacing") {
        if (check_single_kw({"normal"})) return true;
        return canonicalize_length_or_pct_tok(toks, true, true, false, out_canonical);
    }
    if (prop == "outline-offset") {
        return canonicalize_length_or_pct_tok(toks, false, true, false, out_canonical);
    }
    if (prop == "tab-size") {
        if (toks.size() == 1U && toks[0].kind == TokenKind::Number) {
            if (toks[0].number_value < 0.0) return false;
            if (out_canonical != nullptr) *out_canonical = format_canon_number(toks[0].number_value);
            return true;
        }
        if (token_slice_is_calc(toks)) {
            std::string num_c;
            if (canonicalize_css_math_value(toks, CalcValueDomain::Number, false, true, num_c)) {
                if (out_canonical != nullptr) *out_canonical = std::move(num_c);
                return true;
            }
        }
        return canonicalize_length_or_pct_tok(toks, false, false, false, out_canonical);
    }
    if (prop == "font-weight") {
        if (check_single_kw({"normal", "bold", "bolder", "lighter"})) return true;
        if (toks.size() == 1U && toks[0].kind == TokenKind::Number) {
            if (toks[0].number_value < 1.0 || toks[0].number_value > 1000.0) return false;
            if (out_canonical != nullptr) *out_canonical = format_canon_number(toks[0].number_value);
            return true;
        }
        return validate_scalar_or_math(toks, false, out_canonical);
    }
    if (prop == "line-height") {
        if (check_single_kw({"normal"})) return true;
        if (toks.size() == 1U && toks[0].kind == TokenKind::Number) {
            if (toks[0].number_value < 0.0) return false;
            if (out_canonical != nullptr) *out_canonical = format_canon_number(toks[0].number_value);
            return true;
        }
        if (token_slice_is_calc(toks)) {
            if (validate_scalar_or_math(toks, false, out_canonical, true)) return true;
        }
        return canonicalize_length_or_pct_tok(toks, true, false, false, out_canonical);
    }
    if (prop == "orphans" || prop == "widows") {
        if (toks.size() == 1U && toks[0].kind == TokenKind::Number) {
            if (!toks[0].number_is_int || toks[0].number_value < 1.0) return false;
            if (out_canonical != nullptr) *out_canonical = format_canon_number(toks[0].number_value);
            return true;
        }
        return validate_scalar_or_math(toks, false, out_canonical);
    }
    if (prop == "image-resolution") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 3U) return false;
        bool saw_fi = false, saw_res = false, saw_snap = false;
        size_t snap_idx = 0U;
        std::string res_c;
        for (size_t pi = 0U; pi < parts.size(); ++pi) {
            const auto& p = parts[pi];
            if (p.size() == 1U && p[0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(p[0].text);
                if (lw == "from-image" && !saw_fi) { saw_fi = true; continue; }
                if (lw == "snap" && !saw_snap) { saw_snap = true; snap_idx = pi; continue; }
            }
            if (!saw_res) {
                if (p.size() == 1U && p[0].kind == TokenKind::Dimension) {
                    const std::string u = ascii_lower(p[0].unit);
                    if ((u == "dppx" || u == "x" || u == "dpi" || u == "dpcm") &&
                        std::isfinite(p[0].number_value)) {
                        saw_res = true;
                        res_c = serialize_token_slice(p, 0U, p.size());
                        continue;
                    }
                } else if (token_slice_is_calc(p)) {
                    bool is_const_res = false;
                    if (canonicalize_css_math_value(p, CalcValueDomain::Resolution, false, false,
                                                    res_c, &is_const_res)) {
                        if (!is_const_res) {
                            res_c = serialize_token_slice(p, 0U, p.size());
                        }
                        saw_res = true;
                        continue;
                    }
                }
            }
            return false;
        }
        if (!saw_fi && !saw_res) return false;
        /* CSS Images 4 §5.1: [ from-image || <resolution> ] && snap? forbids snap between from-image and <resolution>. */
        if (saw_snap && parts.size() == 3U && snap_idx == 1U) return false;
        if (out_canonical != nullptr) {
            std::string out;
            if (saw_fi) out = "from-image";
            if (saw_res) { if (!out.empty()) out.push_back(' '); out.append(res_c); }
            if (saw_snap) { if (!out.empty()) out.push_back(' '); out.append("snap"); }
            *out_canonical = std::move(out);
        }
        return true;
    }
    if (prop == "margin" || prop == "padding" || prop == "inset") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 4U) return false;
        const bool allow_neg = (prop != "padding");
        const bool allow_auto = (prop != "padding");
        const bool allow_anchor = (prop == "inset");
        const bool allow_anchor_size = (prop == "margin" || prop == "inset");
        std::string out;
        for (size_t i = 0U; i < parts.size(); ++i) {
            std::string c;
            if (!canonicalize_anchor_or_len_tok(parts[i], true, allow_neg, allow_auto,
                                                 allow_anchor, allow_anchor_size, &c)) {
                return false;
            }
            if (i > 0U) out.push_back(' ');
            out.append(c);
        }
        if (out_canonical != nullptr) *out_canonical = std::move(out);
        return true;
    }
    if (prop == "background-position") {
        if (has_edge_or_empty_comma(toks)) return false;
        const auto layers = split_tokens_by_comma(toks);
        if (layers.empty()) return false;
        std::string all;
        for (size_t li = 0U; li < layers.size(); ++li) {
            CssPositionValue pv{};
            std::string layer_s;
            if (!parse_css_position_tokens_impl(layers[li], pv, &layer_s, true)) return false;
            if (li > 0U) all.append(", ");
            all.append(layer_s);
        }
        if (out_canonical != nullptr) *out_canonical = std::move(all);
        return true;
    }
    if (prop == "row-gap" || prop == "column-gap") {
        if (check_single_kw({"normal"})) return true;
        return canonicalize_length_or_pct_tok(toks, true, false, false, out_canonical);
    }
    if (prop == "gap") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 2U) return false;
        std::string c1, c2;
        auto parse_gap_part = [&](const std::vector<Token>& p, std::string& out_c) -> bool {
            if (p.size() == 1U && p[0].kind == TokenKind::Ident && ascii_lower(p[0].text) == "normal") {
                out_c = "normal";
                return true;
            }
            return canonicalize_length_or_pct_tok(p, true, false, false, &out_c);
        };
        if (!parse_gap_part(parts[0], c1)) return false;
        if (parts.size() == 2U && !parse_gap_part(parts[1], c2)) return false;
        if (out_canonical != nullptr) {
            *out_canonical = (c2.empty() || c1 == c2) ? c1 : (c1 + " " + c2);
        }
        return true;
    }
    if (prop == "border-top-style" || prop == "border-right-style" ||
        prop == "border-bottom-style" || prop == "border-left-style" ||
        prop == "border-block-start-style" || prop == "border-block-end-style" ||
        prop == "border-inline-start-style" || prop == "border-inline-end-style") {
        return check_single_kw({"none", "hidden", "dotted", "dashed", "solid",
                                "double", "groove", "ridge", "inset", "outset"});
    }
    if (prop == "border-block-style" || prop == "border-inline-style") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 2U) return false;
        auto is_bs = [](const std::vector<Token>& p, std::string& out_c) -> bool {
            if (p.size() != 1U || p[0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(p[0].text);
            if (lw == "none" || lw == "hidden" || lw == "dotted" || lw == "dashed" || lw == "solid" ||
                lw == "double" || lw == "groove" || lw == "ridge" || lw == "inset" || lw == "outset") {
                out_c = lw;
                return true;
            }
            return false;
        };
        std::string c1, c2;
        if (!is_bs(parts[0], c1)) return false;
        if (parts.size() == 2U && !is_bs(parts[1], c2)) return false;
        if (out_canonical != nullptr) *out_canonical = (c2.empty() || c1 == c2) ? c1 : (c1 + " " + c2);
        return true;
    }
    if (prop == "outline-style") {
        return check_single_kw({"none", "hidden", "dotted", "dashed", "solid",
                                "double", "groove", "ridge", "inset", "outset", "auto"});
    }
    if (prop == "border-top-width" || prop == "border-right-width" ||
        prop == "border-bottom-width" || prop == "border-left-width" || prop == "outline-width" ||
        prop == "border-block-start-width" || prop == "border-block-end-width" ||
        prop == "border-inline-start-width" || prop == "border-inline-end-width") {
        if (check_single_kw({"thin", "medium", "thick"})) return true;
        return canonicalize_length_or_pct_tok(toks, false, false, false, out_canonical);
    }
    if (prop == "border-block-width" || prop == "border-inline-width") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 2U) return false;
        auto parse_bw = [&](const std::vector<Token>& p, std::string& out_c) -> bool {
            if (p.size() == 1U && p[0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(p[0].text);
                if (lw == "thin" || lw == "medium" || lw == "thick") { out_c = lw; return true; }
                return false;
            }
            return canonicalize_length_or_pct_tok(p, false, false, false, &out_c);
        };
        std::string c1, c2;
        if (!parse_bw(parts[0], c1)) return false;
        if (parts.size() == 2U && !parse_bw(parts[1], c2)) return false;
        if (out_canonical != nullptr) *out_canonical = (c2.empty() || c1 == c2) ? c1 : (c1 + " " + c2);
        return true;
    }
    if (prop == "caption-side") {
        return check_single_kw({"top", "bottom", "block-start", "block-end",
                                "inline-start", "inline-end"});
    }
    if (prop == "empty-cells") {
        return check_single_kw({"show", "hide"});
    }
    if (prop == "zoom") {
        if (check_single_kw({"normal"})) {
            if (out_canonical != nullptr) *out_canonical = "1";
            return true;
        }
        if (toks.size() == 1U &&
            (toks[0].kind == TokenKind::Number || toks[0].kind == TokenKind::Percentage) &&
            toks[0].number_value >= 0.0) {
            set_canon_default();
            return true;
        }
        if (validate_scalar_or_math(toks, true, out_canonical, false)) return true;
        std::string tmp_canon;
        if (canonicalize_css_math_value(toks, CalcValueDomain::Percentage, true, false, tmp_canon)) {
            if (out_canonical != nullptr) *out_canonical = std::move(tmp_canon);
            return true;
        }
        return false;
    }
    if (prop == "vertical-align") {
        if (check_single_kw({"baseline", "sub", "super", "text-top", "text-bottom",
                             "middle", "top", "bottom"})) {
            return true;
        }
        return canonicalize_length_or_pct_tok(toks, true, true, false, out_canonical);
    }
    if (prop == "border-spacing") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 2U) return false;
        std::string canon_bs;
        for (size_t pi = 0U; pi < parts.size(); ++pi) {
            std::string canon_p;
            if (!canonicalize_length_or_pct_tok(parts[pi], false, false, false, &canon_p)) {
                return false;
            }
            if (pi > 0U) canon_bs.push_back(' ');
            canon_bs.append(canon_p);
        }
        if (out_canonical != nullptr) *out_canonical = std::move(canon_bs);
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
                lw == "revert" || lw == "revert-layer" || lw == "revert-rule") {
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
    if (prop == "border" || prop == "border-top" || prop == "border-right" ||
        prop == "border-bottom" || prop == "border-left") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 3U) return false;
        std::string out_b;
        for (size_t pi = 0U; pi < parts.size(); ++pi) {
            const auto& p = parts[pi];
            std::string pc;
            if (p.size() == 1U && p[0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(p[0].text);
                if (lw == "thin" || lw == "medium" || lw == "thick" ||
                    lw == "none" || lw == "hidden" || lw == "dotted" || lw == "dashed" ||
                    lw == "solid" || lw == "double" || lw == "groove" || lw == "ridge" ||
                    lw == "inset" || lw == "outset") {
                    pc = lw;
                } else {
                    pc = serialize_token_slice(p, 0U, p.size());
                }
            } else if (!canonicalize_length_or_pct_tok(p, false, false, false, &pc)) {
                pc = serialize_token_slice(p, 0U, p.size());
            }
            if (pi > 0U) out_b.push_back(' ');
            out_b.append(pc);
        }
        if (out_canonical != nullptr) *out_canonical = std::move(out_b);
        return true;
    }
    if (prop == "font-stretch" || prop == "font-width") {
        /* CSS Fonts 4 §2.2: single keyword or single non-negative <percentage> (no ranges outside @font-face). */
        if (check_single_kw({"normal", "ultra-condensed", "extra-condensed", "condensed",
                             "semi-condensed", "semi-expanded", "expanded", "extra-expanded",
                             "ultra-expanded"})) {
            return true;
        }
        const auto parts = split_tokens_by_space(toks);
        if (parts.size() != 1U) return false;
        const auto& p = parts[0];
        if (p.size() == 1U && p[0].kind == TokenKind::Percentage) {
            if (!std::isfinite(p[0].number_value) || p[0].number_value < 0.0) return false;
            if (out_canonical != nullptr) *out_canonical = format_canon_number(p[0].number_value) + "%";
            return true;
        }
        if (token_slice_is_calc(p)) {
            std::string pc;
            if (!canonicalize_css_math_value(p, CalcValueDomain::Percentage, true, false, pc)) {
                return false;
            }
            if (out_canonical != nullptr) *out_canonical = std::move(pc);
            return true;
        }
        return false;
    }
    if (prop == "font-palette") {
        std::string pm_canon;
        if (canonicalize_palette_mix_tokens(toks, nullptr, pm_canon)) {
            if (out_canonical != nullptr) *out_canonical = std::move(pm_canon);
            return true;
        }
        /* Reject malformed palette-mix() calls; allow normal/light/dark/<dashed-ident>. */
        if (!toks.empty() && toks[0].kind == TokenKind::Function &&
            ascii_lower(toks[0].text) == "palette-mix") {
            return false;
        }
        if (toks.size() == 1U && toks[0].kind == TokenKind::Ident) {
            const std::string lw = ascii_lower(toks[0].text);
            if (lw == "normal" || lw == "light" || lw == "dark" ||
                (toks[0].text.size() >= 2U && toks[0].text[0] == '-' && toks[0].text[1] == '-')) {
                set_canon_default();
                return true;
            }
        }
        return false;
    }
    if (prop == "font-size-adjust") {
        /* CSS Fonts 5 §2.6: none | [ex-height | cap-height | ch-width | ic-width | ic-height]? [from-font | <number [0,∞]>] */
        if (check_single_kw({"none"})) return true;
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 2U) return false;
        auto is_metric_kw = [](std::string_view lw) -> bool {
            return lw == "ex-height" || lw == "cap-height" || lw == "ch-width" ||
                   lw == "ic-width" || lw == "ic-height";
        };
        auto is_adjust_num = [](const std::vector<Token>& pt, std::string& out_c) -> bool {
            if (pt.size() == 1U && pt[0].kind == TokenKind::Ident &&
                ascii_lower(pt[0].text) == "from-font") {
                out_c = "from-font";
                return true;
            }
            if (pt.size() == 1U && pt[0].kind == TokenKind::Number) {
                if (!std::isfinite(pt[0].number_value) || pt[0].number_value < 0.0) return false;
                out_c = serialize_token_slice(pt, 0U, 1U);
                return true;
            }
            if (token_slice_is_calc(pt)) {
                return canonicalize_css_math_value(pt, CalcValueDomain::Number, false, true, out_c);
            }
            return false;
        };
        std::string canon;
        if (parts.size() == 1U) {
            if (!is_adjust_num(parts[0], canon)) return false;
        } else {
            if (parts[0].size() != 1U || parts[0][0].kind != TokenKind::Ident) return false;
            const std::string mkw = ascii_lower(parts[0][0].text);
            if (!is_metric_kw(mkw)) return false;
            std::string val_c;
            if (!is_adjust_num(parts[1], val_c)) return false;
            canon = (mkw == "ex-height") ? val_c : (mkw + " " + val_c);
        }
        if (out_canonical != nullptr) *out_canonical = std::move(canon);
        return true;
    }
    if (prop == "background" || prop == "background-image" ||
        prop == "border-image-source" || prop == "content" ||
        prop == "cursor" || prop == "list-style-image" ||
        prop == "mask-image" || prop == "shape-outside") {
        return validate_css_image_property_tokens(prop, toks, out_canonical, recursion_depth);
    }
    if (prop == "filter" || prop == "backdrop-filter") {
        if (check_single_kw({"none"})) return true;
        const auto fns = split_tokens_by_space(toks);
        if (fns.empty()) return false;
        GravityCssCalcContext fctx{};
        fctx.viewport_width_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_WIDTH);
        fctx.viewport_height_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT);
        fctx.root_font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
        fctx.font_px = fctx.root_font_px;
        fctx.percentage_basis_px = -1.0F;
        for (const auto& grp : fns) {
            if (grp.size() < 3U || grp[0].kind != TokenKind::Function ||
                grp.back().kind != TokenKind::RightParen) {
                return false;
            }
            const std::string fn = ascii_lower(grp[0].text);
            std::vector<Token> inner(grp.begin() + 1U, grp.end() - 1U);
            if (fn == "hue-rotate") {
                if (inner.size() == 1U) {
                    if (inner[0].kind == TokenKind::Number && inner[0].number_value == 0.0) continue;
                    double deg = 0.0;
                    if (inner[0].kind == TokenKind::Dimension &&
                        evaluate_angle_calc_deg(inner, 0U, inner.size(), fctx, deg)) {
                        continue;
                    }
                    return false;
                }
                double deg = 0.0;
                if (!token_slice_is_calc(inner) ||
                    !evaluate_angle_calc_deg(inner, 0U, inner.size(), fctx, deg)) {
                    return false;
                }
            } else if (fn == "opacity") {
                bool is_p = false;
                double dv = 0.0;
                if (inner.size() == 1U &&
                    (inner[0].kind == TokenKind::Number || inner[0].kind == TokenKind::Percentage)) {
                    if (inner[0].number_value < 0.0) return false;
                } else if (!token_slice_is_calc(inner) ||
                           !evaluate_scalar_or_pct_calc_ex(inner, 0U, inner.size(), fctx,
                                                           true, true, is_p, dv)) {
                    return false;
                }
            }
        }
        set_canon_default();
        return true;
    }
    if (prop == "offset-rotate") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 2U) return false;
        GravityCssCalcContext octx{};
        octx.viewport_width_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_WIDTH);
        octx.viewport_height_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT);
        octx.root_font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
        octx.font_px = octx.root_font_px;
        octx.percentage_basis_px = -1.0F;
        bool saw_kw = false, saw_ang = false;
        for (const auto& p : parts) {
            if (p.size() == 1U && p[0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(p[0].text);
                if ((lw == "auto" || lw == "reverse") && !saw_kw) {
                    saw_kw = true;
                    continue;
                }
                return false;
            }
            if (saw_ang) return false;
            double deg = 0.0;
            if (!evaluate_angle_calc_deg(p, 0U, p.size(), octx, deg)) return false;
            saw_ang = true;
        }
        set_canon_default();
        return true;
    }
    if (prop == "offset-path") {
        if (check_single_kw({"none"})) return true;
        GravityCssCalcContext octx{};
        octx.viewport_width_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_WIDTH);
        octx.viewport_height_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT);
        octx.root_font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
        octx.font_px = octx.root_font_px;
        octx.percentage_basis_px = -1.0F;
        octx.percentage_basis_px = -1.0F;
        if (toks.size() >= 3U && toks[0].kind == TokenKind::Function &&
            ascii_lower(toks[0].text) == "ray" && toks.back().kind == TokenKind::RightParen) {
            std::vector<Token> inner(toks.begin() + 1U, toks.end() - 1U);
            const auto parts = split_tokens_by_space(inner);
            if (parts.empty()) return false;
            double deg = 0.0;
            bool saw_ang = false;
            for (const auto& p : parts) {
                if (p.size() == 1U && p[0].kind == TokenKind::Ident) {
                    const std::string lw = ascii_lower(p[0].text);
                    if (lw == "closest-side" || lw == "closest-corner" || lw == "farthest-side" ||
                        lw == "farthest-corner" || lw == "sides" || lw == "contain" || lw == "at") {
                        continue;
                    }
                }
                if (!saw_ang && evaluate_angle_calc_deg(p, 0U, p.size(), octx, deg)) {
                    saw_ang = true;
                    continue;
                }
                return false;
            }
            if (!saw_ang) return false;
        }
        set_canon_default();
        return true;
    }
    if (prop == "column-count") {
        if (check_single_kw({"auto"})) return true;
        if (toks.size() == 1U && toks[0].kind == TokenKind::Number &&
            toks[0].number_is_int && toks[0].number_value >= 1.0) {
            set_canon_default();
            return true;
        }
        return validate_scalar_or_math(toks, false, out_canonical);
    }
    if (prop == "font-feature-settings") {
        if (check_single_kw({"normal"})) return true;
        if (has_edge_or_empty_comma(toks)) return false;
        const auto items = split_tokens_by_comma(toks);
        if (items.empty()) return false;
        std::string out_ffs;
        for (size_t ii = 0U; ii < items.size(); ++ii) {
            const auto parts = split_tokens_by_space(items[ii]);
            if (parts.empty() || parts.size() > 2U) return false;
            constexpr size_t kFeatureTagLen = 4U;
            constexpr unsigned char kOpenTypeTagAsciiMin = 0x20U;
            constexpr unsigned char kOpenTypeTagAsciiMax = 0x7EU;
            if (parts[0].size() != 1U || parts[0][0].kind != TokenKind::String ||
                parts[0][0].text.size() != kFeatureTagLen) {
                return false;
            }
            for (unsigned char ch : parts[0][0].text) {
                if (ch < kOpenTypeTagAsciiMin || ch > kOpenTypeTagAsciiMax) return false;
            }
            std::string entry = "\"";
            for (const char ch : parts[0][0].text) {
                if (ch == '"' || ch == '\\') entry.push_back('\\');
                entry.push_back(ch);
            }
            entry.push_back('"');
            if (parts.size() == 2U) {
                const auto& vp = parts[1];
                if (vp.size() == 1U && vp[0].kind == TokenKind::Ident) {
                    const std::string lw = ascii_lower(vp[0].text);
                    if (lw == "off") entry.append(" 0");
                    else if (lw != "on") return false;
                } else if (vp.size() == 1U && vp[0].kind == TokenKind::Number) {
                    if (!vp[0].number_is_int || vp[0].number_value < 0.0) return false;
                    if (vp[0].number_value != 1.0) {
                        entry.push_back(' ');
                        entry.append(format_canon_number(vp[0].number_value));
                    }
                } else {
                    std::string mc;
                    if (!validate_scalar_or_math(vp, false, &mc)) return false;
                    if (mc != "1") { entry.push_back(' '); entry.append(mc); }
                }
            }
            if (ii > 0U) out_ffs.append(", ");
            out_ffs.append(entry);
        }
        if (out_canonical != nullptr) *out_canonical = std::move(out_ffs);
        return true;
    }
    if (prop == "initial-letter") {
        if (check_single_kw({"normal"})) return true;
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 2U) return false;
        if (parts[0].size() == 1U && parts[0][0].kind == TokenKind::Number) {
            if (parts[0][0].number_value < 1.0) return false;
        } else if (!validate_scalar_or_math(parts[0], false, nullptr)) {
            return false;
        }
        if (parts.size() == 2U) {
            const auto& p1 = parts[1];
            if (p1.size() == 1U && p1[0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(p1[0].text);
                if (lw != "drop" && lw != "raise") return false;
            } else if (p1.size() == 1U && p1[0].kind == TokenKind::Number) {
                if (!p1[0].number_is_int || p1[0].number_value < 1.0) return false;
            } else if (!validate_scalar_or_math(p1, false, nullptr)) {
                return false;
            }
        }
        set_canon_default();
        return true;
    }
    if (prop == "box-shadow") {
        /* CSS Backgrounds 3 §7.1: none | [ color? && <length>{2,4} && inset? ]# with adjacent lengths. */
        if (check_single_kw({"none"})) return true;
        if (toks.empty() || toks.front().kind == TokenKind::Comma || toks.back().kind == TokenKind::Comma) {
            return false;
        }
        const auto items = split_tokens_by_comma(toks);
        if (items.empty()) return false;
        constexpr size_t kMinBoxShadowLengths = 2U;
        constexpr size_t kMaxBoxShadowLengths = 4U;
        constexpr size_t kBlurRadiusIndex = 2U;
        std::string bs_canon;
        for (size_t ii = 0U; ii < items.size(); ++ii) {
            const auto& it = items[ii];
            if (it.empty()) return false;
            const auto parts = split_tokens_by_space(it);
            if (parts.empty()) return false;
            bool saw_inset = false;
            bool saw_color = false;
            bool lengths_started = false;
            bool lengths_closed = false;
            size_t len_count = 0U;
            std::string col_str;
            std::vector<std::string> len_strs;
            len_strs.reserve(kMaxBoxShadowLengths);
            for (const auto& p : parts) {
                if (p.empty()) continue;
                if (p.size() == 1U && p[0].kind == TokenKind::Ident && ascii_lower(p[0].text) == "inset") {
                    if (saw_inset) return false;
                    saw_inset = true;
                    if (lengths_started) lengths_closed = true;
                    continue;
                }
                std::string len_c;
                if (canonicalize_length_or_pct_tok(p, false, true, false, &len_c)) {
                    if (lengths_closed || len_count >= kMaxBoxShadowLengths) return false;
                    if (len_count == kBlurRadiusIndex && p.size() == 1U &&
                        (p[0].kind == TokenKind::Dimension || p[0].kind == TokenKind::Number) &&
                        p[0].number_value < 0.0) {
                        return false;
                    }
                    lengths_started = true;
                    ++len_count;
                    len_strs.push_back(std::move(len_c));
                    continue;
                }
                std::string parsed_col_str;
                GravityCssColor parsed_col{};
                if (!saw_color && parse_color_from_tokens(p, GravityCssColor{0, 0, 0, 255}, parsed_col)) {
                    saw_color = true;
                    if (lengths_started) lengths_closed = true;
                    if (!format_specified_css_color(p, col_str)) col_str = serialize_tokens(p, 0U, p.size());
                    continue;
                }
                return false;
            }
            if (len_count < kMinBoxShadowLengths || len_count > kMaxBoxShadowLengths) return false;
            if (ii > 0U) bs_canon.append(", ");
            if (!col_str.empty()) {
                bs_canon.append(col_str);
                bs_canon.push_back(' ');
            }
            for (size_t li = 0U; li < len_strs.size(); ++li) {
                if (li > 0U) bs_canon.push_back(' ');
                bs_canon.append(len_strs[li]);
            }
            if (saw_inset) bs_canon.append(" inset");
        }
        if (out_canonical != nullptr) *out_canonical = std::move(bs_canon);
        return true;
    }
    auto serialize_font_family_group = [](const std::vector<Token>& grp) -> std::string {
        if (grp.size() == 1U && grp[0].kind == TokenKind::String) {
            /* CSSOM §6.7.2: serialize string tokens with proper quote/backslash escaping. */
            std::string out;
            out.reserve(grp[0].text.size() + 2U);
            out.push_back('"');
            for (const unsigned char ch : grp[0].text) {
                if (ch == '"' || ch == '\\') {
                    out.push_back('\\');
                    out.push_back(static_cast<char>(ch));
                } else if (ch == '\0') {
                    out.append("\\fffd");
                } else if (ch <= 0x1FU || ch == 0x7FU) {
                    char hex[8]{};
                    std::snprintf(hex, sizeof(hex), "\\%x ", ch);
                    out.append(hex);
                } else {
                    out.push_back(static_cast<char>(ch));
                }
            }
            out.push_back('"');
            return out;
        }
        return serialize_token_slice_verbatim(grp, 0U, grp.size());
    };
    if (prop == "font-family") {
        /* CSS Fonts 4 §2.1: <family-name> = <string> | <ident>+ (no dimensions/numbers/CSS-wide keywords). */
        auto is_generic_family_kw = [](std::string_view lw) noexcept -> bool {
            return lw == "serif" || lw == "sans-serif" || lw == "monospace" ||
                   lw == "cursive" || lw == "fantasy" || lw == "system-ui" ||
                   lw == "ui-serif" || lw == "ui-sans-serif" || lw == "ui-monospace" ||
                   lw == "ui-rounded" || lw == "math" || lw == "fangsong" || lw == "emoji";
        };
        auto is_forbidden_family_kw = [](std::string_view lw) noexcept -> bool {
            return lw == "initial" || lw == "inherit" || lw == "unset" ||
                   lw == "revert" || lw == "revert-layer" || lw == "revert-rule" ||
                   lw == "default";
        };
        auto can_unquote_family_string = [&](std::string_view s) noexcept -> bool {
            if (s.empty()) return false;
            size_t word_cnt = 0U;
            size_t i = 0U;
            std::string single_word;
            while (i < s.size()) {
                if (i > 0U) {
                    if (s[i] != ' ') return false;
                    ++i;
                    if (i >= s.size() || s[i] == ' ') return false;
                }
                const size_t ws = i;
                constexpr unsigned char kNonAsciiByteMin = 0x80U;
                const unsigned char c0 = static_cast<unsigned char>(s[i]);
                if (!((c0 >= 'a' && c0 <= 'z') || (c0 >= 'A' && c0 <= 'Z') || c0 == '_' || c0 >= kNonAsciiByteMin)) {
                    return false;
                }
                ++i;
                while (i < s.size() && s[i] != ' ') {
                    const unsigned char ck = static_cast<unsigned char>(s[i]);
                    if (!((ck >= 'a' && ck <= 'z') || (ck >= 'A' && ck <= 'Z') ||
                          (ck >= '0' && ck <= '9') || ck == '_' || ck == '-' || ck >= kNonAsciiByteMin)) {
                        return false;
                    }
                    ++i;
                }
                if (word_cnt == 0U) single_word = ascii_lower(s.substr(ws, i - ws));
                ++word_cnt;
            }
            if (word_cnt == 0U) return false;
            if (word_cnt == 1U && (is_generic_family_kw(single_word) || is_forbidden_family_kw(single_word))) {
                return false;
            }
            return true;
        };
        if (has_edge_or_empty_comma(toks)) return false;
        const auto comma_split = split_tokens_by_comma(toks);
        if (comma_split.empty()) return false;
        std::string canon;
        for (size_t ci = 0U; ci < comma_split.size(); ++ci) {
            const auto& seg = comma_split[ci];
            if (seg.empty()) return false;
            const auto parts = split_tokens_by_space(seg);
            if (parts.empty()) return false;
            bool is_quoted = false;
            size_t total_toks = 0U;
            bool all_generic = true;
            for (const auto& grp : parts) {
                for (const Token& tk : grp) {
                    ++total_toks;
                    if (tk.kind == TokenKind::String) {
                        if (total_toks > 1U) return false;
                        is_quoted = true;
                        all_generic = false;
                    } else if (tk.kind == TokenKind::Ident) {
                        if (is_quoted) return false;
                        if (!is_generic_family_kw(ascii_lower(tk.text))) all_generic = false;
                    } else {
                        return false;
                    }
                }
            }
            if (!is_quoted && total_toks > 1U && all_generic) {
                return false;
            }
            if (!is_quoted && total_toks == 1U) {
                const std::string lw = ascii_lower(parts[0][0].text);
                if (is_forbidden_family_kw(lw)) return false;
            }
            if (ci > 0U) canon.append(", ");
            if (!is_quoted && total_toks == 1U) {
                const std::string lw = ascii_lower(parts[0][0].text);
                if (is_generic_family_kw(lw)) {
                    canon.append(lw);
                    continue;
                }
            }
            if (is_quoted && parts.size() == 1U && parts[0].size() == 1U &&
                can_unquote_family_string(parts[0][0].text)) {
                canon.append(parts[0][0].text);
                continue;
            }
            for (size_t gi = 0U; gi < parts.size(); ++gi) {
                if (gi > 0U) canon.push_back(' ');
                canon.append(serialize_font_family_group(parts[gi]));
            }
        }
        if (out_canonical != nullptr) *out_canonical = std::move(canon);
        return true;
    }
    if (prop == "font") {
        /* CSS Fonts 4 §3.1: system font keywords are valid standalone font shorthand values. */
        if (check_single_kw({"caption", "icon", "menu", "message-box", "small-caption", "status-bar"})) {
            return true;
        }
        const auto comma_split = split_tokens_by_comma(toks);
        const auto head_parts = split_tokens_by_space(comma_split.empty() ? toks : comma_split[0]);
        auto is_font_size_kw = [](std::string_view lw) noexcept -> bool {
            return lw == "xx-small" || lw == "x-small" || lw == "small" || lw == "medium" ||
                   lw == "large" || lw == "x-large" || lw == "xx-large" || lw == "xxx-large" ||
                   lw == "smaller" || lw == "larger";
        };
        auto is_valid_font_lh = [&](const std::vector<Token>& lh_toks, std::string& out_lh) -> bool {
            if (lh_toks.empty()) return false;
            if (lh_toks.size() == 1U && lh_toks[0].kind == TokenKind::Ident &&
                ascii_lower(lh_toks[0].text) == "normal") {
                out_lh = "normal";
                return true;
            }
            if (lh_toks.size() == 1U && lh_toks[0].kind == TokenKind::Number &&
                lh_toks[0].number_value >= 0.0) {
                out_lh = serialize_token_slice(lh_toks, 0U, lh_toks.size());
                return true;
            }
            return canonicalize_length_or_pct_tok(lh_toks, true, false, false, &out_lh);
        };
        auto is_valid_font_size = [&](const std::vector<Token>& sz_toks, std::string& out_sz) -> bool {
            if (sz_toks.empty()) return false;
            if (sz_toks.size() == 1U && sz_toks[0].kind == TokenKind::Ident) {
                const std::string slw = ascii_lower(sz_toks[0].text);
                if (!is_font_size_kw(slw)) return false;
                out_sz = slw;
                return true;
            }
            return canonicalize_length_or_pct_tok(sz_toks, true, false, false, &out_sz);
        };

        std::string font_style_s, font_variant_s, font_weight_s, font_stretch_s;
        std::string font_size_s, line_height_s;
        std::vector<std::string> family_head;
        bool saw_style = false, saw_variant = false, saw_weight = false, saw_stretch = false;
        bool expect_oblique_angle = false;
        size_t normal_cnt = 0U;
        bool saw_size = false, expect_lh = false, saw_family = false;
        constexpr size_t kMaxFontPreSizeSlots = 4U;
        constexpr double kFontObliqueMinDeg = -90.0;
        constexpr double kFontObliqueMaxDeg = 90.0;
        constexpr double kFontObliqueDefaultDeg = 14.0;
        constexpr double kFontAngleEps = 1e-6;
        constexpr double kFontPi = 3.14159265358979323846;
        constexpr double kFontRadToDeg = 180.0 / kFontPi;
        constexpr double kFontGradToDeg = 0.9;
        constexpr double kFontTurnToDeg = 360.0;
        for (const auto& grp : head_parts) {
            if (grp.empty()) continue;
            if (!saw_size) {
                if (expect_oblique_angle) {
                    expect_oblique_angle = false;
                    bool got_ob_ang = false;
                    std::string ob_str;
                    if (grp.size() == 1U && grp[0].kind == TokenKind::Dimension) {
                        const std::string au = ascii_lower(grp[0].unit);
                        if (au == "deg" || au == "rad" || au == "grad" || au == "turn") {
                            double ob_deg = grp[0].number_value;
                            if (au == "rad") ob_deg *= kFontRadToDeg;
                            else if (au == "grad") ob_deg *= kFontGradToDeg;
                            else if (au == "turn") ob_deg *= kFontTurnToDeg;
                            if (!std::isfinite(ob_deg) || ob_deg < kFontObliqueMinDeg ||
                                ob_deg > kFontObliqueMaxDeg) {
                                return false;
                            }
                            got_ob_ang = true;
                            if (std::fabs(ob_deg - kFontObliqueDefaultDeg) >= kFontAngleEps) {
                                ob_str = format_canon_number(ob_deg) + "deg";
                            }
                        }
                    } else if (token_slice_is_calc(grp)) {
                        std::string ac;
                        bool is_c = false;
                        double cv = 0.0;
                        if (canonicalize_css_math_value(grp, CalcValueDomain::Angle, false, true, ac, &is_c, &cv)) {
                            got_ob_ang = true;
                            ob_str = std::move(ac);
                        }
                    }
                    if (got_ob_ang) {
                        if (!ob_str.empty()) font_style_s = "oblique " + ob_str;
                        continue;
                    }
                }
                if (grp.size() == 1U && grp[0].kind == TokenKind::Ident) {
                    const std::string lw = ascii_lower(grp[0].text);
                    if (lw == "normal") {
                        ++normal_cnt;
                        continue;
                    }
                    if (lw == "italic" || lw == "oblique") {
                        if (saw_style) return false;
                        saw_style = true;
                        font_style_s = lw;
                        expect_oblique_angle = (lw == "oblique");
                        continue;
                    }
                    if (lw == "small-caps") {
                        if (saw_variant) return false;
                        saw_variant = true;
                        font_variant_s = lw;
                        continue;
                    }
                    if (lw == "bold" || lw == "bolder" || lw == "lighter") {
                        if (saw_weight) return false;
                        saw_weight = true;
                        font_weight_s = lw;
                        continue;
                    }
                    if (lw == "ultra-condensed" || lw == "extra-condensed" || lw == "condensed" ||
                        lw == "semi-condensed" || lw == "semi-expanded" || lw == "expanded" ||
                        lw == "extra-expanded" || lw == "ultra-expanded") {
                        if (saw_stretch) return false;
                        saw_stretch = true;
                        font_stretch_s = lw;
                        continue;
                    }
                    if (is_font_size_kw(lw)) {
                        saw_size = true;
                        font_size_s = lw;
                        continue;
                    }
                    return false;
                }
                if (grp.size() == 1U && grp[0].kind == TokenKind::Number &&
                    grp[0].number_value >= 1.0 && grp[0].number_value <= 1000.0) {
                    if (saw_weight) return false;
                    saw_weight = true;
                    font_weight_s = serialize_token_slice(grp, 0U, grp.size());
                    continue;
                }
                if (!saw_weight && token_slice_is_calc(grp)) {
                    std::string wc;
                    if (canonicalize_css_math_value(grp, CalcValueDomain::Number, false, true, wc)) {
                        saw_weight = true;
                        font_weight_s = std::move(wc);
                        continue;
                    }
                }
                size_t slash_idx = grp.size();
                size_t pd = 0U;
                for (size_t k = 0U; k < grp.size(); ++k) {
                    if (grp[k].kind == TokenKind::Function || grp[k].kind == TokenKind::LeftParen) ++pd;
                    else if (grp[k].kind == TokenKind::RightParen && pd > 0U) --pd;
                    else if (pd == 0U && grp[k].kind == TokenKind::Delim && grp[k].delim == '/') {
                        slash_idx = k;
                        break;
                    }
                }
                std::vector<Token> sz(grp.begin(), grp.begin() + static_cast<ptrdiff_t>(slash_idx));
                if (!is_valid_font_size(sz, font_size_s)) return false;
                saw_size = true;
                if (slash_idx < grp.size()) {
                    if (slash_idx + 1U == grp.size()) {
                        expect_lh = true;
                    } else {
                        std::vector<Token> lh(grp.begin() + static_cast<ptrdiff_t>(slash_idx + 1U), grp.end());
                        if (!is_valid_font_lh(lh, line_height_s)) return false;
                    }
                }
            } else if (grp.size() == 1U && grp[0].kind == TokenKind::Delim && grp[0].delim == '/' &&
                       !expect_lh && !saw_family) {
                expect_lh = true;
            } else if (expect_lh) {
                if (!is_valid_font_lh(grp, line_height_s)) return false;
                expect_lh = false;
            } else {
                for (const Token& tk : grp) {
                    if (tk.kind != TokenKind::Ident && tk.kind != TokenKind::String) return false;
                }
                family_head.push_back(serialize_font_family_group(grp));
                saw_family = true;
            }
        }
        const size_t pre_size_slots =
            normal_cnt + (saw_style ? 1U : 0U) + (saw_variant ? 1U : 0U) +
            (saw_weight ? 1U : 0U) + (saw_stretch ? 1U : 0U);
        if (pre_size_slots > kMaxFontPreSizeSlots) return false;
        if (!saw_size || expect_lh || (!saw_family && comma_split.size() <= 1U)) return false;
        /* CSS Fonts 4 §2.1: validate both first family-head and every comma-separated fallback. */
        if (family_head.size() == 1U && !family_head[0].empty() &&
            family_head[0].front() != '"' && family_head[0].front() != '\'') {
            const std::string hlw = ascii_lower(family_head[0]);
            if (hlw == "initial" || hlw == "inherit" || hlw == "unset" ||
                hlw == "revert" || hlw == "revert-layer" || hlw == "default") {
                return false;
            }
        }
        if (family_head.size() > 1U) {
            bool saw_str = false;
            for (const std::string& fh : family_head) {
                if (!fh.empty() && (fh.front() == '"' || fh.front() == '\'')) saw_str = true;
            }
            if (saw_str) return false;
        }
        for (size_t ci = 1U; ci < comma_split.size(); ++ci) {
            const auto& seg = comma_split[ci];
            if (seg.empty()) return false;
            const auto sp = split_tokens_by_space(seg);
            if (sp.empty()) return false;
            bool is_q = false;
            size_t tc = 0U;
            for (const auto& sg : sp) {
                for (const Token& tk : sg) {
                    ++tc;
                    if (tk.kind == TokenKind::String) {
                        if (tc > 1U) return false;
                        is_q = true;
                    } else if (tk.kind == TokenKind::Ident) {
                        if (is_q) return false;
                    } else {
                        return false;
                    }
                }
            }
            if (!is_q && tc == 1U) {
                const std::string flw = ascii_lower(sp[0][0].text);
                if (flw == "initial" || flw == "inherit" || flw == "unset" ||
                    flw == "revert" || flw == "revert-layer" || flw == "default") {
                    return false;
                }
            }
        }
        if (out_canonical != nullptr) {
            std::string out;
            auto append_part = [&](std::string_view p) {
                if (p.empty()) return;
                if (!out.empty()) out.push_back(' ');
                out.append(p);
            };
            append_part(font_style_s);
            append_part(font_variant_s);
            append_part(font_weight_s);
            append_part(font_stretch_s);
            append_part(font_size_s);
            if (!line_height_s.empty() && line_height_s != "normal") {
                out.append(" / ");
                out.append(line_height_s);
            }
            std::string fam;
            for (size_t fi = 0U; fi < family_head.size(); ++fi) {
                if (fi > 0U) fam.push_back(' ');
                fam.append(family_head[fi]);
            }
            for (size_t ci = 1U; ci < comma_split.size(); ++ci) {
                const auto sp = split_tokens_by_space(comma_split[ci]);
                fam.append(", ");
                for (size_t gi = 0U; gi < sp.size(); ++gi) {
                    if (gi > 0U) fam.push_back(' ');
                    fam.append(serialize_font_family_group(sp[gi]));
                }
            }
            append_part(fam);
            *out_canonical = std::move(out);
        }
        return true;
    }
    if (prop == "word-break") {
        return check_single_kw({"normal", "break-all", "keep-all", "break-word", "auto-phrase", "manual"});
    }
    /* CSS Masking 1 strict grammar validation (prevents invalid values from parsing). */
    if (prop == "clip") {
        if (check_single_kw({"auto"})) return true;
        if (toks.size() >= 3U && toks[0].kind == TokenKind::Function &&
            ascii_lower(toks[0].text) == "rect" && toks.back().kind == TokenKind::RightParen) {
            std::vector<Token> inner(toks.begin() + 1U, toks.end() - 1U);
            auto parts = split_tokens_by_comma(inner);
            if (parts.size() == 1U) {
                parts = split_tokens_by_space(inner);
            }
            if (parts.size() != 4U) return false;
            std::string rect_c = "rect(";
            for (size_t pi = 0U; pi < parts.size(); ++pi) {
                std::vector<Token> pt;
                pt.reserve(parts[pi].size());
                for (const Token& tk : parts[pi]) {
                    if (tk.kind != TokenKind::Whitespace) pt.push_back(tk);
                }
                if (pi > 0U) rect_c.append(", ");
                if (pt.size() == 1U && pt[0].kind == TokenKind::Ident && ascii_lower(pt[0].text) == "auto") {
                    rect_c.append("auto");
                    continue;
                }
                std::string side_c;
                if (!canonicalize_length_or_pct_tok(pt, false, true, false, &side_c)) return false;
                rect_c.append(side_c);
            }
            rect_c.push_back(')');
            if (out_canonical != nullptr) *out_canonical = std::move(rect_c);
            return true;
        }
        return false;
    }
    if (prop == "clip-rule") {
        return check_single_kw({"nonzero", "evenodd"});
    }
    if (prop == "mask-type") {
        return check_single_kw({"luminance", "alpha"});
    }
    if (prop == "mask-mode") {
        if (has_edge_or_empty_comma(toks)) return false;
        const auto layers = split_tokens_by_comma(toks);
        if (layers.empty()) return false;
        std::string all;
        for (size_t li = 0U; li < layers.size(); ++li) {
            const auto sp = split_tokens_by_space(layers[li]);
            if (sp.size() != 1U || sp[0].size() != 1U || sp[0][0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(sp[0][0].text);
            if (lw != "alpha" && lw != "luminance" && lw != "match-source") return false;
            if (li > 0U) all.append(", ");
            all.append(lw);
        }
        if (out_canonical != nullptr) *out_canonical = std::move(all);
        return true;
    }
    if (prop == "mask-composite") {
        if (has_edge_or_empty_comma(toks)) return false;
        const auto layers = split_tokens_by_comma(toks);
        if (layers.empty()) return false;
        std::string all;
        for (size_t li = 0U; li < layers.size(); ++li) {
            const auto sp = split_tokens_by_space(layers[li]);
            if (sp.size() != 1U || sp[0].size() != 1U || sp[0][0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(sp[0][0].text);
            if (lw != "add" && lw != "subtract" && lw != "intersect" && lw != "exclude") return false;
            if (li > 0U) all.append(", ");
            all.append(lw);
        }
        if (out_canonical != nullptr) *out_canonical = std::move(all);
        return true;
    }
    if (prop == "mask-repeat") {
        if (has_edge_or_empty_comma(toks)) return false;
        const auto layers = split_tokens_by_comma(toks);
        if (layers.empty()) return false;
        std::string all;
        for (size_t li = 0U; li < layers.size(); ++li) {
            const auto sp = split_tokens_by_space(layers[li]);
            if (sp.empty() || sp.size() > 2U) return false;
            std::string layer_c;
            if (sp.size() == 1U) {
                if (sp[0].size() != 1U || sp[0][0].kind != TokenKind::Ident) return false;
                const std::string lw = ascii_lower(sp[0][0].text);
                if (lw != "repeat-x" && lw != "repeat-y" && lw != "repeat" &&
                    lw != "space" && lw != "round" && lw != "no-repeat") return false;
                layer_c = lw;
            } else {
                if (sp[0].size() != 1U || sp[0][0].kind != TokenKind::Ident ||
                    sp[1].size() != 1U || sp[1][0].kind != TokenKind::Ident) return false;
                const std::string a = ascii_lower(sp[0][0].text);
                const std::string b = ascii_lower(sp[1][0].text);
                auto ok_r = [](std::string_view w) noexcept {
                    return w == "repeat" || w == "space" || w == "round" || w == "no-repeat";
                };
                if (!ok_r(a) || !ok_r(b)) return false;
                if (a == b) layer_c = a;
                else if (a == "repeat" && b == "no-repeat") layer_c = "repeat-x";
                else if (a == "no-repeat" && b == "repeat") layer_c = "repeat-y";
                else layer_c = a + " " + b;
            }
            if (li > 0U) all.append(", ");
            all.append(layer_c);
        }
        if (out_canonical != nullptr) *out_canonical = std::move(all);
        return true;
    }
    if (prop == "mask-size") {
        if (has_edge_or_empty_comma(toks)) return false;
        const auto layers = split_tokens_by_comma(toks);
        if (layers.empty()) return false;
        std::string all;
        for (size_t li = 0U; li < layers.size(); ++li) {
            const auto sp = split_tokens_by_space(layers[li]);
            if (sp.empty() || sp.size() > 2U) return false;
            std::string layer_c;
            if (sp.size() == 1U && sp[0].size() == 1U && sp[0][0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(sp[0][0].text);
                if (lw != "cover" && lw != "contain" && lw != "auto") return false;
                layer_c = lw;
            } else {
                std::vector<std::string> vals;
                for (const auto& pt : sp) {
                    if (pt.size() == 1U && pt[0].kind == TokenKind::Ident &&
                        ascii_lower(pt[0].text) == "auto") {
                        vals.emplace_back("auto");
                    } else {
                        std::string vc;
                        if (!canonicalize_length_or_pct_tok(pt, true, false, false, &vc)) return false;
                        vals.push_back(std::move(vc));
                    }
                }
                if (vals.size() == 1U) {
                    layer_c = vals[0] + " auto";
                } else if (vals[0] == "auto" && vals[1] == "auto") {
                    layer_c = "auto";
                } else {
                    layer_c = vals[0] + " " + vals[1];
                }
            }
            if (li > 0U) all.append(", ");
            all.append(layer_c);
        }
        if (out_canonical != nullptr) *out_canonical = std::move(all);
        return true;
    }
    if (prop == "mask-position") {
        if (has_edge_or_empty_comma(toks)) return false;
        const auto layers = split_tokens_by_comma(toks);
        if (layers.empty()) return false;
        std::string all;
        for (size_t li = 0U; li < layers.size(); ++li) {
            CssPositionValue pv{};
            std::string layer_c;
            if (!parse_css_position_tokens_impl(layers[li], pv, &layer_c, false)) return false;
            if (li > 0U) all.append(", ");
            all.append(layer_c);
        }
        if (out_canonical != nullptr) *out_canonical = std::move(all);
        return true;
    }
    if (prop == "mask") {
        if (has_edge_or_empty_comma(toks)) return false;
        const auto layers = split_tokens_by_comma(toks);
        if (layers.empty()) return false;
        auto is_mask_box = [](std::string_view lw) noexcept -> bool {
            return lw == "content-box" || lw == "padding-box" || lw == "border-box" ||
                   lw == "fill-box" || lw == "stroke-box" || lw == "view-box";
        };
        auto is_mask_rep = [](std::string_view lw) noexcept -> bool {
            return lw == "repeat" || lw == "space" || lw == "round" || lw == "no-repeat";
        };
        for (const auto& ly : layers) {
            const auto sp = split_tokens_by_space(ly);
            if (sp.empty()) return false;
            bool saw_img = false, saw_mode = false, saw_comp = false, saw_rep = false;
            size_t box_cnt = 0U;
            size_t rep_cnt = 0U;
            bool after_slash = false;
            std::vector<Token> pos_toks, size_toks;
            bool pos_closed = false;
            bool size_has_kw_only = false;
            for (size_t k = 0U; k < sp.size(); ++k) {
                const auto& pt = sp[k];
                if (pt.size() == 1U && pt[0].kind == TokenKind::Delim && pt[0].delim == '/') {
                    if (after_slash || pos_toks.empty()) return false;
                    after_slash = true;
                    pos_closed = true;
                    continue;
                }
                if (after_slash) {
                    if (pt.size() == 1U && pt[0].kind == TokenKind::Ident) {
                        const std::string lw = ascii_lower(pt[0].text);
                        if (lw == "cover" || lw == "contain" || lw == "auto") {
                            if (!size_toks.empty() && (lw == "cover" || lw == "contain" || size_has_kw_only)) return false;
                            if (lw == "cover" || lw == "contain") size_has_kw_only = true;
                            for (const Token& t : pt) size_toks.push_back(t);
                            continue;
                        }
                        if (is_mask_box(lw) || lw == "no-clip" || lw == "alpha" || lw == "luminance" ||
                            lw == "match-source" || lw == "add" || lw == "subtract" || lw == "intersect" ||
                            lw == "exclude" || is_mask_rep(lw) || lw == "repeat-x" || lw == "repeat-y") {
                            after_slash = false;
                            /* fall through to normal token handling */
                        } else {
                            return false;
                        }
                    } else if (canonicalize_length_or_pct_tok(pt, true, false, false, nullptr)) {
                        if (size_has_kw_only) return false;
                        for (const Token& t : pt) size_toks.push_back(t);
                        continue;
                    } else {
                        return false;
                    }
                }
                if (pt.size() == 1U && pt[0].kind == TokenKind::Url) {
                    if (saw_img) return false;
                    if (!pos_toks.empty()) pos_closed = true;
                    saw_img = true;
                } else if (pt.size() >= 2U && pt[0].kind == TokenKind::Function) {
                    if (saw_img) return false;
                    const std::string fn = ascii_lower(pt[0].text);
                    if (fn == "linear-gradient" || fn == "radial-gradient" || fn == "conic-gradient" ||
                        fn == "repeating-linear-gradient" || fn == "repeating-radial-gradient" ||
                        fn == "repeating-conic-gradient" || fn == "url" || fn == "image-set" || fn == "cross-fade") {
                        std::string gr_err;
                        if (fn.find("gradient") != std::string::npos) {
                            /* CSS Syntax 3 §5.4.8: auto-close open function tokens at EOF. */
                            std::vector<Token> grad_toks = pt;
                            size_t open_parens = 0U;
                            for (const Token& gt : grad_toks) {
                                if (gt.kind == TokenKind::Function || gt.kind == TokenKind::LeftParen) {
                                    ++open_parens;
                                } else if (gt.kind == TokenKind::RightParen && open_parens > 0U) {
                                    --open_parens;
                                }
                            }
                            while (open_parens > 0U) {
                                grad_toks.push_back(Token{TokenKind::RightParen, ")", {}, 0.0, false, false, '\0'});
                                --open_parens;
                            }
                            if (!format_gradient_specified_string(
                                    grad_toks, GravityCssColor{0U, 0U, 0U, GRAVITY_CSS_CHANNEL_MAX}, gr_err)) {
                                return false;
                            }
                        }
                        if (!pos_toks.empty()) pos_closed = true;
                        saw_img = true;
                    } else if (canonicalize_length_or_pct_tok(pt, true, true, false, nullptr)) {
                        if (pos_closed) return false;
                        if (!pos_toks.empty()) pos_toks.push_back(Token{TokenKind::Whitespace, " ", {}, 0.0, false, false, '\0'});
                        for (const Token& t : pt) pos_toks.push_back(t);
                    } else {
                        return false;
                    }
                } else if (pt.size() == 1U && pt[0].kind == TokenKind::Ident) {
                    const std::string lw = ascii_lower(pt[0].text);
                    if (lw == "none") {
                        if (saw_img) return false;
                        if (!pos_toks.empty()) pos_closed = true;
                        saw_img = true;
                    } else if (lw == "alpha" || lw == "luminance" || lw == "match-source") {
                        if (saw_mode) return false;
                        if (!pos_toks.empty()) pos_closed = true;
                        saw_mode = true;
                    } else if (lw == "add" || lw == "subtract" || lw == "intersect" || lw == "exclude") {
                        if (saw_comp) return false;
                        if (!pos_toks.empty()) pos_closed = true;
                        saw_comp = true;
                    } else if (is_mask_box(lw)) {
                        if (++box_cnt > 2U) return false;
                        if (!pos_toks.empty()) pos_closed = true;
                    } else if (lw == "no-clip") {
                        if (++box_cnt > 2U) return false;
                        if (!pos_toks.empty()) pos_closed = true;
                    } else if (lw == "repeat-x" || lw == "repeat-y") {
                        if (saw_rep || rep_cnt > 0U) return false;
                        if (!pos_toks.empty()) pos_closed = true;
                        saw_rep = true;
                        rep_cnt = 2U;
                    } else if (is_mask_rep(lw)) {
                        if (saw_rep || rep_cnt >= 2U) return false;
                        if (!pos_toks.empty()) pos_closed = true;
                        ++rep_cnt;
                    } else if (lw == "left" || lw == "right" || lw == "top" || lw == "bottom" || lw == "center") {
                        if (pos_closed) return false;
                        if (!pos_toks.empty()) pos_toks.push_back(Token{TokenKind::Whitespace, " ", {}, 0.0, false, false, '\0'});
                        pos_toks.push_back(pt[0]);
                    } else {
                        return false;
                    }
                } else if (canonicalize_length_or_pct_tok(pt, true, true, false, nullptr)) {
                    if (pos_closed) return false;
                    if (!pos_toks.empty()) pos_toks.push_back(Token{TokenKind::Whitespace, " ", {}, 0.0, false, false, '\0'});
                    for (const Token& t : pt) pos_toks.push_back(t);
                } else {
                    return false;
                }
            }
            if (after_slash && size_toks.empty()) return false;
            if (!pos_toks.empty()) {
                CssPositionValue pv{};
                if (!parse_css_position_tokens(pos_toks, pv, nullptr)) return false;
            }
        }
        /* CSS Syntax 3 §5.4.8: auto-close any open function/paren blocks at EOF in canonical output. */
        size_t mask_open_parens = 0U;
        for (const Token& t : toks) {
            if (t.kind == TokenKind::Function || t.kind == TokenKind::LeftParen) {
                ++mask_open_parens;
            } else if (t.kind == TokenKind::RightParen && mask_open_parens > 0U) {
                --mask_open_parens;
            }
        }
        if (mask_open_parens > 0U) {
            std::vector<Token> closed_toks = toks;
            for (size_t k = 0U; k < mask_open_parens; ++k) {
                closed_toks.push_back(Token{TokenKind::RightParen, ")", {}, 0.0, false, false, '\0'});
            }
            if (out_canonical != nullptr) {
                *out_canonical = serialize_token_slice(closed_toks, 0U, closed_toks.size());
            }
        } else {
            set_canon_default();
        }
        return true;
    }
    if (prop == "clip-path") {
        if (check_single_kw({"none", "fill-box", "stroke-box", "view-box", "margin-box",
                             "border-box", "padding-box", "content-box", "half-border-box"})) {
            return true;
        }
        auto is_geom_box = [](std::string_view lw) noexcept -> bool {
            return lw == "fill-box" || lw == "stroke-box" || lw == "view-box" ||
                   lw == "margin-box" || lw == "border-box" || lw == "padding-box" ||
                   lw == "content-box" || lw == "half-border-box";
        };
        auto compact_box4 = [](std::vector<std::string> v) -> std::string {
            constexpr size_t kBoxFourSides = 4U;
            constexpr size_t kBoxThreeSides = 3U;
            constexpr size_t kBoxLeftIdx = 3U;
            if (v.size() == kBoxFourSides && v[kBoxLeftIdx] == v[1]) v.pop_back();
            if (v.size() == kBoxThreeSides && v[2] == v[0]) v.pop_back();
            if (v.size() == 2U && v[1] == v[0]) v.pop_back();
            std::string r;
            for (size_t i = 0U; i < v.size(); ++i) {
                if (i > 0U) r.push_back(' ');
                r.append(v[i]);
            }
            return r;
        };
        auto is_valid_shape_fn = [&](const std::vector<Token>& ft, std::string& out_fn) -> bool {
            if (ft.size() < 2U || ft[0].kind != TokenKind::Function || ft.back().kind != TokenKind::RightParen) {
                return false;
            }
            const std::string fn = ascii_lower(ft[0].text);
            std::vector<Token> inner(ft.begin() + 1U, ft.end() - 1U);
            if (fn == "url") {
                out_fn = serialize_token_slice(ft, 0U, ft.size());
                return true;
            }
            if (fn == "inset") {
                const auto sp = split_tokens_by_space(inner);
                if (sp.empty()) return false;
                size_t ri = sp.size();
                for (size_t k = 0U; k < sp.size(); ++k) {
                    if (sp[k].size() == 1U && sp[k][0].kind == TokenKind::Ident && ascii_lower(sp[k][0].text) == "round") {
                        ri = k; break;
                    }
                }
                if (ri == 0U || ri > 4U) return false;
                std::vector<std::string> sides;
                sides.reserve(ri);
                for (size_t k = 0U; k < ri; ++k) {
                    std::string lc;
                    if (!canonicalize_length_or_pct_tok(sp[k], true, true, false, &lc)) return false;
                    sides.push_back(std::move(lc));
                }
                std::vector<std::string> rh, rv;
                if (ri < sp.size()) {
                    if (ri + 1U >= sp.size()) return false;
                    size_t slash_c = 0U;
                    size_t side_n = 0U;
                    bool after_slash = false;
                    for (size_t k = ri + 1U; k < sp.size(); ++k) {
                        std::vector<Token> cur;
                        for (size_t ti = 0U; ti < sp[k].size(); ++ti) {
                            if (sp[k][ti].kind == TokenKind::Delim && sp[k][ti].delim == '/') {
                                if (!cur.empty()) {
                                    if (++side_n > 4U) return false;
                                    std::string rc;
                                    if (!canonicalize_length_or_pct_tok(cur, true, false, false, &rc)) return false;
                                    (after_slash ? rv : rh).push_back(std::move(rc));
                                    cur.clear();
                                }
                                if (after_slash || side_n == 0U) return false;
                                after_slash = true; side_n = 0U; ++slash_c;
                            } else {
                                cur.push_back(sp[k][ti]);
                            }
                        }
                        if (!cur.empty()) {
                            if (++side_n > 4U) return false;
                            std::string rc;
                            if (!canonicalize_length_or_pct_tok(cur, true, false, false, &rc)) return false;
                            (after_slash ? rv : rh).push_back(std::move(rc));
                        }
                    }
                    if (side_n == 0U || slash_c > 1U) return false;
                }
                out_fn = "inset(" + compact_box4(std::move(sides));
                if (!rh.empty()) {
                    const std::string sh = compact_box4(std::move(rh));
                    const std::string sv = rv.empty() ? std::string{} : compact_box4(std::move(rv));
                    out_fn.append(" round ");
                    out_fn.append(sh);
                    if (!sv.empty() && sv != sh) {
                        out_fn.append(" / ");
                        out_fn.append(sv);
                    }
                }
                out_fn.push_back(')');
                return true;
            }
            if (fn == "circle" || fn == "ellipse") {
                const auto sp = split_tokens_by_space(inner);
                size_t ati = sp.size();
                for (size_t k = 0U; k < sp.size(); ++k) {
                    if (sp[k].size() == 1U && sp[k][0].kind == TokenKind::Ident && ascii_lower(sp[k][0].text) == "at") {
                        ati = k; break;
                    }
                }
                const size_t max_r = (fn == "circle") ? 1U : 2U;
                if (ati > max_r) return false;
                std::vector<std::string> rads;
                for (size_t k = 0U; k < ati; ++k) {
                    if (sp[k].size() == 1U && sp[k][0].kind == TokenKind::Ident) {
                        const std::string lw = ascii_lower(sp[k][0].text);
                        if (lw != "closest-side" && lw != "farthest-side") return false;
                        rads.push_back(lw);
                    } else {
                        std::string rc;
                        if (!canonicalize_length_or_pct_tok(sp[k], true, false, false, &rc)) return false;
                        rads.push_back(std::move(rc));
                    }
                }
                std::string pos_c;
                if (ati < sp.size()) {
                    if (ati + 1U >= sp.size()) return false;
                    std::vector<Token> pt;
                    for (size_t k = ati + 1U; k < sp.size(); ++k) {
                        if (!pt.empty()) pt.push_back(Token{TokenKind::Whitespace, " ", {}, 0.0, false, false, '\0'});
                        pt.insert(pt.end(), sp[k].begin(), sp[k].end());
                    }
                    CssPositionValue pv{};
                    if (!parse_css_position_tokens_impl(pt, pv, &pos_c)) return false;
                }
                if (fn == "circle" && rads.size() == 1U && rads[0] == "closest-side") rads.clear();
                if (fn == "ellipse" &&
                    ((rads.size() == 1U && rads[0] == "closest-side") ||
                     (rads.size() == 2U && rads[0] == "closest-side" && rads[1] == "closest-side"))) {
                    rads.clear();
                }
                out_fn = fn + "(";
                for (size_t i = 0U; i < rads.size(); ++i) {
                    if (i > 0U) out_fn.push_back(' ');
                    out_fn.append(rads[i]);
                }
                if (!pos_c.empty()) {
                    if (!rads.empty()) out_fn.push_back(' ');
                    out_fn.append("at ");
                    out_fn.append(pos_c);
                }
                out_fn.push_back(')');
                return true;
            }
            if (fn == "polygon") {
                const auto parts = split_tokens_by_comma(inner);
                if (parts.empty()) return false;
                size_t start_i = 0U;
                std::string hdr;
                {
                    const auto p0 = split_tokens_by_space(parts[0]);
                    if (!p0.empty() && p0[0].size() == 1U && p0[0][0].kind == TokenKind::Ident) {
                        const std::string lw0 = ascii_lower(p0[0][0].text);
                        if (lw0 == "nonzero" || lw0 == "evenodd") {
                            if (p0.size() == 1U) {
                                if (lw0 == "evenodd") hdr = "evenodd";
                                start_i = 1U;
                            } else if (p0.size() == 3U && p0[1].size() == 1U &&
                                       p0[1][0].kind == TokenKind::Ident &&
                                       ascii_lower(p0[1][0].text) == "round") {
                                std::string rc;
                                if (!canonicalize_length_or_pct_tok(p0[2], false, false, false, &rc)) {
                                    return false;
                                }
                                if (lw0 == "evenodd") hdr = "evenodd";
                                if (rc != "0px") {
                                    if (!hdr.empty()) hdr.push_back(' ');
                                    hdr.append("round ").append(rc);
                                }
                                start_i = 1U;
                            } else {
                                return false;
                            }
                        } else if (lw0 == "round") {
                            std::string rc;
                            if (p0.size() != 2U ||
                                !canonicalize_length_or_pct_tok(p0[1], false, false, false, &rc)) {
                                return false;
                            }
                            if (rc != "0px") hdr = "round " + rc;
                            start_i = 1U;
                        } else {
                            return false;
                        }
                    }
                }
                if (start_i >= parts.size()) return false;
                out_fn = "polygon(";
                if (!hdr.empty()) { out_fn.append(hdr); out_fn.append(", "); }
                for (size_t k = start_i; k < parts.size(); ++k) {
                    const auto pt = split_tokens_by_space(parts[k]);
                    if (pt.size() != 2U) return false;
                    std::string x_c, y_c;
                    if (!canonicalize_length_or_pct_tok(pt[0], true, true, false, &x_c) ||
                        !canonicalize_length_or_pct_tok(pt[1], true, true, false, &y_c)) {
                        return false;
                    }
                    if (k > start_i) out_fn.append(", ");
                    out_fn.append(x_c);
                    out_fn.push_back(' ');
                    out_fn.append(y_c);
                }
                out_fn.push_back(')');
                return true;
            }
            if (fn == "xywh" || fn == "rect") {
                const auto sp = split_tokens_by_space(inner);
                size_t ri = sp.size();
                for (size_t k = 0U; k < sp.size(); ++k) {
                    if (sp[k].size() == 1U && sp[k][0].kind == TokenKind::Ident && ascii_lower(sp[k][0].text) == "round") {
                        ri = k; break;
                    }
                }
                if (ri != 4U) return false;
                out_fn = fn + "(";
                for (size_t k = 0U; k < 4U; ++k) {
                    if (k > 0U) out_fn.push_back(' ');
                    if (fn == "rect" && sp[k].size() == 1U && sp[k][0].kind == TokenKind::Ident &&
                        ascii_lower(sp[k][0].text) == "auto") {
                        out_fn.append("auto");
                        continue;
                    }
                    const bool allow_neg = !(fn == "xywh" && k >= 2U);
                    std::string lc;
                    if (!canonicalize_length_or_pct_tok(sp[k], true, allow_neg, false, &lc)) return false;
                    out_fn.append(lc);
                }
                if (ri < sp.size()) {
                    if (ri + 1U >= sp.size()) return false;
                    std::vector<std::string> rh, rv;
                    bool after_slash = false;
                    size_t slash_c = 0U, side_n = 0U;
                    constexpr size_t kRoundRadiusMaxSides = 4U;
                    for (size_t k = ri + 1U; k < sp.size(); ++k) {
                        std::vector<Token> cur;
                        size_t pdepth = 0U;
                        for (size_t ti = 0U; ti < sp[k].size(); ++ti) {
                            const TokenKind kk = sp[k][ti].kind;
                            if (kk == TokenKind::Function || kk == TokenKind::LeftParen) {
                                ++pdepth;
                                cur.push_back(sp[k][ti]);
                            } else if (kk == TokenKind::RightParen) {
                                if (pdepth > 0U) --pdepth;
                                cur.push_back(sp[k][ti]);
                            } else if (pdepth == 0U && kk == TokenKind::Delim && sp[k][ti].delim == '/') {
                                if (!cur.empty()) {
                                    if (++side_n > kRoundRadiusMaxSides) return false;
                                    std::string rc;
                                    if (!canonicalize_length_or_pct_tok(cur, true, false, false, &rc)) return false;
                                    (after_slash ? rv : rh).push_back(std::move(rc));
                                    cur.clear();
                                }
                                if (after_slash || side_n == 0U) return false;
                                after_slash = true; side_n = 0U; ++slash_c;
                            } else { cur.push_back(sp[k][ti]); }
                        }
                        if (!cur.empty()) {
                            if (++side_n > kRoundRadiusMaxSides) return false;
                            std::string rc;
                            if (!canonicalize_length_or_pct_tok(cur, true, false, false, &rc)) return false;
                            (after_slash ? rv : rh).push_back(std::move(rc));
                        }
                    }
                    if (side_n == 0U || slash_c > 1U) return false;
                    const std::string sh = compact_box4(std::move(rh));
                    const std::string sv = rv.empty() ? std::string{} : compact_box4(std::move(rv));
                    if (sh != "0px" || (!sv.empty() && sv != "0px")) {
                        out_fn.append(" round ");
                        out_fn.append(sh);
                        if (!sv.empty() && sv != sh) { out_fn.append(" / "); out_fn.append(sv); }
                    }
                }
                out_fn.push_back(')');
                return true;
            }
            if (fn == "path") {
                auto canon_svg_path = [](std::string_view raw) -> std::string {
                    constexpr size_t kPathReserveSlack = 16U;
                    std::string out;
                    out.reserve(raw.size() + kPathReserveSlack);
                    size_t i = 0U;
                    const size_t n = raw.size();
                    auto is_ws_or_comma = [](char ch) noexcept {
                        return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == ',';
                    };
                    auto is_cmd = [](char ch) noexcept {
                        return ch == 'M' || ch == 'm' || ch == 'L' || ch == 'l' ||
                               ch == 'H' || ch == 'h' || ch == 'V' || ch == 'v' ||
                               ch == 'C' || ch == 'c' || ch == 'S' || ch == 's' ||
                               ch == 'Q' || ch == 'q' || ch == 'T' || ch == 't' ||
                               ch == 'A' || ch == 'a' || ch == 'Z' || ch == 'z';
                    };
                    while (i < n) {
                        while (i < n && is_ws_or_comma(raw[i])) ++i;
                        if (i >= n) break;
                        if (is_cmd(raw[i])) {
                            if (!out.empty()) out.push_back(' ');
                            out.push_back(raw[i] == 'z' ? 'Z' : raw[i]);
                            ++i;
                            continue;
                        }
                        const size_t num_start = i;
                        if (raw[i] == '+' || raw[i] == '-') ++i;
                        bool saw_dot = false;
                        while (i < n && ((raw[i] >= '0' && raw[i] <= '9') || (raw[i] == '.' && !saw_dot))) {
                            if (raw[i] == '.') saw_dot = true;
                            ++i;
                        }
                        if (i < n && (raw[i] == 'e' || raw[i] == 'E') && i > num_start) {
                            size_t ei = i + 1U;
                            if (ei < n && (raw[ei] == '+' || raw[ei] == '-')) ++ei;
                            if (ei < n && raw[ei] >= '0' && raw[ei] <= '9') {
                                i = ei;
                                while (i < n && raw[i] >= '0' && raw[i] <= '9') ++i;
                            }
                        }
                        if (i == num_start) {
                            return std::string(raw);
                        }
                        if (!out.empty()) out.push_back(' ');
                        std::string_view ns = raw.substr(num_start, i - num_start);
                        if (!ns.empty() && ns[0] == '+') ns.remove_prefix(1U);
                        out.append(ns);
                    }
                    return out;
                };
                const auto parts = split_tokens_by_comma(inner);
                if (parts.size() == 1U) {
                    const auto p0 = split_tokens_by_space(parts[0]);
                    if (p0.size() != 1U || p0[0].size() != 1U || p0[0][0].kind != TokenKind::String ||
                        p0[0][0].text.find_first_not_of(" \t\r\n") == std::string::npos) return false;
                    out_fn = "path(\"" + canon_svg_path(p0[0][0].text) + "\")";
                    return true;
                }
                if (parts.size() == 2U) {
                    const auto p0 = split_tokens_by_space(parts[0]);
                    const auto p1 = split_tokens_by_space(parts[1]);
                    if (p0.size() != 1U || p0[0].size() != 1U || p0[0][0].kind != TokenKind::Ident) return false;
                    const std::string lw = ascii_lower(p0[0][0].text);
                    if (lw != "nonzero" && lw != "evenodd") return false;
                    if (p1.size() != 1U || p1[0].size() != 1U || p1[0][0].kind != TokenKind::String ||
                        p1[0][0].text.find_first_not_of(" \t\r\n") == std::string::npos) return false;
                    out_fn = std::string("path(") + (lw == "evenodd" ? "evenodd, " : "") + "\"" +
                             canon_svg_path(p1[0][0].text) + "\")";
                    return true;
                }
                return false;
            }
            if (fn == "shape") {
                /* CSS Shapes 2 §2.1: shape( <fill-rule>? from <coordinate-pair>, <shape-command># ) */
                if (inner.empty() || has_edge_or_empty_comma(inner)) return false;
                const auto segs = split_tokens_by_comma(inner);
                constexpr size_t kMinShapeSegments = 2U;
                if (segs.size() < kMinShapeSegments) return false;
                auto is_shape_coord = [&](const std::vector<Token>& pt, std::string& out_c) -> bool {
                    if (pt.size() == 1U && pt[0].kind == TokenKind::Dimension) {
                        out_c = format_canon_number(pt[0].number_value) + ascii_lower(pt[0].unit);
                        return true;
                    }
                    if (pt.size() == 1U && pt[0].kind == TokenKind::Percentage) {
                        out_c = format_canon_number(pt[0].number_value) + "%";
                        return true;
                    }
                    if (pt.size() == 1U && pt[0].kind == TokenKind::Number && pt[0].number_value == 0.0) {
                        out_c = "0px";
                        return true;
                    }
                    if (pt.size() == 1U && pt[0].kind == TokenKind::Ident) {
                        const std::string lw = ascii_lower(pt[0].text);
                        if (lw == "left" || lw == "right" || lw == "top" || lw == "bottom" || lw == "center") {
                            out_c = lw;
                            return true;
                        }
                        return false;
                    }
                    if (!pt.empty() && pt[0].kind == TokenKind::Function) {
                        out_c = serialize_token_slice(pt, 0U, pt.size());
                        return true;
                    }
                    return false;
                };
                auto is_shape_angle = [&](const std::vector<Token>& pt, std::string& out_a, bool& is_zero) -> bool {
                    is_zero = false;
                    if (pt.size() == 1U && pt[0].kind == TokenKind::Dimension &&
                        is_angle_unit_str(ascii_lower(pt[0].unit))) {
                        is_zero = (pt[0].number_value == 0.0);
                        out_a = format_canon_number(pt[0].number_value) + ascii_lower(pt[0].unit);
                        return true;
                    }
                    if (pt.size() == 1U && pt[0].kind == TokenKind::Number && pt[0].number_value == 0.0) {
                        is_zero = true;
                        out_a = "0deg";
                        return true;
                    }
                    if (!pt.empty() && pt[0].kind == TokenKind::Function) {
                        out_a = serialize_token_slice(pt, 0U, pt.size());
                        return true;
                    }
                    return false;
                };
                /* Parse segment 0: [nonzero | evenodd]? from <x> <y> */
                const auto p0 = split_tokens_by_space(segs[0]);
                size_t k0 = 0U;
                std::string rule_kw;
                if (k0 < p0.size() && p0[k0].size() == 1U && p0[k0][0].kind == TokenKind::Ident) {
                    const std::string lw = ascii_lower(p0[k0][0].text);
                    if (lw == "nonzero" || lw == "evenodd") {
                        rule_kw = lw;
                        ++k0;
                    }
                }
                constexpr size_t kFromClauseParts = 3U;
                if (p0.size() - k0 != kFromClauseParts || p0[k0].size() != 1U ||
                    p0[k0][0].kind != TokenKind::Ident || ascii_lower(p0[k0][0].text) != "from") {
                    return false;
                }
                std::string fx, fy;
                if (!is_shape_coord(p0[k0 + 1U], fx) || !is_shape_coord(p0[k0 + 2U], fy)) return false;
                std::string s_out = "shape(";
                if (rule_kw == "evenodd") s_out.append("evenodd ");
                s_out.append("from ").append(fx).append(" ").append(fy);
                for (size_t si = 1U; si < segs.size(); ++si) {
                    const auto ps = split_tokens_by_space(segs[si]);
                    if (ps.empty() || ps[0].size() != 1U || ps[0][0].kind != TokenKind::Ident) return false;
                    const std::string cmd = ascii_lower(ps[0][0].text);
                    s_out.append(", ");
                    if (cmd == "close") {
                        if (ps.size() != 1U) return false;
                        s_out.append("close");
                        continue;
                    }
                    if (ps.size() < 2U || ps[1].size() != 1U || ps[1][0].kind != TokenKind::Ident) return false;
                    const std::string rel = ascii_lower(ps[1][0].text);
                    if (rel != "to" && rel != "by") return false;
                    constexpr size_t kShapeCmdXIdx = 2U;
                    constexpr size_t kShapeCmdYIdx = 3U;
                    if (cmd == "move" || cmd == "line") {
                        constexpr size_t kMoveLineParts = 4U;
                        if (ps.size() != kMoveLineParts) return false;
                        std::string cx, cy;
                        if (!is_shape_coord(ps[kShapeCmdXIdx], cx) || !is_shape_coord(ps[kShapeCmdYIdx], cy)) return false;
                        s_out.append(cmd).append(" ").append(rel).append(" ").append(cx).append(" ").append(cy);
                    } else if (cmd == "hline" || cmd == "vline") {
                        constexpr size_t kHVLineParts = 3U;
                        if (ps.size() != kHVLineParts) return false;
                        std::string cv;
                        if (!is_shape_coord(ps[kShapeCmdXIdx], cv)) return false;
                        s_out.append(cmd).append(" ").append(rel).append(" ").append(cv);
                    } else if (cmd == "curve" || cmd == "smooth") {
                        constexpr size_t kSmoothNoWithParts = 4U;
                        constexpr size_t kCoordPairStep = 2U;
                        if (ps.size() < kSmoothNoWithParts) return false;
                        std::string ex, ey;
                        if (!is_shape_coord(ps[kShapeCmdXIdx], ex) || !is_shape_coord(ps[kShapeCmdYIdx], ey)) return false;
                        if (cmd == "smooth" && ps.size() == kSmoothNoWithParts) {
                            s_out.append("smooth ").append(rel).append(" ").append(ex).append(" ").append(ey);
                            continue;
                        }
                        size_t ci = kSmoothNoWithParts;
                        if (ci >= ps.size() || ps[ci].size() != 1U ||
                            ps[ci][0].kind != TokenKind::Ident || ascii_lower(ps[ci][0].text) != "with") {
                            return false;
                        }
                        ++ci;
                        /* CSS Shapes 2 §3.2: <control-point> = <coord-pair> [from (origin|start|end)]? */
                        auto parse_ctrl_pt = [&](size_t& idx, std::string& out_cp) -> bool {
                            if (idx + 1U >= ps.size()) return false;
                            std::string cx, cy;
                            if (!is_shape_coord(ps[idx], cx) || !is_shape_coord(ps[idx + 1U], cy)) return false;
                            idx += kCoordPairStep;
                            out_cp = cx + " " + cy;
                            if (idx < ps.size() && ps[idx].size() == 1U &&
                                ps[idx][0].kind == TokenKind::Ident && ascii_lower(ps[idx][0].text) == "from") {
                                if (idx + 1U >= ps.size() || ps[idx + 1U].size() != 1U ||
                                    ps[idx + 1U][0].kind != TokenKind::Ident) {
                                    return false;
                                }
                                const std::string orig = ascii_lower(ps[idx + 1U][0].text);
                                if (orig != "origin" && orig != "start" && orig != "end") return false;
                                idx += kCoordPairStep;
                                const bool is_def = (rel == "to" && orig == "origin") ||
                                                    (rel == "by" && orig == "start");
                                if (!is_def) out_cp.append(" from ").append(orig);
                            }
                            return true;
                        };
                        std::string cp1;
                        if (!parse_ctrl_pt(ci, cp1)) return false;
                        if (ci == ps.size()) {
                            s_out.append(cmd).append(" ").append(rel).append(" ").append(ex).append(" ")
                                .append(ey).append(" with ").append(cp1);
                            continue;
                        }
                        if (cmd == "curve" && ps[ci].size() == 1U &&
                            ps[ci][0].kind == TokenKind::Delim && ps[ci][0].delim == '/') {
                            ++ci;
                            std::string cp2;
                            if (!parse_ctrl_pt(ci, cp2) || ci != ps.size()) return false;
                            s_out.append("curve ").append(rel).append(" ").append(ex).append(" ")
                                .append(ey).append(" with ").append(cp1).append(" / ").append(cp2);
                            continue;
                        }
                        return false;
                    } else if (cmd == "arc") {
                        constexpr size_t kMinArcParts = 6U;
                        constexpr size_t kArcOfKwIdx = 4U;
                        constexpr size_t kArcRadiiStartIdx = 5U;
                        if (ps.size() < kMinArcParts) return false;
                        std::string ex, ey;
                        if (!is_shape_coord(ps[kShapeCmdXIdx], ex) || !is_shape_coord(ps[kShapeCmdYIdx], ey)) return false;
                        if (ps[kArcOfKwIdx].size() != 1U || ps[kArcOfKwIdx][0].kind != TokenKind::Ident ||
                            ascii_lower(ps[kArcOfKwIdx][0].text) != "of") {
                            return false;
                        }
                        size_t ai = kArcRadiiStartIdx;
                        std::string rx, ry;
                        if (!is_shape_coord(ps[ai], rx)) return false;
                        ++ai;
                        if (ai < ps.size() && is_shape_coord(ps[ai], ry)) ++ai;
                        bool saw_sweep = false, is_cw = false;
                        bool saw_size = false, is_large = false;
                        bool saw_rot = false, rot_zero = true;
                        std::string rot_s;
                        while (ai < ps.size()) {
                            if (ps[ai].size() != 1U || ps[ai][0].kind != TokenKind::Ident) return false;
                            const std::string opt = ascii_lower(ps[ai][0].text);
                            if ((opt == "cw" || opt == "ccw") && !saw_sweep) {
                                saw_sweep = true; is_cw = (opt == "cw"); ++ai;
                            } else if ((opt == "large" || opt == "small") && !saw_size) {
                                saw_size = true; is_large = (opt == "large"); ++ai;
                            } else if (opt == "rotate" && !saw_rot && ai + 1U < ps.size()) {
                                saw_rot = true;
                                if (!is_shape_angle(ps[ai + 1U], rot_s, rot_zero)) return false;
                                ai += 2U;
                            } else {
                                return false;
                            }
                        }
                        s_out.append("arc ").append(rel).append(" ").append(ex).append(" ").append(ey)
                            .append(" of ").append(rx);
                        if (!ry.empty()) s_out.append(" ").append(ry);
                        if (is_cw) s_out.append(" cw");
                        if (is_large) s_out.append(" large");
                        if (saw_rot && !rot_zero) s_out.append(" rotate ").append(rot_s);
                    } else {
                        return false;
                    }
                }
                s_out.push_back(')');
                out_fn = std::move(s_out);
                return true;
            }
            return false;
        };
        if (toks.size() == 1U && toks[0].kind == TokenKind::Url) { set_canon_default(); return true; }
        const auto sp = split_tokens_by_space(toks);
        if (sp.empty() || sp.size() > 2U) return false;
        bool saw_shape = false, saw_box = false;
        std::string shape_c, box_c;
        for (const auto& pt : sp) {
            if (pt.size() == 1U && pt[0].kind == TokenKind::Ident && is_geom_box(ascii_lower(pt[0].text))) {
                if (saw_box) return false;
                saw_box = true;
                box_c = ascii_lower(pt[0].text);
            } else if (is_valid_shape_fn(pt, shape_c)) {
                if (saw_shape) return false;
                saw_shape = true;
            } else {
                return false;
            }
        }
        if (!saw_shape && !saw_box) return false;
        if (out_canonical != nullptr) {
            if (saw_shape && saw_box) {
                *out_canonical = (box_c == "border-box") ? shape_c : (shape_c + " " + box_c);
            } else {
                *out_canonical = saw_shape ? shape_c : box_c;
            }
        }
        return true;
    }
    if (prop == "columns") {
        /* CSS Multicol 2: [ <'column-width'> || <'column-count'> ] [ / <'column-height'> ]? */
        std::vector<Token> lhs_toks;
        std::vector<Token> rhs_toks;
        bool saw_slash = false;
        size_t pdepth = 0U;
        for (const Token& tk : toks) {
            if (tk.kind == TokenKind::Function || tk.kind == TokenKind::LeftParen) ++pdepth;
            else if (tk.kind == TokenKind::RightParen && pdepth > 0U) --pdepth;
            else if (pdepth == 0U && tk.kind == TokenKind::Delim && tk.delim == '/') {
                if (saw_slash) return false;
                saw_slash = true;
                continue;
            }
            (saw_slash ? rhs_toks : lhs_toks).push_back(tk);
        }
        const auto parts = split_tokens_by_space(lhs_toks);
        if (parts.empty() || parts.size() > 2U) return false;
        bool saw_w = false, saw_c = false;
        size_t auto_cnt = 0U;
        std::string w_s, c_s;
        for (const auto& pt : parts) {
            if (pt.size() == 1U && pt[0].kind == TokenKind::Ident && ascii_lower(pt[0].text) == "auto") {
                ++auto_cnt;
                continue;
            }
            if (!saw_c && pt.size() == 1U && pt[0].kind == TokenKind::Number &&
                pt[0].number_is_int && std::isfinite(pt[0].number_value) &&
                pt[0].number_value >= 1.0) {
                saw_c = true;
                c_s = format_canon_number(pt[0].number_value);
                continue;
            }
            std::string lc;
            if (!saw_w && canonicalize_length_or_pct_tok(pt, false, false, false, &lc)) {
                saw_w = true;
                w_s = std::move(lc);
                continue;
            }
            if (!saw_c && token_slice_is_calc(pt)) {
                std::string nc;
                if (canonicalize_css_math_value(pt, CalcValueDomain::Number, false, true, nc)) {
                    saw_c = true;
                    c_s = std::move(nc);
                    continue;
                }
            }
            return false;
        }
        if (auto_cnt + (saw_w ? 1U : 0U) + (saw_c ? 1U : 0U) > 2U) return false;
        std::string h_s;
        if (saw_slash) {
            const auto rparts = split_tokens_by_space(rhs_toks);
            if (rparts.size() != 1U) return false;
            if (rparts[0].size() == 1U && rparts[0][0].kind == TokenKind::Ident &&
                ascii_lower(rparts[0][0].text) == "auto") {
                h_s = "auto";
            } else if (!canonicalize_length_or_pct_tok(rparts[0], false, false, false, &h_s)) {
                return false;
            }
        }
        if (out_canonical != nullptr) {
            std::string base;
            if (saw_w && saw_c) base = w_s + " " + c_s;
            else if (saw_w) base = w_s;
            else if (saw_c) base = c_s;
            else base = "auto";
            *out_canonical = (saw_slash && h_s != "auto") ? (base + " / " + h_s) : base;
        }
        return true;
    }
    if (prop == "contain") {
        if (check_single_kw({"none", "strict", "content"})) return true;
        constexpr size_t kMaxContainFlags = 4U;
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > kMaxContainFlags) return false;
        bool has_size = false, has_isize = false, has_layout = false, has_style = false, has_paint = false;
        for (const auto& pt : parts) {
            if (pt.size() != 1U || pt[0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(pt[0].text);
            if (lw == "size" && !has_size && !has_isize) has_size = true;
            else if (lw == "inline-size" && !has_size && !has_isize) has_isize = true;
            else if (lw == "layout" && !has_layout) has_layout = true;
            else if (lw == "style" && !has_style) has_style = true;
            else if (lw == "paint" && !has_paint) has_paint = true;
            else return false;
        }
        if (out_canonical != nullptr) {
            std::string r;
            auto add = [&](std::string_view sv) { if (!r.empty()) r.push_back(' '); r.append(sv); };
            if (has_size) add("size");
            if (has_isize) add("inline-size");
            if (has_layout) add("layout");
            if (has_style) add("style");
            if (has_paint) add("paint");
            *out_canonical = std::move(r);
        }
        return true;
    }
    if (prop == "text-wrap-mode") {
        return check_single_kw({"wrap", "nowrap"});
    }
    if (prop == "white-space-collapse") {
        return check_single_kw({"collapse", "discard", "preserve", "preserve-breaks", "preserve-spaces", "break-spaces"});
    }
    if (prop == "font-variant-ligatures") {
        if (check_single_kw({"normal", "none"})) return true;
        constexpr size_t kMaxLigatureFlags = 4U;
        constexpr uint8_t kLigCommonBit = 1U << 0U;
        constexpr uint8_t kLigDiscBit = 1U << 1U;
        constexpr uint8_t kLigHistBit = 1U << 2U;
        constexpr uint8_t kLigCtxBit = 1U << 3U;
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > kMaxLigatureFlags) return false;
        uint8_t mask = 0U;
        std::array<std::string, kMaxLigatureFlags> slots{};
        for (const auto& pt : parts) {
            if (pt.size() != 1U || pt[0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(pt[0].text);
            uint8_t b = 0U;
            size_t slot = 0U;
            if (lw == "common-ligatures" || lw == "no-common-ligatures") { b = kLigCommonBit; slot = 0U; }
            else if (lw == "discretionary-ligatures" || lw == "no-discretionary-ligatures") { b = kLigDiscBit; slot = 1U; }
            else if (lw == "historical-ligatures" || lw == "no-historical-ligatures") { b = kLigHistBit; slot = 2U; }
            else if (lw == "contextual" || lw == "no-contextual") { b = kLigCtxBit; slot = 3U; }
            else return false;
            if ((mask & b) != 0U) return false;
            mask |= b;
            slots[slot] = lw;
        }
        if (out_canonical != nullptr) {
            std::string r;
            for (const std::string& sl : slots) {
                if (sl.empty()) continue;
                if (!r.empty()) r.push_back(' ');
                r.append(sl);
            }
            *out_canonical = std::move(r);
        }
        return true;
    }
    if (prop == "font-variant-east-asian") {
        if (check_single_kw({"normal"})) return true;
        constexpr size_t kMaxEastAsianFlags = 3U;
        constexpr uint8_t kEaVariantBit = 1U << 0U;
        constexpr uint8_t kEaWidthBit = 1U << 1U;
        constexpr uint8_t kEaRubyBit = 1U << 2U;
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > kMaxEastAsianFlags) return false;
        uint8_t mask = 0U;
        std::array<std::string, kMaxEastAsianFlags> slots{};
        for (const auto& pt : parts) {
            if (pt.size() != 1U || pt[0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(pt[0].text);
            uint8_t b = 0U;
            size_t slot = 0U;
            if (lw == "jis78" || lw == "jis83" || lw == "jis90" || lw == "jis04" || lw == "simplified" || lw == "traditional") { b = kEaVariantBit; slot = 0U; }
            else if (lw == "full-width" || lw == "proportional-width") { b = kEaWidthBit; slot = 1U; }
            else if (lw == "ruby") { b = kEaRubyBit; slot = 2U; }
            else return false;
            if ((mask & b) != 0U) return false;
            mask |= b;
            slots[slot] = lw;
        }
        if (out_canonical != nullptr) {
            std::string r;
            for (const std::string& sl : slots) {
                if (sl.empty()) continue;
                if (!r.empty()) r.push_back(' ');
                r.append(sl);
            }
            *out_canonical = std::move(r);
        }
        return true;
    }
    if (prop == "font-variant-numeric") {
        if (check_single_kw({"normal"})) return true;
        constexpr size_t kMaxNumericFlags = 5U;
        constexpr uint8_t kNumFigureBit = 1U << 0U;
        constexpr uint8_t kNumSpacingBit = 1U << 1U;
        constexpr uint8_t kNumFractionBit = 1U << 2U;
        constexpr uint8_t kNumOrdinalBit = 1U << 3U;
        constexpr uint8_t kNumSlashedZeroBit = 1U << 4U;
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > kMaxNumericFlags) return false;
        uint8_t mask = 0U;
        std::array<std::string, kMaxNumericFlags> slots{};
        for (const auto& pt : parts) {
            if (pt.size() != 1U || pt[0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(pt[0].text);
            uint8_t b = 0U;
            size_t slot = 0U;
            if (lw == "lining-nums" || lw == "oldstyle-nums") { b = kNumFigureBit; slot = 0U; }
            else if (lw == "proportional-nums" || lw == "tabular-nums") { b = kNumSpacingBit; slot = 1U; }
            else if (lw == "diagonal-fractions" || lw == "stacked-fractions") { b = kNumFractionBit; slot = 2U; }
            else if (lw == "ordinal") { b = kNumOrdinalBit; slot = 3U; }
            else if (lw == "slashed-zero") { b = kNumSlashedZeroBit; slot = 4U; }
            else return false;
            if ((mask & b) != 0U) return false;
            mask |= b;
            slots[slot] = lw;
        }
        if (out_canonical != nullptr) {
            std::string r;
            for (const std::string& sl : slots) {
                if (sl.empty()) continue;
                if (!r.empty()) r.push_back(' ');
                r.append(sl);
            }
            *out_canonical = std::move(r);
        }
        return true;
    }
    if (prop == "font-variant-alternates") {
        if (check_single_kw({"normal"})) return true;
        constexpr size_t kMaxAlternatesFlags = 7U;
        constexpr size_t kMinFuncTokens = 3U;
        constexpr uint8_t kAltHistFormsBit = 1U << 0U;
        constexpr uint8_t kAltStylisticBit = 1U << 1U;
        constexpr uint8_t kAltStylesetBit = 1U << 2U;
        constexpr uint8_t kAltCharVariantBit = 1U << 3U;
        constexpr uint8_t kAltSwashBit = 1U << 4U;
        constexpr uint8_t kAltOrnamentsBit = 1U << 5U;
        constexpr uint8_t kAltAnnotationBit = 1U << 6U;
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > kMaxAlternatesFlags) return false;
        uint8_t mask = 0U;
        std::string canon_alt;
        for (const auto& pt : parts) {
            if (!canon_alt.empty()) canon_alt.push_back(' ');
            if (pt.size() == 1U && pt[0].kind == TokenKind::Ident) {
                if (ascii_lower(pt[0].text) != "historical-forms" || (mask & kAltHistFormsBit) != 0U) return false;
                mask |= kAltHistFormsBit;
                canon_alt.append("historical-forms");
                continue;
            }
            if (pt.size() < kMinFuncTokens || pt[0].kind != TokenKind::Function || pt.back().kind != TokenKind::RightParen) {
                return false;
            }
            const std::string fn = ascii_lower(pt[0].text);
            uint8_t b = 0U;
            bool multi = false;
            if (fn == "stylistic") b = kAltStylisticBit;
            else if (fn == "styleset") { b = kAltStylesetBit; multi = true; }
            else if (fn == "character-variant") { b = kAltCharVariantBit; multi = true; }
            else if (fn == "swash") b = kAltSwashBit;
            else if (fn == "ornaments") b = kAltOrnamentsBit;
            else if (fn == "annotation") b = kAltAnnotationBit;
            else return false;
            if ((mask & b) != 0U) return false;
            mask |= b;
            std::vector<Token> inner(pt.begin() + 1U, pt.end() - 1U);
            if (has_edge_or_empty_comma(inner)) return false;
            const auto args = split_tokens_by_comma(inner);
            if (args.empty() || (!multi && args.size() != 1U)) return false;
            canon_alt.append(fn);
            canon_alt.push_back('(');
            for (size_t ai = 0U; ai < args.size(); ++ai) {
                const auto ap = split_tokens_by_space(args[ai]);
                if (ap.size() != 1U || ap[0].size() != 1U || ap[0][0].kind != TokenKind::Ident) return false;
                const std::string alw = ascii_lower(ap[0][0].text);
                if (alw == "initial" || alw == "inherit" || alw == "unset" || alw == "revert" || alw == "default") return false;
                if (ai > 0U) canon_alt.append(", ");
                canon_alt.append(ap[0][0].text);
            }
            canon_alt.push_back(')');
        }
        if (out_canonical != nullptr) *out_canonical = std::move(canon_alt);
        return true;
    }
    if (prop == "font-variant") {
        if (check_single_kw({"normal", "none"})) return true;
        constexpr size_t kMinAltFuncTokens = 3U;
        enum class FontVariantBit : uint32_t {
            CommonLig = 1U << 0U,
            DiscLig = 1U << 1U,
            HistLig = 1U << 2U,
            CtxLig = 1U << 3U,
            Caps = 1U << 4U,
            HistForms = 1U << 5U,
            NumFigure = 1U << 6U,
            NumSpacing = 1U << 7U,
            NumFraction = 1U << 8U,
            NumOrdinal = 1U << 9U,
            NumSlashedZero = 1U << 10U,
            EaVariant = 1U << 11U,
            EaWidth = 1U << 12U,
            EaRuby = 1U << 13U,
            Position = 1U << 14U,
            Emoji = 1U << 15U,
            AltStylistic = 1U << 16U,
            AltStyleset = 1U << 17U,
            AltCharVar = 1U << 18U,
            AltSwash = 1U << 19U,
            AltOrnaments = 1U << 20U,
            AltAnnotation = 1U << 21U,
        };
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty()) return false;
        enum class FontVariantSlot : size_t {
            CommonLig = 0U, DiscLig, HistLig, CtxLig, Caps,
            AltStylistic, HistForms, AltStyleset, AltCharVar, AltSwash,
            AltOrnaments, AltAnnotation, NumFigure, NumSpacing, NumFraction,
            NumOrdinal, NumSlashedZero, EaVariant, EaWidth, EaRuby,
            Position, Emoji, Count
        };
        std::array<std::string, static_cast<size_t>(FontVariantSlot::Count)> fv_slots{};
        uint32_t mask = 0U;
        for (const auto& pt : parts) {
            if (pt.size() == 1U && pt[0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(pt[0].text);
                uint32_t b = 0U;
                FontVariantSlot slot = FontVariantSlot::CommonLig;
                if (lw == "common-ligatures" || lw == "no-common-ligatures") { b = static_cast<uint32_t>(FontVariantBit::CommonLig); slot = FontVariantSlot::CommonLig; }
                else if (lw == "discretionary-ligatures" || lw == "no-discretionary-ligatures") { b = static_cast<uint32_t>(FontVariantBit::DiscLig); slot = FontVariantSlot::DiscLig; }
                else if (lw == "historical-ligatures" || lw == "no-historical-ligatures") { b = static_cast<uint32_t>(FontVariantBit::HistLig); slot = FontVariantSlot::HistLig; }
                else if (lw == "contextual" || lw == "no-contextual") { b = static_cast<uint32_t>(FontVariantBit::CtxLig); slot = FontVariantSlot::CtxLig; }
                else if (lw == "small-caps" || lw == "all-small-caps" || lw == "petite-caps" || lw == "all-petite-caps" || lw == "unicase" || lw == "titling-caps") { b = static_cast<uint32_t>(FontVariantBit::Caps); slot = FontVariantSlot::Caps; }
                else if (lw == "historical-forms") { b = static_cast<uint32_t>(FontVariantBit::HistForms); slot = FontVariantSlot::HistForms; }
                else if (lw == "lining-nums" || lw == "oldstyle-nums") { b = static_cast<uint32_t>(FontVariantBit::NumFigure); slot = FontVariantSlot::NumFigure; }
                else if (lw == "proportional-nums" || lw == "tabular-nums") { b = static_cast<uint32_t>(FontVariantBit::NumSpacing); slot = FontVariantSlot::NumSpacing; }
                else if (lw == "diagonal-fractions" || lw == "stacked-fractions") { b = static_cast<uint32_t>(FontVariantBit::NumFraction); slot = FontVariantSlot::NumFraction; }
                else if (lw == "ordinal") { b = static_cast<uint32_t>(FontVariantBit::NumOrdinal); slot = FontVariantSlot::NumOrdinal; }
                else if (lw == "slashed-zero") { b = static_cast<uint32_t>(FontVariantBit::NumSlashedZero); slot = FontVariantSlot::NumSlashedZero; }
                else if (lw == "jis78" || lw == "jis83" || lw == "jis90" || lw == "jis04" || lw == "simplified" || lw == "traditional") { b = static_cast<uint32_t>(FontVariantBit::EaVariant); slot = FontVariantSlot::EaVariant; }
                else if (lw == "full-width" || lw == "proportional-width") { b = static_cast<uint32_t>(FontVariantBit::EaWidth); slot = FontVariantSlot::EaWidth; }
                else if (lw == "ruby") { b = static_cast<uint32_t>(FontVariantBit::EaRuby); slot = FontVariantSlot::EaRuby; }
                else if (lw == "sub" || lw == "super") { b = static_cast<uint32_t>(FontVariantBit::Position); slot = FontVariantSlot::Position; }
                else if (lw == "text" || lw == "emoji" || lw == "unicode") { b = static_cast<uint32_t>(FontVariantBit::Emoji); slot = FontVariantSlot::Emoji; }
                else return false;
                if ((mask & b) != 0U) return false;
                mask |= b;
                fv_slots[static_cast<size_t>(slot)] = lw;
            } else if (pt.size() >= kMinAltFuncTokens && pt[0].kind == TokenKind::Function && pt.back().kind == TokenKind::RightParen) {
                std::string fn_canon;
                if (!validate_property_value_tokens("font-variant-alternates", pt, &fn_canon, recursion_depth + 1U)) return false;
                const std::string fn = ascii_lower(pt[0].text);
                uint32_t b = 0U;
                FontVariantSlot slot = FontVariantSlot::AltStylistic;
                if (fn == "stylistic") { b = static_cast<uint32_t>(FontVariantBit::AltStylistic); slot = FontVariantSlot::AltStylistic; }
                else if (fn == "styleset") { b = static_cast<uint32_t>(FontVariantBit::AltStyleset); slot = FontVariantSlot::AltStyleset; }
                else if (fn == "character-variant") { b = static_cast<uint32_t>(FontVariantBit::AltCharVar); slot = FontVariantSlot::AltCharVar; }
                else if (fn == "swash") { b = static_cast<uint32_t>(FontVariantBit::AltSwash); slot = FontVariantSlot::AltSwash; }
                else if (fn == "ornaments") { b = static_cast<uint32_t>(FontVariantBit::AltOrnaments); slot = FontVariantSlot::AltOrnaments; }
                else { b = static_cast<uint32_t>(FontVariantBit::AltAnnotation); slot = FontVariantSlot::AltAnnotation; }
                if ((mask & b) != 0U) return false;
                mask |= b;
                fv_slots[static_cast<size_t>(slot)] = std::move(fn_canon);
            } else {
                return false;
            }
        }
        if (out_canonical != nullptr) {
            std::string r;
            for (const std::string& sl : fv_slots) {
                if (sl.empty()) continue;
                if (!r.empty()) r.push_back(' ');
                r.append(sl);
            }
            *out_canonical = std::move(r);
        }
        return true;
    }
    if (prop == "font-variation-settings") {
        if (check_single_kw({"normal"})) return true;
        if (has_edge_or_empty_comma(toks)) return false;
        constexpr size_t kOpenTypeAxisTagLen = 4U;
        constexpr unsigned char kOpenTypeAxisAsciiMin = 0x20U;
        constexpr unsigned char kOpenTypeAxisAsciiMax = 0x7EU;
        const auto items = split_tokens_by_comma(toks);
        if (items.empty()) return false;
        std::string out_fvs;
        for (size_t ii = 0U; ii < items.size(); ++ii) {
            const auto parts = split_tokens_by_space(items[ii]);
            if (parts.size() != 2U) return false;
            if (parts[0].size() != 1U || parts[0][0].kind != TokenKind::String ||
                parts[0][0].text.size() != kOpenTypeAxisTagLen) return false;
            for (unsigned char ch : parts[0][0].text) {
                if (ch < kOpenTypeAxisAsciiMin || ch > kOpenTypeAxisAsciiMax) return false;
            }
            std::string nc;
            if (parts[1].size() == 1U && parts[1][0].kind == TokenKind::Number) {
                nc = format_canon_number(parts[1][0].number_value);
            } else if (!validate_scalar_or_math(parts[1], false, &nc)) {
                return false;
            }
            if (ii > 0U) out_fvs.append(", ");
            out_fvs.push_back('"');
            out_fvs.append(parts[0][0].text);
            out_fvs.append("\" ");
            out_fvs.append(nc);
        }
        if (out_canonical != nullptr) *out_canonical = std::move(out_fvs);
        return true;
    }
    if (prop == "background-clip") {
        if (has_edge_or_empty_comma(toks)) return false;
        const auto items = split_tokens_by_comma(toks);
        if (items.empty()) return false;
        std::string out_bc;
        for (size_t ii = 0U; ii < items.size(); ++ii) {
            const auto parts = split_tokens_by_space(items[ii]);
            constexpr size_t kMaxBgClipPair = 2U;
            if (parts.empty() || parts.size() > kMaxBgClipPair) return false;
            std::string entry;
            if (parts.size() == 1U) {
                if (parts[0].size() != 1U || parts[0][0].kind != TokenKind::Ident) return false;
                const std::string lw = ascii_lower(parts[0][0].text);
                if (lw != "border-box" && lw != "padding-box" && lw != "content-box" &&
                    lw != "text" && lw != "border-area") return false;
                entry = lw;
            } else {
                if (parts[0].size() != 1U || parts[0][0].kind != TokenKind::Ident ||
                    parts[1].size() != 1U || parts[1][0].kind != TokenKind::Ident) return false;
                const std::string a = ascii_lower(parts[0][0].text);
                const std::string b = ascii_lower(parts[1][0].text);
                if ((a == "border-area" && b == "text") || (a == "text" && b == "border-area")) {
                    entry = "border-area text";
                } else {
                    return false;
                }
            }
            if (ii > 0U) out_bc.append(", ");
            out_bc.append(entry);
        }
        if (out_canonical != nullptr) *out_canonical = std::move(out_bc);
        return true;
    }
    if (prop == "background-position-x" || prop == "background-position-y") {
        if (has_edge_or_empty_comma(toks)) return false;
        const bool is_x = (prop == "background-position-x");
        const auto items = split_tokens_by_comma(toks);
        if (items.empty()) return false;
        std::string out_p;
        for (size_t ii = 0U; ii < items.size(); ++ii) {
            const auto parts = split_tokens_by_space(items[ii]);
            if (parts.empty() || parts.size() > 2U) return false;
            std::string entry;
            if (parts.size() == 1U) {
                if (parts[0].size() == 1U && parts[0][0].kind == TokenKind::Ident) {
                    const std::string lw = ascii_lower(parts[0][0].text);
                    const bool ok = (lw == "center") ||
                        (is_x ? (lw == "left" || lw == "right" || lw == "x-start" || lw == "x-end")
                              : (lw == "top" || lw == "bottom" || lw == "y-start" || lw == "y-end"));
                    if (!ok) return false;
                    entry = lw;
                } else if (!canonicalize_length_or_pct_tok(parts[0], true, true, false, &entry)) {
                    return false;
                }
            } else {
                if (parts[0].size() != 1U || parts[0][0].kind != TokenKind::Ident) return false;
                const std::string lw = ascii_lower(parts[0][0].text);
                const bool ok = is_x ? (lw == "left" || lw == "right" || lw == "x-start" || lw == "x-end")
                                     : (lw == "top" || lw == "bottom" || lw == "y-start" || lw == "y-end");
                std::string lc;
                if (!ok || !canonicalize_length_or_pct_tok(parts[1], true, true, false, &lc)) return false;
                entry = lw + " " + lc;
            }
            if (ii > 0U) out_p.append(", ");
            out_p.append(entry);
        }
        if (out_canonical != nullptr) *out_canonical = std::move(out_p);
        return true;
    }
    if (prop == "transform-origin") {
        constexpr size_t kTransformOriginMaxParts = 3U;
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > kTransformOriginMaxParts) return false;
        std::string xy_c, z_c;
        if (parts.size() == kTransformOriginMaxParts) {
            /* CSS Transforms 1 §6.1: 3rd arg MUST be a <length>, NOT a percentage or keyword. */
            if (parts[2].size() == 1U && parts[2][0].kind == TokenKind::Percentage) return false;
            if (!canonicalize_length_or_pct_tok(parts[2], false, true, false, &z_c)) return false;
            std::vector<Token> xy_t;
            xy_t.insert(xy_t.end(), parts[0].begin(), parts[0].end());
            xy_t.push_back(Token{TokenKind::Whitespace, " ", {}, 0.0, false, false, '\0'});
            xy_t.insert(xy_t.end(), parts[1].begin(), parts[1].end());
            CssPositionValue pv{};
            if (!parse_css_position_tokens_impl(xy_t, pv, &xy_c)) return false;
        } else {
            CssPositionValue pv{};
            if (!parse_css_position_tokens_impl(toks, pv, &xy_c)) return false;
        }
        if (out_canonical != nullptr) {
            *out_canonical = (z_c.empty() || z_c == "0px") ? xy_c : (xy_c + " " + z_c);
        }
        return true;
    }
    if (prop == "translate") {
        if (check_single_kw({"none"})) return true;
        constexpr size_t kTranslateAxisCount = 3U;
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > kTranslateAxisCount) return false;
        std::vector<std::string> vals;
        for (size_t i = 0U; i < parts.size(); ++i) {
            std::string lc;
            const bool allow_pct = (i < 2U);
            if (!canonicalize_length_or_pct_tok(parts[i], allow_pct, true, false, &lc)) return false;
            vals.push_back(std::move(lc));
        }
        if (vals.size() == kTranslateAxisCount && vals[2] == "0px") vals.pop_back();
        if (vals.size() == 2U && vals[1] == "0px") vals.pop_back();
        if (out_canonical != nullptr) {
            std::string r;
            for (size_t i = 0U; i < vals.size(); ++i) { if (i > 0U) r.push_back(' '); r.append(vals[i]); }
            *out_canonical = std::move(r);
        }
        return true;
    }
    if (prop == "text-combine-upright") {
        if (check_single_kw({"none", "all"})) return true;
        auto parts = split_tokens_by_space(toks);
        /* CSS Syntax 3: `digits+3` tokenizes as adjacent <ident> + <number> without whitespace. */
        if (parts.size() == 1U && parts[0].size() == 2U &&
            parts[0][0].kind == TokenKind::Ident && ascii_lower(parts[0][0].text) == "digits" &&
            parts[0][1].kind == TokenKind::Number) {
            std::vector<Token> second{parts[0][1]};
            parts[0].resize(1U);
            parts.push_back(std::move(second));
        }
        if (parts.empty() || parts.size() > 2U) return false;
        if (parts[0].size() != 1U || parts[0][0].kind != TokenKind::Ident ||
            ascii_lower(parts[0][0].text) != "digits") return false;
        constexpr double kMinCombineDigits = 2.0;
        constexpr double kMaxCombineDigits = 4.0;
        if (parts.size() == 2U) {
            int digit_val = 0;
            if (parts[1].size() == 1U && parts[1][0].kind == TokenKind::Number &&
                parts[1][0].number_is_int && std::isfinite(parts[1][0].number_value)) {
                if (parts[1][0].number_value < kMinCombineDigits ||
                    parts[1][0].number_value > kMaxCombineDigits) {
                    return false;
                }
                digit_val = static_cast<int>(parts[1][0].number_value);
            } else if (token_slice_is_calc(parts[1])) {
                /* CSS Writing Modes 4 / Values 3: digits <integer [2,4]> calc() must have
                   integer-typed numeric operands and evaluate within [2, 4]. */
                for (const auto& ct : parts[1]) {
                    if (ct.kind == TokenKind::Number && !ct.number_is_int) return false;
                }
                std::string nc;
                bool is_const = false;
                double dv = 0.0;
                if (!canonicalize_css_math_value(parts[1], CalcValueDomain::Integer, false, true,
                                                 nc, &is_const, &dv)) {
                    return false;
                }
                if (is_const) {
                    if (!std::isfinite(dv) || dv < kMinCombineDigits || dv > kMaxCombineDigits) {
                        return false;
                    }
                    digit_val = static_cast<int>(std::round(dv));
                } else {
                    if (out_canonical != nullptr) *out_canonical = "digits " + nc;
                    return true;
                }
            } else {
                return false;
            }
            if (out_canonical != nullptr) {
                *out_canonical = (digit_val == static_cast<int>(kMinCombineDigits))
                                     ? "digits"
                                     : ("digits " + std::to_string(digit_val));
            }
        } else if (out_canonical != nullptr) {
            *out_canonical = "digits";
        }
        return true;
    }
    if (prop == "hyphenate-limit-chars") {
        constexpr size_t kHyphenateLimitCharFields = 3U;
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > kHyphenateLimitCharFields) return false;
        std::vector<std::string> vals;
        for (const auto& pt : parts) {
            if (pt.size() == 1U && pt[0].kind == TokenKind::Ident && ascii_lower(pt[0].text) == "auto") {
                vals.emplace_back("auto");
            } else if (pt.size() == 1U && pt[0].kind == TokenKind::Number &&
                       pt[0].number_is_int && std::isfinite(pt[0].number_value)) {
                vals.push_back(format_canon_number(pt[0].number_value));
            } else {
                std::string nc;
                if (!token_slice_is_calc(pt) ||
                    !canonicalize_css_math_value(pt, CalcValueDomain::Number, false, true, nc)) {
                    return false;
                }
                vals.push_back(std::move(nc));
            }
        }
        if (vals.size() == kHyphenateLimitCharFields && vals[2] == vals[1]) vals.pop_back();
        if (vals.size() == 2U && vals[1] == "auto") vals.pop_back();
        if (out_canonical != nullptr) {
            std::string r;
            for (size_t i = 0U; i < vals.size(); ++i) { if (i > 0U) r.push_back(' '); r.append(vals[i]); }
            *out_canonical = std::move(r);
        }
        return true;
    }
    if (prop == "hyphenate-limit-lines") {
        /* CSS Text 4 §5.5: hyphenate-limit-lines = no-limit | <integer [0,∞]> */
        if (check_single_kw({"no-limit"})) return true;
        if (toks.size() == 1U && toks[0].kind == TokenKind::Number &&
            toks[0].number_is_int && std::isfinite(toks[0].number_value) &&
            toks[0].number_value >= 0.0) {
            if (out_canonical != nullptr) *out_canonical = format_canon_number(toks[0].number_value);
            return true;
        }
        return token_slice_is_calc(toks) && validate_scalar_or_math(toks, false, out_canonical);
    }
    if (prop == "hyphenate-character") {
        if (check_single_kw({"auto"})) return true;
        if (toks.size() == 1U && toks[0].kind == TokenKind::String) {
            set_canon_default();
            return true;
        }
        return false;
    }
    if (prop == "position-visibility") {
        if (check_single_kw({"always"})) return true;
        const auto parts = split_tokens_by_space(toks);
        constexpr size_t kMaxPosVisFlags = 3U;
        if (parts.empty() || parts.size() > kMaxPosVisFlags) return false;
        bool has_val = false, has_vis = false, has_noov = false;
        for (const auto& pt : parts) {
            if (pt.size() != 1U || pt[0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(pt[0].text);
            if (lw == "anchor-valid" && !has_val) has_val = true;
            else if (lw == "anchor-visible" && !has_vis) has_vis = true;
            else if (lw == "no-overflow" && !has_noov) has_noov = true;
            else return false;
        }
        if (out_canonical != nullptr) {
            std::string r;
            auto add = [&](std::string_view sv) { if (!r.empty()) r.push_back(' '); r.append(sv); };
            if (has_val) add("anchor-valid");
            if (has_vis) add("anchor-visible");
            if (has_noov) add("no-overflow");
            *out_canonical = std::move(r);
        }
        return true;
    }
    if (prop == "anchor-name") {
        if (check_single_kw({"none"})) return true;
        if (has_edge_or_empty_comma(toks)) return false;
        const auto items = split_tokens_by_comma(toks);
        if (items.empty()) return false;
        std::string r;
        for (size_t ii = 0U; ii < items.size(); ++ii) {
            const auto sp = split_tokens_by_space(items[ii]);
            if (sp.size() != 1U || sp[0].size() != 1U || sp[0][0].kind != TokenKind::Ident ||
                sp[0][0].text.size() < 3U || !sp[0][0].text.starts_with("--")) {
                return false;
            }
            if (ii > 0U) r.append(", ");
            r.append(sp[0][0].text);
        }
        if (out_canonical != nullptr) *out_canonical = std::move(r);
        return true;
    }
    if (prop == "position-anchor") {
        if (check_single_kw({"normal", "none", "auto", "match-parent"})) return true;
        const auto sp = split_tokens_by_space(toks);
        if (sp.size() == 1U && sp[0].size() == 1U && sp[0][0].kind == TokenKind::Ident &&
            sp[0][0].text.size() >= 3U && sp[0][0].text.starts_with("--")) {
            if (out_canonical != nullptr) *out_canonical = sp[0][0].text;
            return true;
        }
        return false;
    }
    if (prop == "anchor-scope") {
        if (check_single_kw({"none", "all"})) return true;
        if (has_edge_or_empty_comma(toks)) return false;
        const auto items = split_tokens_by_comma(toks);
        if (items.empty()) return false;
        std::string r;
        for (size_t ii = 0U; ii < items.size(); ++ii) {
            const auto sp = split_tokens_by_space(items[ii]);
            if (sp.size() != 1U || sp[0].size() != 1U || sp[0][0].kind != TokenKind::Ident ||
                !sp[0][0].text.starts_with("--")) return false;
            if (ii > 0U) r.append(", ");
            r.append(sp[0][0].text);
        }
        if (out_canonical != nullptr) *out_canonical = std::move(r);
        return true;
    }
    if (prop == "hanging-punctuation") {
        if (check_single_kw({"none"})) return true;
        constexpr size_t kMaxHangingPunctFlags = 3U;
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > kMaxHangingPunctFlags) return false;
        bool has_first = false, has_last = false;
        std::string end_kw;
        std::string ordered;
        for (const auto& pt : parts) {
            if (pt.size() != 1U || pt[0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(pt[0].text);
            if (lw == "first" && !has_first) has_first = true;
            else if (lw == "last" && !has_last) has_last = true;
            else if ((lw == "force-end" || lw == "allow-end") && end_kw.empty()) end_kw = lw;
            else return false;
            if (!ordered.empty()) ordered.push_back(' ');
            ordered.append(lw);
        }
        if (out_canonical != nullptr) *out_canonical = std::move(ordered);
        return true;
    }
    if (prop == "text-spacing-trim") {
        return check_single_kw({"normal", "space-all", "space-first", "trim-start", "trim-both", "trim-all", "auto"});
    }
    if (prop == "text-spacing") {
        if (check_single_kw({"none", "auto"})) return true;
        constexpr size_t kMaxTextSpacingFlags = 5U;
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > kMaxTextSpacingFlags) return false;
        std::string trim_kw;
        size_t normal_cnt = 0U;
        bool has_no_as = false, has_ic = false, has_in = false, has_p = false, has_r = false, has_iall = false;
        for (const auto& pt : parts) {
            if (pt.size() != 1U || pt[0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(pt[0].text);
            if (lw == "normal") {
                ++normal_cnt;
                if (normal_cnt > 2U) return false;
            } else if ((lw == "space-all" || lw == "space-first" || lw == "trim-start" || lw == "trim-both" || lw == "trim-all") && trim_kw.empty()) {
                trim_kw = lw;
            } else if (lw == "no-autospace" && !has_no_as && !has_ic && !has_in && !has_p && !has_r && !has_iall) {
                has_no_as = true;
            } else if (lw == "ideograph-alpha" && !has_no_as && !has_ic) has_ic = true;
            else if (lw == "ideograph-numeric" && !has_no_as && !has_in) has_in = true;
            else if (lw == "punctuation" && !has_no_as && !has_p) has_p = true;
            else if (lw == "replace" && !has_no_as && !has_r && !has_iall) has_r = true;
            else if (lw == "insert" && !has_no_as && !has_iall && !has_r) has_iall = true;
            else return false;
        }
        const bool has_autospace = (has_no_as || has_ic || has_in || has_p || has_r || has_iall);
        if (normal_cnt > 0U) {
            const size_t used_slots = (!trim_kw.empty() ? 1U : 0U) + (has_autospace ? 1U : 0U);
            if (normal_cnt + used_slots > 2U) return false;
        }
        if (out_canonical != nullptr) {
            const std::string eff_trim = trim_kw.empty() ? "normal" : trim_kw;
            std::string eff_auto;
            if (has_no_as) {
                eff_auto = "no-autospace";
            } else if (has_autospace) {
                auto add_a = [&](std::string_view sv) { if (!eff_auto.empty()) eff_auto.push_back(' '); eff_auto.append(sv); };
                if (has_ic) add_a("ideograph-alpha");
                if (has_in) add_a("ideograph-numeric");
                if (has_p) add_a("punctuation");
                if (has_iall) add_a("insert");
                if (has_r) add_a("replace");
            } else {
                eff_auto = "normal";
            }
            if (eff_trim == "normal" && eff_auto == "normal") {
                *out_canonical = "normal";
            } else if (eff_trim == "space-all" && eff_auto == "no-autospace") {
                *out_canonical = "none";
            } else if (eff_trim == "normal") {
                *out_canonical = eff_auto;
            } else if (eff_auto == "normal") {
                *out_canonical = eff_trim;
            } else {
                *out_canonical = eff_trim + " " + eff_auto;
            }
        }
        return true;
    }
    if (prop == "text-autospace-size") {
        if (toks.size() == 1U && toks[0].kind == TokenKind::Number && std::isfinite(toks[0].number_value)) {
            if (out_canonical != nullptr) *out_canonical = format_canon_number(toks[0].number_value);
            return true;
        }
        return token_slice_is_calc(toks) && validate_scalar_or_math(toks, false, out_canonical);
    }
    if (prop == "text-fit") {
        if (check_single_kw({"none"})) return true;
        constexpr size_t kMaxTextFitParts = 3U;
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > kMaxTextFitParts) return false;
        if (parts[0].size() != 1U || parts[0][0].kind != TokenKind::Ident) return false;
        const std::string mode = ascii_lower(parts[0][0].text);
        if (mode != "grow" && mode != "shrink") return false;
        std::string method, pct_s;
        for (size_t i = 1U; i < parts.size(); ++i) {
            if (parts[i].size() == 1U && parts[i][0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(parts[i][0].text);
                if (!method.empty() || !pct_s.empty() ||
                    (lw != "consistent" && lw != "per-line" && lw != "per-line-all")) {
                    return false;
                }
                method = lw;
            } else if (parts[i].size() == 1U && parts[i][0].kind == TokenKind::Percentage &&
                       pct_s.empty() && std::isfinite(parts[i][0].number_value) &&
                       parts[i][0].number_value >= 0.0) {
                pct_s = format_canon_number(parts[i][0].number_value) + "%";
            } else {
                return false;
            }
        }
        if (out_canonical != nullptr) {
            *out_canonical = mode +
                             (method.empty() ? "" : (" " + method)) +
                             (pct_s.empty() ? "" : (" " + pct_s));
        }
        return true;
    }
    if (prop == "scroll-marker-group") {
        if (check_single_kw({"none"})) return true;
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 2U) return false;
        if (parts[0].size() != 1U || parts[0][0].kind != TokenKind::Ident) return false;
        const std::string pos_kw = ascii_lower(parts[0][0].text);
        if (pos_kw != "before" && pos_kw != "after") return false;
        std::string mode_kw;
        if (parts.size() == 2U) {
            if (parts[1].size() != 1U || parts[1][0].kind != TokenKind::Ident) return false;
            mode_kw = ascii_lower(parts[1][0].text);
            if (mode_kw != "links" && mode_kw != "tabs") return false;
        }
        if (out_canonical != nullptr) *out_canonical = mode_kw.empty() ? pos_kw : (pos_kw + " " + mode_kw);
        return true;
    }
    if (prop == "scroll-target-group") {
        return check_single_kw({"none", "auto"});
    }
    if (prop == "reading-flow") {
        return check_single_kw({"normal", "flex-visual", "flex-flow", "grid-rows", "grid-columns",
                                "grid-order", "source-order", "grid-lanes-rows", "grid-lanes-columns",
                                "grid-lanes-flow", "grid-lanes-track", "grid-lanes-order"});
    }
    if (prop == "reading-order") {
        if (toks.size() == 1U && toks[0].kind == TokenKind::Number &&
            toks[0].number_is_int && std::isfinite(toks[0].number_value)) {
            if (out_canonical != nullptr) *out_canonical = format_canon_number(toks[0].number_value);
            return true;
        }
        return token_slice_is_calc(toks) && validate_scalar_or_math(toks, false, out_canonical);
    }
    if (prop == "white-space-trim") {
        if (check_single_kw({"none"})) return true;
        constexpr size_t kMaxWhiteSpaceTrimFlags = 3U;
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > kMaxWhiteSpaceTrimFlags) return false;
        bool db = false, da = false, di = false;
        for (const auto& pt : parts) {
            if (pt.size() != 1U || pt[0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(pt[0].text);
            if (lw == "discard-before" && !db) db = true;
            else if (lw == "discard-after" && !da) da = true;
            else if (lw == "discard-inner" && !di) di = true;
            else return false;
        }
        if (out_canonical != nullptr) {
            std::string r;
            auto add = [&](std::string_view sv) { if (!r.empty()) r.push_back(' '); r.append(sv); };
            if (db) add("discard-before");
            if (da) add("discard-after");
            if (di) add("discard-inner");
            *out_canonical = std::move(r);
        }
        return true;
    }
    if (prop == "margin-trim") {
        if (check_single_kw({"none", "block"})) return true;
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 2U) return false;
        bool bs = false, be = false;
        for (const auto& pt : parts) {
            if (pt.size() != 1U || pt[0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(pt[0].text);
            if (lw == "block-start" && !bs) bs = true;
            else if (lw == "block-end" && !be) be = true;
            else return false;
        }
        if (out_canonical != nullptr) {
            if (bs && be) *out_canonical = "block";
            else if (bs) *out_canonical = "block-start";
            else *out_canonical = "block-end";
        }
        return true;
    }
    if (prop == "object-fit") {
        if (check_single_kw({"fill", "none"})) return true;
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 2U) return false;
        std::string mode_kw;
        bool has_sd = false;
        for (const auto& pt : parts) {
            if (pt.size() != 1U || pt[0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(pt[0].text);
            if ((lw == "contain" || lw == "cover") && mode_kw.empty()) mode_kw = lw;
            else if (lw == "scale-down" && !has_sd) has_sd = true;
            else return false;
        }
        if (out_canonical != nullptr) {
            if (has_sd) {
                *out_canonical = (mode_kw == "cover") ? "cover scale-down" : "scale-down";
            } else {
                *out_canonical = mode_kw;
            }
        }
        return true;
    }
    if (prop == "font-language-override") {
        if (check_single_kw({"normal"})) return true;
        static constexpr size_t kFontLangOverrideMaxLen = 4U;
        static constexpr unsigned char kAsciiPrintableMin = 0x20U;
        static constexpr unsigned char kAsciiPrintableMax = 0x7EU;
        if (toks.size() == 1U && toks[0].kind == TokenKind::String &&
            !toks[0].text.empty() && toks[0].text.size() <= kFontLangOverrideMaxLen) {
            for (unsigned char ch : toks[0].text) {
                if (ch < kAsciiPrintableMin || ch > kAsciiPrintableMax) return false;
            }
            if (out_canonical != nullptr) {
                std::string trimmed = toks[0].text;
                while (!trimmed.empty() && trimmed.back() == ' ') trimmed.pop_back();
                std::string out_s = "\"";
                for (const char ch : trimmed) {
                    if (ch == '"' || ch == '\\') out_s.push_back('\\');
                    out_s.push_back(ch);
                }
                out_s.push_back('"');
                *out_canonical = std::move(out_s);
            }
            return true;
        }
        return false;
    }
    if (prop == "font-variant-emoji") {
        return check_single_kw({"normal", "text", "emoji", "unicode"});
    }
    if (prop == "transform-box") {
        return check_single_kw({"content-box", "border-box", "fill-box", "stroke-box", "view-box"});
    }
    if (prop == "wrap-inside") {
        return check_single_kw({"auto", "avoid"});
    }
    if (prop == "word-space-transform") {
        if (check_single_kw({"none"})) return true;
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 2U) return false;
        std::string sp_kw;
        bool has_ap = false;
        std::string ordered;
        for (const auto& pt : parts) {
            if (pt.size() != 1U || pt[0].kind != TokenKind::Ident) return false;
            const std::string lw = ascii_lower(pt[0].text);
            if ((lw == "space" || lw == "ideographic-space") && sp_kw.empty()) {
                sp_kw = lw;
            } else if (lw == "auto-phrase" && !has_ap) {
                has_ap = true;
            } else {
                return false;
            }
            if (!ordered.empty()) ordered.push_back(' ');
            ordered.append(lw);
        }
        if (sp_kw.empty()) return false;
        if (out_canonical != nullptr) *out_canonical = std::move(ordered);
        return true;
    }
    if (prop == "text-align-all") {
        return check_single_kw({"start", "end", "left", "right", "center", "justify", "match-parent"});
    }
    if (prop == "text-group-align") {
        return check_single_kw({"none", "start", "end", "left", "right", "center"});
    }
    if (prop == "block-ellipsis") {
        if (check_single_kw({"no-ellipsis", "ellipsis"})) return true;
        if (toks.size() == 1U && toks[0].kind == TokenKind::String) { set_canon_default(); return true; }
        return false;
    }
    if (prop == "word-wrap" || prop == "overflow-wrap") {
        return check_single_kw({"normal", "break-word", "anywhere"});
    }
    if (prop == "border-image-outset") {
        constexpr size_t kBorderImageOutsetSides = 4U;
        constexpr size_t kBorderImageOutsetThree = 3U;
        constexpr size_t kBorderImageOutsetLeftIdx = 3U;
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > kBorderImageOutsetSides) return false;
        std::vector<std::string> vals;
        for (const auto& pt : parts) {
            std::string vc;
            if (pt.size() == 1U && pt[0].kind == TokenKind::Number &&
                std::isfinite(pt[0].number_value) && pt[0].number_value >= 0.0) {
                vc = format_canon_number(pt[0].number_value);
            } else if (!canonicalize_length_or_pct_tok(pt, false, false, false, &vc)) {
                return false;
            }
            vals.push_back(std::move(vc));
        }
        if (vals.size() == kBorderImageOutsetSides && vals[kBorderImageOutsetLeftIdx] == vals[1]) vals.pop_back();
        if (vals.size() == kBorderImageOutsetThree && vals[2] == vals[0]) vals.pop_back();
        if (vals.size() == 2U && vals[1] == vals[0]) vals.pop_back();
        if (out_canonical != nullptr) {
            std::string r;
            for (size_t i = 0U; i < vals.size(); ++i) { if (i > 0U) r.push_back(' '); r.append(vals[i]); }
            *out_canonical = std::move(r);
        }
        return true;
    }
    if (prop == "size" || prop == "min-size" || prop == "max-size") {
        const auto parts = split_tokens_by_space(toks);
        if (parts.empty() || parts.size() > 2U) return false;
        const std::string_view sub_prop =
            (prop == "size") ? "width" : (prop == "min-size" ? "min-width" : "max-width");
        std::string c0, c1;
        if (!validate_property_value_tokens(sub_prop, parts[0], &c0, recursion_depth + 1U)) return false;
        if (parts.size() == 2U && !validate_property_value_tokens(sub_prop, parts[1], &c1, recursion_depth + 1U)) return false;
        if (out_canonical != nullptr) {
            *out_canonical = (c1.empty() || c0 == c1) ? c0 : (c0 + " " + c1);
        }
        return true;
    }
    if (prop == "frame-sizing") {
        return check_single_kw({"auto", "content-width", "content-height", "content-inline-size", "content-block-size"});
    }
    if (prop == "all") {
        return false;
    }
    if (tokens_have_anchor_fn(toks)) {
        return false;
    }
    set_canon_default();
    return true;
}

bool validate_supports_declaration(const std::vector<Token>& toks,
                                   size_t start,
                                   size_t end,
                                   bool is_quirks = false) {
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
    if (is_quirks && val_toks.size() == 1U && val_toks[0].kind == TokenKind::Number) {
        const std::string_view cp = resolve_css_property_alias(prop);
        if (cp == "width" || cp == "height" || cp == "min-width" || cp == "min-height" ||
            cp == "max-width" || cp == "max-height" || cp == "top" || cp == "right" ||
            cp == "bottom" || cp == "left" || cp == "font-size" ||
            cp == "letter-spacing" || cp == "word-spacing" ||
            cp.starts_with("margin-") || cp.starts_with("padding-")) {
            val_toks[0].kind = TokenKind::Dimension;
            val_toks[0].unit = "px";
        }
    }
    return validate_property_value_tokens(prop, val_toks, nullptr);
}

bool eval_supports_expr(const std::vector<Token>& tokens,
                        size_t start,
                        size_t end,
                        size_t depth,
                        bool is_quirks = false) {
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
                                                     sels, false, false) &&
                     sels.size() == 1U && !sels[0].has_invalid_forgiving;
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
                out_ok = validate_supports_declaration(tokens, inner_s, inner_e, is_quirks);
            } else {
                /* Wait: also check if inner starts with 'not' or parens/selector() */
                out_ok = eval_supports_expr(tokens, inner_s, inner_e, depth + 1U, is_quirks);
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

void parse_counter_style_block(const std::vector<Token>& tokens,
                               size_t prelude_s,
                               size_t prelude_e,
                               size_t body_s,
                               size_t body_e,
                               std::string_view active_layer,
                               uint32_t source_order,
                               std::vector<CounterStyleRule>& out_styles) {
    std::string name;
    for (size_t k = prelude_s; k < prelude_e; ++k) {
        if (tokens[k].kind == TokenKind::Ident) {
            name = ascii_lower(tokens[k].text);
            break;
        }
    }
    if (name.empty() || name == "none") return;
    std::vector<Token> sub(tokens.begin() + static_cast<ptrdiff_t>(body_s),
                           tokens.begin() + static_cast<ptrdiff_t>(body_e));
    sub.push_back(Token{TokenKind::Eof, {}, {}, 0.0, false, false, '\0'});
    std::vector<Declaration> decls;
    parse_declaration_tokens(sub, decls);
    CounterStyleRule cr;
    cr.name = std::move(name);
    cr.system = "symbolic";
    cr.layer_name = std::string(active_layer);
    cr.source_order = source_order;
    for (const Declaration& d : decls) {
        if (d.name_lower == "system") {
            std::vector<std::string> idents;
            for (const Token& tk : d.value_tokens) {
                if (tk.kind == TokenKind::Ident) idents.push_back(ascii_lower(tk.text));
            }
            if (!idents.empty()) {
                cr.system = idents[0];
                if (cr.system == "extends") {
                    cr.extends_name = (idents.size() >= 2U) ? idents[1] : std::string("decimal");
                }
            }
        } else if (d.name_lower == "symbols") {
            for (const Token& tk : d.value_tokens) {
                if (tk.kind == TokenKind::String || tk.kind == TokenKind::Ident) {
                    cr.symbols.push_back(tk.text);
                }
            }
        }
    }
    out_styles.push_back(std::move(cr));
}

void parse_font_face_block(const std::vector<Token>& tokens,
                           size_t start,
                           size_t end,
                           const std::string& layer_name,
                           std::vector<FontFaceEntry>& out_faces) {
    std::vector<Token> sub(tokens.begin() + static_cast<ptrdiff_t>(start),
                           tokens.begin() + static_cast<ptrdiff_t>(end));
    sub.push_back(Token{TokenKind::Eof, {}, {}, 0.0, false, false, '\0'});
    std::vector<Declaration> decls;
    parse_declaration_tokens(sub, decls);
    FontFaceEntry entry{};
    entry.layer = layer_name;
    for (const Declaration& d : decls) {
        if (d.name_lower == "font-family") {
            parse_font_family_tokens(d.value_tokens, entry.font_family);
        } else if (d.name_lower == "src") {
            /* CSS Fonts 4 §4.3: evaluate src list in order, skip local() & unsupported formats, prefer woff2/ttf/otf/woff. */
            const auto src_items = split_tokens_by_comma(d.value_tokens);
            int best_priority = -1;
            std::string best_url;
            uint8_t best_cred = 1U;
            std::string best_integrity;
            for (const auto& si_toks : src_items) {
                const auto parts = split_tokens_by_space(si_toks);
                std::string cand_url;
                uint8_t cand_cred = 1U;
                std::string cand_integrity;
                std::string fmt_hint;
                bool is_local = false;
                for (const auto& pt : parts) {
                    if (pt.empty()) continue;
                    if (pt[0].kind == TokenKind::Function && ascii_lower(pt[0].text) == "local") {
                        is_local = true;
                        break;
                    }
                    if (pt[0].kind == TokenKind::Function && ascii_lower(pt[0].text) == "format") {
                        for (size_t fi = 1U; fi < pt.size(); ++fi) {
                            if (pt[fi].kind == TokenKind::String || pt[fi].kind == TokenKind::Ident) {
                                fmt_hint = ascii_lower(pt[fi].text);
                                break;
                            }
                        }
                        continue;
                    }
                    if (pt.size() == 1U && (pt[0].kind == TokenKind::Url || pt[0].kind == TokenKind::String) &&
                        !pt[0].text.empty()) {
                        cand_url = pt[0].text;
                    } else if (pt[0].kind == TokenKind::Function && ascii_lower(pt[0].text) == "url") {
                        std::string uc, ru;
                        if (!parse_and_serialize_url_call(pt, uc, &ru) || ru.empty()) {
                            cand_url.clear();
                            break;
                        }
                        cand_url = ru;
                        if (uc.find("cross-origin(use-credentials)") != std::string::npos) {
                            cand_cred = 2U;
                        } else {
                            cand_cred = 1U;
                        }
                        if (const size_t ip = uc.find("integrity(\""); ip != std::string::npos) {
                            const size_t is = ip + 11U;
                            const size_t ie = uc.find('"', is);
                            if (ie != std::string::npos && ie > is) {
                                cand_integrity = uc.substr(is, ie - is);
                            }
                        }
                    }
                }
                if (is_local || cand_url.empty()) continue;
                const std::string url_l = ascii_lower(cand_url);
                if (fmt_hint == "embedded-opentype" || fmt_hint == "eot" || fmt_hint == "svg" ||
                    url_l.find(".eot") != std::string::npos) {
                    continue;
                }
                int prio = 1;
                if (fmt_hint == "woff2" || url_l.find(".woff2") != std::string::npos) prio = 4;
                else if (fmt_hint == "truetype" || fmt_hint == "opentype" ||
                         url_l.find(".ttf") != std::string::npos || url_l.find(".otf") != std::string::npos) prio = 3;
                else if (fmt_hint == "woff" || url_l.find(".woff") != std::string::npos) prio = 2;
                if (prio > best_priority) {
                    best_priority = prio;
                    best_url = std::move(cand_url);
                    best_cred = cand_cred;
                    best_integrity = std::move(cand_integrity);
                }
            }
            if (!best_url.empty()) {
                entry.src_url = std::move(best_url);
                entry.credentials_mode = best_cred;
                entry.integrity = std::move(best_integrity);
                entry.has_src = true;
            }
        } else if (d.name_lower == "unicode-range") {
            /* CSS Fonts 4 §4.5 / CSS Syntax 3: preserve exact raw number+unit tokens (e.g. U+0000-00FF). */
            std::string ur;
            for (const Token& ut : d.value_tokens) {
                if (ut.kind == TokenKind::Whitespace) continue;
                if (ut.kind == TokenKind::Comma) {
                    if (!ur.empty()) ur.push_back(',');
                } else if (ut.kind == TokenKind::Delim) {
                    ur.push_back(ut.delim);
                } else if (ut.kind == TokenKind::Dimension) {
                    if (!ut.text.empty()) ur.append(ut.text);
                    else ur.append(std::to_string(static_cast<long>(std::lround(ut.number_value))));
                    ur.append(ut.unit);
                } else if (!ut.text.empty()) {
                    ur.append(ut.text);
                } else if (ut.kind == TokenKind::Number) {
                    ur.append(std::to_string(static_cast<long>(std::lround(ut.number_value))));
                }
            }
            entry.unicode_range = std::move(ur);
        } else if (d.name_lower == "font-weight" && !d.value_tokens.empty()) {
            /* CSS Fonts 4 §4.4: font-weight descriptor accepts single keyword/number or two-value range (e.g. "100 900"). */
            std::vector<uint16_t> wvals;
            for (const Token& wt : d.value_tokens) {
                if (wt.kind == TokenKind::Whitespace) continue;
                if (wt.kind == TokenKind::Ident) {
                    const std::string kw = ascii_lower(wt.text);
                    if (kw == "bold") wvals.push_back(static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_BOLD));
                    else if (kw == "normal") wvals.push_back(static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_NORMAL));
                } else if (wt.kind == TokenKind::Number) {
                    wvals.push_back(static_cast<uint16_t>(std::clamp<long>(
                        static_cast<long>(std::lround(wt.number_value)), 1L, 1000L)));
                }
            }
            if (wvals.size() == 1U) {
                entry.font_weight = wvals[0];
                entry.font_weight_min = wvals[0];
                entry.font_weight_max = wvals[0];
            } else if (wvals.size() >= 2U) {
                const uint16_t lo = std::min(wvals[0], wvals[1]);
                const uint16_t hi = std::max(wvals[0], wvals[1]);
                entry.font_weight_min = lo;
                entry.font_weight_max = hi;
                entry.font_weight = std::clamp<uint16_t>(
                    static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_NORMAL), lo, hi);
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
            bool has_random = false;
            for (const Token& vt : d.value_tokens) {
                if (vt.kind == TokenKind::Function) {
                    const std::string lf = ascii_lower(vt.text);
                    if (lf == "random" || lf == "random-item") {
                        has_random = true;
                        break;
                    }
                }
            }
            if (has_random) return;
            pr.initial_value = d.value_tokens;
        }
    }
    if (has_syntax && has_inherits) {
        out_props.push_back(std::move(pr));
    }
}

void parse_position_try_rule_block(const std::vector<Token>& tokens,
                                   size_t prelude_s,
                                   size_t prelude_e,
                                   size_t body_s,
                                   size_t body_e,
                                   std::string_view active_layer,
                                   uint32_t order,
                                   std::vector<PositionTryRule>& out_rules) {
    std::string name;
    for (size_t k = prelude_s; k < prelude_e; ++k) {
        if (tokens[k].kind == TokenKind::Whitespace) continue;
        if (tokens[k].kind == TokenKind::Ident && name.empty()) {
            name = tokens[k].text;
        } else {
            return;
        }
    }
    if (!name.starts_with("--")) return;
    std::vector<Token> sub(tokens.begin() + static_cast<ptrdiff_t>(body_s),
                           tokens.begin() + static_cast<ptrdiff_t>(body_e));
    sub.push_back(Token{TokenKind::Eof, {}, {}, 0.0, false, false, '\0'});
    std::vector<Declaration> decls;
    parse_declaration_tokens(sub, decls);
    PositionTryRule rule;
    rule.name = std::move(name);
    rule.layer = std::string(active_layer);
    rule.order = order;
    for (Declaration& d : decls) {
        /* CSS Anchor Positioning §4.1: !important declarations inside @position-try are ignored. */
        if (d.important) continue;
        rule.declarations.push_back(std::move(d));
    }
    out_rules.push_back(std::move(rule));
}

void parse_function_rule_block(const std::vector<Token>& tokens,
                               size_t prelude_s,
                               size_t prelude_e,
                               size_t body_s,
                               size_t body_e,
                               std::string_view active_layer,
                               uint32_t source_order,
                               std::vector<CustomFunctionRule>& out_fns) {
    /* CSS Functions and Mixins Level 1 (#defining-custom-functions):
     * @function --name( [--param [<type>]? [: <default>]?]* ) [returns <type>]? { ... } */
    size_t fn_tok = prelude_e;
    for (size_t k = prelude_s; k < prelude_e; ++k) {
        if (tokens[k].kind == TokenKind::Whitespace) continue;
        if (tokens[k].kind == TokenKind::Function && tokens[k].text.starts_with("--")) {
            fn_tok = k;
        }
        break;
    }
    if (fn_tok >= prelude_e) return;

    size_t close_p = fn_tok + 1U;
    size_t p_depth = 1U;
    while (close_p < prelude_e && p_depth > 0U) {
        const TokenKind tk = tokens[close_p].kind;
        if (tk == TokenKind::Function || tk == TokenKind::LeftParen) ++p_depth;
        else if (tk == TokenKind::RightParen) {
            --p_depth;
            if (p_depth == 0U) break;
        }
        ++close_p;
    }
    if (p_depth != 0U) return;

    CustomFunctionRule fn;
    fn.name = tokens[fn_tok].text;
    fn.layer = std::string(active_layer);
    fn.source_order = source_order;

    auto trim_range = [&](size_t& s, size_t& e) {
        while (s < e && tokens[s].kind == TokenKind::Whitespace) ++s;
        while (e > s && tokens[e - 1U].kind == TokenKind::Whitespace) --e;
    };
    auto collect_syntax_str = [&](size_t s, size_t e) -> std::string {
        trim_range(s, e);
        std::string out;
        for (size_t k = s; k < e; ++k) {
            const Token& tk = tokens[k];
            if (tk.kind == TokenKind::Function) {
                out.append(tk.text);
                out.push_back('(');
            } else if (tk.kind == TokenKind::Delim && tk.delim != '\0') {
                out.push_back(tk.delim);
            } else if (tk.kind == TokenKind::Dimension) {
                out.append(tk.text);
                out.append(tk.unit);
            } else if (tk.kind == TokenKind::Percentage) {
                out.append(tk.text);
                out.push_back('%');
            } else {
                out.append(tk.text);
            }
        }
        return out;
    };

    size_t seg_s = fn_tok + 1U;
    size_t bd = 0U;
    for (size_t k = fn_tok + 1U; k <= close_p; ++k) {
        const bool at_sep = (k == close_p) ||
                            (bd == 0U && tokens[k].kind == TokenKind::Comma);
        if (!at_sep) {
            const TokenKind tk = tokens[k].kind;
            if (tk == TokenKind::Function || tk == TokenKind::LeftParen ||
                tk == TokenKind::LeftSquare || tk == TokenKind::LeftCurly) {
                ++bd;
            } else if ((tk == TokenKind::RightParen || tk == TokenKind::RightSquare ||
                        tk == TokenKind::RightCurly) && bd > 0U) {
                --bd;
            }
            continue;
        }
        size_t ps = seg_s;
        size_t pe = k;
        seg_s = k + 1U;
        trim_range(ps, pe);
        if (ps >= pe) continue;
        if (tokens[ps].kind != TokenKind::Ident || !tokens[ps].text.starts_with("--")) {
            return;
        }
        CustomFunctionParam param;
        param.name = tokens[ps].text;
        size_t colon_pos = pe;
        size_t cbd = 0U;
        for (size_t m = ps + 1U; m < pe; ++m) {
            const TokenKind mk = tokens[m].kind;
            if (mk == TokenKind::Function || mk == TokenKind::LeftParen ||
                mk == TokenKind::LeftSquare || mk == TokenKind::LeftCurly) {
                ++cbd;
            } else if ((mk == TokenKind::RightParen || mk == TokenKind::RightSquare ||
                        mk == TokenKind::RightCurly) && cbd > 0U) {
                --cbd;
            } else if (cbd == 0U && mk == TokenKind::Colon) {
                colon_pos = m;
                break;
            }
        }
        size_t type_s = ps + 1U;
        size_t type_e = colon_pos;
        trim_range(type_s, type_e);
        if (type_s < type_e) {
            param.is_typed = true;
            param.syntax = collect_syntax_str(type_s, type_e);
        }
        if (colon_pos < pe) {
            size_t def_s = colon_pos + 1U;
            size_t def_e = pe;
            trim_range(def_s, def_e);
            param.default_tokens.assign(tokens.begin() + static_cast<ptrdiff_t>(def_s),
                                        tokens.begin() + static_cast<ptrdiff_t>(def_e));
        }
        fn.params.push_back(std::move(param));
    }

    size_t ret_pos = close_p + 1U;
    while (ret_pos < prelude_e && tokens[ret_pos].kind == TokenKind::Whitespace) ++ret_pos;
    if (ret_pos < prelude_e) {
        if (tokens[ret_pos].kind != TokenKind::Ident ||
            ascii_lower(tokens[ret_pos].text) != "returns") {
            return;
        }
        const std::string ret_syn = collect_syntax_str(ret_pos + 1U, prelude_e);
        if (ret_syn.empty()) return;
        fn.has_return_type = true;
        fn.return_syntax = ret_syn;
    }

    std::vector<Token> sub(tokens.begin() + static_cast<ptrdiff_t>(body_s),
                           tokens.begin() + static_cast<ptrdiff_t>(body_e));
    sub.push_back(Token{TokenKind::Eof, {}, {}, 0.0, false, false, '\0'});
    std::vector<Declaration> decls;
    parse_declaration_tokens(sub, decls);
    for (const Declaration& d : decls) {
        if (d.name_lower == "result") {
            fn.result_tokens = d.value_tokens;
        } else if (d.name_lower.starts_with("--")) {
            bool updated = false;
            for (auto& loc : fn.locals) {
                if (loc.first == d.name_lower) {
                    loc.second = d.value_tokens;
                    updated = true;
                    break;
                }
            }
            if (!updated) {
                fn.locals.emplace_back(d.name_lower, d.value_tokens);
            }
        }
    }
    if (!fn.result_tokens.empty()) {
        out_fns.push_back(std::move(fn));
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
    /* CSS Values 5 §10.4 / #10982: random() and random-item() are disallowed in @container style() queries. */
    if (!out_clause.query_text.empty()) {
        std::string rewritten;
        rewritten.reserve(out_clause.query_text.size());
        bool modified = false;
        size_t ti = p;
        while (ti < end) {
            if (tokens[ti].kind == TokenKind::Function && ascii_lower(tokens[ti].text) == "style") {
                size_t depth = 1U;
                size_t tj = ti + 1U;
                bool has_random_fn = false;
                while (tj < end && depth > 0U) {
                    if (tokens[tj].kind == TokenKind::Function) {
                        const std::string fn_lw = ascii_lower(tokens[tj].text);
                        if (fn_lw == "random" || fn_lw == "random-item") has_random_fn = true;
                        ++depth;
                    } else if (tokens[tj].kind == TokenKind::LeftParen) {
                        ++depth;
                    } else if (tokens[tj].kind == TokenKind::RightParen) {
                        --depth;
                    }
                    ++tj;
                }
                if (has_random_fn) {
                    rewritten.append("(random-disallowed: 0)");
                    modified = true;
                    ti = tj;
                    continue;
                }
            }
            rewritten.append(serialize_tokens(tokens, ti, ti + 1U));
            ++ti;
        }
        if (modified) out_clause.query_text = std::move(rewritten);
    }
    return !out_clause.query_text.empty();
}

bool compound_contains_scope_or_nesting(const CompoundSelector& comp) noexcept {
    for (const PseudoMatcher& pm : comp.pseudos) {
        if (pm.kind == PseudoKind::Scope || pm.kind == PseudoKind::Nesting) return true;
        for (const ComplexSelector& sub : pm.sub_selectors) {
            for (const ComplexPart& sp : sub.parts) {
                if (compound_contains_scope_or_nesting(sp.compound)) return true;
            }
        }
        for (const ComplexSelector& of : pm.of_selectors) {
            for (const ComplexPart& op : of.parts) {
                if (compound_contains_scope_or_nesting(op.compound)) return true;
            }
        }
    }
    return false;
}

bool complex_contains_scope_or_nesting(const ComplexSelector& sel) noexcept {
    for (const ComplexPart& part : sel.parts) {
        if (compound_contains_scope_or_nesting(part.compound)) return true;
    }
    return false;
}

void replace_ampersand_with_scope_tokens(std::vector<Token>& toks) {
    std::vector<Token> scope_ref;
    tokenize_css(":where(:scope)", scope_ref);
    while (!scope_ref.empty() && scope_ref.back().kind == TokenKind::Eof) scope_ref.pop_back();
    std::vector<Token> replaced;
    replaced.reserve(toks.size());
    for (const Token& st : toks) {
        if (st.kind == TokenKind::Delim && st.delim == '&') {
            replaced.insert(replaced.end(), scope_ref.begin(), scope_ref.end());
        } else {
            replaced.push_back(st);
        }
    }
    toks = std::move(replaced);
}

bool parse_scope_prelude(const std::vector<Token>& tokens,
                         size_t start,
                         size_t end,
                         ScopeRuleBound& out_bound,
                         bool allow_start_rel = false,
                         const std::vector<Token>* nested_parent_tokens = nullptr,
                         const CssNamespaceTable* namespaces = nullptr) {
    out_bound = ScopeRuleBound{};
    size_t p = start;
    while (p < end && tokens[p].kind == TokenKind::Whitespace) ++p;
    if (p >= end) {
        out_bound.implicit_parent = true;
        return true;
    }

    auto read_paren_selectors = [&](bool is_start,
                                    bool allow_rel,
                                    std::vector<ComplexSelector>& out_sels) -> bool {
        if (p >= end || tokens[p].kind != TokenKind::LeftParen) return false;
        size_t pd = 1U;
        size_t q = p + 1U;
        while (q < end && pd > 0U) {
            if (tokens[q].kind == TokenKind::LeftParen || tokens[q].kind == TokenKind::Function) ++pd;
            else if (tokens[q].kind == TokenKind::RightParen) --pd;
            ++q;
        }
        if (pd != 0U || q <= p + 1U) return false;
        std::vector<Token> sub;
        if (is_start && nested_parent_tokens != nullptr) {
            sub = build_nested_selector_tokens(*nested_parent_tokens, tokens, p + 1U, q - 1U);
        } else {
            sub.assign(tokens.begin() + static_cast<ptrdiff_t>(p + 1U),
                       tokens.begin() + static_cast<ptrdiff_t>(q - 1U));
            if (!is_start || allow_rel) {
                replace_ampersand_with_scope_tokens(sub);
            }
        }
        sub.push_back(Token{TokenKind::Eof, {}, {}, 0.0, false, false, '\0'});
        p = q;
        if (!parse_selector_list_from_tokens(
                sub, GRAVITY_DEFAULT_CSS_MAX_SELECTOR_DEPTH, out_sels, allow_rel, true,
                namespaces) ||
            out_sels.empty()) {
            return false;
        }
        for (ComplexSelector& sc : out_sels) {
            if (sc.pseudo_element != PseudoElementKind::None) return false;
            if (!is_start && !sc.has_leading_combinator &&
                !complex_contains_scope_or_nesting(sc)) {
                /* CSS Cascade 6 §2.5: non-relative <scope-end> without :scope/& is scoped under :scope */
                sc.has_leading_combinator = true;
                sc.leading_combinator = Combinator::Descendant;
            }
        }
        return true;
    };

    if (tokens[p].kind == TokenKind::LeftParen) {
        if (!read_paren_selectors(true, allow_start_rel, out_bound.start_selectors)) return false;
    } else {
        out_bound.implicit_parent = true;
    }
    while (p < end && tokens[p].kind == TokenKind::Whitespace) ++p;
    if (p < end) {
        if (tokens[p].kind == TokenKind::Ident && ascii_lower(tokens[p].text) == "to") {
            ++p;
            while (p < end && tokens[p].kind == TokenKind::Whitespace) ++p;
            if (!read_paren_selectors(false, true, out_bound.limit_selectors)) return false;
        } else {
            return false;
        }
    }
    while (p < end && tokens[p].kind == TokenKind::Whitespace) ++p;
    return p >= end;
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
                    const bool allow_start_rel =
                        (!rule_state.active_scopes.empty() || nested_parent_tokens != nullptr);
                    if (parse_scope_prelude(tokens, i + 1U, j, sb, allow_start_rel,
                                            nested_parent_tokens, &sink.namespaces) &&
                        rule_state.active_scopes.size() <
                            static_cast<size_t>(GRAVITY_CSS_MAX_SCOPES_DEPTH)) {
                        ParseRuleState next_state = rule_state;
                        next_state.active_scopes.push_back(std::move(sb));
                        /* Inside @scope, `&` and implicit declarations bind to :where(:scope),
                         * not the outer nesting style rule (CSS Cascade 6 §2.5.2). */
                        parse_stylesheet_range(tokens, j + 1U, close_idx, origin, next_state, sink,
                                               nest_depth, nullptr, nullptr);
                    }
                } else if (kw == "starting-style") {
                    ParseRuleState next_state = rule_state;
                    next_state.in_starting_style = true;
                    parse_stylesheet_range(tokens, j + 1U, close_idx, origin, next_state, sink,
                                           nest_depth, nested_parent_tokens, nested_parent_sels);
                } else if (kw == "page") {
                    parse_page_rule_block(tokens, j + 1U, close_idx, sink.page_rules);
                } else if (kw == "keyframes" || kw == "webkit-keyframes" || kw == "-webkit-keyframes") {
                    parse_keyframes_block(tokens, j + 1U, close_idx, prelude,
                                          rule_state.active_layer,
                                          static_cast<uint32_t>(sink.keyframes.size()),
                                          sink.keyframes);
                } else if (kw == "counter-style") {
                    parse_counter_style_block(tokens, i + 1U, j, j + 1U, close_idx,
                                              rule_state.active_layer,
                                              static_cast<uint32_t>(sink.counter_styles.size()),
                                              sink.counter_styles);
                } else if (kw == "font-face") {
                    parse_font_face_block(tokens, j + 1U, close_idx,
                                          rule_state.active_layer, sink.font_faces);
                } else if (kw == "property") {
                    parse_property_rule_block(tokens, i + 1U, j, j + 1U, close_idx,
                                              rule_state.active_layer, sink.property_rules);
                } else if (kw == "function") {
                    parse_function_rule_block(tokens, i + 1U, j, j + 1U, close_idx,
                                              rule_state.active_layer,
                                              static_cast<uint32_t>(sink.custom_functions.size()),
                                              sink.custom_functions);
                } else if (kw == "position-try") {
                    parse_position_try_rule_block(tokens, i + 1U, j, j + 1U, close_idx,
                                                  rule_state.active_layer,
                                                  static_cast<uint32_t>(sink.position_try_rules.size()),
                                                  sink.position_try_rules);
                }
                i = (close_idx < end) ? (close_idx + 1U) : end;
            } else {
                if (kw == "namespace" && sink.rules.empty()) {
                    std::vector<std::pair<bool, std::string>> ns_items;
                    for (size_t k = i + 1U; k < j; ++k) {
                        if (tokens[k].kind == TokenKind::Whitespace) continue;
                        if (tokens[k].kind == TokenKind::Ident) {
                            ns_items.push_back({true, tokens[k].text});
                        } else if (tokens[k].kind == TokenKind::String ||
                                   tokens[k].kind == TokenKind::Url) {
                            ns_items.push_back({false, tokens[k].text});
                        } else if (tokens[k].kind == TokenKind::Function &&
                                   ascii_lower(tokens[k].text) == "url") {
                            std::string u;
                            size_t pd = 1U;
                            size_t cp = k + 1U;
                            while (cp < j && pd > 0U) {
                                if (tokens[cp].kind == TokenKind::Function ||
                                    tokens[cp].kind == TokenKind::LeftParen) ++pd;
                                else if (tokens[cp].kind == TokenKind::RightParen) --pd;
                                else if (pd == 1U && tokens[cp].kind == TokenKind::String && u.empty()) {
                                    u = tokens[cp].text;
                                }
                                ++cp;
                            }
                            if (pd == 0U) {
                                ns_items.push_back({false, u});
                                k = cp - 1U;
                            } else {
                                ns_items.clear();
                                break;
                            }
                        } else {
                            ns_items.clear();
                            break;
                        }
                    }
                    if (ns_items.size() == 1U && !ns_items[0].first) {
                        sink.namespaces.has_default = true;
                        sink.namespaces.default_uri = ns_items[0].second;
                    } else if (ns_items.size() == 2U && ns_items[0].first && !ns_items[1].first) {
                        sink.namespaces.prefixes[ns_items[0].second] = ns_items[1].second;
                    }
                } else if (kw == "layer") {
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
                                }
                                ++cp;
                            }
                            if (pd != 0U) continue;
                            const std::vector<Token> url_call_toks(
                                tokens.begin() + static_cast<ptrdiff_t>(k),
                                tokens.begin() + static_cast<ptrdiff_t>(cp));
                            std::string uc;
                            if (!parse_and_serialize_url_call(url_call_toks, uc, &imp_url) ||
                                imp_url.empty()) {
                                continue;
                            }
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
            replace_ampersand_with_scope_tokens(sel_tokens);
        }
        std::vector<Token> raw_sel_no_eof = sel_tokens;
        sel_tokens.push_back(Token{TokenKind::Eof, {}, {}, 0.0, false, false, '\0'});

        std::vector<ComplexSelector> sels;
        const bool allow_rel = (!rule_state.active_scopes.empty() && nested_parent_tokens == nullptr);
        if (parse_selector_list_from_tokens(
                sel_tokens, GRAVITY_DEFAULT_CSS_MAX_SELECTOR_DEPTH, sels, allow_rel, true,
                &sink.namespaces) &&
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

struct ContainerBoxMetrics {
    float width_px = 0.0F;
    float height_px = 0.0F;
    float inline_px = 0.0F;
    float block_px = 0.0F;
    uint32_t sibling_index = 1U;
    uint32_t sibling_count = 1U;
};

bool parse_length_condition_px(std::string_view val,
                               const GravityCssResolveOptions& opts,
                               float& out_px,
                               const ContainerBoxMetrics* container = nullptr) {
    const std::string trimmed = ascii_lower(trim_ascii_ws(val));
    if (trimmed.empty()) {
        return false;
    }
    const double root_font = opts.root_font_px > 0.0F
                                 ? static_cast<double>(opts.root_font_px)
                                 : static_cast<double>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    std::vector<Token> toks;
    tokenize_css(trimmed, toks);
    if (!toks.empty()) {
        GravityCssCalcContext ctx{};
        ctx.viewport_width_px = opts.viewport_width_px;
        ctx.viewport_height_px = opts.viewport_height_px;
        ctx.root_font_px = static_cast<float>(root_font);
        ctx.font_px = ctx.root_font_px;
        if (container != nullptr) {
            ctx.sibling_index = container->sibling_index;
            ctx.sibling_count = container->sibling_count;
            ctx.container_width_px = container->width_px;
            ctx.container_height_px = container->height_px;
        }
        GravityCssLength len{};
        if (parse_length_from_tokens(toks, ctx, false, len) && len.unit == GRAVITY_LEN_PX) {
            out_px = len.value < 0.0F ? 0.0F : len.value;
            return true;
        }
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

bool media_feature_actual_numeric(std::string_view feat_in,
                                  std::string_view rhs,
                                  const GravityCssResolveOptions& opts,
                                  const ContainerBoxMetrics* container,
                                  double& out_actual,
                                  double& out_target) {
    const std::string feat = ascii_lower(trim_ascii_ws(feat_in));
    const float vw = (container != nullptr) ? container->width_px : opts.viewport_width_px;
    const float vh = (container != nullptr) ? container->height_px : opts.viewport_height_px;
    float px = 0.0F;
    if (feat == "width" && parse_length_condition_px(rhs, opts, px, container)) {
        out_actual = vw;
        out_target = px;
        return true;
    }
    if (feat == "height" && parse_length_condition_px(rhs, opts, px, container)) {
        out_actual = vh;
        out_target = px;
        return true;
    }
    if (container != nullptr && feat == "inline-size" &&
        parse_length_condition_px(rhs, opts, px, container)) {
        out_actual = container->inline_px;
        out_target = px;
        return true;
    }
    if (container != nullptr && feat == "block-size" &&
        parse_length_condition_px(rhs, opts, px, container)) {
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
                               const ContainerBoxMetrics* container) {
    const std::string feat = ascii_lower(trim_ascii_ws(feat_in));
    if (feat.empty()) return MediaKleene::False;
    /* CSS Values 5 §10.4: tree-counting functions are invalid in media queries (Kleene unknown), allowed in @container. */
    if (container == nullptr &&
        (feat.find("sibling-index(") != std::string::npos ||
         feat.find("sibling-count(") != std::string::npos)) {
        return MediaKleene::Unknown;
    }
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
            return parse_length_condition_px(val, opts, px, container)
                       ? (vw >= px ? MediaKleene::True : MediaKleene::False)
                       : MediaKleene::Unknown;
        }
        if (key == "max-width") {
            return parse_length_condition_px(val, opts, px, container)
                       ? (vw <= px ? MediaKleene::True : MediaKleene::False)
                       : MediaKleene::Unknown;
        }
        if (key == "width") {
            return parse_length_condition_px(val, opts, px, container)
                       ? (std::fabs(vw - px) <= 1e-4F ? MediaKleene::True : MediaKleene::False)
                       : MediaKleene::Unknown;
        }
        if (key == "min-height") {
            return parse_length_condition_px(val, opts, px, container)
                       ? (vh >= px ? MediaKleene::True : MediaKleene::False)
                       : MediaKleene::Unknown;
        }
        if (key == "max-height") {
            return parse_length_condition_px(val, opts, px, container)
                       ? (vh <= px ? MediaKleene::True : MediaKleene::False)
                       : MediaKleene::Unknown;
        }
        if (key == "height") {
            return parse_length_condition_px(val, opts, px, container)
                       ? (std::fabs(vh - px) <= 1e-4F ? MediaKleene::True : MediaKleene::False)
                       : MediaKleene::Unknown;
        }
        if (container != nullptr &&
            (key == "min-inline-size" || key == "max-inline-size" || key == "inline-size")) {
            if (!parse_length_condition_px(val, opts, px, container)) return MediaKleene::Unknown;
            if (key == "min-inline-size") return il >= px ? MediaKleene::True : MediaKleene::False;
            if (key == "max-inline-size") return il <= px ? MediaKleene::True : MediaKleene::False;
            return std::fabs(il - px) <= 1e-4F ? MediaKleene::True : MediaKleene::False;
        }
        if (container != nullptr &&
            (key == "min-block-size" || key == "max-block-size" || key == "block-size")) {
            if (!parse_length_condition_px(val, opts, px, container)) return MediaKleene::Unknown;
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

    if (feat == "width") return vw > 0.0F ? MediaKleene::True : MediaKleene::False;
    if (feat == "height") return vh > 0.0F ? MediaKleene::True : MediaKleene::False;
    if (feat == "aspect-ratio" || feat == "device-aspect-ratio") {
        return (vw > 0.0F && vh > 0.0F) ? MediaKleene::True : MediaKleene::False;
    }
    if (feat == "resolution") return MediaKleene::True;

    if (container != nullptr) {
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

MediaKleene eval_anchored_feature(std::string_view feat_in) {
    const std::string feat = trim_ascii_ws(feat_in);
    if (feat.empty()) return MediaKleene::Unknown;
    /* Reject range operators inside anchored() queries (CSS Anchor Positioning 2). */
    for (char c : feat) {
        if (c == '<' || c == '>' || c == '=') return MediaKleene::Unknown;
    }
    const size_t colon = feat.find(':');
    if (colon == std::string::npos) {
        if (ascii_lower(feat) == "fallback") return MediaKleene::False;
        return MediaKleene::Unknown;
    }
    const std::string key = ascii_lower(trim_ascii_ws(std::string_view(feat).substr(0U, colon)));
    const std::string val = trim_ascii_ws(std::string_view(feat).substr(colon + 1U));
    if (key != "fallback" || val.empty()) return MediaKleene::Unknown;
    std::vector<Token> vtoks;
    tokenize_css(val, vtoks);
    while (!vtoks.empty() && vtoks.back().kind == TokenKind::Eof) vtoks.pop_back();
    const auto parts = split_tokens_by_space(vtoks);
    if (parts.empty()) return MediaKleene::Unknown;
    if (parts.size() == 1U && parts[0].size() == 1U && parts[0][0].kind == TokenKind::Ident) {
        const std::string lw = ascii_lower(parts[0][0].text);
        if (lw == "none") return MediaKleene::True;
        if (lw == "any") return MediaKleene::False;
    }
    if (parts.size() == 2U && parts[0].size() == 1U && parts[1].size() == 1U &&
        parts[0][0].kind == TokenKind::Ident && parts[1][0].kind == TokenKind::Ident) {
        const std::string k0 = ascii_lower(parts[0][0].text);
        const std::string k1 = ascii_lower(parts[1][0].text);
        if (k0 == "any" && k1 == "any") return MediaKleene::False;
        if (k0 == "any" || k1 == "any") {
            const std::vector<Token>& other = (k0 == "any") ? parts[1] : parts[0];
            std::string pa_c;
            if (canonicalize_position_area_tok(other, &pa_c) && pa_c != "none") {
                return MediaKleene::False;
            }
            return MediaKleene::Unknown;
        }
    }
    if (split_tokens_by_comma(vtoks).size() != 1U) return MediaKleene::Unknown;
    if (validate_property_value_tokens("position-try-fallbacks", vtoks, nullptr)) {
        return MediaKleene::False;
    }
    return MediaKleene::Unknown;
}

MediaKleene eval_anchored_condition(std::string_view expr_in, size_t depth) {
    if (depth > static_cast<size_t>(GRAVITY_CSS_MAX_SUPPORTS_DEPTH)) return MediaKleene::Unknown;
    const std::string expr = trim_ascii_ws(expr_in);
    if (expr.empty()) return MediaKleene::Unknown;
    struct ATerm {
        bool is_paren = false;
        bool is_fn = false;
        std::string text;
    };
    std::vector<ATerm> terms;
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
            if (pd != 0U) return MediaKleene::Unknown;
            terms.push_back(ATerm{true, false, trim_ascii_ws(std::string_view(expr).substr(i + 1U, j - i - 2U))});
            i = j;
        } else {
            const size_t s = i;
            while (i < expr.size() && expr[i] != ' ' && expr[i] != '\t' &&
                   expr[i] != '\n' && expr[i] != '(') {
                ++i;
            }
            if (i < expr.size() && expr[i] == '(') {
                /* Function inside anchored() (e.g. style(...)) is unknown. */
                size_t pd = 1U;
                size_t j = i + 1U;
                while (j < expr.size() && pd > 0U) {
                    if (expr[j] == '(') ++pd;
                    else if (expr[j] == ')') --pd;
                    ++j;
                }
                if (pd != 0U) return MediaKleene::Unknown;
                terms.push_back(ATerm{false, true, expr.substr(s, j - s)});
                i = j;
            } else {
                terms.push_back(ATerm{false, false, expr.substr(s, i - s)});
            }
        }
    }
    if (terms.empty()) return MediaKleene::Unknown;
    if (terms.size() == 1U && terms[0].is_fn) return MediaKleene::Unknown;
    if (!terms[0].is_paren && ascii_lower(terms[0].text) != "not") {
        /* Bare feature inside anchored(fallback[: ...]) without outer parens. */
        bool has_fn = false;
        for (const auto& t : terms) {
            if (t.is_fn || t.is_paren) { has_fn = true; break; }
        }
        if (!has_fn) return eval_anchored_feature(expr);
        return MediaKleene::Unknown;
    }
    size_t ti = 0U;
    bool invert_all = false;
    if (!terms[ti].is_paren && ascii_lower(terms[ti].text) == "not") {
        invert_all = true;
        ++ti;
    }
    auto read_unit = [&](MediaKleene& out) -> bool {
        if (ti >= terms.size() || !terms[ti].is_paren) return false;
        out = eval_anchored_condition(terms[ti].text, depth + 1U);
        ++ti;
        return true;
    };
    MediaKleene cond = MediaKleene::Unknown;
    if (!read_unit(cond)) return MediaKleene::Unknown;
    if (invert_all) return (ti == terms.size()) ? kleene_not(cond) : MediaKleene::Unknown;
    std::string combiner;
    while (ti < terms.size()) {
        if (terms[ti].is_paren || terms[ti].is_fn) return MediaKleene::Unknown;
        const std::string op = ascii_lower(terms[ti].text);
        if (op != "and" && op != "or") return MediaKleene::Unknown;
        if (combiner.empty()) combiner = op;
        else if (combiner != op) return MediaKleene::Unknown;
        ++ti;
        MediaKleene rhs = MediaKleene::Unknown;
        if (!read_unit(rhs)) return MediaKleene::Unknown;
        cond = (op == "and") ? kleene_and(cond, rhs) : kleene_or(cond, rhs);
    }
    return cond;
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
        std::string fn_name;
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
            terms.push_back(Term{true, {}, trim_ascii_ws(std::string_view(expr).substr(i + 1U, j - i - 2U))});
            i = j;
        } else {
            const size_t s = i;
            while (i < expr.size() && expr[i] != ' ' && expr[i] != '\t' &&
                   expr[i] != '\n' && expr[i] != '(') {
                ++i;
            }
            if (container != nullptr && i < expr.size() && expr[i] == '(') {
                const std::string fname = expr.substr(s, i - s);
                size_t pd = 1U;
                size_t j = i + 1U;
                while (j < expr.size() && pd > 0U) {
                    if (expr[j] == '(') ++pd;
                    else if (expr[j] == ')') --pd;
                    ++j;
                }
                if (pd != 0U) return MediaKleene::False;
                terms.push_back(Term{true, fname,
                                     trim_ascii_ws(std::string_view(expr).substr(i + 1U, j - i - 2U))});
                i = j;
            } else {
                terms.push_back(Term{false, {}, expr.substr(s, i - s)});
            }
        }
    }
    if (terms.empty()) return MediaKleene::False;

    auto has_top_level_feature_op = [](std::string_view s) noexcept -> bool {
        size_t pdepth = 0U;
        for (char c : s) {
            if (c == '(') ++pdepth;
            else if (c == ')' && pdepth > 0U) --pdepth;
            else if (pdepth == 0U && (c == ':' || c == '<' || c == '>' || c == '=')) return true;
        }
        return false;
    };
    auto eval_paren_inner = [&](const Term& term) -> MediaKleene {
        if (!term.fn_name.empty()) {
            if (term.fn_name == "anchored") {
                return eval_anchored_condition(term.text, depth + 1U);
            }
            return MediaKleene::Unknown;
        }
        const std::string& inner = term.text;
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
            out = eval_paren_inner(terms[ti]);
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

bool canonicalize_palette_mix_tokens(const std::vector<Token>& toks,
                                     const GravityCssCalcContext* calc_ctx,
                                     std::string& out_canonical) {
    /* CSS Fonts Level 4 §4.3.2: palette-mix([in <colorspace> [<hue> hue],]? [<palette> <percentage>?]#) */
    size_t s = 0U;
    size_t e = toks.size();
    while (s < e && toks[s].kind == TokenKind::Whitespace) ++s;
    while (e > s && (toks[e - 1U].kind == TokenKind::Whitespace ||
                     toks[e - 1U].kind == TokenKind::Eof)) {
        --e;
    }
    if (e - s < 3U || toks[s].kind != TokenKind::Function ||
        ascii_lower(toks[s].text) != "palette-mix" ||
        toks[e - 1U].kind != TokenKind::RightParen) {
        return false;
    }
    const std::vector<Token> inner(toks.begin() + static_cast<ptrdiff_t>(s + 1U),
                                   toks.begin() + static_cast<ptrdiff_t>(e - 1U));
    const auto args = split_tokens_by_comma(inner);
    if (args.empty()) return false;

    auto is_rect_cs = [](std::string_view lw) noexcept -> bool {
        return lw == "srgb" || lw == "srgb-linear" || lw == "display-p3" ||
               lw == "display-p3-linear" || lw == "a98-rgb" || lw == "prophoto-rgb" ||
               lw == "rec2020" || lw == "lab" || lw == "oklab" ||
               lw == "xyz" || lw == "xyz-d50" || lw == "xyz-d65";
    };
    auto is_polar_cs = [](std::string_view lw) noexcept -> bool {
        return lw == "hsl" || lw == "hwb" || lw == "lch" || lw == "oklch";
    };
    auto is_hue_kw = [](std::string_view lw) noexcept -> bool {
        return lw == "shorter" || lw == "longer" || lw == "increasing" || lw == "decreasing";
    };
    auto fmt_pct = [](double v) -> std::string {
        char buf[48];
        const double rnd = std::round(v);
        if (std::fabs(v - rnd) < 1e-5) {
            return std::to_string(static_cast<long long>(rnd)) + "%";
        }
        std::snprintf(buf, sizeof(buf), "%.6g%%", v);
        return std::string(buf);
    };

    size_t start_arg = 0U;
    std::string cs_prefix;
    const auto first_parts = split_tokens_by_space(args[0]);
    if (!first_parts.empty() && first_parts[0].size() == 1U &&
        first_parts[0][0].kind == TokenKind::Ident &&
        ascii_lower(first_parts[0][0].text) == "in") {
        if (args.size() < 2U || first_parts.size() < 2U) return false;
        if (first_parts[1].size() != 1U || first_parts[1][0].kind != TokenKind::Ident) return false;
        std::string cs = ascii_lower(first_parts[1][0].text);
        if (cs == "xyz") cs = "xyz-d65";
        std::string hue;
        if (is_rect_cs(cs)) {
            if (first_parts.size() != 2U) return false;
        } else if (is_polar_cs(cs)) {
            if (first_parts.size() == 4U) {
                if (first_parts[2].size() != 1U || first_parts[2][0].kind != TokenKind::Ident ||
                    first_parts[3].size() != 1U || first_parts[3][0].kind != TokenKind::Ident ||
                    ascii_lower(first_parts[3][0].text) != "hue") {
                    return false;
                }
                const std::string hkw = ascii_lower(first_parts[2][0].text);
                if (!is_hue_kw(hkw)) return false;
                if (hkw != "shorter") hue = hkw + " hue";
            } else if (first_parts.size() != 2U) {
                return false;
            }
        } else {
            return false;
        }
        /* CSS Fonts 4 §4.3.2: omit default 'in oklab' unless hue interpolation is specified. */
        if (cs != "oklab" || !hue.empty()) {
            cs_prefix = "in " + cs + (hue.empty() ? "" : (" " + hue)) + ", ";
        }
        start_arg = 1U;
    }

    struct PmItem {
        std::string palette;
        bool has_pct = false;
        bool is_num_pct = false;
        double num_pct = 0.0;
        std::string pct_str;
    };
    std::vector<PmItem> items;
    for (size_t ai = start_arg; ai < args.size(); ++ai) {
        const auto parts = split_tokens_by_space(args[ai]);
        if (parts.empty() || parts.size() > 2U) return false;
        PmItem it;
        bool saw_pal = false;
        for (const auto& p : parts) {
            if (p.empty()) continue;
            if (p.size() == 1U && p[0].kind == TokenKind::Percentage) {
                if (it.has_pct || !std::isfinite(p[0].number_value) ||
                    p[0].number_value < 0.0 || p[0].number_value > 100.0) {
                    return false;
                }
                it.has_pct = true;
                it.is_num_pct = true;
                it.num_pct = p[0].number_value;
                it.pct_str = fmt_pct(it.num_pct);
            } else if (token_slice_is_calc(p)) {
                if (it.has_pct) return false;
                if (calc_ctx != nullptr) {
                    double dv = 0.0;
                    bool is_pct_out = false;
                    if (evaluate_scalar_or_pct_calc_ex(p, 0U, p.size(), *calc_ctx,
                                                       true, true, is_pct_out, dv) &&
                        is_pct_out && std::isfinite(dv)) {
                        it.has_pct = true;
                        it.is_num_pct = true;
                        it.num_pct = std::clamp(dv, 0.0, 100.0);
                        it.pct_str = fmt_pct(it.num_pct);
                        continue;
                    }
                }
                std::string pc;
                if (!canonicalize_css_math_value(p, CalcValueDomain::Percentage, true, false, pc)) {
                    return false;
                }
                it.has_pct = true;
                it.is_num_pct = false;
                it.pct_str = std::move(pc);
            } else if (p.size() >= 3U && p[0].kind == TokenKind::Function &&
                       ascii_lower(p[0].text) == "palette-mix" &&
                       p.back().kind == TokenKind::RightParen) {
                if (saw_pal) return false;
                std::string nested;
                if (!canonicalize_palette_mix_tokens(p, calc_ctx, nested)) return false;
                it.palette = std::move(nested);
                saw_pal = true;
            } else if (p.size() == 1U && p[0].kind == TokenKind::Ident) {
                if (saw_pal) return false;
                const std::string lw = ascii_lower(p[0].text);
                if (lw == "normal" || lw == "light" || lw == "dark") {
                    it.palette = lw;
                } else if (p[0].text.size() >= 2U && p[0].text[0] == '-' && p[0].text[1] == '-') {
                    it.palette = p[0].text;
                } else {
                    return false;
                }
                saw_pal = true;
            } else {
                return false;
            }
        }
        if (!saw_pal) return false;
        items.push_back(std::move(it));
    }
    if (items.empty()) return false;

    /* Normalization per CSS Fonts 4 §4.3.2 */
    if (items.size() == 1U) {
        if (items[0].has_pct && items[0].is_num_pct && std::fabs(items[0].num_pct - 100.0) < 1e-5) {
            items[0].has_pct = false;
        }
    } else if (items.size() == 2U) {
        PmItem& a = items[0];
        PmItem& b = items[1];
        if (a.has_pct && b.has_pct && a.is_num_pct && b.is_num_pct &&
            std::fabs(a.num_pct - 50.0) < 1e-5 && std::fabs(b.num_pct - 50.0) < 1e-5) {
            a.has_pct = false;
            b.has_pct = false;
        } else if (a.has_pct && !b.has_pct && a.is_num_pct) {
            if (std::fabs(a.num_pct - 50.0) < 1e-5) {
                a.has_pct = false;
            } else {
                b.has_pct = true;
                b.is_num_pct = true;
                b.num_pct = 100.0 - a.num_pct;
                b.pct_str = fmt_pct(b.num_pct);
            }
        } else if (!a.has_pct && b.has_pct && b.is_num_pct) {
            if (std::fabs(b.num_pct - 50.0) < 1e-5) {
                b.has_pct = false;
            } else {
                a.has_pct = true;
                a.is_num_pct = true;
                a.num_pct = 100.0 - b.num_pct;
                a.pct_str = fmt_pct(a.num_pct);
            }
        }
    } else {
        size_t missing = 0U;
        double sum_spec = 0.0;
        bool all_spec_num = true;
        for (const PmItem& it : items) {
            if (!it.has_pct) ++missing;
            else if (it.is_num_pct) sum_spec += it.num_pct;
            else all_spec_num = false;
        }
        if (missing > 0U && missing < items.size() && all_spec_num && sum_spec <= 100.0) {
            const double share = (100.0 - sum_spec) / static_cast<double>(missing);
            const std::string share_s = fmt_pct(share);
            for (PmItem& it : items) {
                if (!it.has_pct) {
                    it.has_pct = true;
                    it.is_num_pct = true;
                    it.num_pct = share;
                    it.pct_str = share_s;
                }
            }
        }
    }

    std::string out = "palette-mix(" + cs_prefix;
    for (size_t i = 0U; i < items.size(); ++i) {
        if (i > 0U) out.append(", ");
        out.append(items[i].palette);
        if (items[i].has_pct) {
            out.push_back(' ');
            out.append(items[i].pct_str);
        }
    }
    out.push_back(')');
    out_canonical = std::move(out);
    return true;
}

bool canonicalize_css_white_space_tokens(const std::vector<Token>& toks,
                                         std::string& out_canonical) {
    /* CSS Text 4: white-space shorthand = legacy kw | [collapse||wrap||trim] */
    const auto parts = split_tokens_by_space(toks);
    if (parts.empty()) return false;
    if (parts.size() == 1U && parts[0].size() == 1U && parts[0][0].kind == TokenKind::Ident) {
        const std::string lw = ascii_lower(parts[0][0].text);
        if (lw == "normal" || lw == "nowrap" || lw == "pre" ||
            lw == "pre-wrap" || lw == "pre-line" || lw == "break-spaces") {
            out_canonical = lw;
            return true;
        }
    }
    std::string collapse, wrap;
    bool d_before = false, d_after = false, d_inner = false;
    for (const auto& pt : parts) {
        if (pt.size() != 1U || pt[0].kind != TokenKind::Ident) return false;
        const std::string lw = ascii_lower(pt[0].text);
        if (lw == "collapse" || lw == "preserve" || lw == "preserve-breaks" ||
            lw == "preserve-spaces" || lw == "break-spaces") {
            if (!collapse.empty()) return false;
            collapse = lw;
        } else if (lw == "wrap" || lw == "nowrap") {
            if (!wrap.empty()) return false;
            wrap = lw;
        } else if (lw == "discard-before") {
            if (d_before) return false;
            d_before = true;
        } else if (lw == "discard-after") {
            if (d_after) return false;
            d_after = true;
        } else if (lw == "discard-inner") {
            if (d_inner) return false;
            d_inner = true;
        } else {
            return false;
        }
    }
    const std::string eff_c = collapse.empty() ? "collapse" : collapse;
    const std::string eff_w = wrap.empty() ? "wrap" : wrap;
    std::string out;
    auto push_w = [&](std::string_view w) {
        if (!out.empty()) out.push_back(' ');
        out.append(w);
    };
    const bool has_trim = (d_before || d_after || d_inner);
    if (!has_trim) {
        if (eff_c == "collapse" && eff_w == "wrap") out = "normal";
        else if (eff_c == "preserve" && eff_w == "nowrap") out = "pre";
        else if (eff_c == "collapse" && eff_w == "nowrap") out = "nowrap";
        else if (eff_c == "preserve" && eff_w == "wrap") out = "pre-wrap";
        else if (eff_c == "preserve-breaks" && eff_w == "wrap") out = "pre-line";
        else if (eff_c == "break-spaces" && eff_w == "wrap") out = "break-spaces";
        else { push_w(eff_c); push_w(eff_w); }
    } else {
        if (eff_c != "collapse") push_w(eff_c);
        if (eff_w != "wrap") push_w(eff_w);
        if (d_before) push_w("discard-before");
        if (d_after) push_w("discard-after");
        if (d_inner) push_w("discard-inner");
    }
    out_canonical = std::move(out);
    return true;
}

bool parse_css_position_tokens(const std::vector<Token>& toks,
                               CssPositionValue& out_pos,
                               std::string* out_canonical_specified) {
    return parse_css_position_tokens_impl(toks, out_pos, out_canonical_specified);
}

std::string format_css_position_computed(const CssPositionValue& pos,
                                         GravityCssWritingMode writing_mode,
                                         GravityCssDirection direction) {
    return format_css_position_computed_impl(pos, writing_mode, direction);
}

std::string_view resolve_css_property_alias(std::string_view prop_lower) noexcept {
    /* WHATWG Compat §3.1 Simple Aliases & §3.2 -webkit-mask-box-image mappings */
    struct LegacyAliasEntry {
        std::string_view alias;
        std::string_view target;
    };
    static constexpr auto kLegacyAliases = std::to_array<LegacyAliasEntry>({
        {"-webkit-align-content", "align-content"},
        {"-webkit-align-items", "align-items"},
        {"-webkit-align-self", "align-self"},
        {"-webkit-animation", "animation"},
        {"-webkit-animation-delay", "animation-delay"},
        {"-webkit-animation-direction", "animation-direction"},
        {"-webkit-animation-duration", "animation-duration"},
        {"-webkit-animation-fill-mode", "animation-fill-mode"},
        {"-webkit-animation-iteration-count", "animation-iteration-count"},
        {"-webkit-animation-name", "animation-name"},
        {"-webkit-animation-play-state", "animation-play-state"},
        {"-webkit-animation-timing-function", "animation-timing-function"},
        {"-webkit-backface-visibility", "backface-visibility"},
        {"-webkit-background-clip", "background-clip"},
        {"-webkit-background-origin", "background-origin"},
        {"-webkit-background-size", "background-size"},
        {"-webkit-border-bottom-left-radius", "border-bottom-left-radius"},
        {"-webkit-border-bottom-right-radius", "border-bottom-right-radius"},
        {"-webkit-border-radius", "border-radius"},
        {"-webkit-border-top-left-radius", "border-top-left-radius"},
        {"-webkit-border-top-right-radius", "border-top-right-radius"},
        {"-webkit-box-shadow", "box-shadow"},
        {"-webkit-box-sizing", "box-sizing"},
        {"-webkit-filter", "filter"},
        {"-webkit-flex", "flex"},
        {"-webkit-flex-basis", "flex-basis"},
        {"-webkit-flex-direction", "flex-direction"},
        {"-webkit-flex-flow", "flex-flow"},
        {"-webkit-flex-grow", "flex-grow"},
        {"-webkit-flex-shrink", "flex-shrink"},
        {"-webkit-flex-wrap", "flex-wrap"},
        {"-webkit-justify-content", "justify-content"},
        {"-webkit-mask", "mask"},
        {"-webkit-mask-box-image", "mask-border"},
        {"-webkit-mask-box-image-outset", "mask-border-outset"},
        {"-webkit-mask-box-image-repeat", "mask-border-repeat"},
        {"-webkit-mask-box-image-slice", "mask-border-slice"},
        {"-webkit-mask-box-image-source", "mask-border-source"},
        {"-webkit-mask-box-image-width", "mask-border-width"},
        {"-webkit-mask-clip", "mask-clip"},
        {"-webkit-mask-composite", "mask-composite"},
        {"-webkit-mask-image", "mask-image"},
        {"-webkit-mask-origin", "mask-origin"},
        {"-webkit-mask-position", "mask-position"},
        {"-webkit-mask-repeat", "mask-repeat"},
        {"-webkit-mask-size", "mask-size"},
        {"-webkit-order", "order"},
        {"-webkit-perspective", "perspective"},
        {"-webkit-perspective-origin", "perspective-origin"},
        {"-webkit-text-orientation", "text-orientation"},
        {"-webkit-transform", "transform"},
        {"-webkit-transform-origin", "transform-origin"},
        {"-webkit-transform-style", "transform-style"},
        {"-webkit-transition", "transition"},
        {"-webkit-transition-delay", "transition-delay"},
        {"-webkit-transition-duration", "transition-duration"},
        {"-webkit-transition-property", "transition-property"},
        {"-webkit-transition-timing-function", "transition-timing-function"},
        {"grid-gap", "gap"},
        {"grid-row-gap", "row-gap"},
        {"grid-column-gap", "column-gap"},
        {"font-stretch", "font-width"},
    });
    for (const auto& entry : kLegacyAliases) {
        if (entry.alias == prop_lower) return entry.target;
    }
    return prop_lower;
}

bool token_slice_is_calc(const std::vector<Token>& toks) noexcept {
    if (toks.empty() || toks[0].kind != TokenKind::Function) return false;
    return is_css_math_function_name(ascii_lower(toks[0].text));
}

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
                    const std::string p_low = ascii_lower(prop_name);
                    std::vector<Token> vtoks(tokens.begin() + static_cast<ptrdiff_t>(val_start),
                                             tokens.begin() + static_cast<ptrdiff_t>(val_end));
                    const bool strict_parse_check =
                        (p_low == "font-family" || p_low == "font" ||
                         p_low == "gap" || p_low == "row-gap" || p_low == "column-gap" ||
                         p_low == "grid-gap" || p_low == "grid-row-gap" || p_low == "grid-column-gap" ||
                         p_low == "text-orientation" || p_low == "-webkit-text-orientation" ||
                         p_low == "text-combine-upright" || p_low == "writing-mode" ||
                         p_low == "vector-effect" || p_low == "dominant-baseline" ||
                         p_low == "anchor-name" || p_low == "position-anchor");
                    if (strict_parse_check &&
                        !contains_var_or_env(vtoks) &&
                        !validate_property_value_tokens(p_low, vtoks, nullptr)) {
                        i = (semi < tokens.size()) ? (semi + 1U) : semi;
                        continue;
                    }
                    if (p_low == "writing-mode" && vtoks.size() == 1U &&
                        vtoks[0].kind == TokenKind::Ident) {
                        const std::string wlw = ascii_lower(vtoks[0].text);
                        if (wlw == "lr" || wlw == "lr-tb" || wlw == "rl" || wlw == "rl-tb") {
                            vtoks[0].text = "horizontal-tb";
                        } else if (wlw == "tb" || wlw == "tb-rl") {
                            vtoks[0].text = "vertical-rl";
                        }
                    }
                    Declaration decl;
                    decl.name_lower = prop_name;
                    decl.raw_value = (p_low == "writing-mode" && vtoks.size() == 1U &&
                                      vtoks[0].kind == TokenKind::Ident)
                                         ? vtoks[0].text
                                         : serialize_tokens(tokens, val_start, val_end);
                    decl.value_tokens = std::move(vtoks);
                    decl.important = is_important;
                    out_decls.push_back(std::move(decl));
                }
            }
        }
        i = (semi < tokens.size()) ? (semi + 1U) : semi;
    }
}

bool eval_supports_tokens(const std::vector<Token>& tokens, size_t depth, bool is_quirks) {
    if (eval_supports_expr(tokens, 0U, tokens.size(), depth, is_quirks)) return true;
    size_t s = 0U;
    size_t e = tokens.size();
    while (s < e && tokens[s].kind == TokenKind::Whitespace) ++s;
    while (e > s && (tokens[e - 1U].kind == TokenKind::Whitespace ||
                     tokens[e - 1U].kind == TokenKind::Eof)) {
        --e;
    }
    if (e - s >= 2U && tokens[s].kind == TokenKind::Ident) {
        size_t t1 = s + 1U;
        while (t1 < e && tokens[t1].kind == TokenKind::Whitespace) ++t1;
        if (t1 < e && tokens[t1].kind == TokenKind::Colon) {
            std::vector<Token> wrapped;
            wrapped.reserve((e - s) + 2U);
            wrapped.push_back(Token{TokenKind::LeftParen, "(", {}, 0.0, false, false, '\0'});
            wrapped.insert(wrapped.end(),
                           tokens.begin() + static_cast<ptrdiff_t>(s),
                           tokens.begin() + static_cast<ptrdiff_t>(e));
            wrapped.push_back(Token{TokenKind::RightParen, ")", {}, 0.0, false, false, '\0'});
            return eval_supports_expr(wrapped, 0U, wrapped.size(), depth, is_quirks);
        }
    }
    return false;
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
                          const GravityCssResolveOptions& opts,
                          uint32_t container_sib_index,
                          uint32_t container_sib_count) noexcept {
    const std::string trimmed = trim_ascii_ws(query);
    if (trimmed.empty()) return false;
    ContainerBoxMetrics metrics{};
    metrics.width_px = width_px;
    metrics.height_px = height_px;
    metrics.inline_px = vertical_writing_mode ? height_px : width_px;
    metrics.block_px = vertical_writing_mode ? width_px : height_px;
    metrics.sibling_index = container_sib_index;
    metrics.sibling_count = container_sib_count;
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
            sheet->counter_styles, sheet->imports, sheet->import_metas, sheet->property_rules,
            sheet->custom_functions, sheet->position_try_rules, sheet->font_faces,
            sheet->page_rules, 0U, {}};
        gravity::css_internal::ParseRuleState init_state{};
        gravity::css_internal::parse_stylesheet_range(tokens, 0U, tokens.size(), origin,
                                                      init_state, sink);
        gravity::css_internal::build_stylesheet_rule_index(*sheet);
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
    const size_t in = std::min(src.integrity.size(),
                               static_cast<size_t>(GRAVITY_CSS_FONT_FAMILY_MAX - 1));
    std::memcpy(out_rule->integrity, src.integrity.data(), in);
    out_rule->integrity[in] = '\0';
    out_rule->font_weight = src.font_weight;
    out_rule->credentials_mode = src.credentials_mode;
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
    const std::string canon_prop =
        std::string(gravity::css_internal::resolve_css_property_alias(prop_str));
    return gravity::css_internal::validate_property_value_tokens(canon_prop, val_toks, nullptr);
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
    const std::string canon_prop =
        std::string(gravity::css_internal::resolve_css_property_alias(prop_str));
    if (!gravity::css_internal::validate_property_value_tokens(canon_prop, val_toks, &canon)) {
        return false;
    }
    /* Close any unclosed open parentheses/brackets remaining in `canon` at EOF per CSS Syntax §5. */
    {
        std::vector<char> close_stk;
        bool in_sq = false;
        bool in_dq = false;
        bool esc = false;
        for (size_t ci = 0U; ci < canon.size(); ++ci) {
            const char c = canon[ci];
            if (esc) {
                esc = false;
                continue;
            }
            if (c == '\\') {
                esc = true;
                continue;
            }
            if (in_sq) {
                if (c == '\'') in_sq = false;
                continue;
            }
            if (in_dq) {
                if (c == '"') in_dq = false;
                continue;
            }
            if (c == '\'') { in_sq = true; continue; }
            if (c == '"') { in_dq = true; continue; }
            if (c == '(') close_stk.push_back(')');
            else if (c == '[') close_stk.push_back(']');
            else if (c == '{') close_stk.push_back('}');
            else if ((c == ')' || c == ']' || c == '}') && !close_stk.empty() &&
                     close_stk.back() == c) {
                close_stk.pop_back();
            }
        }
        while (!close_stk.empty()) {
            canon.push_back(close_stk.back());
            close_stk.pop_back();
        }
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

bool gravity_css_canonical_property_name(const char* prop_utf8,
                                         size_t prop_len,
                                         char* out_buf,
                                         size_t out_cap,
                                         size_t* out_len) {
    if (out_len != nullptr) *out_len = 0U;
    if (prop_utf8 == nullptr || prop_len == 0U) return false;
    const std::string_view raw(prop_utf8, prop_len);
    const std::string canon =
        raw.starts_with("--")
            ? std::string(raw)
            : std::string(gravity::css_internal::resolve_css_property_alias(
                  gravity::css_internal::ascii_lower(raw)));
    if (out_len != nullptr) *out_len = canon.size();
    if (out_buf != nullptr && out_cap > 0U) {
        const size_t n = std::min(canon.size(), out_cap - 1U);
        std::memcpy(out_buf, canon.data(), n);
        out_buf[n] = '\0';
    }
    return true;
}

} /* extern "C" */
