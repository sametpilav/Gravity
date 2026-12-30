#include "css_cascade_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace gravity::css_internal {

bool expand_text_writing_shorthand(PropMap& map,
                                   const std::string& name_lower,
                                   const std::vector<Token>& resolved_tokens,
                                   const CascadeKey& key) {
    if (name_lower == "column-rule") {
        if (is_css_wide_kw_toks(resolved_tokens)) {
            push_candidate(map, "column-rule-width", key, resolved_tokens);
            push_candidate(map, "column-rule-style", key, resolved_tokens);
            push_candidate(map, "column-rule-color", key, resolved_tokens);
            return true;
        }
        std::vector<Token> width_toks, style_toks, color_toks;
        extract_line_box_parts(resolved_tokens, width_toks, style_toks, color_toks, false);
        if (!width_toks.empty() || !style_toks.empty() || !color_toks.empty()) {
            push_candidate(map, "column-rule-width", key,
                           width_toks.empty() ? make_ident_toks("medium") : width_toks);
            push_candidate(map, "column-rule-style", key,
                           style_toks.empty() ? make_ident_toks("none") : style_toks);
            push_candidate(map, "column-rule-color", key,
                           color_toks.empty() ? make_ident_toks("currentcolor") : color_toks);
        }
        return true;
    }
    if (name_lower == "columns") {
        const Token auto_tok{TokenKind::Ident, "auto", {}, 0.0, false, false, '\0'};
        if (is_css_wide_kw_toks(resolved_tokens)) {
            push_candidate(map, "column-width", key, resolved_tokens);
            push_candidate(map, "column-count", key, resolved_tokens);
            push_candidate(map, "column-height", key, resolved_tokens);
            return true;
        }
        size_t slash_idx = resolved_tokens.size();
        for (size_t ti = 0U; ti < resolved_tokens.size(); ++ti) {
            if (resolved_tokens[ti].kind == TokenKind::Delim && resolved_tokens[ti].delim == '/') {
                slash_idx = ti;
                break;
            }
        }
        std::vector<Token> lhs_toks(resolved_tokens.begin(),
                                    resolved_tokens.begin() + static_cast<ptrdiff_t>(slash_idx));
        const auto parts = split_tokens_by_space(lhs_toks);
        bool set_w = false;
        bool set_c = false;
        for (const auto& pt : parts) {
            if (pt.size() == 1U && pt[0].kind == TokenKind::Number && pt[0].number_value >= 1.0 && !set_c) {
                push_candidate(map, "column-count", key, pt);
                set_c = true;
            } else if (!(pt.size() == 1U && pt[0].kind == TokenKind::Ident &&
                         ascii_lower(pt[0].text) == "auto") &&
                       !set_w) {
                push_candidate(map, "column-width", key, pt);
                set_w = true;
            }
        }
        if (!set_w) push_candidate(map, "column-width", key, {auto_tok});
        if (!set_c) push_candidate(map, "column-count", key, {auto_tok});
        if (slash_idx < resolved_tokens.size()) {
            std::vector<Token> rhs_toks(resolved_tokens.begin() + static_cast<ptrdiff_t>(slash_idx + 1U),
                                        resolved_tokens.end());
            const auto rhs_trimmed = trim_ws_token_edges(rhs_toks);
            push_candidate(map, "column-height", key, rhs_trimmed.empty() ? std::vector<Token>{auto_tok} : rhs_trimmed);
        } else {
            push_candidate(map, "column-height", key, {auto_tok});
        }
        return true;
    }
    if (name_lower == "text-wrap") {
        push_candidate(map, "text-wrap-mode", key, resolved_tokens);
        return true;
    }
    if (name_lower == "margin-inline" || name_lower == "padding-inline" || name_lower == "inset-inline") {
        const auto parts = split_tokens_by_space(resolved_tokens);
        if (!parts.empty()) {
            const std::string pfx = (name_lower == "inset-inline")
                                        ? std::string("inset-inline")
                                        : name_lower;
            push_candidate(map, pfx + "-start", key, parts[0]);
            push_candidate(map, pfx + "-end", key, (parts.size() >= 2U) ? parts[1] : parts[0]);
        }
        return true;
    }
    if (name_lower == "margin-block" || name_lower == "padding-block" || name_lower == "inset-block") {
        const auto parts = split_tokens_by_space(resolved_tokens);
        if (!parts.empty()) {
            const std::string pfx = (name_lower == "inset-block")
                                        ? std::string("inset-block")
                                        : name_lower;
            push_candidate(map, pfx + "-start", key, parts[0]);
            push_candidate(map, pfx + "-end", key, (parts.size() >= 2U) ? parts[1] : parts[0]);
        }
        return true;
    }
    if (name_lower == "overflow") {
        const auto parts = split_tokens_by_space(resolved_tokens);
        if (!parts.empty()) {
            push_candidate(map, "overflow-x", key, parts[0]);
            push_candidate(map, "overflow-y", key, (parts.size() >= 2U) ? parts[1] : parts[0]);
        }
        return true;
    }
    if (name_lower == "text-decoration") {
        const auto parts = split_tokens_by_space(resolved_tokens);
        std::vector<Token> line_toks;
        std::vector<Token> style_toks;
        std::vector<Token> color_toks;
        for (const auto& grp : parts) {
            if (grp.empty()) continue;
            GravityCssColor dummy{};
            if (grp[0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(grp[0].text);
                if (lw == "none" || lw == "underline" || lw == "overline" || lw == "line-through") {
                    line_toks.push_back(grp[0]);
                    continue;
                }
                if (lw == "solid" || lw == "double" || lw == "dotted" || lw == "dashed" || lw == "wavy") {
                    style_toks = grp;
                    continue;
                }
            }
            if (parse_color_from_tokens(grp, GravityCssColor{0, 0, 0, 255}, dummy)) {
                color_toks = grp;
                push_candidate(map, "text-decoration-color", key, grp);
            }
        }
        if (!line_toks.empty()) push_candidate(map, "text-decoration-line", key, line_toks);
        if (!style_toks.empty()) push_candidate(map, "text-decoration-style", key, style_toks);
        if (!line_toks.empty() || !style_toks.empty() || !color_toks.empty()) {
            std::vector<Token> canon_td;
            auto append_grp = [&](const std::vector<Token>& g) {
                for (size_t gi = 0U; gi < g.size(); ++gi) {
                    if (!canon_td.empty()) {
                        canon_td.push_back(Token{TokenKind::Whitespace, " ", {}, 0.0, false, false, '\0'});
                    }
                    canon_td.push_back(g[gi]);
                }
            };
            if (!line_toks.empty()) append_grp(line_toks);
            if (!style_toks.empty()) append_grp(style_toks);
            if (!color_toks.empty()) append_grp(color_toks);
            push_candidate(map, "text-decoration", key, std::move(canon_td));
        }
        return true;
    }
    if (name_lower == "list-style") {
        const auto parts = split_tokens_by_space(resolved_tokens);
        for (const auto& grp : parts) {
            if (grp.empty() || grp[0].kind != TokenKind::Ident) continue;
            const std::string lw = ascii_lower(grp[0].text);
            if (lw == "inside" || lw == "outside") {
                push_candidate(map, "list-style-position", key, grp);
            } else {
                push_candidate(map, "list-style-type", key, grp);
            }
        }
        return true;
    }
    if (name_lower == "font") {
        if (resolved_tokens.size() == 1U && resolved_tokens[0].kind == TokenKind::Ident) {
            const std::string kw = ascii_lower(resolved_tokens[0].text);
            if (kw == "initial" || kw == "inherit" || kw == "unset" || kw == "revert" ||
                kw == "revert-layer" || kw == "revert-rule") {
                push_candidate(map, "font-style", key, resolved_tokens);
                push_candidate(map, "font-variant", key, resolved_tokens);
                push_candidate(map, "font-weight", key, resolved_tokens);
                push_candidate(map, "font-width", key, resolved_tokens);
                push_candidate(map, "font-size", key, resolved_tokens);
                push_candidate(map, "line-height", key, resolved_tokens);
                push_candidate(map, "font-family", key, resolved_tokens);
                return true;
            }
            if (kw == "caption" || kw == "icon" || kw == "menu" ||
                kw == "message-box" || kw == "small-caption" || kw == "status-bar") {
                const std::vector<Token> normal_t{Token{TokenKind::Ident, "normal", {}, 0.0, false, false, '\0'}};
                const std::vector<Token> w400_t{Token{TokenKind::Number, "400", {}, 400.0, false, false, '\0'}};
                const std::vector<Token> sz_t{Token{TokenKind::Dimension, "16", "px", 16.0, false, false, '\0'}};
                const std::vector<Token> fam_t{Token{TokenKind::Ident, "sans-serif", {}, 0.0, false, false, '\0'}};
                const std::vector<Token> stretch_t{Token{TokenKind::Percentage, "100", "%", 100.0, false, false, '\0'}};
                push_candidate(map, "font-style", key, normal_t);
                push_candidate(map, "font-variant", key, normal_t);
                push_candidate(map, "font-weight", key, w400_t);
                push_candidate(map, "font-width", key, stretch_t);
                push_candidate(map, "font-size", key, sz_t);
                push_candidate(map, "line-height", key, normal_t);
                push_candidate(map, "font-family", key, fam_t);
                return true;
            }
        }
        /* Shorthand: [style] [variant] [weight] [stretch] size[/line-height] family... */
        const auto comma_split = split_tokens_by_comma(resolved_tokens);
        const auto head_parts = split_tokens_by_space(comma_split.empty() ? resolved_tokens : comma_split[0]);
        bool saw_size = false;
        bool expect_line_height = false;
        bool set_style = false, set_variant = false, set_weight = false, set_width = false, set_lh = false;
        std::vector<Token> family_tokens;
        auto stretch_kw_to_pct = [](std::string_view lw) noexcept -> double {
            if (lw == "ultra-condensed") return 50.0;
            if (lw == "extra-condensed") return 62.5;
            if (lw == "condensed") return 75.0;
            if (lw == "semi-condensed") return 87.5;
            if (lw == "semi-expanded") return 112.5;
            if (lw == "expanded") return 125.0;
            if (lw == "extra-expanded") return 150.0;
            if (lw == "ultra-expanded") return 200.0;
            return -1.0;
        };
        for (size_t hi = 0U; hi < head_parts.size(); ++hi) {
            const auto& grp = head_parts[hi];
            if (grp.empty()) continue;
            if (!saw_size) {
                if (grp.size() == 1U && grp[0].kind == TokenKind::Ident) {
                    const std::string lw = ascii_lower(grp[0].text);
                    if (lw == "normal") {
                        continue;
                    }
                    if (lw == "italic" || lw == "oblique") {
                        push_candidate(map, "font-style", key, grp);
                        set_style = true;
                        continue;
                    }
                    if (lw == "small-caps") {
                        push_candidate(map, "font-variant", key, grp);
                        set_variant = true;
                        continue;
                    }
                    if (lw == "bold" || lw == "bolder" || lw == "lighter") {
                        push_candidate(map, "font-weight", key, grp);
                        set_weight = true;
                        continue;
                    }
                    const double spct = stretch_kw_to_pct(lw);
                    if (spct > 0.0) {
                        char sbuf[32];
                        std::snprintf(sbuf, sizeof(sbuf), "%.6g", spct);
                        const std::vector<Token> st_t{Token{TokenKind::Percentage, sbuf, "%", spct, false, false, '\0'}};
                        push_candidate(map, "font-width", key, st_t);
                        set_width = true;
                        continue;
                    }
                }
                if (grp.size() == 1U && grp[0].kind == TokenKind::Number &&
                    grp[0].number_value >= 1.0 && grp[0].number_value <= 1000.0) {
                    push_candidate(map, "font-weight", key, grp);
                    set_weight = true;
                    continue;
                }
                /* Check size or size/line-height at paren depth 0 */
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
                if (!sz.empty()) push_candidate(map, "font-size", key, sz);
                if (slash_idx + 1U < grp.size()) {
                    std::vector<Token> lh(grp.begin() + static_cast<ptrdiff_t>(slash_idx + 1U), grp.end());
                    push_candidate(map, "line-height", key, lh);
                    set_lh = true;
                } else if (slash_idx + 1U == grp.size()) {
                    expect_line_height = true;
                }
                saw_size = true;
            } else if (grp.size() == 1U && grp[0].kind == TokenKind::Delim && grp[0].delim == '/' &&
                       !expect_line_height && family_tokens.empty()) {
                expect_line_height = true;
            } else if (expect_line_height) {
                push_candidate(map, "line-height", key, grp);
                set_lh = true;
                expect_line_height = false;
            } else {
                for (const Token& tk : grp) family_tokens.push_back(tk);
                family_tokens.push_back(Token{TokenKind::Whitespace, " ", {}, 0.0, false, false, '\0'});
            }
        }
        /* Push initial defaults only for omitted sub-properties so same-decl_order ties never clobber explicit values. */
        const std::vector<Token> init_normal{Token{TokenKind::Ident, "normal", {}, 0.0, false, false, '\0'}};
        const std::vector<Token> init_w400{Token{TokenKind::Number, "400", {}, 400.0, false, false, '\0'}};
        const std::vector<Token> init_width{Token{TokenKind::Percentage, "100", "%", 100.0, false, false, '\0'}};
        if (!set_style) push_candidate(map, "font-style", key, init_normal);
        if (!set_variant) push_candidate(map, "font-variant", key, init_normal);
        if (!set_weight) push_candidate(map, "font-weight", key, init_w400);
        if (!set_width) push_candidate(map, "font-width", key, init_width);
        if (!set_lh) push_candidate(map, "line-height", key, init_normal);
        if (comma_split.size() > 1U) {
            for (size_t ci = 1U; ci < comma_split.size(); ++ci) {
                family_tokens.push_back(Token{TokenKind::Comma, ",", {}, 0.0, false, false, ','});
                for (const Token& tk : comma_split[ci]) family_tokens.push_back(tk);
            }
        }
        if (!family_tokens.empty()) push_candidate(map, "font-family", key, family_tokens);
        return true;
    }
    return false;
}

void apply_text_writing_early(CascadeApplyContext& ctx) {
    PropMap& prop_map = ctx.prop_map;
    const GravityComputedStyleExt& parent_ext = ctx.parent_ext;
    const GravityComputedStyleExt& initial_ext = ctx.initial_ext;
    GravityComputedStyleExt& ext = ctx.ext;

    /* Resolve writing-mode & text-orientation first so viewport logical units and vertical ch resolve properly */
    {
        auto it = prop_map.find("writing-mode");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("writing-mode", true, w);
        if (mode == 1) ext.writing_mode = parent_ext.writing_mode;
        else if (mode == 2) ext.writing_mode = initial_ext.writing_mode;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "horizontal-tb") ext.writing_mode = GRAVITY_WM_HORIZONTAL_TB;
            else if (kw == "vertical-rl" || kw == "tb-rl") ext.writing_mode = GRAVITY_WM_VERTICAL_RL;
            else if (kw == "vertical-lr") ext.writing_mode = GRAVITY_WM_VERTICAL_LR;
            else if (kw == "sideways-rl") ext.writing_mode = GRAVITY_WM_SIDEWAYS_RL;
            else if (kw == "sideways-lr") ext.writing_mode = GRAVITY_WM_SIDEWAYS_LR;
        }
    }
    {
        auto it = prop_map.find("text-orientation");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("text-orientation", true, w);
        if (mode == 1) ext.text_orientation = parent_ext.text_orientation;
        else if (mode == 2) ext.text_orientation = initial_ext.text_orientation;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "upright") ext.text_orientation = GRAVITY_TEXT_ORIENT_UPRIGHT;
            else if (kw == "sideways" || kw == "sideways-right") ext.text_orientation = GRAVITY_TEXT_ORIENT_SIDEWAYS;
            else ext.text_orientation = GRAVITY_TEXT_ORIENT_MIXED;
        }
    }
    const uint8_t wm_is_vert_flag = (ext.writing_mode != GRAVITY_WM_HORIZONTAL_TB) ? 1U : 0U;
    const uint8_t upright_flag = (ext.text_orientation == GRAVITY_TEXT_ORIENT_UPRIGHT) ? 1U : 0U;
    ctx.wm_is_vert_flag = wm_is_vert_flag;
    ctx.upright_flag = upright_flag;
}

void apply_text_writing_font_size(CascadeApplyContext& apply_ctx) {
    PropMap& prop_map = apply_ctx.prop_map;
    const GravityComputedStyle& parent_style = apply_ctx.parent_style;
    const GravityComputedStyleExt& parent_ext = apply_ctx.parent_ext;
    const GravityComputedStyle& initial_style = apply_ctx.initial_style;
    const GravityCssResolveOptions& opts = apply_ctx.opts;
    GravityComputedStyle& style = apply_ctx.style;
    const float incoming_root_font = apply_ctx.incoming_root_font;
    const uint8_t wm_is_vert_flag = apply_ctx.wm_is_vert_flag;
    const uint8_t upright_flag = apply_ctx.upright_flag;
    const uint32_t sib_idx = apply_ctx.sib_idx;
    const uint32_t sib_cnt = apply_ctx.sib_cnt;
    const bool quirks_table_reset = apply_ctx.quirks_table_reset;
    const bool is_root_element = apply_ctx.is_root_element;
    const float own_zoom = apply_ctx.own_zoom;
    const float eff_zoom = apply_ctx.eff_zoom;
    const float root_zoom_rel = apply_ctx.root_zoom_rel;

    /* 1. Resolve font-size first so `em` on other properties uses element's own font-size */
    {
        auto it = prop_map.find("font-size");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("font-size", true, w);
        if (mode == 1) {
            style.font_size_px = quirks_table_reset
                                     ? (initial_style.font_size_px * eff_zoom)
                                     : (parent_style.font_size_px * own_zoom);
        } else if (mode == 2) {
            style.font_size_px = initial_style.font_size_px * eff_zoom;
        } else {
            const float fs_root = is_root_element ? (initial_style.font_size_px * eff_zoom)
                                                  : (incoming_root_font * root_zoom_rel);
            GravityCssCalcContext ctx{opts.viewport_width_px, opts.viewport_height_px,
                                      fs_root, parent_style.font_size_px * own_zoom,
                                      parent_style.font_size_px * own_zoom, wm_is_vert_flag, upright_flag,
                                      sib_idx, sib_cnt, 0.0F, 0.0F, eff_zoom};
            CssFontMetricHint fs_metric_hint{};
            if (parent_ext.loaded_font_ch_ratio > 0.0F) {
                fs_metric_hint.ch_em_ratio = parent_ext.loaded_font_ch_ratio;
            }
            bool parsed_fs = false;
            if (it != prop_map.end()) {
                for (const CandidateDecl& cand : it->second) {
                    const int cm = eval_keyword("font-size", true, &cand);
                    if (cm == 1) {
                        style.font_size_px = parent_style.font_size_px * own_zoom;
                        parsed_fs = true;
                        break;
                    }
                    if (cm == 2) {
                        style.font_size_px = initial_style.font_size_px * eff_zoom;
                        parsed_fs = true;
                        break;
                    }
                    if (cand.tokens.size() == 1U && cand.tokens[0].kind == TokenKind::Ident) {
                        /* CSS Fonts Level 4 §2.5: absolute-size and relative-size keywords. */
                        constexpr float kFsXxSmallPx = 9.0F;
                        constexpr float kFsXSmallPx = 10.0F;
                        constexpr float kFsSmallPx = 13.0F;
                        constexpr float kFsMediumPx = 16.0F;
                        constexpr float kFsLargePx = 18.0F;
                        constexpr float kFsXLargePx = 24.0F;
                        constexpr float kFsXxLargePx = 32.0F;
                        constexpr float kFsXxxLargePx = 48.0F;
                        constexpr float kFsRelScale = 1.2F;
                        const std::string lw = ascii_lower(cand.tokens[0].text);
                        const float pfs = parent_style.font_size_px * own_zoom;
                        float kw_px = -1.0F;
                        if (lw == "xx-small") kw_px = kFsXxSmallPx * eff_zoom;
                        else if (lw == "x-small") kw_px = kFsXSmallPx * eff_zoom;
                        else if (lw == "small") kw_px = kFsSmallPx * eff_zoom;
                        else if (lw == "medium") kw_px = kFsMediumPx * eff_zoom;
                        else if (lw == "large") kw_px = kFsLargePx * eff_zoom;
                        else if (lw == "x-large") kw_px = kFsXLargePx * eff_zoom;
                        else if (lw == "xx-large") kw_px = kFsXxLargePx * eff_zoom;
                        else if (lw == "xxx-large") kw_px = kFsXxxLargePx * eff_zoom;
                        else if (lw == "larger") kw_px = pfs * kFsRelScale;
                        else if (lw == "smaller") kw_px = pfs / kFsRelScale;
                        if (kw_px >= 0.0F) {
                            style.font_size_px = kw_px;
                            parsed_fs = true;
                            break;
                        }
                    }
                    GravityCssLength len{};
                    if (parse_length_from_tokens(cand.tokens, ctx, false, len,
                                                 parent_ext.loaded_font_ch_ratio > 0.0F ? &fs_metric_hint : nullptr) &&
                        len.value >= 0.0F) {
                        if (len.unit == GRAVITY_LEN_PERCENT) {
                            style.font_size_px = (parent_style.font_size_px * own_zoom) * len.value / 100.0F;
                            parsed_fs = true;
                            break;
                        }
                        if (len.unit == GRAVITY_LEN_PX) {
                            style.font_size_px = len.value;
                            parsed_fs = true;
                            break;
                        }
                    }
                }
            }
            if (!parsed_fs) {
                style.font_size_px = parent_style.font_size_px * own_zoom;
            }
        }
        if (style.font_size_px < 0.0F) {
            style.font_size_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX) * eff_zoom;
        }
    }

}

void apply_text_writing_inherited_and_logical(CascadeApplyContext& ctx) {
    PropMap& prop_map = ctx.prop_map;
    const GravityNodeId node = ctx.node;
    const GravityComputedStyle& parent_style = ctx.parent_style;
    const GravityComputedStyleExt& parent_ext = ctx.parent_ext;
    const GravityComputedStyle& initial_style = ctx.initial_style;
    const GravityComputedStyleExt& initial_ext = ctx.initial_ext;
    const GravityCssResolveOptions& opts = ctx.opts;
    GravityStyleTree* const out_tree = ctx.out_tree;
    GravityComputedStyle& style = ctx.style;
    GravityComputedStyleExt& ext = ctx.ext;
    const bool is_root_element = ctx.is_root_element;
    const bool is_th_element = ctx.is_th_element;
    const float resolved_root_lh_px = ctx.resolved_root_lh_px;
    const bool quirks_table_reset = ctx.quirks_table_reset;
    const float own_zoom = ctx.own_zoom;
    const float root_zoom_rel = ctx.root_zoom_rel;
    const GravityCssCalcContext& elem_ctx = ctx.elem_ctx;
    const GravityCssCalcContext& font_prop_ctx = ctx.font_prop_ctx;
    const GravityStyleTree::ExtraCssValues& parent_extra_vals = ctx.parent_extra_vals;
    GravityStyleTree::ExtraCssValues& extra_vals = ctx.extra_vals;
    auto parse_float_ctx = [&](const std::vector<Token>& tokens, float& out,
                               const GravityCssCalcContext* custom_ctx = nullptr) {
        return ctx.parse_float_ctx(tokens, out, custom_ctx);
    };

    {
        auto it = prop_map.find("font-weight");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("font-weight", true, w);
        if (mode == 1) style.font_weight = quirks_table_reset ? initial_style.font_weight : parent_style.font_weight;
        else if (mode == 2) style.font_weight = initial_style.font_weight;
        else {
            const std::string kw = ident_lower(w->tokens);
            GravityCssCalcContext cand_ctx = font_prop_ctx;
            if (w != nullptr && w->key.from_part_rule) {
                cand_ctx.sibling_index = 1U;
                cand_ctx.sibling_count = 1U;
            }
            float fw = 0.0F;
            if (kw == "bold") style.font_weight = static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_BOLD);
            else if (kw == "normal") style.font_weight = static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_NORMAL);
            else if (parse_float_ctx(w->tokens, fw, &cand_ctx) &&
                     ((fw >= 1.0F && fw <= 1000.0F) || token_slice_is_calc(w->tokens))) {
                const float clamped_fw = std::isnan(fw) ? 1.0F : std::clamp(fw, 1.0F, 1000.0F);
                style.font_weight = static_cast<uint16_t>(std::lround(clamped_fw));
            } else {
                style.font_weight = parent_style.font_weight;
            }
        }
    }
    {
        auto it = prop_map.find("font-style");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("font-style", true, w);
        auto copy_parent_font_style = [&]() noexcept {
            if (quirks_table_reset) {
                ext.font_italic = initial_ext.font_italic;
                ext.has_font_style_oblique = initial_ext.has_font_style_oblique;
                ext.has_font_style_oblique_angle = initial_ext.has_font_style_oblique_angle;
                ext.font_style_oblique_deg = initial_ext.font_style_oblique_deg;
                return;
            }
            ext.font_italic = parent_ext.font_italic;
            ext.has_font_style_oblique = parent_ext.has_font_style_oblique;
            ext.has_font_style_oblique_angle = parent_ext.has_font_style_oblique_angle;
            ext.font_style_oblique_deg = parent_ext.font_style_oblique_deg;
        };
        if (mode == 1) {
            copy_parent_font_style();
        } else if (mode == 2) {
            ext.font_italic = initial_ext.font_italic;
            ext.has_font_style_oblique = initial_ext.has_font_style_oblique;
            ext.has_font_style_oblique_angle = initial_ext.has_font_style_oblique_angle;
            ext.font_style_oblique_deg = initial_ext.font_style_oblique_deg;
        } else {
            const auto parts = split_tokens_by_space(w->tokens);
            const std::string kw = ident_lower(w->tokens);
            ext.font_italic = false;
            ext.has_font_style_oblique = false;
            ext.has_font_style_oblique_angle = false;
            ext.font_style_oblique_deg = 0.0F;
            if (kw == "italic") {
                ext.font_italic = true;
            } else if (kw == "oblique") {
                ext.font_italic = true;
                ext.has_font_style_oblique = true;
            } else if (kw == "normal") {
                /* normal */
            } else if (parts.size() == 2U && parts[0].size() == 1U &&
                       parts[0][0].kind == TokenKind::Ident &&
                       ascii_lower(parts[0][0].text) == "oblique") {
                double deg = 0.0;
                if (evaluate_angle_calc_deg(parts[1], 0U, parts[1].size(), font_prop_ctx, deg) &&
                    std::isfinite(deg) && deg >= -90.0 && deg <= 90.0) {
                    ext.font_italic = true;
                    ext.has_font_style_oblique = true;
                    ext.has_font_style_oblique_angle = true;
                    ext.font_style_oblique_deg = static_cast<float>(deg);
                } else {
                    copy_parent_font_style();
                }
            } else {
                copy_parent_font_style();
            }
        }
    }
    {
        auto it = prop_map.find("font-family");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("font-family", true, w);
        if (mode == 1) {
            std::memcpy(ext.font_family, parent_ext.font_family, sizeof(ext.font_family));
        ext.loaded_font_ch_ratio = parent_ext.loaded_font_ch_ratio;
        } else if (mode == 2) {
            std::memcpy(ext.font_family, initial_ext.font_family, sizeof(ext.font_family));
        } else {
            std::string fam;
            if (parse_font_family_tokens(w->tokens, fam)) {
                const size_t n = std::min(fam.size(), static_cast<size_t>(GRAVITY_CSS_FONT_FAMILY_MAX - 1));
                std::memcpy(ext.font_family, fam.data(), n);
                ext.font_family[n] = '\0';
            } else {
                std::memcpy(ext.font_family, parent_ext.font_family, sizeof(ext.font_family));
        ext.loaded_font_ch_ratio = parent_ext.loaded_font_ch_ratio;
            }
        }
    }
    const std::string resolved_fam_lower = ascii_lower(ext.font_family);
    bool is_ahem_font = false;
    bool is_unloaded_webfont = false;
    bool matched_loaded_font = false;
    float default_ch_ratio =
        static_cast<float>(GRAVITY_LAYOUT_GLYPH_ADVANCE_NUM) /
        static_cast<float>(GRAVITY_LAYOUT_GLYPH_ADVANCE_DEN);
    float webfont_normal_lh_ratio = 0.0F;
    {
        size_t pos = 0U;
        while (pos <= resolved_fam_lower.size()) {
            size_t comma = resolved_fam_lower.find(',', pos);
            if (comma == std::string::npos) comma = resolved_fam_lower.size();
            std::string cand_fam = trim_ascii_ws(
                std::string_view(resolved_fam_lower).substr(pos, comma - pos));
            if (cand_fam.size() >= 2U &&
                ((cand_fam.front() == '"' && cand_fam.back() == '"') ||
                 (cand_fam.front() == '\'' && cand_fam.back() == '\''))) {
                cand_fam = trim_ascii_ws(cand_fam.substr(1U, cand_fam.size() - 2U));
            }
            if (!cand_fam.empty()) {
                if (cand_fam == "ahem") {
                    is_ahem_font = true;
                    default_ch_ratio =
                        static_cast<float>(GRAVITY_AHEM_ADVANCE_NUM) /
                        static_cast<float>(GRAVITY_AHEM_ADVANCE_DEN);
                    break;
                }
                if (opts.loaded_font_families != nullptr && opts.loaded_font_count > 0U) {
                    for (size_t fi = 0U; fi < opts.loaded_font_count; ++fi) {
                        const GravityStrSpan& sp = opts.loaded_font_families[fi];
                        if (sp.data != nullptr && sp.length > 0U &&
                            ascii_lower(std::string_view(sp.data, sp.length)) == cand_fam) {
                            matched_loaded_font = true;
                            if (opts.loaded_font_ch_ratios != nullptr &&
                                opts.loaded_font_ch_ratios[fi] > 0.0F) {
                                default_ch_ratio = opts.loaded_font_ch_ratios[fi];
                                ext.loaded_font_ch_ratio = default_ch_ratio;
                            }
                            if (opts.loaded_font_lh_ratios != nullptr &&
                                opts.loaded_font_lh_ratios[fi] > 0.0F) {
                                webfont_normal_lh_ratio = opts.loaded_font_lh_ratios[fi];
                            }
                            break;
                        }
                    }
                    if (matched_loaded_font) break;
                }
                if (out_tree != nullptr) {
                    for (const auto& ff : out_tree->font_faces) {
                        if (ff.has_src && ascii_lower(ff.font_family) == cand_fam) {
                            is_unloaded_webfont = true;
                            break;
                        }
                    }
                    if (is_unloaded_webfont) break;
                }
            }
            if (comma >= resolved_fam_lower.size()) break;
            pos = comma + 1U;
        }
    }
    if (is_unloaded_webfont) {
        default_ch_ratio = static_cast<float>(GRAVITY_CSS_CH_FALLBACK_RATIO_NUM) /
                           static_cast<float>(GRAVITY_CSS_CH_FALLBACK_RATIO_DEN);
    } else if (!is_ahem_font && !matched_loaded_font && opts.measure_ch_px != nullptr &&
               style.font_size_px > 0.0F) {
        const float ch_w = opts.measure_ch_px(style.font_size_px, style.font_weight,
                                              ext.font_family, opts.measure_ch_user_ctx);
        if (ch_w > 0.0F) default_ch_ratio = ch_w / style.font_size_px;
    }
    float ex_ratio = is_ahem_font
                         ? (static_cast<float>(GRAVITY_AHEM_ASCENT_NUM) /
                            static_cast<float>(GRAVITY_AHEM_ASCENT_DEN))
                         : (static_cast<float>(GRAVITY_CSS_EX_HEIGHT_RATIO_NUM) /
                            static_cast<float>(GRAVITY_CSS_EX_HEIGHT_RATIO_DEN));
    float cap_ratio = is_ahem_font
                          ? (static_cast<float>(GRAVITY_AHEM_ASCENT_NUM) /
                             static_cast<float>(GRAVITY_AHEM_ASCENT_DEN))
                          : (static_cast<float>(GRAVITY_CSS_CAP_HEIGHT_RATIO_NUM) /
                             static_cast<float>(GRAVITY_CSS_CAP_HEIGHT_RATIO_DEN));
    if (!is_ahem_font && !is_unloaded_webfont && style.font_size_px > 0.0F) {
        if (opts.measure_ex_px != nullptr) {
            const float ex_h = opts.measure_ex_px(style.font_size_px, style.font_weight,
                                                  ext.font_family, opts.measure_ch_user_ctx);
            if (ex_h > 0.0F) ex_ratio = ex_h / style.font_size_px;
        }
        if (opts.measure_cap_px != nullptr) {
            const float cap_h = opts.measure_cap_px(style.font_size_px, style.font_weight,
                                                    ext.font_family, opts.measure_ch_user_ctx);
            if (cap_h > 0.0F) cap_ratio = cap_h / style.font_size_px;
        }
    }
    CssFontMetricHint font_metric_hint{
        default_ch_ratio,
        ex_ratio,
        1.0F,
        cap_ratio,
        parent_style.line_height_px * own_zoom,
        is_root_element ? (parent_style.line_height_px * own_zoom)
                        : (resolved_root_lh_px * root_zoom_rel)};
    {
        auto it = prop_map.find("text-size-adjust");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("text-size-adjust", true, w);
        if (mode == 1) {
            ext.text_size_adjust_mode = parent_ext.text_size_adjust_mode;
            ext.text_size_adjust_pct = parent_ext.text_size_adjust_pct;
        } else if (mode == 2) {
            ext.text_size_adjust_mode = initial_ext.text_size_adjust_mode;
            ext.text_size_adjust_pct = initial_ext.text_size_adjust_pct;
        } else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "auto") {
                ext.text_size_adjust_mode = 0U;
                ext.text_size_adjust_pct = 0.0F;
            } else if (kw == "none") {
                ext.text_size_adjust_mode = 1U;
                ext.text_size_adjust_pct = 0.0F;
            } else {
                GravityCssLength len{};
                if (parse_length_from_tokens(w->tokens, elem_ctx, true, len, &font_metric_hint) &&
                    len.unit == GRAVITY_LEN_PERCENT && len.value >= 0.0F) {
                    ext.text_size_adjust_mode = 2U;
                    ext.text_size_adjust_pct = len.value;
                } else if (!w->tokens.empty()) {
                    GravityCssLength calc_l{};
                    if (evaluate_calc_token_range(w->tokens, 0U, w->tokens.size() - 1U, elem_ctx,
                                                  calc_l, &font_metric_hint)) {
                        if (calc_l.unit == GRAVITY_LEN_PERCENT && calc_l.value >= 0.0F) {
                            ext.text_size_adjust_mode = 2U;
                            ext.text_size_adjust_pct = calc_l.value;
                        } else if (calc_l.unit == GRAVITY_LEN_CALC && calc_l.percent >= 0.0F &&
                                   std::fabs(calc_l.value) < 1e-4F) {
                            ext.text_size_adjust_mode = 2U;
                            ext.text_size_adjust_pct = calc_l.percent;
                        } else {
                            ext.text_size_adjust_mode = parent_ext.text_size_adjust_mode;
                            ext.text_size_adjust_pct = parent_ext.text_size_adjust_pct;
                        }
                    } else {
                        ext.text_size_adjust_mode = parent_ext.text_size_adjust_mode;
                        ext.text_size_adjust_pct = parent_ext.text_size_adjust_pct;
                    }
                }
            }
        }
    }
    {
        auto it = prop_map.find("line-height");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("line-height", true, w);
        static_assert(GRAVITY_AHEM_ASCENT_DEN == GRAVITY_AHEM_DESCENT_DEN,
                      "Ahem ascent and descent denominators must match");
        float normal_lh = 0.0F;
        if (webfont_normal_lh_ratio > 0.0F) {
            normal_lh = style.font_size_px * webfont_normal_lh_ratio;
        } else if (is_ahem_font) {
            normal_lh = style.font_size_px *
                        static_cast<float>(GRAVITY_AHEM_ASCENT_NUM + GRAVITY_AHEM_DESCENT_NUM) /
                        static_cast<float>(GRAVITY_AHEM_ASCENT_DEN);
        } else {
            float sys_lh = 0.0F;
            if (opts.measure_normal_lh_px != nullptr && style.font_size_px > 0.0F) {
                sys_lh = opts.measure_normal_lh_px(style.font_size_px, style.font_weight,
                                                   ext.font_family, opts.measure_ch_user_ctx);
            }
            if (sys_lh > 0.0F && std::isfinite(sys_lh)) {
                normal_lh = (sys_lh >= 1.0F) ? std::round(sys_lh) : sys_lh;
            } else {
                normal_lh = std::round(style.font_size_px *
                                       static_cast<float>(GRAVITY_CSS_LINE_HEIGHT_SCALE_NUM) /
                                       static_cast<float>(GRAVITY_CSS_LINE_HEIGHT_SCALE_DEN));
            }
        }
        if (mode == 1) {
            if (quirks_table_reset) {
                ext.line_height_number = -1.0F;
                style.line_height_px = normal_lh;
            } else if (parent_ext.line_height_number >= 0.0F) {
                ext.line_height_number = parent_ext.line_height_number;
                style.line_height_px = ext.line_height_number * style.font_size_px;
            } else if (parent_ext.line_height_number <= -1.5F) {
                ext.line_height_number = -2.0F;
                style.line_height_px = parent_style.line_height_px * own_zoom;
            } else {
                /* CSS Inline Layout 3 §4.2: computed `normal` inherits as keyword `normal`,
                   re-evaluating against this element's own font-size and font metrics. */
                ext.line_height_number = -1.0F;
                style.line_height_px = normal_lh;
            }
        } else if (mode == 2 || is_keyword_token(w->tokens, "normal")) {
            ext.line_height_number = -1.0F;
            style.line_height_px = normal_lh;
        } else {
            float mult = 0.0F;
            GravityCssLength len{};
            const bool is_calc_lh = token_slice_is_calc(w->tokens);
            if (parse_float_val(w->tokens, mult) && (mult >= 0.0F || is_calc_lh)) {
                ext.line_height_number = clamp_css_float(mult, true);
                style.line_height_px = ext.line_height_number * style.font_size_px;
            } else if (is_calc_lh) {
                GravityCssCalcContext lh_scalar_ctx = elem_ctx;
                lh_scalar_ctx.percentage_basis_px = style.font_size_px;
                bool lh_is_pct = false;
                double lh_dv = 0.0;
                if (evaluate_scalar_or_pct_calc_ex(w->tokens, 0U, w->tokens.size(), lh_scalar_ctx,
                                                   true, true, lh_is_pct, lh_dv,
                                                   &font_metric_hint) &&
                    !lh_is_pct) {
                    mult = std::isnan(lh_dv) ? 0.0F : static_cast<float>(lh_dv);
                    ext.line_height_number = clamp_css_float(mult, true);
                    style.line_height_px = ext.line_height_number * style.font_size_px;
                } else if (parse_length_from_tokens(w->tokens, elem_ctx, false, len, &font_metric_hint) &&
                           (len.value >= 0.0F || !std::isfinite(len.value) || is_calc_lh)) {
                    ext.line_height_number = -2.0F; /* explicit length sentinel (distinct from -1.0F normal) */
                    if (len.unit == GRAVITY_LEN_PERCENT) {
                        const float p = clamp_css_float(len.value, true);
                        style.line_height_px = style.font_size_px * p / 100.0F;
                    } else {
                        style.line_height_px = clamp_css_float(len.value, true);
                    }
                } else if (parent_ext.line_height_number >= 0.0F) {
                    ext.line_height_number = parent_ext.line_height_number;
                    style.line_height_px = ext.line_height_number * style.font_size_px;
                } else if (parent_ext.line_height_number <= -1.5F) {
                    ext.line_height_number = -2.0F;
                    style.line_height_px = parent_style.line_height_px * own_zoom;
                } else {
                    ext.line_height_number = -1.0F;
                    style.line_height_px = normal_lh;
                }
            } else if (parse_length_from_tokens(w->tokens, elem_ctx, false, len, &font_metric_hint) &&
                       (len.value >= 0.0F || !std::isfinite(len.value) || is_calc_lh)) {
                ext.line_height_number = -2.0F; /* explicit length sentinel (distinct from -1.0F normal) */
                if (len.unit == GRAVITY_LEN_PERCENT) {
                    const float p = clamp_css_float(len.value, true);
                    style.line_height_px = style.font_size_px * p / 100.0F;
                } else {
                    style.line_height_px = clamp_css_float(len.value, true);
                }
            } else if (parent_ext.line_height_number >= 0.0F) {
                ext.line_height_number = parent_ext.line_height_number;
                style.line_height_px = ext.line_height_number * style.font_size_px;
            } else if (parent_ext.line_height_number <= -1.5F) {
                ext.line_height_number = -2.0F;
                style.line_height_px = parent_style.line_height_px * own_zoom;
            } else {
                ext.line_height_number = -1.0F;
                style.line_height_px = normal_lh;
            }
        }
        font_metric_hint.line_height_px = style.line_height_px;
        if (is_root_element) {
            font_metric_hint.root_line_height_px = style.line_height_px;
        }
    }
    {
        auto it = prop_map.find("letter-spacing");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("letter-spacing", true, w);
        if (mode == 1) {
            ext.letter_spacing_px = parent_ext.letter_spacing_px;
            extra_vals.has_letter_spacing = parent_extra_vals.has_letter_spacing;
            extra_vals.letter_spacing_len = parent_extra_vals.letter_spacing_len;
        } else if (mode == 2 || is_keyword_token(w->tokens, "normal")) {
            ext.letter_spacing_px = initial_ext.letter_spacing_px;
            extra_vals.has_letter_spacing = false;
            extra_vals.letter_spacing_len = GravityCssLength{GRAVITY_LEN_PX, 0.0F, 0.0F};
        } else {
            GravityCssLength len{};
            bool is_def = false;
            if (parse_length_or_deferred_calc(w->tokens, elem_ctx, false, len, is_def,
                                              &font_metric_hint)) {
                if (len.unit == GRAVITY_LEN_PX) {
                    len.value = clamp_css_float(len.value, false);
                } else if (len.unit == GRAVITY_LEN_PERCENT) {
                    len.value = clamp_css_float(len.value, false);
                } else if (len.unit == GRAVITY_LEN_CALC &&
                           (!std::isfinite(len.value) || !std::isfinite(len.percent))) {
                    const float inf_sig = (!std::isfinite(len.percent) && len.percent != 0.0F)
                                              ? len.percent
                                              : len.value;
                    len = GravityCssLength{GRAVITY_LEN_PX,
                                           std::isnan(len.value) || std::isnan(len.percent)
                                               ? 0.0F
                                               : ((inf_sig > 0.0F) ? kCssComputedInfClamp : -kCssComputedInfClamp),
                                           0.0F};
                    is_def = false;
                }
                extra_vals.has_letter_spacing = true;
                extra_vals.letter_spacing_len = len;
                ext.letter_spacing_px = (len.unit == GRAVITY_LEN_PX) ? len.value : 0.0F;
                if (is_def && out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                    DeferredCalcEntry dce;
                    dce.tokens = w->tokens;
                    dce.ctx = elem_ctx;
                    dce.metric_hint = font_metric_hint;
                    dce.allow_auto = false;
                    out_tree->deferred_calcs[node]["letter-spacing"] = std::move(dce);
                }
            } else {
                ext.letter_spacing_px = parent_ext.letter_spacing_px;
                extra_vals.has_letter_spacing = parent_extra_vals.has_letter_spacing;
                extra_vals.letter_spacing_len = parent_extra_vals.letter_spacing_len;
            }
        }
    }
    {
        auto it = prop_map.find("word-spacing");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("word-spacing", true, w);
        if (mode == 1) ext.word_spacing_px = parent_ext.word_spacing_px;
        else if (mode == 2 || is_keyword_token(w->tokens, "normal")) ext.word_spacing_px = 0.0F;
        else {
            GravityCssLength len{};
            if (parse_length_from_tokens(w->tokens, elem_ctx, false, len, &font_metric_hint) &&
                len.unit != GRAVITY_LEN_PERCENT && len.unit != GRAVITY_LEN_CALC) {
                ext.word_spacing_px = clamp_css_float(len.value, false);
            } else {
                ext.word_spacing_px = parent_ext.word_spacing_px;
            }
        }
    }
    {
        auto it = prop_map.find("text-align");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("text-align", true, w);
        if (w == nullptr && is_th_element) {
            style.text_align = (parent_style.text_align == GRAVITY_TEXT_ALIGN_LEFT)
                                   ? GRAVITY_TEXT_ALIGN_CENTER
                                   : parent_style.text_align;
        } else if (mode == 1) style.text_align = parent_style.text_align;
        else if (mode == 2) style.text_align = initial_style.text_align;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "left" || kw == "start") style.text_align = GRAVITY_TEXT_ALIGN_LEFT;
            else if (kw == "right" || kw == "end") style.text_align = GRAVITY_TEXT_ALIGN_RIGHT;
            else if (kw == "center") style.text_align = GRAVITY_TEXT_ALIGN_CENTER;
            else if (kw == "justify") style.text_align = GRAVITY_TEXT_ALIGN_JUSTIFY;
        }
    }

    if (auto it = prop_map.find("vertical-align"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("vertical-align", false, w);
        if (mode == 1) {
            ext.vertical_align = parent_ext.vertical_align;
            ext.vertical_align_length = parent_ext.vertical_align_length;
        } else if (mode == 2) {
            ext.vertical_align = 0U;
            ext.vertical_align_length = GravityCssLength{GRAVITY_LEN_PX, 0.0F, 0.0F};
        } else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "baseline") ext.vertical_align = 0U;
            else if (kw == "top") ext.vertical_align = 1U;
            else if (kw == "middle") ext.vertical_align = 2U;
            else if (kw == "bottom") ext.vertical_align = 3U;
            else if (kw == "text-top") ext.vertical_align = 4U;
            else if (kw == "text-bottom") ext.vertical_align = 5U;
            else if (kw == "sub") ext.vertical_align = 7U;
            else if (kw == "super") ext.vertical_align = 8U;
            else {
                GravityCssLength val_len{};
                bool is_def = false;
                if (parse_length_or_deferred_calc(w->tokens, elem_ctx, false, val_len, is_def,
                                                  &font_metric_hint)) {
                    ext.vertical_align = 6U;
                    ext.vertical_align_length = val_len;
                } else {
                    ext.vertical_align = 0U;
                }
            }
        }
    }
    {
        /* CSS Syntax 3 / Text 4: discard invalid vendor white-space values (e.g. -moz-pre-wrap !important). */
        auto is_valid_ws_cand = [](const CandidateDecl& c) -> bool {
            if (c.tokens.empty()) return false;
            const std::string lw = ident_lower(c.tokens);
            if (lw == "normal" || lw == "nowrap" || lw == "pre" || lw == "pre-wrap" ||
                lw == "pre-line" || lw == "break-spaces" || lw == "initial" ||
                lw == "inherit" || lw == "unset" || lw == "revert" ||
                lw == "revert-layer" || lw == "revert-rule") {
                return true;
            }
            std::string canon;
            return canonicalize_css_white_space_tokens(c.tokens, canon) && !canon.empty();
        };
        auto it = prop_map.find("white-space");
        std::vector<CandidateDecl> valid_ws_cands;
        if (it != prop_map.end()) {
            for (const CandidateDecl& c : it->second) {
                if (is_valid_ws_cand(c)) valid_ws_cands.push_back(c);
            }
        }
        const CandidateDecl* w = valid_ws_cands.empty() ? nullptr : select_winning_candidate(valid_ws_cands);
        const int mode = eval_keyword("white-space", true, w);
        if (mode == 1) {
            style.white_space = quirks_table_reset ? initial_style.white_space : parent_style.white_space;
            if (!quirks_table_reset) {
                if (auto pws = parent_extra_vals.extra_ser_props.find("white-space");
                    pws != parent_extra_vals.extra_ser_props.end()) {
                    extra_vals.extra_ser_props["white-space"] = pws->second;
                }
            }
        } else if (mode == 2) {
            style.white_space = initial_style.white_space;
        } else {
            std::string kw = ident_lower(w->tokens);
            std::string canon;
            if (canonicalize_css_white_space_tokens(w->tokens, canon) && !canon.empty()) {
                kw = std::move(canon);
            }
            if (kw == "normal") style.white_space = GRAVITY_WHITE_SPACE_NORMAL;
            else if (kw == "nowrap") style.white_space = GRAVITY_WHITE_SPACE_NOWRAP;
            else if (kw == "pre") style.white_space = GRAVITY_WHITE_SPACE_PRE;
            else if (kw == "pre-wrap") style.white_space = GRAVITY_WHITE_SPACE_PRE_WRAP;
            else if (kw == "pre-line") style.white_space = GRAVITY_WHITE_SPACE_PRE_LINE;
            else if (!kw.empty()) {
                style.white_space = GRAVITY_WHITE_SPACE_NORMAL;
                extra_vals.extra_ser_props["white-space"] = kw;
            }
        }
    }
    {
        auto it = prop_map.find("word-break");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("word-break", true, w);
        if (mode == 1) ext.word_break_break_all = parent_ext.word_break_break_all;
        else if (mode == 2) ext.word_break_break_all = initial_ext.word_break_break_all;
        else {
            ext.word_break_break_all = (ident_lower(w->tokens) == "break-all");
        }
    }
    {
        auto it = prop_map.find("text-transform");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("text-transform", true, w);
        if (mode == 1) {
            ext.text_transform = parent_ext.text_transform;
        } else if (mode == 2) {
            ext.text_transform = initial_ext.text_transform;
        } else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "uppercase") ext.text_transform = GRAVITY_TEXT_TRANSFORM_UPPERCASE;
            else if (kw == "lowercase") ext.text_transform = GRAVITY_TEXT_TRANSFORM_LOWERCASE;
            else if (kw == "capitalize") ext.text_transform = GRAVITY_TEXT_TRANSFORM_CAPITALIZE;
            else if (kw == "full-width") ext.text_transform = GRAVITY_TEXT_TRANSFORM_FULL_WIDTH;
            else if (kw == "full-size-kana") ext.text_transform = GRAVITY_TEXT_TRANSFORM_FULL_SIZE_KANA;
            else if (kw == "none") ext.text_transform = GRAVITY_TEXT_TRANSFORM_NONE;
        }
    }
    {
        auto it = prop_map.find("direction");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("direction", true, w);
        if (mode == 1) style.direction = parent_style.direction;
        else if (mode == 2) style.direction = initial_style.direction;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "rtl") style.direction = GRAVITY_DIRECTION_RTL;
            else if (kw == "ltr") style.direction = GRAVITY_DIRECTION_LTR;
        }
    }
    {
        auto it = prop_map.find("visibility");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("visibility", true, w);
        if (mode == 1) style.visibility = parent_style.visibility;
        else if (mode == 2) style.visibility = initial_style.visibility;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "visible") style.visibility = GRAVITY_VISIBILITY_VISIBLE;
            else if (kw == "hidden") style.visibility = GRAVITY_VISIBILITY_HIDDEN;
            else if (kw == "collapse") style.visibility = GRAVITY_VISIBILITY_COLLAPSE;
        }
    }

    {
        auto it = prop_map.find("text-wrap-mode");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("text-wrap-mode", true, w);
        if (mode == 1) ext.text_wrap = parent_ext.text_wrap;
        else if (mode == 2) ext.text_wrap = initial_ext.text_wrap;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "wrap") ext.text_wrap = GRAVITY_TEXT_WRAP_WRAP;
            else if (kw == "nowrap") ext.text_wrap = GRAVITY_TEXT_WRAP_NOWRAP;
            else if (kw == "balance") ext.text_wrap = GRAVITY_TEXT_WRAP_BALANCE;
            else if (kw == "pretty") ext.text_wrap = GRAVITY_TEXT_WRAP_PRETTY;
            else if (kw == "stable") ext.text_wrap = GRAVITY_TEXT_WRAP_STABLE;
        }
    }

    /* Map writing-mode & direction logical properties onto physical properties cleanly */
    {
        const GravityCssWritingMode wm = ext.writing_mode;
        const bool is_rtl_dir = (style.direction == GRAVITY_DIRECTION_RTL);
        const bool is_vert = (wm != GRAVITY_WM_HORIZONTAL_TB);
        const char* p_is = "left";
        const char* p_ie = "right";
        const char* p_bs = "top";
        const char* p_be = "bottom";
        if (!is_vert) {
            p_is = is_rtl_dir ? "right" : "left";
            p_ie = is_rtl_dir ? "left" : "right";
        } else {
            const bool bottom_inline_start =
                (wm == GRAVITY_WM_SIDEWAYS_LR) ? !is_rtl_dir : is_rtl_dir;
            p_is = bottom_inline_start ? "bottom" : "top";
            p_ie = bottom_inline_start ? "top" : "bottom";
            const bool right_block_start =
                (wm == GRAVITY_WM_VERTICAL_RL || wm == GRAVITY_WM_SIDEWAYS_RL);
            p_bs = right_block_start ? "right" : "left";
            p_be = right_block_start ? "left" : "right";
        }
        auto map_logical_edge = [&](const char* logical_prop, const char* prefix, const char* side,
                                    const char* suffix) {
            auto it = prop_map.find(logical_prop);
            if (it == prop_map.end()) return;
            std::string phys(prefix);
            if (prefix[0] != '\0') phys.push_back('-');
            phys.append(side);
            phys.append(suffix);
            auto& dst = prop_map[phys];
            for (const CandidateDecl& cd : it->second) dst.push_back(cd);
        };
        map_logical_edge("margin-inline-start", "margin", p_is, "");
        map_logical_edge("margin-inline-end", "margin", p_ie, "");
        map_logical_edge("margin-block-start", "margin", p_bs, "");
        map_logical_edge("margin-block-end", "margin", p_be, "");
        map_logical_edge("padding-inline-start", "padding", p_is, "");
        map_logical_edge("padding-inline-end", "padding", p_ie, "");
        map_logical_edge("padding-block-start", "padding", p_bs, "");
        map_logical_edge("padding-block-end", "padding", p_be, "");
        map_logical_edge("inset-inline-start", "", p_is, "");
        map_logical_edge("inset-inline-end", "", p_ie, "");
        map_logical_edge("inset-block-start", "", p_bs, "");
        map_logical_edge("inset-block-end", "", p_be, "");
        map_logical_edge("border-inline-start-width", "border", p_is, "-width");
        map_logical_edge("border-inline-end-width", "border", p_ie, "-width");
        map_logical_edge("border-inline-start-style", "border", p_is, "-style");
        map_logical_edge("border-inline-end-style", "border", p_ie, "-style");
        map_logical_edge("border-inline-start-color", "border", p_is, "-color");
        map_logical_edge("border-inline-end-color", "border", p_ie, "-color");
        map_logical_edge("border-block-start-width", "border", p_bs, "-width");
        map_logical_edge("border-block-end-width", "border", p_be, "-width");
        map_logical_edge("border-block-start-style", "border", p_bs, "-style");
        map_logical_edge("border-block-end-style", "border", p_be, "-style");
        map_logical_edge("border-block-start-color", "border", p_bs, "-color");
        map_logical_edge("border-block-end-color", "border", p_be, "-color");
        map_logical_edge("inline-size", "", is_vert ? "height" : "width", "");
        map_logical_edge("block-size", "", is_vert ? "width" : "height", "");
        map_logical_edge("min-inline-size", "min", is_vert ? "height" : "width", "");
        map_logical_edge("max-inline-size", "max", is_vert ? "height" : "width", "");
        map_logical_edge("min-block-size", "min", is_vert ? "width" : "height", "");
        map_logical_edge("max-block-size", "max", is_vert ? "width" : "height", "");
    }
    ctx.font_metric_hint = font_metric_hint;
}

void apply_text_writing_multicol_and_overflow(CascadeApplyContext& ctx) {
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
    const CssFontMetricHint& font_metric_hint = ctx.font_metric_hint;
    const GravityStyleTree::ExtraCssValues& parent_extra_vals = ctx.parent_extra_vals;
    GravityStyleTree::ExtraCssValues& extra_vals = ctx.extra_vals;
    const bool elem_prefers_dark = ctx.elem_prefers_dark;
    auto ctx_for_cand = [&](const CandidateDecl* cd) noexcept {
        return ctx.ctx_for_cand(cd);
    };
    auto parse_float_ctx = [&](const std::vector<Token>& tokens, float& out,
                               const GravityCssCalcContext* custom_ctx = nullptr) {
        return ctx.parse_float_ctx(tokens, out, custom_ctx);
    };
    auto parse_int_ctx = [&](const std::vector<Token>& tokens, int32_t& out,
                             const GravityCssCalcContext* custom_ctx = nullptr) {
        return ctx.parse_int_ctx(tokens, out, custom_ctx);
    };

    if (auto it = prop_map.find("column-count"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("column-count", false, w);
        if (mode == 1) ext.column_count = parent_ext.column_count;
        else if (mode == 2 || is_keyword_token(w->tokens, "auto")) ext.column_count = 0U;
        else {
            int32_t cc = 0;
            const GravityCssCalcContext cand_ctx = ctx_for_cand(w);
            if (parse_int_ctx(w->tokens, cc, &cand_ctx) && cc >= 1) {
                ext.column_count = static_cast<uint32_t>(
                    std::min(cc, static_cast<int32_t>(GRAVITY_LAYOUT_MAX_COLUMNS)));
            }
        }
    }
    if (auto it = prop_map.find("column-width"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("column-width", false, w);
        if (mode == 1) ext.column_width = parent_ext.column_width;
        else if (mode == 2 || is_keyword_token(w->tokens, "auto")) ext.column_width = initial_ext.column_width;
        else {
            GravityCssLength len{};
            if (parse_length_from_tokens(w->tokens, elem_ctx, false, len, &font_metric_hint) &&
                len.value >= 0.0F) {
                ext.column_width = len;
            }
        }
    }
    if (auto it = prop_map.find("column-fill"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("column-fill", false, w);
        if (mode == 1) ext.column_fill_auto = parent_ext.column_fill_auto;
        else if (mode == 2) ext.column_fill_auto = initial_ext.column_fill_auto;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "auto") ext.column_fill_auto = true;
            else if (kw == "balance" || kw == "balance-all") ext.column_fill_auto = false;
        }
    }
    if (auto it = prop_map.find("column-span"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("column-span", false, w);
        if (mode == 1) ext.column_span_all = parent_ext.column_span_all;
        else if (mode == 2) ext.column_span_all = initial_ext.column_span_all;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "all") ext.column_span_all = true;
            else if (kw == "none") ext.column_span_all = false;
        }
    }
    if (auto it = prop_map.find("break-inside"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("break-inside", false, w);
        if (mode == 1) ext.break_flags = (ext.break_flags & ~1U) | (parent_ext.break_flags & 1U);
        else if (mode == 2) ext.break_flags &= ~1U;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "avoid" || kw == "avoid-column" || kw == "avoid-page") ext.break_flags |= 1U;
            else if (kw == "auto") ext.break_flags &= ~1U;
        }
    }
    if (auto it = prop_map.find("break-before"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("break-before", false, w);
        if (mode == 1) ext.break_flags = (ext.break_flags & ~2U) | (parent_ext.break_flags & 2U);
        else if (mode == 2) ext.break_flags &= ~2U;
        else if (ident_lower(w->tokens) == "column") ext.break_flags |= 2U;
        else ext.break_flags &= ~2U;
    }
    if (auto it = prop_map.find("break-after"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("break-after", false, w);
        if (mode == 1) ext.break_flags = (ext.break_flags & ~4U) | (parent_ext.break_flags & 4U);
        else if (mode == 2) ext.break_flags &= ~4U;
        else if (ident_lower(w->tokens) == "column") ext.break_flags |= 4U;
        else ext.break_flags &= ~4U;
    }
    if (auto it = prop_map.find("column-rule-style"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("column-rule-style", false, w);
        if (mode == 1) ext.column_rule_style = parent_ext.column_rule_style;
        else if (mode == 2) ext.column_rule_style = initial_ext.column_rule_style;
        else ext.column_rule_style = parse_border_style_kw(ident_lower(w->tokens));
    }
    if (auto it = prop_map.find("column-rule-width"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("column-rule-width", false, w);
        if (mode == 1) ext.column_rule_width_px = parent_ext.column_rule_width_px;
        else if (mode == 2) ext.column_rule_width_px = static_cast<float>(GRAVITY_CSS_BORDER_MEDIUM_PX);
        else if (is_keyword_token(w->tokens, "thin")) ext.column_rule_width_px = static_cast<float>(GRAVITY_CSS_BORDER_THIN_PX);
        else if (is_keyword_token(w->tokens, "medium")) ext.column_rule_width_px = static_cast<float>(GRAVITY_CSS_BORDER_MEDIUM_PX);
        else if (is_keyword_token(w->tokens, "thick")) ext.column_rule_width_px = static_cast<float>(GRAVITY_CSS_BORDER_THICK_PX);
        else {
            GravityCssLength len{};
            if (parse_length_from_tokens(w->tokens, elem_ctx, false, len, &font_metric_hint) &&
                len.unit == GRAVITY_LEN_PX) {
                ext.column_rule_width_px = std::max(0.0F, len.value);
            }
        }
    }
    if (auto it = prop_map.find("column-rule-color"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("column-rule-color", false, w);
        if (mode == 1) ext.column_rule_color = parent_ext.column_rule_color;
        else if (mode == 2) ext.column_rule_color = style.color;
        else {
            GravityCssColor c = style.color;
            if (parse_color_with_scheme(w->tokens, style.color, elem_prefers_dark, c)) {
                ext.column_rule_color = c;
            }
        }
    } else {
        ext.column_rule_color = style.color;
    }

    if (auto it = prop_map.find("tab-size"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("tab-size", true, w);
        if (mode == 1) {
            extra_vals.has_tab_size = parent_extra_vals.has_tab_size;
            extra_vals.tab_size_is_len = parent_extra_vals.tab_size_is_len;
            extra_vals.tab_size_val = parent_extra_vals.tab_size_val;
        } else if (mode == 2) {
            extra_vals.has_tab_size = false;
            extra_vals.tab_size_is_len = false;
            extra_vals.tab_size_val = static_cast<float>(kDefaultTabSize);
        } else if (w != nullptr) {
            float num_v = 0.0F;
            GravityCssLength len_v{};
            const bool is_calc_ts = token_slice_is_calc(w->tokens);
            if (parse_float_ctx(w->tokens, num_v) && (num_v >= 0.0F || is_calc_ts || !std::isfinite(num_v))) {
                extra_vals.has_tab_size = true;
                extra_vals.tab_size_is_len = false;
                extra_vals.tab_size_val = clamp_css_float(num_v, true);
            } else if (parse_length_from_tokens(w->tokens, elem_ctx, false, len_v, &font_metric_hint) &&
                       len_v.unit == GRAVITY_LEN_PX && (len_v.value >= 0.0F || is_calc_ts || !std::isfinite(len_v.value))) {
                extra_vals.has_tab_size = true;
                extra_vals.tab_size_is_len = true;
                extra_vals.tab_size_val = clamp_css_float(len_v.value, true);
            }
        }
    }
    if (auto it = prop_map.find("orphans"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("orphans", true, w);
        if (mode == 1) extra_vals.orphans = parent_extra_vals.orphans;
        else if (mode == 2) extra_vals.orphans = kDefaultOrphansWidows;
        else if (w != nullptr) {
            int32_t ov = kDefaultOrphansWidows;
            if (parse_int_ctx(w->tokens, ov)) {
                if (ov >= 1) extra_vals.orphans = ov;
                else if (token_slice_is_calc(w->tokens)) extra_vals.orphans = 1;
            }
        }
    }
    if (auto it = prop_map.find("widows"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("widows", true, w);
        if (mode == 1) extra_vals.widows = parent_extra_vals.widows;
        else if (mode == 2) extra_vals.widows = kDefaultOrphansWidows;
        else if (w != nullptr) {
            int32_t wv = kDefaultOrphansWidows;
            if (parse_int_ctx(w->tokens, wv)) {
                if (wv >= 1) extra_vals.widows = wv;
                else if (token_slice_is_calc(w->tokens)) extra_vals.widows = 1;
            }
        }
    }

    auto parse_overflow_kw = [](std::string_view kw) noexcept -> GravityCssOverflow {
        if (kw == "hidden") return GRAVITY_OVERFLOW_HIDDEN;
        if (kw == "scroll") return GRAVITY_OVERFLOW_SCROLL;
        if (kw == "auto") return GRAVITY_OVERFLOW_AUTO;
        if (kw == "clip") return GRAVITY_OVERFLOW_CLIP;
        return GRAVITY_OVERFLOW_VISIBLE;
    };
    if (auto it = prop_map.find("overflow-x"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("overflow-x", false, w);
        const GravityCssOverflow ov = (mode == 1)
                                          ? parent_style.overflow_x
                                          : (mode == 2 ? initial_style.overflow_x
                                                       : parse_overflow_kw(ident_lower(w->tokens)));
        ext.overflow_x = ov;
        style.overflow_x = ov;
    }
    if (auto it = prop_map.find("overflow-y"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("overflow-y", false, w);
        const GravityCssOverflow ov = (mode == 1)
                                          ? parent_style.overflow_y
                                          : (mode == 2 ? initial_style.overflow_y
                                                       : parse_overflow_kw(ident_lower(w->tokens)));
        ext.overflow_y = ov;
        style.overflow_y = ov;
    }
    /* CSS Overflow 3 §3.1: non-visible axis promotes sibling `visible` axis */
    if (style.overflow_x == GRAVITY_OVERFLOW_VISIBLE && style.overflow_y != GRAVITY_OVERFLOW_VISIBLE) {
        const GravityCssOverflow promoted = (style.overflow_y == GRAVITY_OVERFLOW_CLIP)
                                                ? GRAVITY_OVERFLOW_CLIP
                                                : GRAVITY_OVERFLOW_AUTO;
        style.overflow_x = promoted;
        ext.overflow_x = promoted;
    } else if (style.overflow_y == GRAVITY_OVERFLOW_VISIBLE &&
               style.overflow_x != GRAVITY_OVERFLOW_VISIBLE) {
        const GravityCssOverflow promoted = (style.overflow_x == GRAVITY_OVERFLOW_CLIP)
                                                ? GRAVITY_OVERFLOW_CLIP
                                                : GRAVITY_OVERFLOW_AUTO;
        style.overflow_y = promoted;
        ext.overflow_y = promoted;
    }
    if (auto it = prop_map.find("scrollbar-gutter"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("scrollbar-gutter", false, w);
        if (mode == 1) {
            ext.scrollbar_gutter = parent_ext.scrollbar_gutter;
        } else if (mode == 2 || w == nullptr) {
            ext.scrollbar_gutter = static_cast<uint8_t>(GRAVITY_SCROLLBAR_GUTTER_AUTO);
        } else {
            const auto parts = split_tokens_by_space(w->tokens);
            bool saw_stable = false;
            bool saw_both = false;
            bool valid_sg = false;
            if (parts.size() == 1U) {
                const std::string kw = ident_lower(parts[0]);
                if (kw == "auto") {
                    valid_sg = true;
                } else if (kw == "stable") {
                    saw_stable = true;
                    valid_sg = true;
                }
            } else if (parts.size() == 2U) {
                const std::string a = ident_lower(parts[0]);
                const std::string b = ident_lower(parts[1]);
                if ((a == "stable" && b == "both-edges") || (a == "both-edges" && b == "stable")) {
                    saw_stable = true;
                    saw_both = true;
                    valid_sg = true;
                }
            }
            if (valid_sg) {
                ext.scrollbar_gutter = static_cast<uint8_t>(
                    saw_stable ? (saw_both ? GRAVITY_SCROLLBAR_GUTTER_STABLE_BOTH
                                           : GRAVITY_SCROLLBAR_GUTTER_STABLE)
                               : GRAVITY_SCROLLBAR_GUTTER_AUTO);
            }
        }
    }

    {
        auto it = prop_map.find("text-decoration-line");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("text-decoration-line", false, w);
        if (mode == 2) ext.text_decoration_line = initial_ext.text_decoration_line;
        else if (mode == 1) ext.text_decoration_line = parent_ext.text_decoration_line;
        else {
            uint8_t mask = GRAVITY_TEXT_DEC_NONE;
            for (const Token& tk : w->tokens) {
                if (tk.kind == TokenKind::Ident) {
                    const std::string lw = ascii_lower(tk.text);
                    if (lw == "underline") mask |= GRAVITY_TEXT_DEC_UNDERLINE;
                    else if (lw == "overline") mask |= GRAVITY_TEXT_DEC_OVERLINE;
                    else if (lw == "line-through") mask |= GRAVITY_TEXT_DEC_LINE_THROUGH;
                }
            }
            ext.text_decoration_line = mask;
        }
    }
    if (auto it = prop_map.find("text-overflow"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            if (ident_lower(w->tokens) == "ellipsis") {
                ext.text_overflow = GRAVITY_TEXT_OVERFLOW_ELLIPSIS;
            }
        }
    }
    {
        auto it = prop_map.find("list-style-type");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("list-style-type", true, w);
        if (mode == 1) ext.list_style_type = parent_ext.list_style_type;
        else if (mode == 2) ext.list_style_type = initial_ext.list_style_type;
        else {
            const std::string lw = ident_lower(w->tokens);
            if (lw == "none") ext.list_style_type = GRAVITY_LIST_NONE;
            else if (lw == "disc") ext.list_style_type = GRAVITY_LIST_DISC;
            else if (lw == "circle") ext.list_style_type = GRAVITY_LIST_CIRCLE;
            else if (lw == "square") ext.list_style_type = GRAVITY_LIST_SQUARE;
            else if (lw == "decimal") ext.list_style_type = GRAVITY_LIST_DECIMAL;
            else if (lw == "lower-alpha" || lw == "lower-latin") ext.list_style_type = GRAVITY_LIST_LOWER_ALPHA;
            else if (lw == "upper-alpha" || lw == "upper-latin") ext.list_style_type = GRAVITY_LIST_UPPER_ALPHA;
            else if (lw == "lower-roman") ext.list_style_type = GRAVITY_LIST_LOWER_ROMAN;
            else if (lw == "upper-roman") ext.list_style_type = GRAVITY_LIST_UPPER_ROMAN;
        }
    }
    {
        auto it = prop_map.find("list-style-position");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("list-style-position", true, w);
        if (mode == 1) ext.list_style_inside = parent_ext.list_style_inside;
        else if (mode == 2) ext.list_style_inside = initial_ext.list_style_inside;
        else ext.list_style_inside = (ident_lower(w->tokens) == "inside");
    }

    if (auto it = prop_map.find("text-indent"); it != prop_map.end() && !it->second.empty()) {
        (void)select_winning_candidate(it->second);
        ext.text_indent = parent_ext.text_indent;
        for (const CandidateDecl& cand : it->second) {
            const int cm = eval_keyword("text-indent", true, &cand);
            if (cm == 1) {
                ext.text_indent = parent_ext.text_indent;
                break;
            }
            if (cm == 2) {
                ext.text_indent = initial_ext.text_indent;
                break;
            }
            /* CSS Text 4 §9.1: text-indent supports optional hanging and each-line keywords. */
            std::vector<Token> ti_len_toks;
            bool ti_hanging = false;
            bool ti_each_line = false;
            bool ti_bad = false;
            for (const auto& pt : split_tokens_by_space(cand.tokens)) {
                if (pt.size() == 1U && pt[0].kind == TokenKind::Ident) {
                    const std::string kw = ascii_lower(pt[0].text);
                    if (kw == "hanging") {
                        if (ti_hanging) { ti_bad = true; break; }
                        ti_hanging = true;
                        continue;
                    }
                    if (kw == "each-line") {
                        if (ti_each_line) { ti_bad = true; break; }
                        ti_each_line = true;
                        continue;
                    }
                }
                if (!ti_len_toks.empty()) ti_len_toks.push_back(Token{TokenKind::Whitespace, " ", {}, 0.0, false, false, '\0'});
                ti_len_toks.insert(ti_len_toks.end(), pt.begin(), pt.end());
            }
            if (!ti_bad && !ti_len_toks.empty()) {
                bool is_def = false;
                GravityCssLength tmp{};
                if (parse_length_or_deferred_calc(ti_len_toks, elem_ctx, false, tmp, is_def,
                                                  &font_metric_hint)) {
                    ext.text_indent = tmp;
                    if (ti_hanging || ti_each_line) {
                        std::string tis;
                        if (tmp.unit == GRAVITY_LEN_PERCENT) {
                            char tb[48]{};
                            std::snprintf(tb, sizeof(tb), "%.6g%%", static_cast<double>(tmp.value));
                            tis = tb;
                        } else if (tmp.unit == GRAVITY_LEN_CALC) {
                            char tb[96]{};
                            std::snprintf(tb, sizeof(tb), "calc(%.6g%% %c %.6gpx)",
                                          static_cast<double>(tmp.percent),
                                          tmp.value < 0.0F ? '-' : '+',
                                          static_cast<double>(std::abs(tmp.value)));
                            tis = tb;
                        } else {
                            char tb[48]{};
                            std::snprintf(tb, sizeof(tb), "%.6gpx", static_cast<double>(tmp.value));
                            tis = tb;
                        }
                        if (ti_hanging) tis.append(" hanging");
                        if (ti_each_line) tis.append(" each-line");
                        extra_vals.extra_ser_props["text-indent"] = std::move(tis);
                    } else {
                        extra_vals.extra_ser_props.erase("text-indent");
                    }
                    if (is_def && out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                        DeferredCalcEntry dce;
                        dce.tokens = ti_len_toks;
                        dce.ctx = elem_ctx;
                        dce.metric_hint = font_metric_hint;
                        dce.allow_auto = false;
                        out_tree->deferred_calcs[node]["text-indent"] = std::move(dce);
                    }
                    break;
                }
            }
        }
    } else {
        ext.text_indent = parent_ext.text_indent;
    }

    if (auto it = prop_map.find("unicode-bidi"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("unicode-bidi", false, w);
        if (mode == 1) {
            ext.unicode_bidi_override = parent_ext.unicode_bidi_override;
        } else if (mode == 2) {
            ext.unicode_bidi_override =
                (parent_style.display == GRAVITY_DISPLAY_INLINE && parent_ext.unicode_bidi_override);
        } else {
            const std::string lw = ident_lower(w->tokens);
            ext.unicode_bidi_override = (lw == "bidi-override" || lw == "isolate-override");
        }
    } else if (parent_style.display == GRAVITY_DISPLAY_INLINE && parent_ext.unicode_bidi_override) {
        ext.unicode_bidi_override = true;
    }

    {
        auto parse_lc = [&](const std::string& prop_name) -> bool {
            static constexpr double kMaxLineClampLines = 100000.0;
            auto it = prop_map.find(prop_name);
            if (it == prop_map.end()) return false;
            const CandidateDecl* w = select_winning_candidate(it->second);
            const int mode = eval_keyword(prop_name, false, w);
            if (mode == 1) {
                ext.line_clamp = parent_ext.line_clamp;
                return true;
            }
            if (mode == 2) {
                ext.line_clamp = 0U;
                return true;
            }
            if (w == nullptr) return false;
            const auto parts = split_tokens_by_space(w->tokens);
            if (parts.empty()) return false;
            if (parts.size() == 1U && parts[0].size() == 1U &&
                parts[0][0].kind == TokenKind::Ident && ascii_lower(parts[0][0].text) == "none") {
                ext.line_clamp = 0U;
                return true;
            }
            if (parts[0].size() == 1U && parts[0][0].kind == TokenKind::Number &&
                parts[0][0].number_is_int && parts[0][0].number_value >= 1.0) {
                const double clamped_d = std::min(parts[0][0].number_value, kMaxLineClampLines);
                ext.line_clamp = static_cast<uint32_t>(clamped_d);
                return true;
            }
            return false;
        };
        if (!parse_lc("line-clamp")) (void)parse_lc("-webkit-line-clamp");
    }
}

void serialize_text_writing_overflow(const ComputedStyleSerializeContext& sctx,
                                     std::string& ser) {
    const GravityComputedStyle* const style = sctx.style;
    const GravityComputedStyleExt* const ext = sctx.ext;
    auto append_kv = ComputedStyleSerializeContext::append_kv;
    auto overflow_str = [](GravityCssOverflow ov) noexcept -> const char* {
        switch (ov) {
            case GRAVITY_OVERFLOW_HIDDEN: return "hidden";
            case GRAVITY_OVERFLOW_SCROLL: return "scroll";
            case GRAVITY_OVERFLOW_AUTO: return "auto";
            case GRAVITY_OVERFLOW_CLIP: return "clip";
            default: return "visible";
        }
    };

    const GravityCssOverflow ox = (ext != nullptr) ? ext->overflow_x : style->overflow_x;
    const GravityCssOverflow oy = (ext != nullptr) ? ext->overflow_y : style->overflow_y;
    append_kv(ser, "overflow-x", overflow_str(ox));
    append_kv(ser, "overflow-y", overflow_str(oy));
    if (ox == oy) append_kv(ser, "overflow", overflow_str(ox));
    else append_kv(ser, "overflow", std::string(overflow_str(ox)) + " " + overflow_str(oy));
    const uint8_t sg_v = (ext != nullptr) ? ext->scrollbar_gutter : 0U;
    const char* sg_s = (sg_v == static_cast<uint8_t>(GRAVITY_SCROLLBAR_GUTTER_STABLE_BOTH))
                           ? "stable both-edges"
                           : ((sg_v == static_cast<uint8_t>(GRAVITY_SCROLLBAR_GUTTER_STABLE))
                                  ? "stable"
                                  : "auto");
    append_kv(ser, "scrollbar-gutter", sg_s);
}

void serialize_text_writing_typography(const ComputedStyleSerializeContext& sctx,
                                       std::string& ser) {
    const GravityComputedStyle* const style = sctx.style;
    const GravityComputedStyleExt* const ext = sctx.ext;
    const GravityStyleTree::ExtraCssValues* const xtra = sctx.xtra;
    auto append_num = ComputedStyleSerializeContext::append_num;
    auto append_kv = ComputedStyleSerializeContext::append_kv;
    auto format_prop_len_str = [&](const char* prop_name, GravityCssLength l, const char* none_str) {
        return sctx.format_prop_len_str(prop_name, l, none_str);
    };

    append_kv(ser, "direction", style->direction == GRAVITY_DIRECTION_RTL ? "rtl" : "ltr");
    const char* wm_s = "horizontal-tb";
    if (ext != nullptr) {
        switch (ext->writing_mode) {
            case GRAVITY_WM_VERTICAL_RL: wm_s = "vertical-rl"; break;
            case GRAVITY_WM_VERTICAL_LR: wm_s = "vertical-lr"; break;
            case GRAVITY_WM_SIDEWAYS_RL: wm_s = "sideways-rl"; break;
            case GRAVITY_WM_SIDEWAYS_LR: wm_s = "sideways-lr"; break;
            default: break;
        }
    }
    append_kv(ser, "writing-mode", wm_s);
    if (ext != nullptr && ext->has_font_style_oblique) {
        if (ext->has_font_style_oblique_angle) {
            std::string fs_s = "oblique ";
            append_num(fs_s, ext->font_style_oblique_deg);
            fs_s.append("deg");
            append_kv(ser, "font-style", fs_s);
        } else {
            append_kv(ser, "font-style", "oblique");
        }
    } else {
        append_kv(ser, "font-style", (ext != nullptr && ext->font_italic) ? "italic" : "normal");
    }
    if (ext != nullptr && ext->text_size_adjust_mode == 1U) {
        append_kv(ser, "text-size-adjust", "none");
    } else if (ext != nullptr && ext->text_size_adjust_mode == 2U) {
        std::string tsa_s;
        append_num(tsa_s, ext->text_size_adjust_pct);
        tsa_s.push_back('%');
        append_kv(ser, "text-size-adjust", tsa_s);
    } else {
        append_kv(ser, "text-size-adjust", "auto");
    }
    ser.append("font-size: "); append_num(ser, style->font_size_px); ser.append("px; ");
    ser.append("font-weight: "); ser.append(std::to_string(style->font_weight)); ser.append("; ");
    if (ext != nullptr && ext->line_height_number > 0.0F) {
        ser.append("line-height: "); append_num(ser, ext->line_height_number); ser.append("; ");
    } else if (style->line_height_px > 0.0F) {
        ser.append("line-height: "); append_num(ser, style->line_height_px); ser.append("px; ");
    } else {
        append_kv(ser, "line-height", "normal");
    }
    const char* ta_s = "left";
    if (style->text_align == GRAVITY_TEXT_ALIGN_RIGHT) ta_s = "right";
    else if (style->text_align == GRAVITY_TEXT_ALIGN_CENTER) ta_s = "center";
    else if (style->text_align == GRAVITY_TEXT_ALIGN_JUSTIFY) ta_s = "justify";
    append_kv(ser, "text-align", ta_s);
    const char* ws_s = "normal";
    switch (style->white_space) {
        case GRAVITY_WHITE_SPACE_NOWRAP: ws_s = "nowrap"; break;
        case GRAVITY_WHITE_SPACE_PRE: ws_s = "pre"; break;
        case GRAVITY_WHITE_SPACE_PRE_WRAP: ws_s = "pre-wrap"; break;
        case GRAVITY_WHITE_SPACE_PRE_LINE: ws_s = "pre-line"; break;
        default: break;
    }
    if (xtra != nullptr) {
        if (auto wsit = xtra->extra_ser_props.find("white-space");
            wsit != xtra->extra_ser_props.end() && !wsit->second.empty()) {
            append_kv(ser, "white-space", wsit->second);
        } else {
            append_kv(ser, "white-space", ws_s);
        }
    } else {
        append_kv(ser, "white-space", ws_s);
    }
    if (ext != nullptr && ext->vertical_align == 6U) {
        append_kv(ser, "vertical-align",
                  format_prop_len_str("vertical-align", ext->vertical_align_length, "0px"));
    } else {
        const char* va_s = "baseline";
        if (ext != nullptr) {
            if (ext->vertical_align == 1U) va_s = "top";
            else if (ext->vertical_align == 2U) va_s = "middle";
            else if (ext->vertical_align == 3U) va_s = "bottom";
            else if (ext->vertical_align == 4U) va_s = "text-top";
            else if (ext->vertical_align == 5U) va_s = "text-bottom";
            else if (ext->vertical_align == 7U) va_s = "sub";
            else if (ext->vertical_align == 8U) va_s = "super";
        }
        append_kv(ser, "vertical-align", va_s);
    }
}

void serialize_text_writing_font_shorthand(const ComputedStyleSerializeContext& sctx,
                                           std::string& ser) {
    const GravityComputedStyle* const style = sctx.style;
    const GravityComputedStyleExt* const ext = sctx.ext;
    const GravityStyleTree::ExtraCssValues* const xtra = sctx.xtra;
    auto append_num = ComputedStyleSerializeContext::append_num;
    auto append_kv = ComputedStyleSerializeContext::append_kv;

    const std::string font_fam_ser =
        (ext != nullptr && ext->font_family[0] != '\0') ? std::string(ext->font_family)
                                                        : std::string("sans-serif");
    append_kv(ser, "font-family", font_fam_ser);
    {
        /* CSS Fonts 4 §3.1: serialize computed 'font' shorthand. */
        std::string fsh;
        auto append_fsh = [&](std::string_view p) {
            if (p.empty()) return;
            if (!fsh.empty()) fsh.push_back(' ');
            fsh.append(p);
        };
        if (ext != nullptr && ext->has_font_style_oblique) {
            if (ext->has_font_style_oblique_angle) {
                std::string fs_s = "oblique ";
                append_num(fs_s, ext->font_style_oblique_deg);
                fs_s.append("deg");
                append_fsh(fs_s);
            } else {
                append_fsh("oblique");
            }
        } else if (ext != nullptr && ext->font_italic) {
            append_fsh("italic");
        }
        if (xtra != nullptr) {
            auto fvit = xtra->extra_inh_props.find("font-variant");
            if (fvit != xtra->extra_inh_props.end() && !fvit->second.empty() && fvit->second != "normal") {
                append_fsh(fvit->second);
            }
        }
        if (style->font_weight != static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_NORMAL)) {
            append_fsh(std::to_string(style->font_weight));
        }
        if (xtra != nullptr) {
            auto fwit = xtra->extra_inh_props.find("font-width");
            if (fwit != xtra->extra_inh_props.end() && !fwit->second.empty() &&
                fwit->second != "100%" && fwit->second != "normal") {
                const std::string& wv = fwit->second;
                std::string_view mapped = wv;
                if (wv == "50%") mapped = "ultra-condensed";
                else if (wv == "62.5%") mapped = "extra-condensed";
                else if (wv == "75%") mapped = "condensed";
                else if (wv == "87.5%") mapped = "semi-condensed";
                else if (wv == "112.5%") mapped = "semi-expanded";
                else if (wv == "125%") mapped = "expanded";
                else if (wv == "150%") mapped = "extra-expanded";
                else if (wv == "200%") mapped = "ultra-expanded";
                append_fsh(mapped);
            }
        }
        std::string fsz_s;
        append_num(fsz_s, style->font_size_px);
        fsz_s.append("px");
        append_fsh(fsz_s);
        if (ext != nullptr && ext->line_height_number > 0.0F) {
            fsh.append(" / ");
            append_num(fsh, ext->line_height_number);
        } else if (ext != nullptr && ext->line_height_number <= -1.5F && style->line_height_px > 0.0F) {
            fsh.append(" / ");
            append_num(fsh, style->line_height_px);
            fsh.append("px");
        }
        append_fsh(font_fam_ser);
        append_kv(ser, "font", fsh);
    }
}

void serialize_text_writing_spacing_and_multicol(const ComputedStyleSerializeContext& sctx,
                                                 std::string& ser) {
    const GravityComputedStyleExt* const ext = sctx.ext;
    const GravityStyleTree::ExtraCssValues* const xtra = sctx.xtra;
    auto append_num = ComputedStyleSerializeContext::append_num;
    auto append_kv = ComputedStyleSerializeContext::append_kv;
    auto format_prop_len_str = [&](const char* prop_name, GravityCssLength l, const char* none_str) {
        return sctx.format_prop_len_str(prop_name, l, none_str);
    };

    if (xtra != nullptr && xtra->has_letter_spacing) {
        append_kv(ser, "letter-spacing",
                  format_prop_len_str("letter-spacing", xtra->letter_spacing_len, "0px"));
    } else if (ext != nullptr && ext->letter_spacing_px != 0.0F) {
        std::string ls_s;
        append_num(ls_s, ext->letter_spacing_px);
        ls_s.append("px");
        append_kv(ser, "letter-spacing", ls_s);
    } else {
        append_kv(ser, "letter-spacing", "normal");
    }
    {
        std::string ws_sp;
        append_num(ws_sp, (ext != nullptr) ? ext->word_spacing_px : 0.0F);
        ws_sp.append("px");
        append_kv(ser, "word-spacing", ws_sp);
    }
    append_kv(ser, "text-indent",
              (xtra != nullptr && xtra->extra_ser_props.contains("text-indent"))
                  ? xtra->extra_ser_props.at("text-indent")
                  : format_prop_len_str("text-indent",
                                        (ext != nullptr) ? ext->text_indent
                                                         : GravityCssLength{GRAVITY_LEN_PX, 0.0F, 0.0F},
                                        "0px"));
    static constexpr int32_t kDefaultTabSizeSer = 8;
    static constexpr int32_t kDefaultOrphansWidowsSer = 2;
    if (xtra != nullptr && xtra->has_tab_size) {
        std::string ts_s;
        append_num(ts_s, xtra->tab_size_val);
        if (xtra->tab_size_is_len) ts_s.append("px");
        append_kv(ser, "tab-size", ts_s);
    } else {
        append_kv(ser, "tab-size", std::to_string(kDefaultTabSizeSer));
    }
    append_kv(ser, "orphans", std::to_string(xtra != nullptr ? xtra->orphans : kDefaultOrphansWidowsSer));
    append_kv(ser, "widows", std::to_string(xtra != nullptr ? xtra->widows : kDefaultOrphansWidowsSer));
    {
        std::string ir_s;
        append_num(ir_s, xtra != nullptr ? xtra->image_resolution_dppx : 1.0F);
        ir_s.append("dppx");
        append_kv(ser, "image-resolution", ir_s);
    }
    const std::string col_cnt_s =
        (ext != nullptr && ext->column_count > 0U) ? std::to_string(ext->column_count) : std::string("auto");
    std::string col_w_s = "auto";
    if (ext != nullptr && ext->column_width.unit == GRAVITY_LEN_PX) {
        col_w_s.clear();
        append_num(col_w_s, std::max(0.0F, ext->column_width.value));
        col_w_s.append("px");
    }
    std::string col_h_s = "auto";
    if (xtra != nullptr) {
        if (auto chit = xtra->extra_ser_props.find("column-height");
            chit != xtra->extra_ser_props.end() && !chit->second.empty()) {
            col_h_s = chit->second;
        }
    }
    append_kv(ser, "column-count", col_cnt_s);
    append_kv(ser, "column-width", col_w_s);
    {
        std::string cols_s;
        if (col_w_s == "auto" && col_cnt_s == "auto") cols_s = "auto auto";
        else if (col_w_s == "auto") cols_s = col_cnt_s;
        else if (col_cnt_s == "auto") cols_s = col_w_s;
        else cols_s = col_w_s + " " + col_cnt_s;
        if (col_h_s != "auto") {
            cols_s.append(" / ");
            cols_s.append(col_h_s);
        }
        append_kv(ser, "columns", cols_s);
    }
}

void serialize_text_writing_column_rule(const ComputedStyleSerializeContext& sctx,
                                        std::string& ser) {
    const GravityComputedStyleExt* const ext = sctx.ext;
    auto append_num = ComputedStyleSerializeContext::append_num;
    auto append_color = ComputedStyleSerializeContext::append_color;
    auto append_kv = ComputedStyleSerializeContext::append_kv;
    auto border_style_str = ComputedStyleSerializeContext::border_style_str;

    if (ext != nullptr) {
        append_kv(ser, "column-rule-style", border_style_str(ext->column_rule_style));
        std::string crw;
        append_num(crw, ext->column_rule_width_px);
        crw.append("px");
        append_kv(ser, "column-rule-width", crw);
        append_color(ser, "column-rule-color", ext->column_rule_color);
    }
}

} /* namespace gravity::css_internal */

extern "C" {

uint8_t gravity_css_line_break_mode_for_node(const GravityStyleTree* tree,
                                             GravityNodeId node) {
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return 0U;
    const auto xit = tree->extra_css_values.find(node);
    if (xit == tree->extra_css_values.end()) return 0U;
    const auto lbit = xit->second.extra_inh_props.find("line-break");
    if (lbit == xit->second.extra_inh_props.end()) return 0U;
    const std::string_view v = lbit->second;
    if (v == "strict") return 1U;
    if (v == "loose") return 2U;
    if (v == "anywhere") return 3U;
    return 0U;
}

bool gravity_css_line_break_strict_for_node(const GravityStyleTree* tree,
                                            GravityNodeId node) {
    return gravity_css_line_break_mode_for_node(tree, node) == 1U;
}

} /* extern "C" */
