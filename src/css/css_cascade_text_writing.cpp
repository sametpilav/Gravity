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
        /* CSS Multicol 1 §4.5: <'column-rule-width'> || <'column-rule-style'> || <'column-rule-color'>.
         * Reject invalid or duplicate tokens so prior cascade declarations remain intact. */
        static constexpr size_t kMaxColumnRuleParts = 3U;
        const auto parts = split_tokens_by_space(resolved_tokens);
        if (parts.empty() || parts.size() > kMaxColumnRuleParts) {
            return true;
        }
        std::vector<Token> width_toks;
        std::vector<Token> style_toks;
        std::vector<Token> color_toks;
        bool valid_rule = true;
        for (const auto& pt : parts) {
            const std::string kw = ident_lower(pt);
            const bool is_style_kw =
                (kw == "none" || kw == "hidden" || kw == "dotted" || kw == "dashed" ||
                 kw == "solid" || kw == "double" || kw == "groove" || kw == "ridge" ||
                 kw == "inset" || kw == "outset");
            if (is_style_kw) {
                if (!style_toks.empty()) { valid_rule = false; break; }
                style_toks = pt;
                continue;
            }
            const bool is_width_kw = (kw == "thin" || kw == "medium" || kw == "thick");
            const bool is_width_dim =
                (pt.size() == 1U &&
                 ((pt[0].kind == TokenKind::Dimension && pt[0].number_value >= 0.0) ||
                  (pt[0].kind == TokenKind::Number && pt[0].number_value == 0.0)));
            const bool is_width_math =
                (!pt.empty() && pt[0].kind == TokenKind::Function && token_slice_is_calc(pt));
            if (is_width_kw || is_width_dim || is_width_math) {
                if (!width_toks.empty()) { valid_rule = false; break; }
                width_toks = pt;
                continue;
            }
            GravityCssColor dummy_c{};
            if (parse_color_with_scheme(pt, GravityCssColor{}, false, dummy_c)) {
                if (!color_toks.empty()) { valid_rule = false; break; }
                color_toks = pt;
                continue;
            }
            valid_rule = false;
            break;
        }
        if (valid_rule && (!width_toks.empty() || !style_toks.empty() || !color_toks.empty())) {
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
        if (parts.empty() || parts.size() > 2U) {
            return true;
        }
        bool set_w = false;
        bool set_c = false;
        size_t auto_cnt = 0U;
        std::vector<Token> cand_w;
        std::vector<Token> cand_c;
        bool valid_cols = true;
        for (const auto& pt : parts) {
            if (pt.size() == 1U && pt[0].kind == TokenKind::Ident && ascii_lower(pt[0].text) == "auto") {
                ++auto_cnt;
                continue;
            }
            if (pt.size() == 1U && pt[0].kind == TokenKind::Number) {
                if (pt[0].number_is_int && pt[0].number_value >= 1.0 && !set_c) {
                    cand_c = pt;
                    set_c = true;
                    continue;
                }
                if (pt[0].number_value == 0.0 && !set_w) {
                    cand_w = pt;
                    set_w = true;
                    continue;
                }
                valid_cols = false;
                break;
            }
            const bool is_dim_or_fn =
                (pt.size() == 1U && pt[0].kind == TokenKind::Dimension && pt[0].number_value >= 0.0) ||
                (!pt.empty() && pt[0].kind == TokenKind::Function);
            if (is_dim_or_fn && !set_w) {
                cand_w = pt;
                set_w = true;
                continue;
            }
            valid_cols = false;
            break;
        }
        if (!valid_cols || (auto_cnt + (set_w ? 1U : 0U) + (set_c ? 1U : 0U)) > 2U) {
            return true;
        }
        push_candidate(map, "column-width", key, set_w ? cand_w : std::vector<Token>{auto_tok});
        push_candidate(map, "column-count", key, set_c ? cand_c : std::vector<Token>{auto_tok});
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
    if (name_lower == "word-wrap") {
        push_candidate(map, "overflow-wrap", key, resolved_tokens);
        return true;
    }
    if (name_lower == "text-wrap") {
        push_candidate(map, "text-wrap-mode", key, resolved_tokens);
        return true;
    }
    if (name_lower == "margin-inline" || name_lower == "padding-inline" || name_lower == "inset-inline" ||
        name_lower == "scroll-margin-inline" || name_lower == "scroll-padding-inline") {
        const auto parts = split_tokens_by_space(resolved_tokens);
        if (!parts.empty()) {
            push_candidate(map, name_lower + "-start", key, parts[0]);
            push_candidate(map, name_lower + "-end", key, (parts.size() >= 2U) ? parts[1] : parts[0]);
        }
        return true;
    }
    if (name_lower == "margin-block" || name_lower == "padding-block" || name_lower == "inset-block" ||
        name_lower == "scroll-margin-block" || name_lower == "scroll-padding-block") {
        const auto parts = split_tokens_by_space(resolved_tokens);
        if (!parts.empty()) {
            push_candidate(map, name_lower + "-start", key, parts[0]);
            push_candidate(map, name_lower + "-end", key, (parts.size() >= 2U) ? parts[1] : parts[0]);
        }
        return true;
    }
    if (name_lower == "border-inline-width" || name_lower == "border-inline-style" ||
        name_lower == "border-inline-color" || name_lower == "border-block-width" ||
        name_lower == "border-block-style" || name_lower == "border-block-color") {
        const auto parts = split_tokens_by_space(resolved_tokens);
        if (!parts.empty()) {
            const size_t last_dash = name_lower.rfind('-');
            const std::string axis_pfx = name_lower.substr(0U, last_dash);
            const std::string prop_sfx = name_lower.substr(last_dash);
            push_candidate(map, axis_pfx + "-start" + prop_sfx, key, parts[0]);
            push_candidate(map, axis_pfx + "-end" + prop_sfx, key, (parts.size() >= 2U) ? parts[1] : parts[0]);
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
        /* HTML §3.2.6.5 / UAX #9 P2-P3: dir="auto" determines element directionality from the
         * first strong directional character among non-excluded descendant text nodes. */
        if (w == nullptr && ctx.doc != nullptr && node != GRAVITY_NODE_INVALID &&
            gravity_dom_node_kind(ctx.doc, node) == GRAVITY_NODE_ELEMENT) {
            static constexpr std::string_view kDirAttrName = "dir";
            static constexpr std::string_view kDirAutoVal = "auto";
            bool has_dir_auto = false;
            const size_t nattrs = gravity_dom_element_attr_count(ctx.doc, node);
            for (size_t ai = 0U; ai < nattrs; ++ai) {
                GravityAttrView av{};
                if (gravity_dom_element_attr_at(ctx.doc, node, ai, &av) &&
                    av.name_str.data != nullptr && av.value.data != nullptr &&
                    gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{kDirAttrName.data(), kDirAttrName.size()}) &&
                    gravity_str_eq_ascii_ci(av.value, GravityStrSpan{kDirAutoVal.data(), kDirAutoVal.size()})) {
                    has_dir_auto = true;
                    break;
                }
            }
            if (has_dir_auto) {
                static constexpr uint32_t kHebStart = 0x0590U;
                static constexpr uint32_t kRtlMiscEnd = 0x08FFU;
                static constexpr uint32_t kPresAStart = 0xFB50U;
                static constexpr uint32_t kPresAEnd = 0xFDFFU;
                static constexpr uint32_t kPresBStart = 0xFE70U;
                static constexpr uint32_t kPresBEnd = 0xFEFFU;
                static constexpr uint32_t kAsciiUpperA = 0x0041U;
                static constexpr uint32_t kAsciiUpperZ = 0x005AU;
                static constexpr uint32_t kAsciiLowerA = 0x0061U;
                static constexpr uint32_t kAsciiLowerZ = 0x007AU;
                static constexpr uint32_t kLatinExtStart = 0x00C0U;
                static constexpr uint32_t kCyrillicEnd = 0x052FU;
                static constexpr uint32_t kLrmCodepoint = 0x200EU;
                static constexpr uint32_t kRlmCodepoint = 0x200FU;
                static constexpr uint32_t kCjkUnifiedStart = 0x3040U;
                static constexpr uint32_t kCjkUnifiedEnd = 0x9FFFU;
                static constexpr uint8_t kUtf8Lead1Mask = 0x80U;
                static constexpr uint8_t kUtf8Lead2Mask = 0xE0U;
                static constexpr uint8_t kUtf8Lead2Tag = 0xC0U;
                static constexpr uint8_t kUtf8Lead3Mask = 0xF0U;
                static constexpr uint8_t kUtf8Lead3Tag = 0xE0U;
                static constexpr uint8_t kUtf8Lead4Mask = 0xF8U;
                static constexpr uint8_t kUtf8Lead4Tag = 0xF0U;
                static constexpr uint8_t kUtf8ContDataMask = 0x3FU;
                static constexpr uint8_t kUtf8Lead2DataMask = 0x1FU;
                static constexpr uint8_t kUtf8Lead3DataMask = 0x0FU;
                static constexpr uint8_t kUtf8Lead4DataMask = 0x07U;
                static constexpr uint32_t kUtf8Shift1 = 6U;
                static constexpr uint32_t kUtf8Shift2 = 12U;
                static constexpr uint32_t kUtf8Shift3 = 18U;
                static constexpr size_t kUtf8Seq3Len = 3U;
                static constexpr size_t kUtf8Seq4Len = 4U;
                GravityCssDirection auto_dir = GRAVITY_DIRECTION_LTR;
                bool found_strong = false;
                std::vector<GravityNodeId> dstack;
                for (GravityNodeId ch = gravity_dom_node_last_child(ctx.doc, node);
                     ch != GRAVITY_NODE_INVALID;
                     ch = gravity_dom_node_prev_sibling(ctx.doc, ch)) {
                    dstack.push_back(ch);
                }
                while (!dstack.empty() && !found_strong) {
                    const GravityNodeId cur = dstack.back();
                    dstack.pop_back();
                    const GravityNodeKind ck = gravity_dom_node_kind(ctx.doc, cur);
                    if (ck == GRAVITY_NODE_TEXT) {
                        const GravityStrSpan sp = gravity_dom_node_text(ctx.doc, cur);
                        if (sp.data == nullptr) continue;
                        size_t ti = 0U;
                        while (ti < sp.length) {
                            const uint8_t b0 = static_cast<uint8_t>(sp.data[ti]);
                            uint32_t cp = b0;
                            size_t step = 1U;
                            if ((b0 & kUtf8Lead1Mask) == 0U) {
                                step = 1U;
                            } else if ((b0 & kUtf8Lead2Mask) == kUtf8Lead2Tag && ti + 1U < sp.length) {
                                cp = ((static_cast<uint32_t>(b0 & kUtf8Lead2DataMask)) << kUtf8Shift1) |
                                     static_cast<uint32_t>(static_cast<uint8_t>(sp.data[ti + 1U]) & kUtf8ContDataMask);
                                step = 2U;
                            } else if ((b0 & kUtf8Lead3Mask) == kUtf8Lead3Tag && ti + 2U < sp.length) {
                                cp = ((static_cast<uint32_t>(b0 & kUtf8Lead3DataMask)) << kUtf8Shift2) |
                                     ((static_cast<uint32_t>(static_cast<uint8_t>(sp.data[ti + 1U]) & kUtf8ContDataMask)) << kUtf8Shift1) |
                                     static_cast<uint32_t>(static_cast<uint8_t>(sp.data[ti + 2U]) & kUtf8ContDataMask);
                                step = kUtf8Seq3Len;
                            } else if ((b0 & kUtf8Lead4Mask) == kUtf8Lead4Tag && ti + kUtf8Seq3Len < sp.length) {
                                cp = ((static_cast<uint32_t>(b0 & kUtf8Lead4DataMask)) << kUtf8Shift3) |
                                     ((static_cast<uint32_t>(static_cast<uint8_t>(sp.data[ti + 1U]) & kUtf8ContDataMask)) << kUtf8Shift2) |
                                     ((static_cast<uint32_t>(static_cast<uint8_t>(sp.data[ti + 2U]) & kUtf8ContDataMask)) << kUtf8Shift1) |
                                     static_cast<uint32_t>(static_cast<uint8_t>(sp.data[ti + kUtf8Seq3Len]) & kUtf8ContDataMask);
                                step = kUtf8Seq4Len;
                            }
                            ti += step;
                            const bool is_rtl_cp =
                                cp == kRlmCodepoint ||
                                (cp >= kHebStart && cp <= kRtlMiscEnd) ||
                                (cp >= kPresAStart && cp <= kPresAEnd) ||
                                (cp >= kPresBStart && cp <= kPresBEnd);
                            if (is_rtl_cp) {
                                auto_dir = GRAVITY_DIRECTION_RTL;
                                found_strong = true;
                                break;
                            }
                            const bool is_ltr_cp =
                                cp == kLrmCodepoint ||
                                (cp >= kAsciiUpperA && cp <= kAsciiUpperZ) ||
                                (cp >= kAsciiLowerA && cp <= kAsciiLowerZ) ||
                                (cp >= kLatinExtStart && cp <= kCyrillicEnd) ||
                                (cp >= kCjkUnifiedStart && cp <= kCjkUnifiedEnd);
                            if (is_ltr_cp) {
                                auto_dir = GRAVITY_DIRECTION_LTR;
                                found_strong = true;
                                break;
                            }
                        }
                    } else if (ck == GRAVITY_NODE_ELEMENT) {
                        const GravityAtom ln = gravity_dom_node_local_name(ctx.doc, cur);
                        if (ln == GRAVITY_ATOM_SCRIPT || ln == GRAVITY_ATOM_STYLE ||
                            ln == GRAVITY_ATOM_TEXTAREA) {
                            continue;
                        }
                        bool skip_el = false;
                        const size_t cn = gravity_dom_element_attr_count(ctx.doc, cur);
                        for (size_t ci = 0U; ci < cn; ++ci) {
                            GravityAttrView cav{};
                            if (gravity_dom_element_attr_at(ctx.doc, cur, ci, &cav) &&
                                cav.name_str.data != nullptr &&
                                gravity_str_eq_ascii_ci(cav.name_str, GravityStrSpan{kDirAttrName.data(), kDirAttrName.size()})) {
                                skip_el = true;
                                break;
                            }
                        }
                        if (skip_el) continue;
                        for (GravityNodeId ch = gravity_dom_node_last_child(ctx.doc, cur);
                             ch != GRAVITY_NODE_INVALID;
                             ch = gravity_dom_node_prev_sibling(ctx.doc, ch)) {
                            dstack.push_back(ch);
                        }
                    }
                }
                style.direction = auto_dir;
            }
        }
    }
    bool text_align_justify_all = false;
    {
        auto parent_ta_all_kw = [&]() -> std::string {
            const auto pit = parent_extra_vals.extra_inh_props.find("text-align-all");
            if (pit != parent_extra_vals.extra_inh_props.end() && !pit->second.empty()) {
                return pit->second;
            }
            if (parent_style.text_align == GRAVITY_TEXT_ALIGN_CENTER) return "center";
            if (parent_style.text_align == GRAVITY_TEXT_ALIGN_JUSTIFY) return "justify";
            return "start";
        };
        auto real_parent_direction = [&]() noexcept -> GravityCssDirection {
            if (ctx.doc != nullptr && out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                const GravityNodeId pnode = gravity_dom_node_parent(ctx.doc, node);
                if (pnode != GRAVITY_NODE_INVALID &&
                    gravity_dom_node_kind(ctx.doc, pnode) == GRAVITY_NODE_ELEMENT &&
                    pnode < out_tree->styles.size()) {
                    return out_tree->styles[pnode].direction;
                }
                /* CSS Text 3 §7.1: on the root element, match-parent computes to start (self direction). */
                return style.direction;
            }
            return parent_style.direction;
        };
        auto it = prop_map.find("text-align");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("text-align", true, w);
        std::string ta_kw = parent_ta_all_kw();
        if (w == nullptr && is_th_element) {
            if (ta_kw == "start") ta_kw = "center";
        } else if (mode == 2) {
            ta_kw = "start";
        } else if (mode == 0 && w != nullptr) {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "start" || kw == "end" || kw == "left" || kw == "right" ||
                kw == "center" || kw == "justify" || kw == "justify-all") {
                ta_kw = kw;
            } else if (kw == "match-parent") {
                const bool has_el_parent =
                    (ctx.doc != nullptr && node != GRAVITY_NODE_INVALID &&
                     gravity_dom_node_parent(ctx.doc, node) != GRAVITY_NODE_INVALID &&
                     gravity_dom_node_kind(ctx.doc, gravity_dom_node_parent(ctx.doc, node)) ==
                         GRAVITY_NODE_ELEMENT);
                if (!has_el_parent) {
                    /* CSS Text 3 §7.1: on the root element, match-parent computes to logical start. */
                    ta_kw = "start";
                } else {
                    const bool p_rtl = (real_parent_direction() == GRAVITY_DIRECTION_RTL);
                    if (ta_kw == "start") ta_kw = p_rtl ? "right" : "left";
                    else if (ta_kw == "end") ta_kw = p_rtl ? "left" : "right";
                }
            }
        }
        if (ta_kw != "start") {
            extra_vals.extra_inh_props["text-align-all"] = ta_kw;
        } else {
            extra_vals.extra_inh_props.erase("text-align-all");
        }
        const bool self_rtl = (style.direction == GRAVITY_DIRECTION_RTL);
        if (ta_kw == "start") {
            style.text_align = self_rtl ? GRAVITY_TEXT_ALIGN_RIGHT : GRAVITY_TEXT_ALIGN_LEFT;
        } else if (ta_kw == "end") {
            style.text_align = self_rtl ? GRAVITY_TEXT_ALIGN_LEFT : GRAVITY_TEXT_ALIGN_RIGHT;
        } else if (ta_kw == "left") {
            style.text_align = GRAVITY_TEXT_ALIGN_LEFT;
        } else if (ta_kw == "right") {
            style.text_align = GRAVITY_TEXT_ALIGN_RIGHT;
        } else if (ta_kw == "center") {
            style.text_align = GRAVITY_TEXT_ALIGN_CENTER;
        } else if (ta_kw == "justify" || ta_kw == "justify-all") {
            style.text_align = GRAVITY_TEXT_ALIGN_JUSTIFY;
            text_align_justify_all = (ta_kw == "justify-all");
        }
    }
    {
        auto it = prop_map.find("text-align-last");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("text-align-last", true, w);
        if (mode == 1) ext.text_align_last = parent_ext.text_align_last;
        else if (mode == 2) ext.text_align_last = initial_ext.text_align_last;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "auto") ext.text_align_last = GRAVITY_TEXT_ALIGN_LAST_AUTO;
            else if (kw == "start") ext.text_align_last = GRAVITY_TEXT_ALIGN_LAST_START;
            else if (kw == "end") ext.text_align_last = GRAVITY_TEXT_ALIGN_LAST_END;
            else if (kw == "left") ext.text_align_last = GRAVITY_TEXT_ALIGN_LAST_LEFT;
            else if (kw == "right") ext.text_align_last = GRAVITY_TEXT_ALIGN_LAST_RIGHT;
            else if (kw == "center") ext.text_align_last = GRAVITY_TEXT_ALIGN_LAST_CENTER;
            else if (kw == "justify") ext.text_align_last = GRAVITY_TEXT_ALIGN_LAST_JUSTIFY;
            else ext.text_align_last = parent_ext.text_align_last;
        }
        if (text_align_justify_all && ext.text_align_last == GRAVITY_TEXT_ALIGN_LAST_AUTO) {
            ext.text_align_last = GRAVITY_TEXT_ALIGN_LAST_JUSTIFY;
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
    const CandidateDecl* winning_ws_decl = nullptr;
    bool ws_set_nowrap = false;
    bool ws_set_wrap = false;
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
            ext.white_space_collapse =
                quirks_table_reset ? initial_ext.white_space_collapse : parent_ext.white_space_collapse;
            if (!quirks_table_reset) {
                if (auto pws = parent_extra_vals.extra_ser_props.find("white-space");
                    pws != parent_extra_vals.extra_ser_props.end()) {
                    extra_vals.extra_ser_props["white-space"] = pws->second;
                }
            }
        } else if (mode == 2) {
            style.white_space = initial_style.white_space;
            ext.white_space_collapse = initial_ext.white_space_collapse;
            extra_vals.extra_ser_props.erase("white-space");
        } else {
            extra_vals.extra_ser_props["explicit-ws"] = "1";
            winning_ws_decl = w;
            std::string kw = ident_lower(w->tokens);
            std::string canon;
            if (canonicalize_css_white_space_tokens(w->tokens, canon) && !canon.empty()) {
                kw = std::move(canon);
            }
            extra_vals.extra_ser_props.erase("white-space");
            if (kw == "normal") {
                style.white_space = GRAVITY_WHITE_SPACE_NORMAL;
                ext.white_space_collapse = GRAVITY_WS_COLLAPSE_COLLAPSE;
                ws_set_wrap = true;
            } else if (kw == "nowrap") {
                style.white_space = GRAVITY_WHITE_SPACE_NOWRAP;
                ext.white_space_collapse = GRAVITY_WS_COLLAPSE_COLLAPSE;
                ws_set_nowrap = true;
            } else if (kw == "pre") {
                style.white_space = GRAVITY_WHITE_SPACE_PRE;
                ext.white_space_collapse = GRAVITY_WS_COLLAPSE_PRESERVE;
                ws_set_nowrap = true;
            } else if (kw == "pre-wrap") {
                style.white_space = GRAVITY_WHITE_SPACE_PRE_WRAP;
                ext.white_space_collapse = GRAVITY_WS_COLLAPSE_PRESERVE;
                ws_set_wrap = true;
            } else if (kw == "pre-line") {
                style.white_space = GRAVITY_WHITE_SPACE_PRE_LINE;
                ext.white_space_collapse = GRAVITY_WS_COLLAPSE_PRESERVE_BREAKS;
                ws_set_wrap = true;
            } else if (kw == "break-spaces") {
                style.white_space = GRAVITY_WHITE_SPACE_PRE_WRAP;
                ext.white_space_collapse = GRAVITY_WS_COLLAPSE_BREAK_SPACES;
                extra_vals.extra_ser_props["white-space"] = "break-spaces";
                ws_set_wrap = true;
            } else if (!kw.empty()) {
                GravityCssWhiteSpaceCollapse wsc = GRAVITY_WS_COLLAPSE_COLLAPSE;
                bool is_nw = false;
                if (kw.find("break-spaces") != std::string::npos) {
                    wsc = GRAVITY_WS_COLLAPSE_BREAK_SPACES;
                } else if (kw.find("preserve-spaces") != std::string::npos) {
                    wsc = GRAVITY_WS_COLLAPSE_PRESERVE_SPACES;
                } else if (kw.find("preserve-breaks") != std::string::npos) {
                    wsc = GRAVITY_WS_COLLAPSE_PRESERVE_BREAKS;
                } else if (kw.find("preserve") != std::string::npos) {
                    wsc = GRAVITY_WS_COLLAPSE_PRESERVE;
                }
                if (kw.find("nowrap") != std::string::npos) {
                    is_nw = true;
                    ws_set_nowrap = true;
                } else {
                    ws_set_wrap = true;
                }
                ext.white_space_collapse = wsc;
                if (wsc == GRAVITY_WS_COLLAPSE_PRESERVE || wsc == GRAVITY_WS_COLLAPSE_PRESERVE_SPACES ||
                    wsc == GRAVITY_WS_COLLAPSE_BREAK_SPACES) {
                    style.white_space = is_nw ? GRAVITY_WHITE_SPACE_PRE : GRAVITY_WHITE_SPACE_PRE_WRAP;
                } else if (wsc == GRAVITY_WS_COLLAPSE_PRESERVE_BREAKS) {
                    style.white_space = is_nw ? GRAVITY_WHITE_SPACE_NOWRAP : GRAVITY_WHITE_SPACE_PRE_LINE;
                } else {
                    style.white_space = is_nw ? GRAVITY_WHITE_SPACE_NOWRAP : GRAVITY_WHITE_SPACE_NORMAL;
                }
                extra_vals.extra_ser_props["white-space"] = kw;
            }
        }
    }
    {
        auto it = prop_map.find("white-space-collapse");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        bool wsc_wins = (w != nullptr);
        if (w != nullptr && winning_ws_decl != nullptr) {
            CandidateDecl c_ws = *winning_ws_decl;
            CandidateDecl c_wsc = *w;
            c_ws.tokens = make_ident_toks("0");
            c_wsc.tokens = make_ident_toks("1");
            std::vector<CandidateDecl> pair{std::move(c_ws), std::move(c_wsc)};
            const CandidateDecl* top = select_winning_candidate(pair);
            wsc_wins = (top != nullptr && !top->tokens.empty() && top->tokens[0].text == "1");
        }
        if (wsc_wins) {
            const int mode = eval_keyword("white-space-collapse", true, w);
            GravityCssWhiteSpaceCollapse wsc = ext.white_space_collapse;
            bool valid_wsc = false;
            if (mode == 1) {
                wsc = parent_ext.white_space_collapse;
                valid_wsc = true;
            } else if (mode == 2) {
                wsc = GRAVITY_WS_COLLAPSE_COLLAPSE;
                valid_wsc = true;
            } else {
                const std::string kw = ident_lower(w->tokens);
                if (kw == "collapse") { wsc = GRAVITY_WS_COLLAPSE_COLLAPSE; valid_wsc = true; }
                else if (kw == "preserve") { wsc = GRAVITY_WS_COLLAPSE_PRESERVE; valid_wsc = true; }
                else if (kw == "preserve-breaks") { wsc = GRAVITY_WS_COLLAPSE_PRESERVE_BREAKS; valid_wsc = true; }
                else if (kw == "preserve-spaces") { wsc = GRAVITY_WS_COLLAPSE_PRESERVE_SPACES; valid_wsc = true; }
                else if (kw == "break-spaces") { wsc = GRAVITY_WS_COLLAPSE_BREAK_SPACES; valid_wsc = true; }
            }
            if (valid_wsc) {
                ext.white_space_collapse = wsc;
                const bool cur_nw = (style.white_space == GRAVITY_WHITE_SPACE_NOWRAP ||
                                     style.white_space == GRAVITY_WHITE_SPACE_PRE);
                if (wsc == GRAVITY_WS_COLLAPSE_PRESERVE || wsc == GRAVITY_WS_COLLAPSE_PRESERVE_SPACES ||
                    wsc == GRAVITY_WS_COLLAPSE_BREAK_SPACES) {
                    style.white_space = cur_nw ? GRAVITY_WHITE_SPACE_PRE : GRAVITY_WHITE_SPACE_PRE_WRAP;
                } else if (wsc == GRAVITY_WS_COLLAPSE_PRESERVE_BREAKS) {
                    style.white_space = cur_nw ? GRAVITY_WHITE_SPACE_NOWRAP : GRAVITY_WHITE_SPACE_PRE_LINE;
                } else {
                    style.white_space = cur_nw ? GRAVITY_WHITE_SPACE_NOWRAP : GRAVITY_WHITE_SPACE_NORMAL;
                }
            }
        }
    }
    {
        auto it = prop_map.find("word-break");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("word-break", true, w);
        if (mode == 1) {
            ext.word_break = parent_ext.word_break;
            ext.word_break_break_all = parent_ext.word_break_break_all;
        } else if (mode == 2) {
            ext.word_break = initial_ext.word_break;
            ext.word_break_break_all = initial_ext.word_break_break_all;
        } else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "break-all") {
                ext.word_break = GRAVITY_WORD_BREAK_BREAK_ALL;
                ext.word_break_break_all = true;
            } else if (kw == "keep-all") {
                ext.word_break = GRAVITY_WORD_BREAK_KEEP_ALL;
                ext.word_break_break_all = false;
            } else if (kw == "break-word") {
                ext.word_break = GRAVITY_WORD_BREAK_BREAK_WORD;
                ext.word_break_break_all = false;
            } else if (kw == "normal") {
                ext.word_break = GRAVITY_WORD_BREAK_NORMAL;
                ext.word_break_break_all = false;
            } else {
                ext.word_break = parent_ext.word_break;
                ext.word_break_break_all = parent_ext.word_break_break_all;
            }
        }
    }
    {
        auto it = prop_map.find("overflow-wrap");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("overflow-wrap", true, w);
        if (mode == 1) ext.overflow_wrap = parent_ext.overflow_wrap;
        else if (mode == 2) ext.overflow_wrap = initial_ext.overflow_wrap;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "normal") ext.overflow_wrap = GRAVITY_OVERFLOW_WRAP_NORMAL;
            else if (kw == "break-word") ext.overflow_wrap = GRAVITY_OVERFLOW_WRAP_BREAK_WORD;
            else if (kw == "anywhere") ext.overflow_wrap = GRAVITY_OVERFLOW_WRAP_ANYWHERE;
            else ext.overflow_wrap = parent_ext.overflow_wrap;
        }
    }
    {
        auto it = prop_map.find("hyphens");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("hyphens", true, w);
        if (mode == 1) ext.hyphens = parent_ext.hyphens;
        else if (mode == 2) ext.hyphens = initial_ext.hyphens;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "none") ext.hyphens = GRAVITY_HYPHENS_NONE;
            else if (kw == "manual") ext.hyphens = GRAVITY_HYPHENS_MANUAL;
            else if (kw == "auto") ext.hyphens = GRAVITY_HYPHENS_AUTO;
            else ext.hyphens = parent_ext.hyphens;
        }
    }
    {
        auto it = prop_map.find("hanging-punctuation");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("hanging-punctuation", true, w);
        if (mode == 1) {
            ext.hanging_punctuation_flags = parent_ext.hanging_punctuation_flags;
        } else if (mode == 2) {
            ext.hanging_punctuation_flags = initial_ext.hanging_punctuation_flags;
        } else {
            const auto parts = split_tokens_by_space(w->tokens);
            uint8_t hp_flags = GRAVITY_HANGING_PUNCT_NONE;
            bool hp_ok = !parts.empty();
            if (parts.size() == 1U && ident_lower(parts[0]) == "none") {
                hp_flags = GRAVITY_HANGING_PUNCT_NONE;
            } else {
                for (const auto& pt : parts) {
                    const std::string kw = ident_lower(pt);
                    if (kw == "first" && (hp_flags & GRAVITY_HANGING_PUNCT_FIRST) == 0U) {
                        hp_flags = static_cast<uint8_t>(hp_flags | GRAVITY_HANGING_PUNCT_FIRST);
                    } else if (kw == "last" && (hp_flags & GRAVITY_HANGING_PUNCT_LAST) == 0U) {
                        hp_flags = static_cast<uint8_t>(hp_flags | GRAVITY_HANGING_PUNCT_LAST);
                    } else if (kw == "allow-end" &&
                               (hp_flags & (GRAVITY_HANGING_PUNCT_ALLOW_END | GRAVITY_HANGING_PUNCT_FORCE_END)) == 0U) {
                        hp_flags = static_cast<uint8_t>(hp_flags | GRAVITY_HANGING_PUNCT_ALLOW_END);
                    } else if (kw == "force-end" &&
                               (hp_flags & (GRAVITY_HANGING_PUNCT_ALLOW_END | GRAVITY_HANGING_PUNCT_FORCE_END)) == 0U) {
                        hp_flags = static_cast<uint8_t>(hp_flags | GRAVITY_HANGING_PUNCT_FORCE_END);
                    } else {
                        hp_ok = false;
                        break;
                    }
                }
            }
            ext.hanging_punctuation_flags = hp_ok ? hp_flags : parent_ext.hanging_punctuation_flags;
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
        if (mode == 1) {
            ext.text_wrap = ws_set_nowrap ? GRAVITY_TEXT_WRAP_NOWRAP
                                          : (ws_set_wrap ? GRAVITY_TEXT_WRAP_WRAP : parent_ext.text_wrap);
        } else if (mode == 2) {
            ext.text_wrap = initial_ext.text_wrap;
        } else {
            const auto parts = split_tokens_by_space(w->tokens);
            GravityCssTextWrap tw = parent_ext.text_wrap;
            bool parsed_tw = false;
            bool saw_nw = false;
            for (const auto& pt : parts) {
                const std::string kw = ident_lower(pt);
                if (kw == "nowrap") { tw = GRAVITY_TEXT_WRAP_NOWRAP; saw_nw = true; parsed_tw = true; }
                else if (kw == "wrap") { if (!saw_nw && !parsed_tw) tw = GRAVITY_TEXT_WRAP_WRAP; parsed_tw = true; }
                else if (kw == "balance") { if (!saw_nw) tw = GRAVITY_TEXT_WRAP_BALANCE; parsed_tw = true; }
                else if (kw == "pretty") { if (!saw_nw) tw = GRAVITY_TEXT_WRAP_PRETTY; parsed_tw = true; }
                else if (kw == "stable") { if (!saw_nw) tw = GRAVITY_TEXT_WRAP_STABLE; parsed_tw = true; }
                else if (kw == "auto") { if (!saw_nw && !parsed_tw) tw = GRAVITY_TEXT_WRAP_WRAP; parsed_tw = true; }
            }
            if (parsed_tw) ext.text_wrap = tw;
        }
    }
    if (auto it = prop_map.find("text-wrap-style"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("text-wrap-style", true, w);
        const bool is_nw = (ext.text_wrap == GRAVITY_TEXT_WRAP_NOWRAP);
        if (!is_nw) {
            if (mode == 1) {
                if (parent_ext.text_wrap != GRAVITY_TEXT_WRAP_NOWRAP) ext.text_wrap = parent_ext.text_wrap;
            } else if (mode == 2) {
                ext.text_wrap = GRAVITY_TEXT_WRAP_WRAP;
            } else if (w != nullptr) {
                const std::string kw = ident_lower(w->tokens);
                if (kw == "balance") ext.text_wrap = GRAVITY_TEXT_WRAP_BALANCE;
                else if (kw == "pretty") ext.text_wrap = GRAVITY_TEXT_WRAP_PRETTY;
                else if (kw == "stable") ext.text_wrap = GRAVITY_TEXT_WRAP_STABLE;
                else if (kw == "auto") ext.text_wrap = GRAVITY_TEXT_WRAP_WRAP;
            }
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
            /* Copy before inserting into prop_map so a rehash cannot invalidate `it`. */
            const std::vector<CandidateDecl> src = it->second;
            std::string phys(prefix);
            if (prefix[0] != '\0') phys.push_back('-');
            phys.append(side);
            phys.append(suffix);
            auto& dst = prop_map[phys];
            for (const CandidateDecl& cd : src) dst.push_back(cd);
        };
        /* HTML §15.3.2: UA stylesheet default vertical block margins on flow elements (not <body>)
         * are logical margin-block-start/end and follow writing-mode block axis. */
        if (is_vert && ctx.doc != nullptr && node != GRAVITY_NODE_INVALID &&
            gravity_dom_node_local_name(ctx.doc, node) != GRAVITY_ATOM_BODY) {
            auto has_ua_tier = [&](const char* prop) noexcept -> bool {
                const auto it = prop_map.find(prop);
                if (it == prop_map.end()) return false;
                for (const CandidateDecl& cd : it->second) {
                    if (cd.key.tier == 0U) return true;
                }
                return false;
            };
            if (!has_ua_tier("margin-left") && !has_ua_tier("margin-right")) {
                auto move_ua_margin = [&](const char* src_prop, const char* dst_side) {
                    auto it = prop_map.find(src_prop);
                    if (it == prop_map.end()) return;
                    /* Move source candidates out and erase by key before mutating prop_map. */
                    std::vector<CandidateDecl> src = std::move(it->second);
                    prop_map.erase(src_prop);
                    std::vector<CandidateDecl> kept;
                    const std::string dst_prop = std::string("margin-") + dst_side;
                    for (CandidateDecl& cd : src) {
                        if (cd.key.tier == 0U) {
                            prop_map[dst_prop].push_back(std::move(cd));
                        } else {
                            kept.push_back(std::move(cd));
                        }
                    }
                    if (!kept.empty()) {
                        prop_map[src_prop] = std::move(kept);
                    }
                };
                move_ua_margin("margin-top", p_bs);
                move_ua_margin("margin-bottom", p_be);
            }
        }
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
        map_logical_edge("scroll-margin-inline-start", "scroll-margin", p_is, "");
        map_logical_edge("scroll-margin-inline-end", "scroll-margin", p_ie, "");
        map_logical_edge("scroll-margin-block-start", "scroll-margin", p_bs, "");
        map_logical_edge("scroll-margin-block-end", "scroll-margin", p_be, "");
        map_logical_edge("scroll-padding-inline-start", "scroll-padding", p_is, "");
        map_logical_edge("scroll-padding-inline-end", "scroll-padding", p_ie, "");
        map_logical_edge("scroll-padding-block-start", "scroll-padding", p_bs, "");
        map_logical_edge("scroll-padding-block-end", "scroll-padding", p_be, "");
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
        map_logical_edge("overflow-inline", "overflow", is_vert ? "y" : "x", "");
        map_logical_edge("overflow-block", "overflow", is_vert ? "x" : "y", "");
        map_logical_edge("contain-intrinsic-inline-size", "contain-intrinsic", is_vert ? "height" : "width", "");
        map_logical_edge("contain-intrinsic-block-size", "contain-intrinsic", is_vert ? "width" : "height", "");

        /* CSS Logical Properties 1 §4.5: logical border radii map to physical corners, swapping
         * the two axis radii in vertical writing modes (inline-axis first -> horizontal first). */
        auto map_logical_corner_radius = [&](const char* logical_prop,
                                             const char* blk_side,
                                             const char* inl_side) {
            auto it = prop_map.find(logical_prop);
            if (it == prop_map.end()) return;
            /* Copy before inserting into prop_map so a rehash cannot invalidate `it`. */
            const std::vector<CandidateDecl> src = it->second;
            const char* vert_side = is_vert ? inl_side : blk_side;
            const char* horiz_side = is_vert ? blk_side : inl_side;
            std::string phys("border-");
            phys.append(vert_side);
            phys.push_back('-');
            phys.append(horiz_side);
            phys.append("-radius");
            auto& dst = prop_map[phys];
            for (const CandidateDecl& cd : src) {
                CandidateDecl mapped = cd;
                if (is_vert) {
                    const auto rparts = split_tokens_by_space(cd.tokens);
                    if (rparts.size() == 2U) {
                        mapped.tokens.clear();
                        mapped.tokens.insert(mapped.tokens.end(), rparts[1].begin(), rparts[1].end());
                        mapped.tokens.push_back(Token{TokenKind::Whitespace, " ", {}, 0.0, false, false, '\0'});
                        mapped.tokens.insert(mapped.tokens.end(), rparts[0].begin(), rparts[0].end());
                    }
                }
                dst.push_back(std::move(mapped));
            }
        };
        map_logical_corner_radius("border-start-start-radius", p_bs, p_is);
        map_logical_corner_radius("border-start-end-radius", p_bs, p_ie);
        map_logical_corner_radius("border-end-start-radius", p_be, p_is);
        map_logical_corner_radius("border-end-end-radius", p_be, p_ie);

        /* CSS Logical Properties 1 §4.1: float & clear logical keywords resolve against the
         * containing block's direction (inline-start/inline-end -> line-left/line-right). */
        GravityCssDirection cb_dir = parent_style.direction;
        if (ctx.doc != nullptr && out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
            for (GravityNodeId anc = gravity_dom_node_parent(ctx.doc, node);
                 anc != GRAVITY_NODE_INVALID;
                 anc = gravity_dom_node_parent(ctx.doc, anc)) {
                if (anc < out_tree->styles.size()) {
                    const GravityComputedStyle& ast = out_tree->styles[anc];
                    if (ast.display != GRAVITY_DISPLAY_INLINE && ast.display != GRAVITY_DISPLAY_CONTENTS) {
                        cb_dir = ast.direction;
                        break;
                    }
                }
            }
        }
        const bool cb_is_rtl = (cb_dir == GRAVITY_DIRECTION_RTL);
        auto rewrite_logical_float_clear = [&](const char* prop_name) {
            auto it = prop_map.find(prop_name);
            if (it == prop_map.end()) return;
            for (CandidateDecl& cd : it->second) {
                const std::string kw = ident_lower(cd.tokens);
                if (kw == "inline-start") {
                    cd.tokens = make_ident_toks(cb_is_rtl ? "right" : "left");
                } else if (kw == "inline-end") {
                    cd.tokens = make_ident_toks(cb_is_rtl ? "left" : "right");
                }
            }
        };
        rewrite_logical_float_clear("float");
        rewrite_logical_float_clear("clear");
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

    if (auto it = prop_map.find("column-count"); it != prop_map.end() && !it->second.empty()) {
        (void)select_winning_candidate(it->second);
        for (const CandidateDecl& cand : it->second) {
            const int mode = eval_keyword("column-count", false, &cand);
            if (mode == 1) {
                ext.column_count = parent_ext.column_count;
                break;
            }
            if (mode == 2 || is_keyword_token(cand.tokens, "auto")) {
                ext.column_count = 0U;
                break;
            }
            const auto tr = trim_ws_token_edges(cand.tokens);
            if (tr.size() == 1U && tr[0].kind == TokenKind::Number && !tr[0].number_is_int) {
                continue;
            }
            int32_t cc = 0;
            const GravityCssCalcContext cand_ctx = ctx_for_cand(&cand);
            if (parse_int_ctx(cand.tokens, cc, &cand_ctx) && cc >= 1) {
                ext.column_count = static_cast<uint32_t>(
                    std::min(cc, static_cast<int32_t>(GRAVITY_LAYOUT_MAX_COLUMNS)));
                break;
            }
        }
    }
    /* CSS Multicol 1 §4.1: strip literal negative column-gap declarations from prop_map before
     * Phase 9's apply_gap_len runs so prior valid cascade candidates win instead of clamping an
     * invalid negative literal to 0 (while preserving calc() for CSS Values 4 clamping). */
    if (auto it = prop_map.find("column-gap"); it != prop_map.end() && !it->second.empty()) {
        std::erase_if(it->second, [&](const CandidateDecl& cand) {
            const auto tr = trim_ws_token_edges(cand.tokens);
            return tr.size() == 1U &&
                   (tr[0].kind == TokenKind::Dimension || tr[0].kind == TokenKind::Percentage ||
                    tr[0].kind == TokenKind::Number) &&
                   tr[0].number_value < 0.0;
        });
        if (it->second.empty()) {
            prop_map.erase(it);
        }
    }
    if (auto it = prop_map.find("column-width"); it != prop_map.end() && !it->second.empty()) {
        (void)select_winning_candidate(it->second);
        for (const CandidateDecl& cand : it->second) {
            const int mode = eval_keyword("column-width", false, &cand);
            if (mode == 1) {
                ext.column_width = parent_ext.column_width;
                break;
            }
            if (mode == 2 || is_keyword_token(cand.tokens, "auto")) {
                ext.column_width = initial_ext.column_width;
                break;
            }
            GravityCssLength len{};
            const GravityCssCalcContext cand_ctx = ctx_for_cand(&cand);
            if (parse_length_from_tokens(cand.tokens, cand_ctx, false, len, &font_metric_hint) &&
                len.unit == GRAVITY_LEN_PX && (len.value >= 0.0F || token_slice_is_calc(cand.tokens))) {
                len.value = std::max(0.0F, len.value);
                ext.column_width = len;
                break;
            }
        }
    }
    if (auto it = prop_map.find("column-fill"); it != prop_map.end() && !it->second.empty()) {
        (void)select_winning_candidate(it->second);
        for (const CandidateDecl& cand : it->second) {
            const int mode = eval_keyword("column-fill", false, &cand);
            if (mode == 1) { ext.column_fill_auto = parent_ext.column_fill_auto; break; }
            if (mode == 2) { ext.column_fill_auto = initial_ext.column_fill_auto; break; }
            const std::string kw = ident_lower(cand.tokens);
            if (kw == "auto") { ext.column_fill_auto = true; break; }
            if (kw == "balance" || kw == "balance-all") { ext.column_fill_auto = false; break; }
        }
    }
    if (auto it = prop_map.find("column-span"); it != prop_map.end() && !it->second.empty()) {
        (void)select_winning_candidate(it->second);
        for (const CandidateDecl& cand : it->second) {
            const int mode = eval_keyword("column-span", false, &cand);
            if (mode == 1) { ext.column_span_all = parent_ext.column_span_all; break; }
            if (mode == 2) { ext.column_span_all = initial_ext.column_span_all; break; }
            const std::string kw = ident_lower(cand.tokens);
            if (kw == "all") { ext.column_span_all = true; break; }
            if (kw == "none") { ext.column_span_all = false; break; }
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
    if (auto it = prop_map.find("column-rule-style"); it != prop_map.end() && !it->second.empty()) {
        (void)select_winning_candidate(it->second);
        for (const CandidateDecl& cand : it->second) {
            const int mode = eval_keyword("column-rule-style", false, &cand);
            if (mode == 1) { ext.column_rule_style = parent_ext.column_rule_style; break; }
            if (mode == 2) { ext.column_rule_style = initial_ext.column_rule_style; break; }
            const std::string kw = ident_lower(cand.tokens);
            if (kw == "none" || kw == "hidden" || kw == "dotted" || kw == "dashed" ||
                kw == "solid" || kw == "double" || kw == "groove" || kw == "ridge" ||
                kw == "inset" || kw == "outset") {
                ext.column_rule_style = parse_border_style_kw(kw);
                break;
            }
        }
    }
    if (auto it = prop_map.find("column-rule-width"); it != prop_map.end() && !it->second.empty()) {
        (void)select_winning_candidate(it->second);
        for (const CandidateDecl& cand : it->second) {
            const int mode = eval_keyword("column-rule-width", false, &cand);
            if (mode == 1) { ext.column_rule_width_px = parent_ext.column_rule_width_px; break; }
            if (mode == 2) {
                ext.column_rule_width_px = static_cast<float>(GRAVITY_CSS_BORDER_MEDIUM_PX);
                break;
            }
            if (is_keyword_token(cand.tokens, "thin")) {
                ext.column_rule_width_px = static_cast<float>(GRAVITY_CSS_BORDER_THIN_PX);
                break;
            }
            if (is_keyword_token(cand.tokens, "medium")) {
                ext.column_rule_width_px = static_cast<float>(GRAVITY_CSS_BORDER_MEDIUM_PX);
                break;
            }
            if (is_keyword_token(cand.tokens, "thick")) {
                ext.column_rule_width_px = static_cast<float>(GRAVITY_CSS_BORDER_THICK_PX);
                break;
            }
            GravityCssLength len{};
            const GravityCssCalcContext cand_ctx = ctx_for_cand(&cand);
            if (parse_length_from_tokens(cand.tokens, cand_ctx, false, len, &font_metric_hint) &&
                len.unit == GRAVITY_LEN_PX && (len.value >= 0.0F || token_slice_is_calc(cand.tokens))) {
                ext.column_rule_width_px = std::max(0.0F, len.value);
                break;
            }
        }
    }
    if (auto it = prop_map.find("column-rule-color"); it != prop_map.end() && !it->second.empty()) {
        (void)select_winning_candidate(it->second);
        bool set_crc = false;
        for (const CandidateDecl& cand : it->second) {
            const int mode = eval_keyword("column-rule-color", false, &cand);
            if (mode == 1) { ext.column_rule_color = parent_ext.column_rule_color; set_crc = true; break; }
            if (mode == 2) { ext.column_rule_color = style.color; set_crc = true; break; }
            GravityCssColor c = style.color;
            if (parse_color_with_scheme(cand.tokens, style.color, elem_prefers_dark, c)) {
                ext.column_rule_color = c;
                set_crc = true;
                break;
            }
        }
        if (!set_crc) ext.column_rule_color = style.color;
    } else {
        ext.column_rule_color = style.color;
    }

    {
        auto it = prop_map.find("tab-size");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("tab-size", true, w);
        if (mode == 1) {
            if (parent_extra_vals.has_tab_size) {
                extra_vals.has_tab_size = true;
                extra_vals.tab_size_is_len = parent_extra_vals.tab_size_is_len;
                extra_vals.tab_size_val = parent_extra_vals.tab_size_val;
            } else if (parent_ext.has_tab_size) {
                extra_vals.has_tab_size = true;
                extra_vals.tab_size_is_len = parent_ext.tab_size_is_px;
                extra_vals.tab_size_val = parent_ext.tab_size_value;
            } else {
                extra_vals.has_tab_size = false;
                extra_vals.tab_size_is_len = false;
                extra_vals.tab_size_val = static_cast<float>(GRAVITY_CSS_TAB_SIZE_DEFAULT);
            }
        } else if (mode == 2) {
            extra_vals.has_tab_size = false;
            extra_vals.tab_size_is_len = false;
            extra_vals.tab_size_val = static_cast<float>(GRAVITY_CSS_TAB_SIZE_DEFAULT);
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
            } else {
                extra_vals.has_tab_size = parent_extra_vals.has_tab_size;
                extra_vals.tab_size_is_len = parent_extra_vals.tab_size_is_len;
                extra_vals.tab_size_val = parent_extra_vals.tab_size_val;
            }
        }
        ext.has_tab_size = extra_vals.has_tab_size;
        ext.tab_size_is_px = extra_vals.tab_size_is_len;
        ext.tab_size_value = extra_vals.has_tab_size
                                 ? extra_vals.tab_size_val
                                 : static_cast<float>(GRAVITY_CSS_TAB_SIZE_DEFAULT);
    }
    /* CSS Text Decoration 3 §4: text-shadow is an inherited property (including onto ::marker). */
    if (prop_map.find("text-shadow") == prop_map.end() &&
        !ext.text_shadow.has_shadow && parent_ext.text_shadow.has_shadow) {
        ext.text_shadow = parent_ext.text_shadow;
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
    /* CSS Overflow 3 §3.1: `visible` and `clip` may combine freely without promotion; a
     * scroll-container axis (`hidden`, `scroll`, `auto`) promotes a sibling `visible` axis to
     * `auto` while preserving an explicit `clip` axis. */
    auto is_scroll_ov = [](GravityCssOverflow ov) noexcept -> bool {
        return ov == GRAVITY_OVERFLOW_HIDDEN || ov == GRAVITY_OVERFLOW_SCROLL ||
               ov == GRAVITY_OVERFLOW_AUTO;
    };
    if (style.overflow_x == GRAVITY_OVERFLOW_VISIBLE && is_scroll_ov(style.overflow_y)) {
        style.overflow_x = GRAVITY_OVERFLOW_AUTO;
        ext.overflow_x = GRAVITY_OVERFLOW_AUTO;
    } else if (style.overflow_y == GRAVITY_OVERFLOW_VISIBLE && is_scroll_ov(style.overflow_x)) {
        style.overflow_y = GRAVITY_OVERFLOW_AUTO;
        ext.overflow_y = GRAVITY_OVERFLOW_AUTO;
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
    if (auto it = prop_map.find("overflow-clip-margin"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("overflow-clip-margin", false, w);
        if (mode == 1) {
            ext.has_overflow_clip_margin = parent_ext.has_overflow_clip_margin;
            ext.overflow_clip_margin_px = parent_ext.overflow_clip_margin_px;
            ext.overflow_clip_margin_box = parent_ext.overflow_clip_margin_box;
        } else if (mode == 2 || w == nullptr) {
            ext.has_overflow_clip_margin = false;
            ext.overflow_clip_margin_px = 0.0F;
            ext.overflow_clip_margin_box = GRAVITY_BOX_AREA_PADDING_BOX;
        } else {
            const auto parts = split_tokens_by_space(w->tokens);
            bool saw_box = false;
            bool saw_len = false;
            bool valid_ocm = !parts.empty() && parts.size() <= 2U;
            GravityCssBoxArea box_area = GRAVITY_BOX_AREA_PADDING_BOX;
            float margin_px = 0.0F;
            for (const auto& pt : parts) {
                if (pt.size() == 1U && pt[0].kind == TokenKind::Ident && !saw_box) {
                    const std::string kw = ascii_lower(pt[0].text);
                    if (kw == "content-box") { box_area = GRAVITY_BOX_AREA_CONTENT_BOX; saw_box = true; continue; }
                    if (kw == "padding-box") { box_area = GRAVITY_BOX_AREA_PADDING_BOX; saw_box = true; continue; }
                    if (kw == "border-box") { box_area = GRAVITY_BOX_AREA_BORDER_BOX; saw_box = true; continue; }
                }
                GravityCssLength len{};
                if (!saw_len &&
                    parse_length_from_tokens(pt, elem_ctx, false, len, &font_metric_hint) &&
                    len.unit == GRAVITY_LEN_PX && len.value >= 0.0F) {
                    margin_px = clamp_css_float(len.value, true);
                    saw_len = true;
                    continue;
                }
                valid_ocm = false;
                break;
            }
            if (valid_ocm) {
                ext.has_overflow_clip_margin = true;
                ext.overflow_clip_margin_px = margin_px;
                ext.overflow_clip_margin_box = box_area;
            }
        }
    }
    if (auto it = prop_map.find("text-overflow"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("text-overflow", false, w);
        if (mode == 1) {
            ext.text_overflow = parent_ext.text_overflow;
            if (auto pit = parent_extra_vals.extra_ser_props.find("text-overflow-str");
                pit != parent_extra_vals.extra_ser_props.end()) {
                extra_vals.extra_ser_props["text-overflow-str"] = pit->second;
            }
        } else if (mode == 2 || w == nullptr) {
            ext.text_overflow = GRAVITY_TEXT_OVERFLOW_CLIP;
            extra_vals.extra_ser_props.erase("text-overflow-str");
        } else {
            /* CSS Overflow 3/4 §5.1: text-overflow accepts 1 or 2 values of clip | ellipsis | <string>. */
            const auto parts = split_tokens_by_space(w->tokens);
            auto valid_to_part = [](const std::vector<Token>& pt) -> bool {
                if (pt.size() != 1U) return false;
                if (pt[0].kind == TokenKind::String) return true;
                if (pt[0].kind == TokenKind::Ident) {
                    const std::string kw = ascii_lower(pt[0].text);
                    return kw == "clip" || kw == "ellipsis";
                }
                return false;
            };
            if (!parts.empty() && parts.size() <= 2U && valid_to_part(parts[0]) &&
                (parts.size() == 1U || valid_to_part(parts[1]))) {
                const auto& end_pt = (parts.size() == 2U) ? parts[1] : parts[0];
                if (end_pt[0].kind == TokenKind::String) {
                    ext.text_overflow = GRAVITY_TEXT_OVERFLOW_ELLIPSIS;
                    extra_vals.extra_ser_props["text-overflow-str"] = end_pt[0].text;
                } else {
                    const std::string kw = ascii_lower(end_pt[0].text);
                    extra_vals.extra_ser_props.erase("text-overflow-str");
                    if (kw == "ellipsis") ext.text_overflow = GRAVITY_TEXT_OVERFLOW_ELLIPSIS;
                    else ext.text_overflow = GRAVITY_TEXT_OVERFLOW_CLIP;
                }
            }
        }
    }
    {
        auto it = prop_map.find("list-style-type");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("list-style-type", true, w);
        if (mode == 1) {
            ext.list_style_type = parent_ext.list_style_type;
            if (auto pit = parent_extra_vals.extra_ser_props.find("list-style-type-str");
                pit != parent_extra_vals.extra_ser_props.end()) {
                extra_vals.extra_ser_props["list-style-type-str"] = pit->second;
            } else {
                extra_vals.extra_ser_props.erase("list-style-type-str");
            }
        } else if (mode == 2) {
            ext.list_style_type = initial_ext.list_style_type;
            extra_vals.extra_ser_props.erase("list-style-type-str");
        } else {
            const auto parts = split_tokens_by_space(w->tokens);
            if (parts.size() == 1U && parts[0].size() == 1U && parts[0][0].kind == TokenKind::String) {
                /* CSS Lists 3 §4.1: string <list-style-type> value overrides counter formatting. */
                ext.list_style_type = GRAVITY_LIST_DECIMAL;
                extra_vals.extra_ser_props["list-style-type-str"] = parts[0][0].text;
            } else {
                const std::string lw = ident_lower(w->tokens);
                bool matched_kw = true;
                if (lw == "none") ext.list_style_type = GRAVITY_LIST_NONE;
                else if (lw == "disc") ext.list_style_type = GRAVITY_LIST_DISC;
                else if (lw == "circle") ext.list_style_type = GRAVITY_LIST_CIRCLE;
                else if (lw == "square") ext.list_style_type = GRAVITY_LIST_SQUARE;
                else if (lw == "decimal") ext.list_style_type = GRAVITY_LIST_DECIMAL;
                else if (lw == "lower-alpha" || lw == "lower-latin") ext.list_style_type = GRAVITY_LIST_LOWER_ALPHA;
                else if (lw == "upper-alpha" || lw == "upper-latin") ext.list_style_type = GRAVITY_LIST_UPPER_ALPHA;
                else if (lw == "lower-roman") ext.list_style_type = GRAVITY_LIST_LOWER_ROMAN;
                else if (lw == "upper-roman") ext.list_style_type = GRAVITY_LIST_UPPER_ROMAN;
                else matched_kw = false;
                if (matched_kw) extra_vals.extra_ser_props.erase("list-style-type-str");
            }
        }
    }
    if (auto cit = prop_map.find("content"); cit != prop_map.end()) {
        const CandidateDecl* cw = select_winning_candidate(cit->second);
        if (cw != nullptr && !cw->tokens.empty()) {
            const std::string clw = ident_lower(cw->tokens);
            if (clw == "none") {
                extra_vals.extra_ser_props["pseudo-content-mode"] = "none";
            } else if (clw == "normal" || clw == "initial" || clw == "unset") {
                extra_vals.extra_ser_props["pseudo-content-mode"] = "normal";
            } else {
                extra_vals.extra_ser_props["pseudo-content-mode"] = "explicit";
                /* Record built-in list-item counter/counters occurrence for layout-time substitution. */
                size_t prefix_lit_bytes = 0U;
                bool saw_other_fn = false;
                for (size_t ti = 0U; ti < cw->tokens.size(); ++ti) {
                    const Token& tk = cw->tokens[ti];
                    if (tk.kind == TokenKind::String) {
                        if (!saw_other_fn) prefix_lit_bytes += tk.text.size();
                        continue;
                    }
                    if (tk.kind == TokenKind::Url) {
                        extra_vals.extra_ser_props["pseudo-content-url"] = "1";
                        continue;
                    }
                    if (tk.kind == TokenKind::Function) {
                        const std::string fn = ascii_lower(tk.text);
                        size_t close_idx = ti + 1U;
                        size_t pd = 1U;
                        while (close_idx < cw->tokens.size() && pd > 0U) {
                            if (cw->tokens[close_idx].kind == TokenKind::Function ||
                                cw->tokens[close_idx].kind == TokenKind::LeftParen) {
                                ++pd;
                            } else if (cw->tokens[close_idx].kind == TokenKind::RightParen) {
                                --pd;
                                if (pd == 0U) break;
                            }
                            ++close_idx;
                        }
                        if (fn == "url") {
                            extra_vals.extra_ser_props["pseudo-content-url"] = "1";
                        } else if ((fn == "counter" || fn == "counters") && close_idx < cw->tokens.size()) {
                            std::vector<Token> arg_toks(
                                cw->tokens.begin() + static_cast<ptrdiff_t>(ti + 1U),
                                cw->tokens.begin() + static_cast<ptrdiff_t>(close_idx));
                            const auto cargs = split_tokens_by_comma(arg_toks);
                            std::string cname;
                            if (!cargs.empty()) cname = ident_lower(cargs[0]);
                            if (cname == "list-item" && !saw_other_fn &&
                                extra_vals.extra_ser_props.find("marker-li-spec") ==
                                    extra_vals.extra_ser_props.end()) {
                                std::string sep;
                                std::string style_kw = "decimal";
                                if (fn == "counters") {
                                    if (cargs.size() >= 2U) {
                                        for (const Token& st : cargs[1]) {
                                            if (st.kind == TokenKind::String) { sep = st.text; break; }
                                        }
                                    }
                                    static constexpr size_t kCountersStyleArgCount = 3U;
                                    if (cargs.size() >= kCountersStyleArgCount) {
                                        const std::string sk = ident_lower(cargs[2]);
                                        if (!sk.empty()) style_kw = sk;
                                    }
                                } else if (cargs.size() >= 2U) {
                                    const std::string sk = ident_lower(cargs[1]);
                                    if (!sk.empty()) style_kw = sk;
                                }
                                std::string spec;
                                spec.push_back(fn == "counters" ? 'S' : 'C');
                                spec.push_back('|');
                                spec.append(std::to_string(prefix_lit_bytes));
                                spec.push_back('|');
                                spec.append(style_kw);
                                spec.push_back('|');
                                spec.append(sep);
                                extra_vals.extra_ser_props["marker-li-spec"] = std::move(spec);
                            } else if (saw_other_fn && cname != "list-item" && cargs.size() >= 2U &&
                                       ident_lower(cargs[1]) == "decimal-leading-zero") {
                                if (auto sit = extra_vals.extra_ser_props.find("marker-li-spec");
                                    sit != extra_vals.extra_ser_props.end()) {
                                    sit->second.append("|dlz");
                                }
                            }
                            saw_other_fn = true;
                        }
                        if (close_idx < cw->tokens.size()) ti = close_idx;
                    }
                }
            }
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
        ext.text_indent_hanging = parent_ext.text_indent_hanging;
        ext.text_indent_each_line = parent_ext.text_indent_each_line;
        for (const CandidateDecl& cand : it->second) {
            const int cm = eval_keyword("text-indent", true, &cand);
            if (cm == 1) {
                ext.text_indent = parent_ext.text_indent;
                ext.text_indent_hanging = parent_ext.text_indent_hanging;
                ext.text_indent_each_line = parent_ext.text_indent_each_line;
                break;
            }
            if (cm == 2) {
                ext.text_indent = initial_ext.text_indent;
                ext.text_indent_hanging = false;
                ext.text_indent_each_line = false;
                extra_vals.extra_ser_props.erase("text-indent");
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
                    ext.text_indent_hanging = ti_hanging;
                    ext.text_indent_each_line = ti_each_line;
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
        ext.text_indent_hanging = parent_ext.text_indent_hanging;
        ext.text_indent_each_line = parent_ext.text_indent_each_line;
    }

    if (auto it = prop_map.find("unicode-bidi"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("unicode-bidi", false, w);
        if (mode == 1) {
            ext.unicode_bidi_override = parent_ext.unicode_bidi_override;
            if (auto pit = parent_extra_vals.extra_ser_props.find("unicode-bidi");
                pit != parent_extra_vals.extra_ser_props.end()) {
                extra_vals.extra_ser_props["unicode-bidi"] = pit->second;
            }
        } else if (mode == 2) {
            ext.unicode_bidi_override =
                (parent_style.display == GRAVITY_DISPLAY_INLINE && parent_ext.unicode_bidi_override);
            extra_vals.extra_ser_props.erase("unicode-bidi");
        } else {
            extra_vals.extra_ser_props["explicit-ub"] = "1";
            const std::string lw = ident_lower(w->tokens);
            ext.unicode_bidi_override = (lw == "bidi-override" || lw == "isolate-override");
            if (lw == "plaintext") {
                extra_vals.extra_ser_props["unicode-bidi"] = "plaintext";
            } else if (lw == "normal" || lw == "embed" || lw == "isolate" ||
                       lw == "bidi-override" || lw == "isolate-override") {
                extra_vals.extra_ser_props.erase("unicode-bidi");
            }
        }
    } else if (parent_style.display == GRAVITY_DISPLAY_INLINE && parent_ext.unicode_bidi_override) {
        ext.unicode_bidi_override = true;
    }

    /* CSS Overflow 4 §5.2: legacy block-overflow alias maps to inherited block-ellipsis */
    if (auto it = prop_map.find("block-overflow"); it != prop_map.end() && !it->second.empty()) {
        (void)select_winning_candidate(it->second);
        for (const CandidateDecl& cand : it->second) {
            const int mode = eval_keyword("block-overflow", true, &cand);
            if (mode == 1) break;
            if (mode == 2) { extra_vals.extra_inh_props.erase("block-ellipsis"); break; }
            const std::string kw = ident_lower(cand.tokens);
            if (kw == "no-ellipsis" || kw == "clip") {
                extra_vals.extra_inh_props["block-ellipsis"] = "none";
                break;
            }
            if (kw == "ellipsis") {
                extra_vals.extra_inh_props["block-ellipsis"] = "auto";
                break;
            }
            if (cand.tokens.size() == 1U && cand.tokens[0].kind == TokenKind::String) {
                extra_vals.extra_inh_props["block-ellipsis"] = "\"" + cand.tokens[0].text + "\"";
                break;
            }
        }
    }
    /* CSS Overflow 4 §5.1: continue (non-inherited) */
    if (auto it = prop_map.find("continue"); it != prop_map.end() && !it->second.empty()) {
        (void)select_winning_candidate(it->second);
        for (const CandidateDecl& cand : it->second) {
            const int mode = eval_keyword("continue", false, &cand);
            if (mode == 1) {
                if (auto pit = parent_extra_vals.extra_ser_props.find("continue");
                    pit != parent_extra_vals.extra_ser_props.end()) {
                    extra_vals.extra_ser_props["continue"] = pit->second;
                }
                break;
            }
            if (mode == 2) {
                extra_vals.extra_ser_props.erase("continue");
                break;
            }
            const std::string kw = ident_lower(cand.tokens);
            if (kw == "auto" || kw == "discard" || kw == "collapse" || kw == "-webkit-legacy") {
                extra_vals.extra_ser_props["continue"] = kw;
                break;
            }
        }
    }

    /* CSS Text 3 §7.4: text-justify (inherited) */
    if (auto it = prop_map.find("text-justify"); it != prop_map.end() && !it->second.empty()) {
        (void)select_winning_candidate(it->second);
        for (const CandidateDecl& cand : it->second) {
            const int mode = eval_keyword("text-justify", true, &cand);
            if (mode == 1) break;
            if (mode == 2) {
                extra_vals.extra_inh_props.erase("text-justify");
                break;
            }
            const std::string kw = ident_lower(cand.tokens);
            if (kw == "auto" || kw == "none" || kw == "inter-word" ||
                kw == "inter-character" || kw == "distribute") {
                extra_vals.extra_inh_props["text-justify"] = kw;
                break;
            }
        }
    }

    /* CSS Text 4 §4.3: word-space-transform (inherited) */
    if (auto it = prop_map.find("word-space-transform"); it != prop_map.end() && !it->second.empty()) {
        (void)select_winning_candidate(it->second);
        for (const CandidateDecl& cand : it->second) {
            const int mode = eval_keyword("word-space-transform", true, &cand);
            if (mode == 1) break;
            if (mode == 2) {
                extra_vals.extra_inh_props.erase("word-space-transform");
                break;
            }
            const auto parts = split_tokens_by_space(cand.tokens);
            if (parts.empty() || parts.size() > 2U) continue;
            if (parts.size() == 1U && ident_lower(parts[0]) == "none") {
                extra_vals.extra_inh_props.erase("word-space-transform");
                break;
            }
            std::string base_kw;
            bool saw_ap = false;
            bool ok_wst = true;
            for (const auto& pt : parts) {
                const std::string kw = ident_lower(pt);
                if ((kw == "space" || kw == "ideographic-space") && base_kw.empty()) {
                    base_kw = kw;
                } else if (kw == "auto-phrase" && !saw_ap) {
                    saw_ap = true;
                } else {
                    ok_wst = false;
                    break;
                }
            }
            if (ok_wst && !base_kw.empty()) {
                extra_vals.extra_inh_props["word-space-transform"] =
                    saw_ap ? (base_kw + " auto-phrase") : base_kw;
                break;
            }
        }
    }

    /* CSS Text 4 §2.4: text-autospace (inherited) */
    if (auto it = prop_map.find("text-autospace"); it != prop_map.end() && !it->second.empty()) {
        (void)select_winning_candidate(it->second);
        for (const CandidateDecl& cand : it->second) {
            const int mode = eval_keyword("text-autospace", true, &cand);
            if (mode == 1) break;
            if (mode == 2) {
                extra_vals.extra_inh_props.erase("text-autospace");
                break;
            }
            static constexpr size_t kMaxAutospaceParts = 2U;
            static constexpr uint8_t kAsAlphaBit = 1U << 0;
            static constexpr uint8_t kAsNumBit = 1U << 1;
            const auto parts = split_tokens_by_space(cand.tokens);
            if (parts.empty() || parts.size() > kMaxAutospaceParts) continue;
            if (parts.size() == 1U) {
                const std::string kw = ident_lower(parts[0]);
                if (kw == "normal" || kw == "auto") {
                    extra_vals.extra_inh_props["text-autospace"] = "normal";
                    break;
                }
                if (kw == "no-autospace") {
                    extra_vals.extra_inh_props["text-autospace"] = "no-autospace";
                    break;
                }
            }
            uint8_t mask = 0U;
            bool ok_as = true;
            for (const auto& pt : parts) {
                const std::string kw = ident_lower(pt);
                if (kw == "ideograph-alpha" && (mask & kAsAlphaBit) == 0U) mask |= kAsAlphaBit;
                else if (kw == "ideograph-numeric" && (mask & kAsNumBit) == 0U) mask |= kAsNumBit;
                else { ok_as = false; break; }
            }
            if (ok_as && mask != 0U) {
                std::string canon;
                if ((mask & kAsAlphaBit) != 0U) canon += "ideograph-alpha";
                if ((mask & kAsNumBit) != 0U) {
                    if (!canon.empty()) canon.push_back(' ');
                    canon += "ideograph-numeric";
                }
                extra_vals.extra_inh_props["text-autospace"] = std::move(canon);
                break;
            }
        }
    }

    /* CSS Text 4 §3.4: white-space-trim (non-inherited) */
    if (auto it = prop_map.find("white-space-trim"); it != prop_map.end() && !it->second.empty()) {
        (void)select_winning_candidate(it->second);
        for (const CandidateDecl& cand : it->second) {
            const int mode = eval_keyword("white-space-trim", false, &cand);
            if (mode == 1) {
                if (auto pit = parent_extra_vals.extra_ser_props.find("white-space-trim");
                    pit != parent_extra_vals.extra_ser_props.end()) {
                    extra_vals.extra_ser_props["white-space-trim"] = pit->second;
                }
                break;
            }
            if (mode == 2) {
                extra_vals.extra_ser_props.erase("white-space-trim");
                break;
            }
            const auto parts = split_tokens_by_space(cand.tokens);
            if (parts.empty()) continue;
            if (parts.size() == 1U && ident_lower(parts[0]) == "none") {
                extra_vals.extra_ser_props.erase("white-space-trim");
                break;
            }
            static constexpr uint8_t kWstBefore = 1U << 0;
            static constexpr uint8_t kWstAfter = 1U << 1;
            static constexpr uint8_t kWstInner = 1U << 2;
            uint8_t mask = 0U;
            bool ok_trim = true;
            for (const auto& pt : parts) {
                const std::string kw = ident_lower(pt);
                if (kw == "discard-before" && (mask & kWstBefore) == 0U) mask |= kWstBefore;
                else if (kw == "discard-after" && (mask & kWstAfter) == 0U) mask |= kWstAfter;
                else if (kw == "discard-inner" && (mask & kWstInner) == 0U) mask |= kWstInner;
                else { ok_trim = false; break; }
            }
            if (ok_trim && mask != 0U) {
                std::string canon;
                auto add_k = [&](std::string_view sv) {
                    if (!canon.empty()) canon.push_back(' ');
                    canon.append(sv);
                };
                if ((mask & kWstBefore) != 0U) add_k("discard-before");
                if ((mask & kWstAfter) != 0U) add_k("discard-after");
                if ((mask & kWstInner) != 0U) add_k("discard-inner");
                extra_vals.extra_ser_props["white-space-trim"] = std::move(canon);
                break;
            }
        }
    }

    /* CSS Text 4 §5.5: wrap-inside (non-inherited) */
    if (auto it = prop_map.find("wrap-inside"); it != prop_map.end() && !it->second.empty()) {
        (void)select_winning_candidate(it->second);
        for (const CandidateDecl& cand : it->second) {
            const int mode = eval_keyword("wrap-inside", false, &cand);
            if (mode == 1) {
                if (auto pit = parent_extra_vals.extra_ser_props.find("wrap-inside");
                    pit != parent_extra_vals.extra_ser_props.end()) {
                    extra_vals.extra_ser_props["wrap-inside"] = pit->second;
                }
                break;
            }
            if (mode == 2) {
                extra_vals.extra_ser_props.erase("wrap-inside");
                break;
            }
            const std::string kw = ident_lower(cand.tokens);
            if (kw == "auto") {
                extra_vals.extra_ser_props.erase("wrap-inside");
                break;
            }
            if (kw == "avoid") {
                extra_vals.extra_ser_props["wrap-inside"] = "avoid";
                break;
            }
        }
    }

    /* CSS Box Model 4 §3.2: margin-trim */
    if (auto it = prop_map.find("margin-trim"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("margin-trim", false, w);
        if (mode == 1) {
            if (auto pit = parent_extra_vals.extra_ser_props.find("margin-trim");
                pit != parent_extra_vals.extra_ser_props.end()) {
                extra_vals.extra_ser_props["margin-trim"] = pit->second;
            }
        } else if (mode == 2 || w == nullptr) {
            extra_vals.extra_ser_props.erase("margin-trim");
        } else {
            const auto parts = split_tokens_by_space(w->tokens);
            static constexpr uint8_t kMtBlockStart = 1U << 0;
            static constexpr uint8_t kMtBlockEnd = 1U << 1;
            static constexpr uint8_t kMtInlineStart = 1U << 2;
            static constexpr uint8_t kMtInlineEnd = 1U << 3;
            uint8_t mask = 0U;
            bool ok = !parts.empty();
            if (parts.size() == 1U && ident_lower(parts[0]) == "none") {
                mask = 0U;
            } else {
                for (const auto& pt : parts) {
                    const std::string kw = ident_lower(pt);
                    if (kw == "block") mask |= static_cast<uint8_t>(kMtBlockStart | kMtBlockEnd);
                    else if (kw == "inline") mask |= static_cast<uint8_t>(kMtInlineStart | kMtInlineEnd);
                    else if (kw == "block-start") mask |= kMtBlockStart;
                    else if (kw == "block-end") mask |= kMtBlockEnd;
                    else if (kw == "inline-start") mask |= kMtInlineStart;
                    else if (kw == "inline-end") mask |= kMtInlineEnd;
                    else { ok = false; break; }
                }
            }
            if (ok) {
                if (mask == 0U) {
                    extra_vals.extra_ser_props.erase("margin-trim");
                } else {
                    std::string canon;
                    auto add_kw = [&](std::string_view sv) {
                        if (!canon.empty()) canon.push_back(' ');
                        canon.append(sv);
                    };
                    const bool bs = (mask & kMtBlockStart) != 0U;
                    const bool be = (mask & kMtBlockEnd) != 0U;
                    const bool is = (mask & kMtInlineStart) != 0U;
                    const bool ie = (mask & kMtInlineEnd) != 0U;
                    if (bs && be) add_kw("block");
                    else if (bs) add_kw("block-start");
                    else if (be) add_kw("block-end");
                    if (is && ie) add_kw("inline");
                    else if (is) add_kw("inline-start");
                    else if (ie) add_kw("inline-end");
                    extra_vals.extra_ser_props["margin-trim"] = std::move(canon);
                }
            }
        }
    }

    /* CSS Overflow 4 §5: block-ellipsis, line-clamp, and legacy -webkit-line-clamp. */
    {
        auto candidate_beats = [&](const CandidateDecl& challenger,
                                   const CandidateDecl& incumbent) -> bool {
            /* select_winning_candidate sorts in-place and returns &pair[0]; tag tokens so the
             * winner identity is preserved independently of element address. */
            CandidateDecl c_inc = incumbent;
            CandidateDecl c_chg = challenger;
            c_inc.tokens = make_ident_toks("0");
            c_chg.tokens = make_ident_toks("1");
            std::vector<CandidateDecl> pair;
            pair.reserve(2U);
            pair.push_back(std::move(c_inc));
            pair.push_back(std::move(c_chg));
            const CandidateDecl* top = select_winning_candidate(pair);
            return top != nullptr && !top->tokens.empty() && top->tokens[0].text == "1";
        };
        if (auto it = prop_map.find("block-ellipsis"); it != prop_map.end()) {
            const CandidateDecl* w = select_winning_candidate(it->second);
            const int mode = eval_keyword("block-ellipsis", true, w);
            if (mode == 2) {
                extra_vals.extra_inh_props["block-ellipsis"] = "none";
            } else if (mode == 0 && w != nullptr) {
                const auto tr = trim_ws_token_edges(w->tokens);
                if (tr.size() == 1U && tr[0].kind == TokenKind::Ident) {
                    const std::string kw = ascii_lower(tr[0].text);
                    if (kw == "none") extra_vals.extra_inh_props["block-ellipsis"] = "none";
                    else if (kw == "auto") extra_vals.extra_inh_props["block-ellipsis"] = "auto";
                } else if (tr.size() == 1U && tr[0].kind == TokenKind::String) {
                    extra_vals.extra_inh_props["block-ellipsis"] = "\"" + tr[0].text + "\"";
                }
            }
        }
        auto explicit_be_beats = [&](const CandidateDecl& lc_decl) -> bool {
            auto beit = prop_map.find("block-ellipsis");
            if (beit == prop_map.end() || beit->second.empty()) return false;
            const CandidateDecl* bew = select_winning_candidate(beit->second);
            return bew != nullptr && candidate_beats(*bew, lc_decl);
        };
        static constexpr uint32_t kLineClampAutoSentinel = UINT32_MAX;
        auto parse_lc = [&](const std::string& prop_name, bool require_webkit_box) -> bool {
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
            if (require_webkit_box) {
                bool is_webkit_box = false;
                if (auto dit = prop_map.find("display"); dit != prop_map.end()) {
                    if (const CandidateDecl* dw = select_winning_candidate(dit->second)) {
                        const std::string dkw = ident_lower(dw->tokens);
                        is_webkit_box = (dkw == "-webkit-box" || dkw == "-webkit-inline-box");
                    }
                }
                bool is_vert_orient = false;
                if (auto oit = prop_map.find("-webkit-box-orient"); oit != prop_map.end()) {
                    if (const CandidateDecl* ow = select_winning_candidate(oit->second)) {
                        const std::string okw = ident_lower(ow->tokens);
                        is_vert_orient = (okw == "vertical" || okw == "block-axis");
                    }
                }
                if (!is_webkit_box || !is_vert_orient) {
                    ext.line_clamp = 0U;
                    return true;
                }
            }
            const auto parts = split_tokens_by_space(w->tokens);
            if (parts.empty()) return false;
            if (parts.size() == 1U && parts[0].size() == 1U && parts[0][0].kind == TokenKind::Ident) {
                const std::string kw = ascii_lower(parts[0][0].text);
                if (kw == "none") {
                    ext.line_clamp = 0U;
                    extra_vals.extra_ser_props.erase("line-clamp-auto-size");
                    if (!explicit_be_beats(*w)) {
                        extra_vals.extra_inh_props.erase("block-ellipsis");
                    }
                    return true;
                }
                if (!require_webkit_box && kw == "auto") {
                    ext.line_clamp = kLineClampAutoSentinel;
                    extra_vals.extra_ser_props["line-clamp-auto-size"] = "1";
                    if (!explicit_be_beats(*w)) {
                        extra_vals.extra_inh_props["block-ellipsis"] = "auto";
                    }
                    return true;
                }
            }
            if (!require_webkit_box && parts[0].size() == 1U && parts[0][0].kind == TokenKind::Ident &&
                ascii_lower(parts[0][0].text) == "auto" && parts.size() >= 2U && parts[1].size() == 1U) {
                bool valid_tail = false;
                if (parts[1][0].kind == TokenKind::String) {
                    valid_tail = true;
                    if (!explicit_be_beats(*w)) {
                        extra_vals.extra_inh_props["block-ellipsis"] = "\"" + parts[1][0].text + "\"";
                    }
                } else if (parts[1][0].kind == TokenKind::Ident) {
                    const std::string ekw = ascii_lower(parts[1][0].text);
                    if (ekw == "none" || ekw == "no-ellipsis") {
                        valid_tail = true;
                        if (!explicit_be_beats(*w)) {
                            extra_vals.extra_inh_props["block-ellipsis"] = "none";
                        }
                    } else if (ekw == "auto") {
                        valid_tail = true;
                        if (!explicit_be_beats(*w)) {
                            extra_vals.extra_inh_props["block-ellipsis"] = "auto";
                        }
                    }
                }
                if (valid_tail) {
                    ext.line_clamp = kLineClampAutoSentinel;
                    extra_vals.extra_ser_props["line-clamp-auto-size"] = "1";
                    return true;
                }
            }
            if (parts[0].size() == 1U && parts[0][0].kind == TokenKind::Number &&
                parts[0][0].number_is_int && parts[0][0].number_value >= 1.0) {
                const double clamped_d = std::min(parts[0][0].number_value, kMaxLineClampLines);
                ext.line_clamp = static_cast<uint32_t>(clamped_d);
                bool has_auto_size_kw = false;
                bool set_explicit_be = false;
                if (!require_webkit_box && parts.size() >= 2U) {
                    for (size_t pi = 1U; pi < parts.size(); ++pi) {
                        if (parts[pi].size() != 1U) continue;
                        if (parts[pi][0].kind == TokenKind::String) {
                            if (!explicit_be_beats(*w)) {
                                extra_vals.extra_inh_props["block-ellipsis"] = "\"" + parts[pi][0].text + "\"";
                            }
                            set_explicit_be = true;
                        } else if (parts[pi][0].kind == TokenKind::Ident) {
                            const std::string ekw = ascii_lower(parts[pi][0].text);
                            if (ekw == "none" || ekw == "no-ellipsis") {
                                if (!explicit_be_beats(*w)) {
                                    extra_vals.extra_inh_props["block-ellipsis"] = "none";
                                }
                                set_explicit_be = true;
                            } else if (ekw == "auto") {
                                /* CSS Overflow 4 §5.1: `line-clamp: <integer> auto` clamps by both
                                 * the line count and the container's block size (whichever comes first). */
                                has_auto_size_kw = true;
                                if (!explicit_be_beats(*w) && !set_explicit_be) {
                                    extra_vals.extra_inh_props["block-ellipsis"] = "auto";
                                }
                            }
                        }
                    }
                }
                if (!set_explicit_be && !explicit_be_beats(*w)) {
                    extra_vals.extra_inh_props["block-ellipsis"] = "auto";
                }
                if (has_auto_size_kw) {
                    extra_vals.extra_ser_props["line-clamp-auto-size"] = "1";
                } else {
                    extra_vals.extra_ser_props.erase("line-clamp-auto-size");
                }
                return true;
            }
            return false;
        };
        /* CSS Overflow 4 §5.1: line-clamp and -webkit-line-clamp compete in cascade order. */
        auto it_lc = prop_map.find("line-clamp");
        auto it_wlc = prop_map.find("-webkit-line-clamp");
        const CandidateDecl* w_lc =
            (it_lc != prop_map.end() && !it_lc->second.empty()) ? select_winning_candidate(it_lc->second)
                                                                : nullptr;
        const CandidateDecl* w_wlc =
            (it_wlc != prop_map.end() && !it_wlc->second.empty()) ? select_winning_candidate(it_wlc->second)
                                                                  : nullptr;
        bool webkit_wins = false;
        if (w_lc != nullptr && w_wlc != nullptr) {
            webkit_wins = candidate_beats(*w_wlc, *w_lc);
        } else if (w_wlc != nullptr) {
            webkit_wins = true;
        }
        if (webkit_wins) {
            if (!parse_lc("-webkit-line-clamp", true)) (void)parse_lc("line-clamp", false);
        } else {
            if (!parse_lc("line-clamp", false)) (void)parse_lc("-webkit-line-clamp", true);
        }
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
    static constexpr int32_t kDefaultTabSizeSer = GRAVITY_CSS_TAB_SIZE_DEFAULT;
    static constexpr int32_t kDefaultOrphansWidowsSer = kDefaultOrphansWidows;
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

uint8_t gravity_css_margin_trim_mask_for_node(const GravityStyleTree* tree,
                                              GravityNodeId node) {
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return 0U;
    const auto xit = tree->extra_css_values.find(node);
    if (xit == tree->extra_css_values.end()) return 0U;
    const auto mtit = xit->second.extra_ser_props.find("margin-trim");
    if (mtit == xit->second.extra_ser_props.end() || mtit->second.empty()) return 0U;
    static constexpr uint8_t kMtBlockStart = 1U << 0;
    static constexpr uint8_t kMtBlockEnd = 1U << 1;
    static constexpr uint8_t kMtInlineStart = 1U << 2;
    static constexpr uint8_t kMtInlineEnd = 1U << 3;
    uint8_t mask = 0U;
    std::string_view sv(mtit->second);
    size_t pos = 0U;
    while (pos < sv.size()) {
        while (pos < sv.size() && sv[pos] == ' ') ++pos;
        const size_t start = pos;
        while (pos < sv.size() && sv[pos] != ' ') ++pos;
        const std::string_view tok = sv.substr(start, pos - start);
        if (tok == "block") mask |= static_cast<uint8_t>(kMtBlockStart | kMtBlockEnd);
        else if (tok == "inline") mask |= static_cast<uint8_t>(kMtInlineStart | kMtInlineEnd);
        else if (tok == "block-start") mask |= kMtBlockStart;
        else if (tok == "block-end") mask |= kMtBlockEnd;
        else if (tok == "inline-start") mask |= kMtInlineStart;
        else if (tok == "inline-end") mask |= kMtInlineEnd;
    }
    return mask;
}

const char* gravity_css_block_ellipsis_for_node(const GravityStyleTree* tree,
                                                GravityNodeId node,
                                                size_t* out_len) {
    if (out_len != nullptr) *out_len = 0U;
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return nullptr;
    const auto xit = tree->extra_css_values.find(node);
    if (xit == tree->extra_css_values.end()) return nullptr;
    const auto beit = xit->second.extra_inh_props.find("block-ellipsis");
    if (beit == xit->second.extra_inh_props.end() || beit->second.empty()) return nullptr;
    if (out_len != nullptr) *out_len = beit->second.size();
    return beit->second.c_str();
}

const char* gravity_css_text_overflow_string_for_node(const GravityStyleTree* tree,
                                                      GravityNodeId node,
                                                      size_t* out_len) {
    if (out_len != nullptr) *out_len = 0U;
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return nullptr;
    const auto xit = tree->extra_css_values.find(node);
    if (xit == tree->extra_css_values.end()) return nullptr;
    const auto toit = xit->second.extra_ser_props.find("text-overflow-str");
    if (toit == xit->second.extra_ser_props.end()) return nullptr;
    if (out_len != nullptr) *out_len = toit->second.size();
    return toit->second.c_str();
}

bool gravity_css_unicode_bidi_is_plaintext(const GravityStyleTree* tree,
                                           GravityNodeId node) {
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return false;
    const auto xit = tree->extra_css_values.find(node);
    if (xit == tree->extra_css_values.end()) return false;
    const auto ubit = xit->second.extra_ser_props.find("unicode-bidi");
    return ubit != xit->second.extra_ser_props.end() && ubit->second == "plaintext";
}

uint8_t gravity_css_word_space_transform_for_node(const GravityStyleTree* tree,
                                                  GravityNodeId node) {
    static constexpr uint8_t kWstNone = 0U;
    static constexpr uint8_t kWstSpace = 1U;
    static constexpr uint8_t kWstIdeographic = 2U;
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return kWstNone;
    const auto xit = tree->extra_css_values.find(node);
    if (xit == tree->extra_css_values.end()) return kWstNone;
    const auto wit = xit->second.extra_inh_props.find("word-space-transform");
    if (wit == xit->second.extra_inh_props.end() || wit->second.empty()) return kWstNone;
    const std::string_view sv(wit->second);
    if (sv.starts_with("ideographic-space")) return kWstIdeographic;
    if (sv.starts_with("space")) return kWstSpace;
    return kWstNone;
}

uint8_t gravity_css_white_space_trim_mask_for_node(const GravityStyleTree* tree,
                                                   GravityNodeId node) {
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return 0U;
    const auto xit = tree->extra_css_values.find(node);
    if (xit == tree->extra_css_values.end()) return 0U;
    const auto tit = xit->second.extra_ser_props.find("white-space-trim");
    if (tit == xit->second.extra_ser_props.end() || tit->second.empty()) return 0U;
    static constexpr uint8_t kWstBefore = 1U << 0;
    static constexpr uint8_t kWstAfter = 1U << 1;
    static constexpr uint8_t kWstInner = 1U << 2;
    uint8_t mask = 0U;
    const std::string_view sv(tit->second);
    if (sv.find("discard-before") != std::string_view::npos) mask |= kWstBefore;
    if (sv.find("discard-after") != std::string_view::npos) mask |= kWstAfter;
    if (sv.find("discard-inner") != std::string_view::npos) mask |= kWstInner;
    return mask;
}

bool gravity_css_wrap_inside_avoid_for_node(const GravityStyleTree* tree,
                                            GravityNodeId node) {
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return false;
    const auto xit = tree->extra_css_values.find(node);
    if (xit == tree->extra_css_values.end()) return false;
    const auto wit = xit->second.extra_ser_props.find("wrap-inside");
    return wit != xit->second.extra_ser_props.end() && wit->second == "avoid";
}

uint8_t gravity_css_text_autospace_mask_for_node(const GravityStyleTree* tree,
                                                 GravityNodeId node) {
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return 0U;
    const auto xit = tree->extra_css_values.find(node);
    if (xit == tree->extra_css_values.end()) return 0U;
    const auto ait = xit->second.extra_inh_props.find("text-autospace");
    if (ait == xit->second.extra_inh_props.end() || ait->second.empty()) return 0U;
    static constexpr uint8_t kAsIdeographAlpha = 1U << 0;
    static constexpr uint8_t kAsIdeographNumeric = 1U << 1;
    const std::string_view sv(ait->second);
    if (sv == "no-autospace") return 0U;
    if (sv == "normal") return static_cast<uint8_t>(kAsIdeographAlpha | kAsIdeographNumeric);
    uint8_t mask = 0U;
    if (sv.find("ideograph-alpha") != std::string_view::npos) mask |= kAsIdeographAlpha;
    if (sv.find("ideograph-numeric") != std::string_view::npos) mask |= kAsIdeographNumeric;
    return mask;
}

uint8_t gravity_css_text_justify_for_node(const GravityStyleTree* tree,
                                          GravityNodeId node) {
    static constexpr uint8_t kTjAuto = 0U;
    static constexpr uint8_t kTjNone = 1U;
    static constexpr uint8_t kTjInterWord = 2U;
    static constexpr uint8_t kTjInterChar = 3U;
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return kTjAuto;
    const auto xit = tree->extra_css_values.find(node);
    if (xit == tree->extra_css_values.end()) return kTjAuto;
    const auto jit = xit->second.extra_inh_props.find("text-justify");
    if (jit == xit->second.extra_inh_props.end() || jit->second.empty()) return kTjAuto;
    const std::string_view sv(jit->second);
    if (sv == "none") return kTjNone;
    if (sv == "inter-word") return kTjInterWord;
    if (sv == "inter-character" || sv == "distribute") return kTjInterChar;
    return kTjAuto;
}

bool gravity_css_continue_is_discard(const GravityStyleTree* tree,
                                     GravityNodeId node) {
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return false;
    const auto xit = tree->extra_css_values.find(node);
    if (xit == tree->extra_css_values.end()) return false;
    const auto cit = xit->second.extra_ser_props.find("continue");
    return cit != xit->second.extra_ser_props.end() &&
           (cit->second == "discard" || cit->second == "collapse");
}

const GravityComputedStyleExt* gravity_css_marker_ext_for_node(const GravityStyleTree* tree,
                                                               GravityNodeId node) {
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return nullptr;
    const auto it = tree->marker_ext_styles.find(node);
    return (it != tree->marker_ext_styles.end()) ? &it->second : nullptr;
}

const GravityComputedStyleExt* gravity_css_first_line_ext_for_node(const GravityStyleTree* tree,
                                                                   GravityNodeId node) {
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return nullptr;
    const auto it = tree->first_line_ext_styles.find(node);
    return (it != tree->first_line_ext_styles.end()) ? &it->second : nullptr;
}

const GravityComputedStyleExt* gravity_css_first_letter_ext_for_node(const GravityStyleTree* tree,
                                                                     GravityNodeId node) {
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return nullptr;
    const auto it = tree->first_letter_ext_styles.find(node);
    return (it != tree->first_letter_ext_styles.end()) ? &it->second : nullptr;
}

const char* gravity_css_list_style_type_string_for_node(const GravityStyleTree* tree,
                                                        GravityNodeId node,
                                                        size_t* out_len) {
    if (out_len != nullptr) *out_len = 0U;
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return nullptr;
    const auto xit = tree->extra_css_values.find(node);
    if (xit == tree->extra_css_values.end()) return nullptr;
    const auto lit = xit->second.extra_ser_props.find("list-style-type-str");
    if (lit == xit->second.extra_ser_props.end()) return nullptr;
    if (out_len != nullptr) *out_len = lit->second.size();
    return lit->second.c_str();
}

bool gravity_css_marker_meta_for_node(const GravityStyleTree* tree,
                                      GravityNodeId node,
                                      uint8_t* out_content_mode,
                                      const char** out_text,
                                      size_t* out_text_len,
                                      const char** out_li_spec,
                                      size_t* out_li_spec_len,
                                      bool* out_explicit_ws,
                                      bool* out_explicit_ub,
                                      bool* out_has_url) {
    static constexpr uint8_t kMarkerContentNormal = 0U;
    static constexpr uint8_t kMarkerContentNone = 1U;
    static constexpr uint8_t kMarkerContentExplicit = 2U;
    if (out_content_mode != nullptr) *out_content_mode = kMarkerContentNormal;
    if (out_text != nullptr) *out_text = nullptr;
    if (out_text_len != nullptr) *out_text_len = 0U;
    if (out_li_spec != nullptr) *out_li_spec = nullptr;
    if (out_li_spec_len != nullptr) *out_li_spec_len = 0U;
    if (out_explicit_ws != nullptr) *out_explicit_ws = false;
    if (out_explicit_ub != nullptr) *out_explicit_ub = false;
    if (out_has_url != nullptr) *out_has_url = false;
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return false;
    const auto mit = tree->marker_styles.find(node);
    if (mit == tree->marker_styles.end()) return false;
    if (const auto tit = tree->marker_texts.find(node); tit != tree->marker_texts.end()) {
        if (out_text != nullptr) *out_text = tit->second.c_str();
        if (out_text_len != nullptr) *out_text_len = tit->second.size();
    }
    if (const auto xit = tree->marker_extra_values.find(node); xit != tree->marker_extra_values.end()) {
        const auto& sp = xit->second.extra_ser_props;
        if (const auto cm = sp.find("pseudo-content-mode"); cm != sp.end()) {
            if (cm->second == "none" && out_content_mode != nullptr) {
                *out_content_mode = kMarkerContentNone;
            } else if (cm->second == "explicit" && out_content_mode != nullptr) {
                *out_content_mode = kMarkerContentExplicit;
            }
        }
        if (const auto ls = sp.find("marker-li-spec"); ls != sp.end()) {
            if (out_li_spec != nullptr) *out_li_spec = ls->second.c_str();
            if (out_li_spec_len != nullptr) *out_li_spec_len = ls->second.size();
        }
        if (sp.find("explicit-ws") != sp.end() && out_explicit_ws != nullptr) {
            *out_explicit_ws = true;
        }
        if (sp.find("explicit-ub") != sp.end() && out_explicit_ub != nullptr) {
            *out_explicit_ub = true;
        }
        if (sp.find("pseudo-content-url") != sp.end() && out_has_url != nullptr) {
            *out_has_url = true;
        }
    }
    return true;
}

uint8_t gravity_css_marker_line_break_mode_for_node(const GravityStyleTree* tree,
                                                    GravityNodeId node) {
    /* Must match layout_flow.cpp kLineBreakNormal/Strict/Loose/Anywhere encoding. */
    static constexpr uint8_t kLbNormal = 0U;
    static constexpr uint8_t kLbStrict = 1U;
    static constexpr uint8_t kLbLoose = 2U;
    static constexpr uint8_t kLbAnywhere = 3U;
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return kLbNormal;
    if (const auto mit = tree->marker_extra_values.find(node);
        mit != tree->marker_extra_values.end()) {
        if (const auto lit = mit->second.extra_inh_props.find("line-break");
            lit != mit->second.extra_inh_props.end() && !lit->second.empty()) {
            if (lit->second == "strict") return kLbStrict;
            if (lit->second == "loose") return kLbLoose;
            if (lit->second == "anywhere") return kLbAnywhere;
            return kLbNormal;
        }
    }
    return gravity_css_line_break_mode_for_node(tree, node);
}

const GravityComputedStyleExt* gravity_css_fallback_style_ext(const GravityStyleTree* tree) {
    if (tree == nullptr) return nullptr;
    return &tree->fallback_ext;
}

bool gravity_css_line_clamp_has_auto_size(const GravityStyleTree* tree, GravityNodeId node) {
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return false;
    const auto it = tree->extra_css_values.find(node);
    if (it == tree->extra_css_values.end()) return false;
    const auto sit = it->second.extra_ser_props.find("line-clamp-auto-size");
    return sit != it->second.extra_ser_props.end() && sit->second == "1";
}

} /* extern "C" */
