#include "css_cascade_internal.hpp"
#include "css_color.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace gravity::css_internal {

namespace {

constexpr double kCssAlphaChannelMax = 255.0;
constexpr double kCssAlphaRoundScale = 1000000.0;
constexpr double kCssAlphaIntEps = 1e-6;
constexpr size_t kCssAlphaBufCap = 32U;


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
                fn == "-webkit-image-set" || fn == "linear-gradient" ||
                fn == "repeating-linear-gradient" || fn == "radial-gradient" ||
                fn == "repeating-radial-gradient" || fn == "conic-gradient" ||
                fn == "repeating-conic-gradient") {
                return true;
            }
        }
    }
    return false;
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
        /* CSS Masking 1 §7.14: expand mask shorthand into image, position, size (after '/'), repeat. */
        const std::vector<Token> init_tok{
            Token{TokenKind::Ident, "initial", {}, 0.0, false, false, '\0'}};
        push_candidate(map, "mask-image", key, resolved_tokens);
        const auto parts = split_tokens_by_space(resolved_tokens);
        std::vector<Token> pos_toks;
        std::vector<Token> size_toks;
        std::vector<Token> rep_toks;
        bool after_slash = false;
        for (const auto& grp : parts) {
            if (grp.empty()) continue;
            if (grp.size() == 1U && grp[0].kind == TokenKind::Delim && grp[0].delim == '/') {
                after_slash = true;
                continue;
            }
            if (grp[0].kind == TokenKind::Url ||
                (grp[0].kind == TokenKind::Function &&
                 (ascii_lower(grp[0].text) == "url" || ascii_lower(grp[0].text).find("gradient") != std::string::npos))) {
                continue;
            }
            if (grp.size() == 1U && grp[0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(grp[0].text);
                if (lw == "repeat" || lw == "no-repeat" || lw == "repeat-x" || lw == "repeat-y" ||
                    lw == "space" || lw == "round") {
                    rep_toks = grp;
                    continue;
                }
                if (lw == "cover" || lw == "contain") {
                    size_toks = grp;
                    after_slash = false;
                    continue;
                }
                if (lw == "none" || lw == "border-box" || lw == "padding-box" || lw == "content-box" ||
                    lw == "fill-box" || lw == "stroke-box" || lw == "view-box" || lw == "no-clip" ||
                    lw == "add" || lw == "subtract" || lw == "intersect" || lw == "exclude" ||
                    lw == "alpha" || lw == "luminance" || lw == "match-source") {
                    continue;
                }
                if (lw == "left" || lw == "right" || lw == "top" || lw == "bottom" || lw == "center") {
                    if (!pos_toks.empty()) pos_toks.push_back(Token{TokenKind::Whitespace, " ", {}, 0.0, false, false, '\0'});
                    pos_toks.push_back(grp[0]);
                    continue;
                }
                if (after_slash && lw == "auto") {
                    if (!size_toks.empty()) size_toks.push_back(Token{TokenKind::Whitespace, " ", {}, 0.0, false, false, '\0'});
                    size_toks.push_back(grp[0]);
                    continue;
                }
            }
            if (after_slash) {
                if (!size_toks.empty()) size_toks.push_back(Token{TokenKind::Whitespace, " ", {}, 0.0, false, false, '\0'});
                size_toks.insert(size_toks.end(), grp.begin(), grp.end());
            } else if (grp[0].kind == TokenKind::Dimension || grp[0].kind == TokenKind::Percentage ||
                       grp[0].kind == TokenKind::Number || grp[0].kind == TokenKind::Function) {
                if (!pos_toks.empty()) pos_toks.push_back(Token{TokenKind::Whitespace, " ", {}, 0.0, false, false, '\0'});
                pos_toks.insert(pos_toks.end(), grp.begin(), grp.end());
            }
        }
        push_candidate(map, "mask-repeat", key, rep_toks.empty() ? init_tok : rep_toks);
        push_candidate(map, "mask-position", key, pos_toks.empty() ? init_tok : pos_toks);
        push_candidate(map, "mask-size", key, size_toks.empty() ? init_tok : size_toks);
        return true;
    }
    if (name_lower == "background") {
        if (resolved_tokens.size() == 1U && resolved_tokens[0].kind == TokenKind::Ident) {
            const std::string kw = ascii_lower(resolved_tokens[0].text);
            if (kw == "initial" || kw == "inherit" || kw == "unset" || kw == "revert" ||
                kw == "revert-layer" || kw == "revert-rule") {
                push_candidate(map, "background-clip", key, resolved_tokens);
                push_candidate(map, "background-color", key, resolved_tokens);
                push_candidate(map, "background-image", key, resolved_tokens);
                push_candidate(map, "background-position", key, resolved_tokens);
                push_candidate(map, "background-repeat", key, resolved_tokens);
                push_candidate(map, "background-size", key, resolved_tokens);
                return true;
            }
        }
        const std::vector<Token> init_tok{
            Token{TokenKind::Ident, "initial", {}, 0.0, false, false, '\0'}};
        GravityCssGradient grad{};
        GravityCssGradientKind gk{};
        bool rep = false;
        float cx = 50.0F, cy = 50.0F;
        if (parse_gradient_ex_from_tokens(
                resolved_tokens, GravityCssColor{0, 0, 0, 255}, grad, gk, rep, cx, cy)) {
            push_candidate(map, "background-clip", key, init_tok);
            push_candidate(map, "background-color", key, init_tok);
            push_candidate(map, "background-image", key, resolved_tokens);
            push_candidate(map, "background-repeat", key, init_tok);
            return true;
        }
        const auto parts = split_tokens_by_space(resolved_tokens);
        bool saw_color = false;
        bool saw_repeat = false;
        bool saw_clip = false;
        bool saw_none = false;
        std::vector<Token> bg_image_toks;
        for (const auto& grp : parts) {
            GravityCssColor dummy{};
            std::string grp_url;
            if (tokens_look_like_bg_image(grp, grp_url)) {
                bg_image_toks = grp;
                continue;
            }
            if (!grp.empty() && grp[0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(grp[0].text);
                if (lw == "none") {
                    saw_none = true;
                    continue;
                }
                if (lw == "border-box" || lw == "padding-box" || lw == "content-box") {
                    push_candidate(map, "background-clip", key, grp);
                    saw_clip = true;
                    continue;
                }
                if (lw == "repeat" || lw == "no-repeat" || lw == "repeat-x" || lw == "repeat-y") {
                    push_candidate(map, "background-repeat", key, grp);
                    saw_repeat = true;
                    continue;
                }
            }
            if (parse_color_from_tokens(grp, GravityCssColor{0, 0, 0, 255}, dummy)) {
                push_candidate(map, "background-color", key, grp);
                saw_color = true;
            }
        }
        if (saw_color || saw_repeat || saw_none || saw_clip || !bg_image_toks.empty()) {
            if (!saw_color) push_candidate(map, "background-color", key, init_tok);
            push_candidate(map, "background-image", key,
                           !bg_image_toks.empty() ? bg_image_toks : init_tok);
            if (!saw_repeat) push_candidate(map, "background-repeat", key, init_tok);
            if (!saw_clip) push_candidate(map, "background-clip", key, init_tok);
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
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("color", true, w);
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
        } else {
            CssColorValue cv{};
            if (parse_css_color_value(w->tokens, resolved_color_val,
                                      elem_prefers_dark, cv, &font_prop_ctx)) {
                resolved_color_val = cv;
                style.color = css_color_to_u8(cv);
                if (!cv.is_legacy_srgb || cv.has_missing_channel()) {
                    extra_vals.extra_ser_props["color"] = serialize_computed_css_color(cv);
                    if (cv.space == CssColorSpace::Srgb) {
                        extra_vals.has_color_srgb = true;
                        extra_vals.color_srgb01 = {cv.c[0], cv.c[1], cv.c[2], cv.alpha};
                    }
                }
            } else if (resolve_relative_css_color(w->tokens, parent_style.color,
                                                  elem_prefers_dark,
                                                  extra_vals.color_srgb01, style.color)) {
                extra_vals.has_color_srgb = true;
                resolved_color_val = css_color_from_u8(style.color);
            } else if (!parse_color_with_scheme(w->tokens, parent_style.color,
                                                elem_prefers_dark, style.color)) {
                style.color = parent_style.color;
                extra_vals.has_color_srgb = parent_extra_vals.has_color_srgb;
                extra_vals.color_srgb01 = parent_extra_vals.color_srgb01;
                if (pcit != parent_extra_vals.extra_ser_props.end()) {
                    extra_vals.extra_ser_props["color"] = pcit->second;
                }
            } else {
                resolved_color_val = css_color_from_u8(style.color);
            }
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

    auto apply_color_prop = [&](const std::string& prop, GravityCssColor& dst,
                                GravityCssColor init_val, GravityCssColor parent_val) {
        auto it = prop_map.find(prop);
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword(prop, false, w);
        if (mode == 1) dst = parent_val;
        else if (mode == 2) dst = init_val;
        else if (!parse_color_with_scheme(w->tokens, style.color,
                                          elem_prefers_dark, dst)) {
            dst = init_val;
        }
    };
    {
        auto it = prop_map.find("background-color");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("background-color", false, w);
        if (mode == 1) {
            style.background_color = parent_style.background_color;
            auto pbg = parent_extra_vals.extra_ser_props.find("background-color");
            if (pbg != parent_extra_vals.extra_ser_props.end()) {
                extra_vals.extra_ser_props["background-color"] = pbg->second;
            }
        } else if (mode == 2) {
            style.background_color = initial_style.background_color;
        } else {
            CssColorValue bgcv{};
            if (parse_css_color_value(w->tokens, resolved_color_val,
                                      elem_prefers_dark, bgcv, &font_prop_ctx)) {
                style.background_color = css_color_to_u8(bgcv);
                if (!bgcv.is_legacy_srgb || bgcv.has_missing_channel()) {
                    extra_vals.extra_ser_props["background-color"] = serialize_computed_css_color(bgcv);
                }
            } else {
                style.background_color = initial_style.background_color;
            }
        }
    }
    apply_color_prop("border-top-color", style.border_top_color, style.color,
                     parent_style.border_top_color);
    apply_color_prop("border-right-color", style.border_right_color, style.color,
                     parent_style.border_right_color);
    apply_color_prop("border-bottom-color", style.border_bottom_color, style.color,
                     parent_style.border_bottom_color);
    apply_color_prop("border-left-color", style.border_left_color, style.color,
                     parent_style.border_left_color);
    apply_color_prop("outline-color", ext.outline_color, style.color, parent_ext.outline_color);
    apply_color_prop("text-decoration-color", ext.text_decoration_color, style.color,
                     parent_ext.text_decoration_color);
    {
        auto it = prop_map.find("accent-color");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("accent-color", true, w);
        if (mode == 1) {
            ext.has_accent_color = parent_ext.has_accent_color;
            ext.accent_color = parent_ext.accent_color;
        } else if (mode == 2 || is_keyword_token(w->tokens, "auto")) {
            ext.has_accent_color = false;
            ext.accent_color = GravityCssColor{0, 0, 0, 0};
        } else if (parse_color_with_scheme(w->tokens, style.color,
                                           elem_prefers_dark, ext.accent_color)) {
            ext.has_accent_color = true;
        } else {
            ext.has_accent_color = parent_ext.has_accent_color;
            ext.accent_color = parent_ext.accent_color;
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
    if (auto it = prop_map.find("background-image"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("background-image", false, w);
        if (mode == 1) {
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
                            out_u = is_tr[0].text;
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
                            out_u = std::move(combined);
                            return true;
                        }
                        return extract_any_url_token(is_tr, out_u);
                    }
                }
                return false;
            };

            auto parse_resolution_dppx = [&](const std::vector<Token>& rtoks,
                                             std::string& out_res_s) -> bool {
                const auto rt = trim_ws_token_edges(rtoks);
                if (rt.empty()) return false;
                for (const Token& tk : rt) {
                    if (tk.attr_tainted) return false;
                }
                if (rt.size() == 1U && rt[0].kind == TokenKind::Dimension) {
                    const std::string u = ascii_lower(rt[0].unit);
                    double dppx = 0.0;
                    if (u == "x" || u == "dppx") dppx = rt[0].number_value;
                    else if (u == "dpi") dppx = rt[0].number_value / 96.0;
                    else if (u == "dpcm") dppx = rt[0].number_value * 2.54 / 96.0;
                    else return false;
                    if (!(dppx > 0.0) && !(dppx == 0.0)) return false;
                    std::ostringstream os;
                    os << dppx << "dppx";
                    out_res_s = os.str();
                    return true;
                }
                double dppx = 0.0;
                if (evaluate_resolution_calc_dppx(rt, 0U, rt.size(), elem_ctx, dppx)) {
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

            const auto layers = split_tokens_by_comma(w->tokens);
            bool all_layers_valid = !layers.empty();
            bool set_primary = false;
            ext.extra_bg_layer_count = 0U;
            ext.bg_layers[0].pos_x = GravityCssLength{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
            ext.bg_layers[0].pos_y = GravityCssLength{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
            ext.bg_layers[0].size_w = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
            ext.bg_layers[0].size_h = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
            ext.bg_layers[0].size_kind = GRAVITY_BG_SIZE_AUTO;
            ext.background_image_url[0] = '\0';
            std::string ser_bg;
            for (const auto& raw_layer : layers) {
                const auto layer_toks = trim_ws_token_edges(raw_layer);
                if (layer_toks.empty()) {
                    all_layers_valid = false;
                    break;
                }
                GravityCssGradient g{};
                GravityCssGradientKind gk = GRAVITY_GRADIENT_LINEAR;
                bool rep = false;
                float cx = 50.0F, cy = 50.0F;
                if (is_keyword_token(layer_toks, "none")) {
                    if (!ser_bg.empty()) ser_bg.append(", ");
                    ser_bg.append("none");
                    continue;
                }
                std::string any_url, full_url_ser;
                if (extract_src_or_url(layer_toks, false, any_url, &full_url_ser)) {
                    if (!ser_bg.empty()) ser_bg.append(", ");
                    ser_bg.append(!full_url_ser.empty() ? full_url_ser : ("url(\"" + any_url + "\")"));
                    if (!any_url.empty() && ext.background_image_url[0] == '\0') {
                        const size_t n = std::min(any_url.size(),
                                                  static_cast<size_t>(GRAVITY_CSS_URL_MAX - 1));
                        std::memcpy(ext.background_image_url, any_url.data(), n);
                        ext.background_image_url[n] = '\0';
                    }
                    if (ext.extra_bg_layer_count <
                        static_cast<uint8_t>(GRAVITY_CSS_MAX_BG_LAYERS)) {
                        GravityCssBackgroundLayer& l =
                            ext.bg_layers[ext.extra_bg_layer_count++];
                        l = GravityCssBackgroundLayer{};
                        l.active = true;
                        l.pos_x = GravityCssLength{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                        l.pos_y = GravityCssLength{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                        l.size_w = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                        l.size_h = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                        l.size_kind = GRAVITY_BG_SIZE_AUTO;
                        l.repeat = GRAVITY_BG_REPEAT;
                    }
                    continue;
                }
                if (layer_toks.size() >= 2U && layer_toks[0].kind == TokenKind::Function &&
                    layer_toks.back().kind == TokenKind::RightParen) {
                    const std::string fn = ascii_lower(layer_toks[0].text);
                    if (fn == "image") {
                        std::vector<Token> inner_img(layer_toks.begin() + 1U, layer_toks.end() - 1U);
                        std::string img_u;
                        if (extract_src_or_url(inner_img, true, img_u)) {
                            if (!ser_bg.empty()) ser_bg.append(", ");
                            ser_bg.append("image(url(\"");
                            ser_bg.append(img_u);
                            ser_bg.append("\"))");
                            continue;
                        }
                        all_layers_valid = false;
                        break;
                    }
                    if (fn == "cross-fade") {
                        std::vector<Token> inner_cf(layer_toks.begin() + 1U, layer_toks.end() - 1U);
                        const auto cf_items = split_tokens_by_comma(inner_cf);
                        if (cf_items.empty()) {
                            all_layers_valid = false;
                            break;
                        }
                        std::string cf_ser = "cross-fade(";
                        bool cf_ok = true;
                        for (size_t ci = 0U; ci < cf_items.size(); ++ci) {
                            const auto parts = split_tokens_by_space(cf_items[ci]);
                            if (parts.empty()) { cf_ok = false; break; }
                            std::string item_s, pct_s;
                            for (const auto& p : parts) {
                                const auto pt = trim_ws_token_edges(p);
                                if (pt.empty()) continue;
                                if (pt.size() == 1U && pt[0].kind == TokenKind::Percentage) {
                                    pct_s = std::to_string(static_cast<long long>(std::llround(pt[0].number_value))) + "%";
                                    continue;
                                }
                                std::string iu, fs, gs;
                                GravityCssGradient ig{};
                                GravityCssGradientKind igk = GRAVITY_GRADIENT_LINEAR;
                                bool irep = false;
                                float icx = 50.0F, icy = 50.0F;
                                GravityCssColor col{};
                                if (extract_src_or_url(pt, false, iu, &fs)) {
                                    item_s = !fs.empty() ? fs : ("url(\"" + iu + "\")");
                                } else if (parse_gradient_ex_from_tokens(pt, style.color, ig, igk, irep, icx, icy, &elem_ctx) &&
                                           format_gradient_computed_string(pt, style.color, elem_prefers_dark, &elem_ctx, gs)) {
                                    item_s = std::move(gs);
                                } else if (parse_color_with_scheme(pt, style.color, elem_prefers_dark, col, &elem_ctx)) {
                                    item_s = "rgb(" + std::to_string(col.r) + ", " +
                                             std::to_string(col.g) + ", " +
                                             std::to_string(col.b) + ")";
                                } else {
                                    cf_ok = false;
                                    break;
                                }
                            }
                            if (!cf_ok || item_s.empty()) { cf_ok = false; break; }
                            if (ci > 0U) cf_ser.append(", ");
                            cf_ser.append(item_s);
                            if (!pct_s.empty()) { cf_ser.push_back(' '); cf_ser.append(pct_s); }
                        }
                        if (!cf_ok) {
                            all_layers_valid = false;
                            break;
                        }
                        cf_ser.push_back(')');
                        if (!ser_bg.empty()) ser_bg.append(", ");
                        ser_bg.append(cf_ser);
                        continue;
                    }
                    if (fn == "image-set" || fn == "-webkit-image-set") {
                        std::vector<Token> inner_is(layer_toks.begin() + 1U, layer_toks.end() - 1U);
                        const auto opts_list = split_tokens_by_comma(inner_is);
                        if (opts_list.empty()) {
                            all_layers_valid = false;
                            break;
                        }
                        std::string is_ser = "image-set(";
                        bool is_ok = true;
                        for (size_t oi = 0U; oi < opts_list.size(); ++oi) {
                            const auto parts = split_tokens_by_space(opts_list[oi]);
                            if (parts.empty()) {
                                is_ok = false;
                                break;
                            }
                            std::string item_img_ser;
                            std::string item_res = "1dppx";
                            std::string item_type;
                            bool saw_img = false, saw_res = false, saw_type = false;
                            for (const auto& p : parts) {
                                const auto pt = trim_ws_token_edges(p);
                                if (pt.empty()) continue;
                                if (!saw_type && pt.size() >= 2U && pt[0].kind == TokenKind::Function &&
                                    ascii_lower(pt[0].text) == "type" &&
                                    pt.back().kind == TokenKind::RightParen) {
                                    for (const Token& ttk : pt) {
                                        if (ttk.attr_tainted) { is_ok = false; break; }
                                    }
                                    if (!is_ok) break;
                                    std::vector<Token> ti(pt.begin() + 1U, pt.end() - 1U);
                                    const auto tit = trim_ws_token_edges(ti);
                                    if (tit.size() == 1U && tit[0].kind == TokenKind::String) {
                                        item_type = "type(\"" + tit[0].text + "\")";
                                        saw_type = true;
                                        continue;
                                    }
                                    is_ok = false;
                                    break;
                                }
                                if (!saw_img) {
                                    std::string iu;
                                    GravityCssGradient ig{};
                                    GravityCssGradientKind igk = GRAVITY_GRADIENT_LINEAR;
                                    bool irep = false;
                                    float icx = 50.0F, icy = 50.0F;
                                    std::string ig_ser;
                                    if (extract_src_or_url(pt, true, iu)) {
                                        item_img_ser = "url(\"" + iu + "\")";
                                        saw_img = true;
                                        continue;
                                    }
                                    if (parse_gradient_ex_from_tokens(pt, style.color, ig, igk, irep, icx, icy, &elem_ctx) &&
                                        format_gradient_computed_string(pt, style.color, elem_prefers_dark, &elem_ctx, ig_ser)) {
                                        item_img_ser = std::move(ig_ser);
                                        saw_img = true;
                                        continue;
                                    }
                                }
                                if (!saw_res && parse_resolution_dppx(pt, item_res)) {
                                    saw_res = true;
                                    continue;
                                }
                                is_ok = false;
                                break;
                            }
                            if (!is_ok || !saw_img) {
                                is_ok = false;
                                break;
                            }
                            if (oi > 0U) is_ser.append(", ");
                            is_ser.append(item_img_ser);
                            is_ser.push_back(' ');
                            is_ser.append(item_res);
                            if (saw_type) {
                                is_ser.push_back(' ');
                                is_ser.append(item_type);
                            }
                        }
                        if (!is_ok) {
                            all_layers_valid = false;
                            break;
                        }
                        is_ser.push_back(')');
                        if (!ser_bg.empty()) ser_bg.append(", ");
                        ser_bg.append(is_ser);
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
                                grad_rand_s.append(nc.a == 255U
                                    ? ("rgb(" + std::to_string(nc.r) + ", " + std::to_string(nc.g) + ", " + std::to_string(nc.b) + ")")
                                    : ("rgba(" + std::to_string(nc.r) + ", " + std::to_string(nc.g) + ", " + std::to_string(nc.b) + ", " + std::to_string(static_cast<double>(nc.a) / 255.0) + ")"));
                            } else {
                                grad_rand_s.append(gt.text);
                            }
                        } else {
                            grad_rand_s.append(gt.text);
                        }
                    }
                    if (!ser_bg.empty()) ser_bg.append(", ");
                    ser_bg.append(trim_ascii_ws(grad_rand_s));
                    continue;
                }
                if (grad_has_tainted_url ||
                    !parse_gradient_ex_from_tokens(layer_toks, style.color, g, gk, rep, cx, cy,
                                                   &elem_ctx)) {
                    all_layers_valid = false;
                    break;
                }
                std::string grad_s;
                if (format_gradient_computed_string(layer_toks, style.color,
                                                    elem_prefers_dark, &elem_ctx, grad_s)) {
                    if (!ser_bg.empty()) ser_bg.append(", ");
                    ser_bg.append(grad_s);
                }
                if (!set_primary) {
                    style.background_gradient = g;
                    ext.gradient_kind = gk;
                    ext.gradient_repeating = rep;
                    ext.gradient_cx_pct = cx;
                    ext.gradient_cy_pct = cy;
                    set_primary = true;
                }
                if (ext.extra_bg_layer_count < static_cast<uint8_t>(GRAVITY_CSS_MAX_BG_LAYERS)) {
                    GravityCssBackgroundLayer& l = ext.bg_layers[ext.extra_bg_layer_count++];
                    l.active = true;
                    l.gradient = g;
                    l.grad_kind = gk;
                    l.grad_repeating = rep;
                    l.grad_cx_pct = cx;
                    l.grad_cy_pct = cy;
                    l.pos_x_pct = 0.0F;
                    l.pos_y_pct = 0.0F;
                    l.pos_x = GravityCssLength{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                    l.pos_y = GravityCssLength{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                    l.size_w = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                    l.size_h = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                    l.size_kind = GRAVITY_BG_SIZE_AUTO;
                    l.repeat = GRAVITY_BG_REPEAT;
                }
            }
            if (!all_layers_valid) {
                style.background_gradient = initial_style.background_gradient;
                ext.gradient_kind = initial_ext.gradient_kind;
                ext.gradient_repeating = initial_ext.gradient_repeating;
                ext.gradient_cx_pct = initial_ext.gradient_cx_pct;
                ext.gradient_cy_pct = initial_ext.gradient_cy_pct;
                ext.extra_bg_layer_count = 0U;
                ext.background_image_url[0] = '\0';
                extra_vals.has_bg_image = true;
                extra_vals.bg_image_str = "none";
            } else if (!ser_bg.empty()) {
                extra_vals.has_bg_image = true;
                extra_vals.bg_image_str = std::move(ser_bg);
            }
        }
    }
    if (auto it = prop_map.find("background-repeat"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            const std::string lw = ident_lower(w->tokens);
            GravityCssBgRepeat rep = GRAVITY_BG_REPEAT;
            if (lw == "no-repeat") rep = GRAVITY_BG_NO_REPEAT;
            else if (lw == "repeat-x") rep = GRAVITY_BG_REPEAT_X;
            else if (lw == "repeat-y") rep = GRAVITY_BG_REPEAT_Y;
            for (uint8_t li = 0U; li < ext.extra_bg_layer_count; ++li) ext.bg_layers[li].repeat = rep;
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
                if (layers.size() > 1U) {
                    /* Normalize each comma-separated layer for computed multi-layer background-position. */
                    std::string ml_ser;
                    for (size_t li_m = 0U; li_m < layers.size(); ++li_m) {
                        const auto lws = split_tokens_by_space(layers[li_m]);
                        float lpx = 0.0F, lpy = 0.0F, lpx_px = 0.0F, lpy_px = 0.0F;
                        bool lx_is_px = false, ly_is_px = false;
                        GravityCssLength llx{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                        GravityCssLength lly{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                        if (!lws.empty()) parse_bg_pos_comp("background-position-x", lws[0], true, lpx, lpx_px, lx_is_px, llx);
                        if (lws.size() >= 2U) {
                            parse_bg_pos_comp("background-position-y", lws[1], false, lpy, lpy_px, ly_is_px, lly);
                        } else if (!lws.empty() && lws[0].size() == 1U && lws[0][0].kind == TokenKind::Ident) {
                            const std::string lkw = ascii_lower(lws[0][0].text);
                            if (lkw == "top") { llx = {GRAVITY_LEN_PERCENT, 50.0F, 0.0F}; lly = {GRAVITY_LEN_PERCENT, 0.0F, 0.0F}; }
                            else if (lkw == "bottom") { llx = {GRAVITY_LEN_PERCENT, 50.0F, 0.0F}; lly = {GRAVITY_LEN_PERCENT, 100.0F, 0.0F}; }
                            else { lly = {GRAVITY_LEN_PERCENT, 50.0F, 0.0F}; }
                        } else {
                            lly = {GRAVITY_LEN_PERCENT, 50.0F, 0.0F};
                        }
                        if (li_m > 0U) ml_ser.append(", ");
                        auto fmt_bp_len = [](const GravityCssLength& l) -> std::string {
                            char lbuf[64]{};
                            if (l.unit == GRAVITY_LEN_PX) {
                                std::snprintf(lbuf, sizeof(lbuf), "%gpx", static_cast<double>(l.value));
                            } else {
                                std::snprintf(lbuf, sizeof(lbuf), "%g%%", static_cast<double>(l.value));
                            }
                            return std::string(lbuf);
                        };
                        ml_ser.append(fmt_bp_len(llx));
                        ml_ser.push_back(' ');
                        ml_ser.append(fmt_bp_len(lly));
                    }
                    extra_vals.extra_ser_props["background-position"] = std::move(ml_ser);
                }
                const auto& first_layer = layers.empty() ? w->tokens : layers[0];
                const auto ws = split_tokens_by_space(first_layer);
                float px = 0.0F, py = 0.0F, px_px = 0.0F, py_px = 0.0F;
                bool x_is_px = false, y_is_px = false;
                GravityCssLength lx{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                GravityCssLength ly{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                auto is_h_kw = [](std::string_view k) noexcept { return k == "left" || k == "right"; };
                auto is_v_kw = [](std::string_view k) noexcept { return k == "top" || k == "bottom"; };
                if (ws.size() >= 3U) {
                    /* CSS Backgrounds 3 §3.6: 3- or 4-value <position> syntax (e.g. top 20% left 40%). */
                    px = 50.0F; py = 50.0F;
                    lx = GravityCssLength{GRAVITY_LEN_PERCENT, 50.0F, 0.0F};
                    ly = GravityCssLength{GRAVITY_LEN_PERCENT, 50.0F, 0.0F};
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
                                parse_bg_pos_comp(is_h_kw(kw) ? "background-position-x" : "background-position-y",
                                                  ws[wi + 1U], is_h_kw(kw), ov_pct, ov_px, ov_is_px, ov_l);
                                wi += 2U;
                            } else {
                                wi += 1U;
                            }
                            if (kw == "left") {
                                px = ov_is_px ? 0.0F : ov_pct;
                                px_px = ov_is_px ? ov_px : 0.0F;
                                x_is_px = ov_is_px;
                                lx = ov_is_px ? GravityCssLength{GRAVITY_LEN_PX, ov_px, 0.0F}
                                              : GravityCssLength{GRAVITY_LEN_PERCENT, ov_pct, 0.0F};
                            } else if (kw == "right") {
                                px = ov_is_px ? 100.0F : (100.0F - ov_pct);
                                px_px = ov_is_px ? -ov_px : 0.0F;
                                x_is_px = ov_is_px;
                                lx = ov_is_px ? GravityCssLength{GRAVITY_LEN_CALC, -ov_px, 100.0F}
                                              : GravityCssLength{GRAVITY_LEN_PERCENT, 100.0F - ov_pct, 0.0F};
                            } else if (kw == "top") {
                                py = ov_is_px ? 0.0F : ov_pct;
                                py_px = ov_is_px ? ov_px : 0.0F;
                                y_is_px = ov_is_px;
                                ly = ov_is_px ? GravityCssLength{GRAVITY_LEN_PX, ov_px, 0.0F}
                                              : GravityCssLength{GRAVITY_LEN_PERCENT, ov_pct, 0.0F};
                            } else if (kw == "bottom") {
                                py = ov_is_px ? 100.0F : (100.0F - ov_pct);
                                py_px = ov_is_px ? -ov_px : 0.0F;
                                y_is_px = ov_is_px;
                                ly = ov_is_px ? GravityCssLength{GRAVITY_LEN_CALC, -ov_px, 100.0F}
                                              : GravityCssLength{GRAVITY_LEN_PERCENT, 100.0F - ov_pct, 0.0F};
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
                    if (!ws.empty()) parse_bg_pos_comp("background-position-x", wx, true, px, px_px, x_is_px, lx);
                    if (ws.size() >= 2U) {
                        parse_bg_pos_comp("background-position-y", wy, false, py, py_px, y_is_px, ly);
                    } else if (!ws.empty() && ws[0].size() == 1U && ws[0][0].kind == TokenKind::Ident) {
                        const std::string kw = ascii_lower(ws[0][0].text);
                        if (kw == "top") {
                            py = 0.0F; px = 50.0F;
                            lx = GravityCssLength{GRAVITY_LEN_PERCENT, 50.0F, 0.0F};
                            ly = GravityCssLength{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                        } else if (kw == "bottom") {
                            py = 100.0F; px = 50.0F;
                            lx = GravityCssLength{GRAVITY_LEN_PERCENT, 50.0F, 0.0F};
                            ly = GravityCssLength{GRAVITY_LEN_PERCENT, 100.0F, 0.0F};
                        } else {
                            py = 50.0F;
                            ly = GravityCssLength{GRAVITY_LEN_PERCENT, 50.0F, 0.0F};
                        }
                    } else {
                        py = 50.0F;
                        ly = GravityCssLength{GRAVITY_LEN_PERCENT, 50.0F, 0.0F};
                    }
                }
                const uint8_t bg_cnt = std::max<uint8_t>(1U, ext.extra_bg_layer_count);
                for (uint8_t li = 0U; li < bg_cnt; ++li) {
                    ext.bg_layers[li].pos_x_pct = px;
                    ext.bg_layers[li].pos_y_pct = py;
                    ext.bg_layers[li].pos_x_px = px_px;
                    ext.bg_layers[li].pos_y_px = py_px;
                    ext.bg_layers[li].pos_x = lx;
                    ext.bg_layers[li].pos_y = ly;
                    ext.bg_layers[li].pos_x_is_px = x_is_px;
                    ext.bg_layers[li].pos_y_is_px = y_is_px;
                }
                }
            }
        }
        if (auto it = prop_map.find("background-position-x"); it != prop_map.end()) {
            if (const CandidateDecl* w = select_winning_candidate(it->second)) {
                const auto ws = split_tokens_by_space(w->tokens);
                if (!ws.empty()) {
                    float px = 0.0F, px_px = 0.0F;
                    bool x_is_px = false;
                    GravityCssLength lx{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                    parse_bg_pos_comp("background-position-x", ws[0], true, px, px_px, x_is_px, lx);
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
                    parse_bg_pos_comp("background-position-y", ws[0], false, py, py_px, y_is_px, ly);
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
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            const auto ws = split_tokens_by_space(w->tokens);
            GravityCssBgSizeKind sk = GRAVITY_BG_SIZE_AUTO;
            float sw = 0.0F, sh = 0.0F;
            GravityCssLength lw{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
            GravityCssLength lh{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
            bool valid_size = false;
            if (ws.size() == 1U && ws[0].size() == 1U && ws[0][0].kind == TokenKind::Ident) {
                const std::string kw = ascii_lower(ws[0][0].text);
                if (kw == "cover") { sk = GRAVITY_BG_SIZE_COVER; valid_size = true; }
                else if (kw == "contain") { sk = GRAVITY_BG_SIZE_CONTAIN; valid_size = true; }
                else if (kw == "auto") { sk = GRAVITY_BG_SIZE_AUTO; valid_size = true; }
            } else if (!ws.empty() && ws.size() <= 2U) {
                auto is_nonneg_bg_len = [](const GravityCssLength& l) noexcept {
                    return l.unit == GRAVITY_LEN_AUTO || l.unit == GRAVITY_LEN_CALC ||
                           ((l.unit == GRAVITY_LEN_PX || l.unit == GRAVITY_LEN_PERCENT) &&
                            l.value >= 0.0F);
                };
                if (parse_length_from_tokens(ws[0], elem_ctx, true, lw, &font_metric_hint) && is_nonneg_bg_len(lw)) {
                    valid_size = true;
                    if (ws.size() >= 2U) {
                        if (!parse_length_from_tokens(ws[1], elem_ctx, true, lh, &font_metric_hint) ||
                            !is_nonneg_bg_len(lh)) {
                            valid_size = false;
                        }
                    }
                    if (valid_size) {
                        sk = (lw.unit == GRAVITY_LEN_AUTO && lh.unit == GRAVITY_LEN_AUTO)
                                 ? GRAVITY_BG_SIZE_AUTO
                                 : GRAVITY_BG_SIZE_EXPLICIT;
                        sw = (lw.unit == GRAVITY_LEN_PX) ? lw.value : 0.0F;
                        sh = (lh.unit == GRAVITY_LEN_PX) ? lh.value
                             : (ws.size() == 1U && lw.unit == GRAVITY_LEN_PX ? lw.value : 0.0F);
                    }
                }
            }
            if (valid_size) {
                const uint8_t bg_cnt = std::max<uint8_t>(1U, ext.extra_bg_layer_count);
                for (uint8_t li = 0U; li < bg_cnt; ++li) {
                    ext.bg_layers[li].size_kind = sk;
                    ext.bg_layers[li].size_w_px = sw;
                    ext.bg_layers[li].size_h_px = sh;
                    ext.bg_layers[li].size_w = lw;
                    ext.bg_layers[li].size_h = lh;
                }
            }
        }
    }
    if (auto it = prop_map.find("box-shadow"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("box-shadow", false, w);
        if (mode == 1) {
            style.box_shadow = parent_style.box_shadow;
            ext.box_shadow_inset = parent_ext.box_shadow_inset;
            ext.extra_shadow_count = parent_ext.extra_shadow_count;
            for (size_t k = 0U; k < static_cast<size_t>(GRAVITY_CSS_MAX_SHADOWS); ++k) {
                ext.extra_shadows[k] = parent_ext.extra_shadows[k];
                ext.extra_shadows_inset[k] = parent_ext.extra_shadows_inset[k];
            }
        } else if (mode == 2) {
            style.box_shadow = initial_style.box_shadow;
            ext.box_shadow_inset = false;
            ext.extra_shadow_count = 0U;
        } else {
            parse_box_shadow_list_from_tokens(
                w->tokens, style.color, elem_ctx, style.box_shadow, ext.box_shadow_inset,
                ext.extra_shadow_count, ext.extra_shadows, ext.extra_shadows_inset);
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
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("clip-path", false, w);
        if (mode == 1) ext.clip_path = parent_ext.clip_path;
        else if (mode == 2) ext.clip_path = initial_ext.clip_path;
        else parse_clip_path_from_tokens(w->tokens, elem_ctx, ext.clip_path);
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

    if (auto it = prop_map.find("mask-image"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("mask-image", false, w);
        if (mode == 1) {
            ext.has_mask_gradient = parent_ext.has_mask_gradient;
            ext.mask_gradient = parent_ext.mask_gradient;
            std::memcpy(ext.mask_image_url, parent_ext.mask_image_url, sizeof(ext.mask_image_url));
        } else if (mode == 2) {
            ext.has_mask_gradient = false;
            ext.mask_gradient = GravityCssGradient{};
            ext.mask_image_url[0] = '\0';
        } else {
            ext.mask_image_url[0] = '\0';
            ext.has_mask_gradient = false;
            std::string mask_url;
            std::string mask_url_base;
            for (size_t ti = 0U; ti < w->tokens.size(); ++ti) {
                const Token& tk = w->tokens[ti];
                if (tk.kind == TokenKind::Url && !tk.text.empty()) {
                    mask_url = tk.text;
                    mask_url_base = tk.url_base;
                    break;
                }
                if (tk.kind == TokenKind::Function && ascii_lower(tk.text) == "url") {
                    mask_url_base = tk.url_base;
                    for (size_t tj = ti + 1U; tj < w->tokens.size(); ++tj) {
                        if (w->tokens[tj].kind == TokenKind::RightParen) break;
                        if (mask_url_base.empty() && !w->tokens[tj].url_base.empty()) {
                            mask_url_base = w->tokens[tj].url_base;
                        }
                        if (w->tokens[tj].kind == TokenKind::String && !w->tokens[tj].text.empty()) {
                            mask_url = w->tokens[tj].text;
                            break;
                        }
                        if (w->tokens[tj].kind != TokenKind::Whitespace &&
                            !w->tokens[tj].text.empty()) {
                            mask_url.append(w->tokens[tj].text);
                        }
                    }
                    if (!mask_url.empty()) break;
                }
            }
            if (!mask_url.empty()) {
                if (!mask_url_base.empty()) {
                    mask_url = resolve_css_relative_url(mask_url_base, mask_url);
                }
                const size_t n = std::min(mask_url.size(),
                                          static_cast<size_t>(GRAVITY_CSS_URL_MAX - 1));
                std::memcpy(ext.mask_image_url, mask_url.data(), n);
                ext.mask_image_url[n] = '\0';
            } else {
                GravityCssGradientKind mk{};
                bool mrep = false;
                float mcx = 50.0F, mcy = 50.0F;
                ext.has_mask_gradient = parse_gradient_ex_from_tokens(
                    w->tokens, style.color, ext.mask_gradient, mk, mrep, mcx, mcy, &elem_ctx);
            }
        }
    }
    if (auto it = prop_map.find("mask-repeat"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("mask-repeat", false, w);
        if (mode == 1) ext.mask_repeat = parent_ext.mask_repeat;
        else if (mode == 2) ext.mask_repeat = GRAVITY_BG_REPEAT;
        else if (w != nullptr) {
            const std::string lw = ident_lower(w->tokens);
            if (lw == "no-repeat") ext.mask_repeat = GRAVITY_BG_NO_REPEAT;
            else if (lw == "repeat-x") ext.mask_repeat = GRAVITY_BG_REPEAT_X;
            else if (lw == "repeat-y") ext.mask_repeat = GRAVITY_BG_REPEAT_Y;
            else ext.mask_repeat = GRAVITY_BG_REPEAT;
        }
    }
    if (auto it = prop_map.find("mask-position"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("mask-position", false, w);
        if (mode == 1) {
            ext.mask_pos_x_pct = parent_ext.mask_pos_x_pct;
            ext.mask_pos_y_pct = parent_ext.mask_pos_y_pct;
            ext.mask_pos_x_px = parent_ext.mask_pos_x_px;
            ext.mask_pos_y_px = parent_ext.mask_pos_y_px;
            ext.mask_pos_x_is_px = parent_ext.mask_pos_x_is_px;
            ext.mask_pos_y_is_px = parent_ext.mask_pos_y_is_px;
        } else if (mode == 2) {
            ext.mask_pos_x_pct = 0.0F;
            ext.mask_pos_y_pct = 0.0F;
            ext.mask_pos_x_px = 0.0F;
            ext.mask_pos_y_px = 0.0F;
            ext.mask_pos_x_is_px = false;
            ext.mask_pos_y_is_px = false;
        } else if (w != nullptr) {
            constexpr float kMaskPosCenterPct = 50.0F;
            constexpr float kMaskPosEndPct = 100.0F;
            auto parse_mp_comp = [&](const std::vector<Token>& vt, bool horiz,
                                     float& out_pct, float& out_px, bool& out_is_px) {
                if (vt.empty()) return;
                if (vt[0].kind == TokenKind::Percentage) {
                    out_pct = static_cast<float>(vt[0].number_value);
                    out_is_px = false;
                } else if (vt[0].kind == TokenKind::Ident) {
                    const std::string kw = ascii_lower(vt[0].text);
                    if (kw == "center") out_pct = kMaskPosCenterPct;
                    else if ((horiz && kw == "right") || (!horiz && kw == "bottom")) out_pct = kMaskPosEndPct;
                    else out_pct = 0.0F;
                    out_is_px = false;
                } else {
                    GravityCssLength lv{};
                    if (parse_length_from_tokens(vt, elem_ctx, false, lv, &font_metric_hint)) {
                        if (lv.unit == GRAVITY_LEN_PERCENT) {
                            out_pct = lv.value;
                            out_is_px = false;
                        } else if (lv.unit == GRAVITY_LEN_PX) {
                            out_px = lv.value;
                            out_is_px = true;
                        }
                    }
                }
            };
            const auto ws = split_tokens_by_space(w->tokens);
            float mpx = 0.0F, mpy = 0.0F, mpx_px = 0.0F, mpy_px = 0.0F;
            bool mx_px = false, my_px = false;
            if (ws.size() >= 2U) {
                parse_mp_comp(ws[0], true, mpx, mpx_px, mx_px);
                parse_mp_comp(ws[1], false, mpy, mpy_px, my_px);
            } else if (ws.size() == 1U) {
                const std::string kw0 = (ws[0].size() == 1U && ws[0][0].kind == TokenKind::Ident)
                                            ? ascii_lower(ws[0][0].text)
                                            : std::string{};
                if (kw0 == "top" || kw0 == "bottom") {
                    mpx = kMaskPosCenterPct;
                    mpy = (kw0 == "bottom") ? kMaskPosEndPct : 0.0F;
                } else {
                    parse_mp_comp(ws[0], true, mpx, mpx_px, mx_px);
                    mpy = kMaskPosCenterPct;
                }
            }
            ext.mask_pos_x_pct = mpx;
            ext.mask_pos_y_pct = mpy;
            ext.mask_pos_x_px = mpx_px;
            ext.mask_pos_y_px = mpy_px;
            ext.mask_pos_x_is_px = mx_px;
            ext.mask_pos_y_is_px = my_px;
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
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("transform", false, w);
        if (mode == 1) {
            style.transform = parent_style.transform;
            ext.transform_3d = parent_ext.transform_3d;
        } else if (mode == 2) {
            style.transform = initial_style.transform;
            ext.transform_3d = initial_ext.transform_3d;
        } else {
            parse_transform_ex_from_tokens(
                w->tokens, style.font_size_px, style.transform, ext.transform_3d, &elem_ctx);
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
        const bool has_ind_tr = extra_vals.has_translate &&
                                extra_vals.translate_x.unit == GRAVITY_LEN_PX &&
                                extra_vals.translate_y.unit == GRAVITY_LEN_PX;
        const bool has_ind_rot = ext.has_rotate && !ext.rotate_has_axis;
        const bool has_ind_sc = ext.has_scale;
        if (has_ind_tr || has_ind_rot || has_ind_sc) {
            GravityCssTransform2D acc{true, 1.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F};
            if (has_ind_tr) {
                const GravityCssTransform2D t{true, 1.0F, 0.0F, 0.0F, 1.0F,
                                              extra_vals.translate_x.value,
                                              extra_vals.translate_y.value};
                acc = mul_2d(acc, t);
            }
            if (has_ind_rot) {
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
    if (auto it = prop_map.find("transform-origin"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("transform-origin", false, w);
        if (mode == 1) {
            ext.has_transform_origin = parent_ext.has_transform_origin;
            ext.transform_origin_x_px = parent_ext.transform_origin_x_px;
            ext.transform_origin_x_pct = parent_ext.transform_origin_x_pct;
            ext.transform_origin_y_px = parent_ext.transform_origin_y_px;
            ext.transform_origin_y_pct = parent_ext.transform_origin_y_pct;
        } else if (mode == 2) {
            ext.has_transform_origin = false;
            ext.transform_origin_x_px = 0.0F;
            ext.transform_origin_x_pct = 0.5F;
            ext.transform_origin_y_px = 0.0F;
            ext.transform_origin_y_pct = 0.5F;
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
            if (ok) {
                ext.has_transform_origin = true;
                ext.transform_origin_x_px = ox_px;
                ext.transform_origin_x_pct = ox_pct;
                ext.transform_origin_y_px = oy_px;
                ext.transform_origin_y_pct = oy_pct;
                extra_vals.extra_ser_props.erase("transform-origin-z");
                if (parts.size() >= 3U) {
                    GravityCssLength zv{};
                    if (parse_length_from_tokens(parts[2], elem_ctx, false, zv, &font_metric_hint) &&
                        zv.unit == GRAVITY_LEN_PX && std::abs(zv.value) > 1e-5F) {
                        char zbuf[64]{};
                        std::snprintf(zbuf, sizeof(zbuf), "%.6gpx", static_cast<double>(zv.value));
                        extra_vals.extra_ser_props["transform-origin-z"] = zbuf;
                    }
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
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("background-clip", false, w);
        if (mode == 1) ext.background_clip = parent_ext.background_clip;
        else if (mode == 2) ext.background_clip = initial_ext.background_clip;
        else {
            const std::string lw = ident_lower(w->tokens);
            if (lw == "padding-box") ext.background_clip = 1U;
            else if (lw == "content-box") ext.background_clip = 2U;
            else ext.background_clip = 0U;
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
    auto format_prop_len_str = [&](const char* prop_name, GravityCssLength l, const char* none_str) {
        return sctx.format_prop_len_str(prop_name, l, none_str);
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
