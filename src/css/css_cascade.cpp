#include "css_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gravity::css_internal {
namespace {

constexpr const char* kUserAgentCss = R"CSS(
html, body, div, p, section, article, header, footer, main, nav, aside,
h1, h2, h3, h4, h5, h6, ul, ol, li, dl, dt, dd, blockquote, pre, form, fieldset, figure, figcaption, hr {
    display: block;
}
head, style, script, meta, link, title, template, noscript {
    display: none;
}
table { display: table; }
thead, tbody, tfoot { display: block; }
tr { display: table-row; }
td, th { display: table-cell; }
strong, b, th, h1, h2, h3, h4, h5, h6 { font-weight: 700; }
h1 { font-size: 32px; margin-top: 12px; margin-bottom: 12px; }
h2 { font-size: 24px; margin-top: 10px; margin-bottom: 10px; }
h3 { font-size: 20px; margin-top: 8px; margin-bottom: 8px; }
p, ul, ol, pre, blockquote { margin-top: 8px; margin-bottom: 8px; }
body { margin: 8px; }
)CSS";

struct CascadeKey {
    uint8_t tier = 0U; /* 0:UA, 1:User, 2:Author, 3:Inline, 4:Author!imp, 5:Inline!imp, 6:User!imp, 7:UA!imp */
    uint32_t layer_rank = UINT32_MAX;
    bool is_layered = false;
    bool important = false;
    uint64_t specificity = 0ULL;
    uint32_t sheet_index = 0U;
    uint32_t source_order = 0U;
    uint32_t decl_index = 0U;
};

int compare_cascade_key(const CascadeKey& a, const CascadeKey& b) noexcept {
    if (a.tier != b.tier) return (a.tier < b.tier) ? -1 : 1;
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
    if (a.sheet_index != b.sheet_index) return (a.sheet_index < b.sheet_index) ? -1 : 1;
    if (a.source_order != b.source_order) return (a.source_order < b.source_order) ? -1 : 1;
    if (a.decl_index != b.decl_index) return (a.decl_index < b.decl_index) ? -1 : 1;
    return 0;
}

uint8_t compute_tier(GravityCssOrigin origin, bool important, bool is_inline) noexcept {
    if (is_inline) {
        return important ? 5U : 3U;
    }
    switch (origin) {
        case GRAVITY_CSS_ORIGIN_USER_AGENT: return important ? 7U : 0U;
        case GRAVITY_CSS_ORIGIN_USER: return important ? 6U : 1U;
        case GRAVITY_CSS_ORIGIN_AUTHOR: return important ? 4U : 2U;
    }
    return 2U;
}

struct CandidateDecl {
    CascadeKey key;
    std::vector<Token> tokens;
};

using PropMap = std::unordered_map<std::string, std::vector<CandidateDecl>>;
using VarMap = std::unordered_map<std::string, std::vector<Token>>;

bool substitute_vars(const std::vector<Token>& in_tokens,
                     const VarMap& vars,
                     size_t depth,
                     size_t max_expansions,
                     size_t& expansion_count,
                     std::unordered_set<std::string>& visiting,
                     std::vector<Token>& out_tokens) {
    if (depth > GRAVITY_CSS_VAR_DEPTH_LIMIT) return false;
    out_tokens.clear();
    for (size_t i = 0U; i < in_tokens.size(); ++i) {
        const Token& t = in_tokens[i];
        if (t.kind == TokenKind::Function && ascii_lower(t.text) == "var") {
            if (++expansion_count > max_expansions) return false;
            size_t j = i + 1U;
            size_t paren_depth = 1U;
            while (j < in_tokens.size() && paren_depth > 0U) {
                if (in_tokens[j].kind == TokenKind::Function || in_tokens[j].kind == TokenKind::LeftParen) {
                    ++paren_depth;
                } else if (in_tokens[j].kind == TokenKind::RightParen) {
                    --paren_depth;
                    if (paren_depth == 0U) break;
                }
                ++j;
            }
            if (paren_depth != 0U) return false;

            std::vector<Token> inner(in_tokens.begin() + static_cast<ptrdiff_t>(i + 1U),
                                     in_tokens.begin() + static_cast<ptrdiff_t>(j));
            const auto comma_split = split_tokens_by_comma(inner);
            std::string var_name;
            if (!comma_split.empty()) {
                for (const Token& nt : comma_split[0]) {
                    if (nt.kind == TokenKind::Ident) {
                        var_name = nt.text;
                        break;
                    }
                }
            }
            bool substituted = false;
            if (!var_name.empty() && var_name.starts_with("--")) {
                if (visiting.contains(var_name)) {
                    return false;
                }
                auto it = vars.find(var_name);
                if (it != vars.end()) {
                    visiting.insert(var_name);
                    std::vector<Token> expanded;
                    const bool ok = substitute_vars(it->second, vars, depth + 1U, max_expansions,
                                                    expansion_count, visiting, expanded);
                    visiting.erase(var_name);
                    if (ok) {
                        for (auto& et : expanded) out_tokens.push_back(std::move(et));
                        substituted = true;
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
                std::vector<Token> expanded;
                if (!substitute_vars(fallback_raw, vars, depth + 1U, max_expansions,
                                     expansion_count, visiting, expanded)) {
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

void push_candidate(PropMap& map,
                    const std::string& prop,
                    const CascadeKey& key,
                    std::vector<Token> tokens) {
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

void collect_expanded_declaration(PropMap& map,
                                  const std::string& name_lower,
                                  const std::vector<Token>& resolved_tokens,
                                  const CascadeKey& key) {
    if (name_lower == "margin" || name_lower == "padding" || name_lower == "inset") {
        const auto parts = split_tokens_by_space(resolved_tokens);
        if (name_lower == "inset") {
            if (parts.size() >= 1U && parts.size() <= 4U) {
                const size_t n = parts.size();
                push_candidate(map, "top", key, parts[0]);
                push_candidate(map, "right", key, (n >= 2U) ? parts[1] : parts[0]);
                push_candidate(map, "bottom", key, (n >= 3U) ? parts[2] : parts[0]);
                push_candidate(map, "left", key, (n == 4U) ? parts[3] : ((n >= 2U) ? parts[1] : parts[0]));
            }
        } else {
            push_quad_edges(map, name_lower, "", key, parts);
        }
        return;
    }
    if (name_lower == "border-width") {
        push_quad_edges(map, "border", "-width", key, split_tokens_by_space(resolved_tokens));
        return;
    }
    if (name_lower == "border-style") {
        push_quad_edges(map, "border", "-style", key, split_tokens_by_space(resolved_tokens));
        return;
    }
    if (name_lower == "border-color") {
        push_quad_edges(map, "border", "-color", key, split_tokens_by_space(resolved_tokens));
        return;
    }
    if (name_lower == "border" || name_lower == "border-top" || name_lower == "border-right" ||
        name_lower == "border-bottom" || name_lower == "border-left") {
        const auto parts = split_tokens_by_space(resolved_tokens);
        std::vector<Token> width_toks;
        std::vector<Token> style_toks;
        std::vector<Token> color_toks;
        for (const auto& grp : parts) {
            if (grp.empty()) continue;
            GravityCssColor dummy{};
            if (grp[0].kind == TokenKind::Dimension || grp[0].kind == TokenKind::Number) {
                width_toks = grp;
            } else if (grp[0].kind == TokenKind::Ident &&
                       (ascii_lower(grp[0].text) == "none" || ascii_lower(grp[0].text) == "hidden" ||
                        parse_border_style_kw(ascii_lower(grp[0].text)) != GRAVITY_BORDER_NONE)) {
                style_toks = grp;
            } else if (parse_color_from_tokens(grp, GravityCssColor{0, 0, 0, 255}, dummy)) {
                color_toks = grp;
            }
        }
        if (name_lower == "border") {
            if (!width_toks.empty()) push_quad_edges(map, "border", "-width", key, {width_toks});
            if (!style_toks.empty()) push_quad_edges(map, "border", "-style", key, {style_toks});
            if (!color_toks.empty()) push_quad_edges(map, "border", "-color", key, {color_toks});
        } else {
            if (!width_toks.empty()) push_candidate(map, name_lower + "-width", key, width_toks);
            if (!style_toks.empty()) push_candidate(map, name_lower + "-style", key, style_toks);
            if (!color_toks.empty()) push_candidate(map, name_lower + "-color", key, color_toks);
        }
        return;
    }
    if (name_lower == "border-radius") {
        const auto parts = split_tokens_by_space(resolved_tokens);
        if (parts.size() >= 1U && parts.size() <= 4U) {
            const size_t n = parts.size();
            push_candidate(map, "border-top-left-radius", key, parts[0]);
            push_candidate(map, "border-top-right-radius", key, (n >= 2U) ? parts[1] : parts[0]);
            push_candidate(map, "border-bottom-right-radius", key, (n >= 3U) ? parts[2] : parts[0]);
            push_candidate(map, "border-bottom-left-radius", key,
                           (n == 4U) ? parts[3] : ((n >= 2U) ? parts[1] : parts[0]));
        }
        return;
    }
    if (name_lower == "gap" || name_lower == "grid-gap") {
        const auto parts = split_tokens_by_space(resolved_tokens);
        if (parts.size() == 1U) {
            push_candidate(map, "row-gap", key, parts[0]);
            push_candidate(map, "column-gap", key, parts[0]);
        } else if (parts.size() >= 2U) {
            push_candidate(map, "row-gap", key, parts[0]);
            push_candidate(map, "column-gap", key, parts[1]);
        }
        return;
    }
    if (name_lower == "background") {
        GravityCssGradient grad{};
        if (parse_linear_gradient_from_tokens(resolved_tokens, GravityCssColor{0, 0, 0, 255}, grad)) {
            push_candidate(map, "background-image", key, resolved_tokens);
            return;
        }
        const auto parts = split_tokens_by_space(resolved_tokens);
        for (const auto& grp : parts) {
            GravityCssColor dummy{};
            if (parse_color_from_tokens(grp, GravityCssColor{0, 0, 0, 255}, dummy)) {
                push_candidate(map, "background-color", key, grp);
            }
        }
        return;
    }
    if (name_lower == "animation") {
        const auto parts = split_tokens_by_space(resolved_tokens);
        for (const auto& grp : parts) {
            if (grp.empty()) continue;
            if (grp[0].kind == TokenKind::Dimension) {
                push_candidate(map, "animation-duration", key, grp);
            } else if (grp[0].kind == TokenKind::Number ||
                       (grp[0].kind == TokenKind::Ident && ascii_lower(grp[0].text) == "infinite")) {
                push_candidate(map, "animation-iteration-count", key, grp);
            } else if (grp[0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(grp[0].text);
                if (lw != "linear" && lw != "ease" && lw != "ease-in" && lw != "ease-out" &&
                    lw != "ease-in-out" && lw != "normal" && lw != "forwards" && lw != "both" &&
                    lw != "alternate") {
                    push_candidate(map, "animation-name", key, grp);
                }
            }
        }
        return;
    }
    if (name_lower == "flex") {
        const auto parts = split_tokens_by_space(resolved_tokens);
        if (parts.size() == 1U && parts[0].size() == 1U) {
            if (parts[0][0].kind == TokenKind::Ident && ascii_lower(parts[0][0].text) == "none") {
                push_candidate(map, "flex-grow", key, {Token{TokenKind::Number, "0", {}, 0.0, true, false, '\0'}});
                push_candidate(map, "flex-shrink", key, {Token{TokenKind::Number, "0", {}, 0.0, true, false, '\0'}});
                push_candidate(map, "flex-basis", key, {Token{TokenKind::Ident, "auto", {}, 0.0, false, false, '\0'}});
                return;
            }
            if (parts[0][0].kind == TokenKind::Ident && ascii_lower(parts[0][0].text) == "auto") {
                push_candidate(map, "flex-grow", key, {Token{TokenKind::Number, "1", {}, 1.0, true, false, '\0'}});
                push_candidate(map, "flex-shrink", key, {Token{TokenKind::Number, "1", {}, 1.0, true, false, '\0'}});
                push_candidate(map, "flex-basis", key, {Token{TokenKind::Ident, "auto", {}, 0.0, false, false, '\0'}});
                return;
            }
            if (parts[0][0].kind == TokenKind::Number) {
                push_candidate(map, "flex-grow", key, parts[0]);
                push_candidate(map, "flex-shrink", key, {Token{TokenKind::Number, "1", {}, 1.0, true, false, '\0'}});
                push_candidate(map, "flex-basis", key, {Token{TokenKind::Number, "0", {}, 0.0, true, false, '\0'}});
                return;
            }
        }
        if (parts.size() >= 2U) {
            push_candidate(map, "flex-grow", key, parts[0]);
            if (parts[1].size() == 1U && parts[1][0].kind == TokenKind::Number) {
                push_candidate(map, "flex-shrink", key, parts[1]);
                if (parts.size() >= 3U) push_candidate(map, "flex-basis", key, parts[2]);
            } else {
                push_candidate(map, "flex-basis", key, parts[1]);
            }
        }
        return;
    }
    push_candidate(map, name_lower, key, resolved_tokens);
}

const CandidateDecl* select_winning_candidate(std::vector<CandidateDecl>& cands) {
    if (cands.empty()) return nullptr;
    std::sort(cands.begin(), cands.end(), [](const CandidateDecl& a, const CandidateDecl& b) {
        return compare_cascade_key(a.key, b.key) > 0;
    });

    size_t idx = 0U;
    while (idx < cands.size()) {
        if (cands[idx].tokens.size() == 1U && cands[idx].tokens[0].kind == TokenKind::Ident) {
            const std::string kw = ascii_lower(cands[idx].tokens[0].text);
            if (kw == "revert-layer") {
                const uint32_t cur_layer = cands[idx].key.layer_rank;
                const uint8_t cur_tier = cands[idx].key.tier;
                ++idx;
                while (idx < cands.size() &&
                       cands[idx].key.tier == cur_tier &&
                       cands[idx].key.layer_rank == cur_layer) {
                    ++idx;
                }
                continue;
            }
            if (kw == "revert") {
                const uint8_t cur_tier = cands[idx].key.tier;
                ++idx;
                while (idx < cands.size() && cands[idx].key.tier == cur_tier) {
                    ++idx;
                }
                continue;
            }
        }
        return &cands[idx];
    }
    return nullptr;
}

bool is_keyword_token(const std::vector<Token>& tokens, std::string_view expected_lower) {
    return tokens.size() == 1U && tokens[0].kind == TokenKind::Ident &&
           ascii_lower(tokens[0].text) == expected_lower;
}

std::string ident_lower(const std::vector<Token>& tokens) {
    if (tokens.size() == 1U && tokens[0].kind == TokenKind::Ident) {
        return ascii_lower(tokens[0].text);
    }
    return {};
}

bool parse_int_val(const std::vector<Token>& tokens, int32_t& out) {
    if (tokens.size() == 1U && tokens[0].kind == TokenKind::Number) {
        out = static_cast<int32_t>(std::lround(tokens[0].number_value));
        return true;
    }
    return false;
}

bool parse_float_val(const std::vector<Token>& tokens, float& out) {
    if (tokens.size() == 1U && tokens[0].kind == TokenKind::Number) {
        out = static_cast<float>(tokens[0].number_value);
        return true;
    }
    return false;
}

GravityCssAlign parse_align_kw(std::string_view kw, GravityCssAlign fallback) noexcept {
    if (kw == "stretch") return GRAVITY_ALIGN_STRETCH;
    if (kw == "flex-start" || kw == "start") return GRAVITY_ALIGN_FLEX_START;
    if (kw == "flex-end" || kw == "end") return GRAVITY_ALIGN_FLEX_END;
    if (kw == "center") return GRAVITY_ALIGN_CENTER;
    if (kw == "space-between") return GRAVITY_ALIGN_SPACE_BETWEEN;
    if (kw == "space-around") return GRAVITY_ALIGN_SPACE_AROUND;
    if (kw == "space-evenly") return GRAVITY_ALIGN_SPACE_EVENLY;
    if (kw == "baseline") return GRAVITY_ALIGN_BASELINE;
    return fallback;
}

struct GridAreaRect {
    int32_t row_start = 0;
    int32_t row_end = 0;
    int32_t col_start = 0;
    int32_t col_end = 0;
};
using GridAreaMap = std::unordered_map<std::string, GridAreaRect>;

void parse_grid_line_pair(const std::vector<Token>& tokens, int32_t& out_start, int32_t& out_end) {
    /* Handles: `<int>`, `<int> / <int>`, `<int> / span <int>`, `span <int>` */
    size_t slash = tokens.size();
    for (size_t i = 0U; i < tokens.size(); ++i) {
        if (tokens[i].kind == TokenKind::Delim && tokens[i].delim == '/') {
            slash = i;
            break;
        }
    }
    auto parse_side = [](const std::vector<Token>& toks, size_t lo, size_t hi, int32_t& target,
                         bool is_end_side) {
        bool saw_span = false;
        for (size_t k = lo; k < hi; ++k) {
            if (toks[k].kind == TokenKind::Ident && ascii_lower(toks[k].text) == "span") {
                saw_span = true;
            } else if (toks[k].kind == TokenKind::Number) {
                const int32_t n = static_cast<int32_t>(std::lround(toks[k].number_value));
                if (saw_span) {
                    if (is_end_side) target = -std::max(1, n);
                } else {
                    target = n;
                }
                return;
            }
        }
    };
    parse_side(tokens, 0U, slash, out_start, false);
    if (slash < tokens.size()) {
        parse_side(tokens, slash + 1U, tokens.size(), out_end, true);
    } else {
        /* Also tolerate space-separated `1 span 2` without slash */
        for (size_t i = 0U; i + 1U < tokens.size(); ++i) {
            if (tokens[i].kind == TokenKind::Ident && ascii_lower(tokens[i].text) == "span") {
                for (size_t j = i + 1U; j < tokens.size(); ++j) {
                    if (tokens[j].kind == TokenKind::Number) {
                        out_end = -std::max(1, static_cast<int32_t>(std::lround(tokens[j].number_value)));
                        break;
                    }
                }
                break;
            }
        }
    }
}

void parse_grid_template_areas(const std::vector<Token>& tokens, GridAreaMap& out_areas) {
    out_areas.clear();
    int32_t row = 1;
    for (const Token& t : tokens) {
        if (t.kind != TokenKind::String || t.text.empty()) continue;
        int32_t col = 1;
        size_t i = 0U;
        while (i < t.text.size()) {
            while (i < t.text.size() && (t.text[i] == ' ' || t.text[i] == '\t')) ++i;
            const size_t s = i;
            while (i < t.text.size() && t.text[i] != ' ' && t.text[i] != '\t') ++i;
            if (i > s) {
                const std::string cell = t.text.substr(s, i - s);
                if (cell != ".") {
                    auto it = out_areas.find(cell);
                    if (it == out_areas.end()) {
                        out_areas[cell] = GridAreaRect{row, row + 1, col, col + 1};
                    } else {
                        it->second.row_start = std::min(it->second.row_start, row);
                        it->second.row_end = std::max(it->second.row_end, row + 1);
                        it->second.col_start = std::min(it->second.col_start, col);
                        it->second.col_end = std::max(it->second.col_end, col + 1);
                    }
                }
                ++col;
            }
        }
        ++row;
    }
}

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

void apply_keyframe_animation(const std::vector<const GravityCssStylesheet*>& sheets,
                              const GravityCssResolveOptions& opts,
                              const GravityCssCalcContext& elem_ctx,
                              GravityComputedStyle& style) {
    if (style.animation_name[0] == '\0' || style.animation_duration_sec <= 0.0F) return;
    const KeyframeRule* matched = nullptr;
    for (const GravityCssStylesheet* sh : sheets) {
        if (sh == nullptr) continue;
        for (const KeyframeRule& kf : sh->keyframes) {
            if (kf.name == style.animation_name) matched = &kf;
        }
    }
    if (matched == nullptr || matched->stops.empty()) return;

    float phase = 0.0F;
    if (opts.animation_time_sec > 0.0F) {
        if (style.animation_iteration_count > 0.0F &&
            opts.animation_time_sec >= style.animation_duration_sec * style.animation_iteration_count) {
            phase = 1.0F;
        } else {
            phase = std::fmod(opts.animation_time_sec, style.animation_duration_sec) /
                    style.animation_duration_sec;
        }
    }
    std::vector<const KeyframeStop*> sorted;
    sorted.reserve(matched->stops.size());
    for (const auto& s : matched->stops) sorted.push_back(&s);
    std::sort(sorted.begin(), sorted.end(), [](const KeyframeStop* a, const KeyframeStop* b) {
        return a->offset < b->offset;
    });

    const KeyframeStop* s0 = sorted.front();
    const KeyframeStop* s1 = sorted.back();
    for (size_t i = 0U; i + 1U < sorted.size(); ++i) {
        if (phase >= sorted[i]->offset && phase <= sorted[i + 1U]->offset) {
            s0 = sorted[i];
            s1 = sorted[i + 1U];
            break;
        }
    }
    const float span = s1->offset - s0->offset;
    const float local_t =
        (span > 1e-6F) ? std::clamp((phase - s0->offset) / span, 0.0F, 1.0F) : 1.0F;

    auto extract_stop_override = [&](const KeyframeStop* st, const std::string& prop)
        -> const Declaration* {
        const Declaration* found = nullptr;
        for (const auto& d : st->declarations) {
            if (d.name_lower == prop) found = &d;
        }
        return found;
    };

    if (const auto* d0 = extract_stop_override(s0, "opacity")) {
        float v0 = style.opacity;
        float v1 = style.opacity;
        if (parse_float_val(d0->value_tokens, v0)) {
            if (const auto* d1 = extract_stop_override(s1, "opacity")) {
                parse_float_val(d1->value_tokens, v1);
            } else {
                v1 = v0;
            }
            style.opacity = std::clamp(v0 + (v1 - v0) * local_t, 0.0F, 1.0F);
        }
    }
    if (const auto* d0 = extract_stop_override(s0, "background-color")) {
        GravityCssColor c0 = style.background_color;
        GravityCssColor c1 = style.background_color;
        if (parse_color_from_tokens(d0->value_tokens, style.color, c0)) {
            if (const auto* d1 = extract_stop_override(s1, "background-color")) {
                parse_color_from_tokens(d1->value_tokens, style.color, c1);
            } else {
                c1 = c0;
            }
            style.background_color = GravityCssColor{
                lerp_u8(c0.r, c1.r, local_t), lerp_u8(c0.g, c1.g, local_t),
                lerp_u8(c0.b, c1.b, local_t), lerp_u8(c0.a, c1.a, local_t)};
        }
    }
    if (const auto* d0 = extract_stop_override(s0, "width")) {
        GravityCssLength l0 = style.width;
        GravityCssLength l1 = style.width;
        if (parse_length_from_tokens(d0->value_tokens, elem_ctx, false, l0) &&
            l0.unit == GRAVITY_LEN_PX) {
            if (const auto* d1 = extract_stop_override(s1, "width")) {
                if (parse_length_from_tokens(d1->value_tokens, elem_ctx, false, l1) &&
                    l1.unit == GRAVITY_LEN_PX) {
                    style.width = GravityCssLength{
                        GRAVITY_LEN_PX, l0.value + (l1.value - l0.value) * local_t, 0.0F};
                }
            }
        }
    }
    if (const auto* d0 = extract_stop_override(s0, "transform")) {
        GravityCssTransform2D xf0{};
        GravityCssTransform2D xf1{};
        if (parse_transform_from_tokens(d0->value_tokens, style.font_size_px, xf0)) {
            if (const auto* d1 = extract_stop_override(s1, "transform")) {
                if (parse_transform_from_tokens(d1->value_tokens, style.font_size_px, xf1)) {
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

void apply_resolved_properties(PropMap& prop_map,
                               const GravityComputedStyle& parent_style,
                               const GravityComputedStyle& initial_style,
                               const GravityCssResolveOptions& opts,
                               const GridAreaMap& parent_grid_areas,
                               const std::vector<const GravityCssStylesheet*>& sheets,
                               GravityStyleTree* out_tree,
                               GridAreaMap* out_own_grid_areas,
                               GravityComputedStyle& style) {
    auto eval_keyword = [&](const std::string& name, bool inherited,
                            const CandidateDecl* winner) -> int {
        if (winner == nullptr) {
            return inherited ? 1 : 2; /* 1=inherit, 2=initial, 0=value */
        }
        if (is_keyword_token(winner->tokens, "inherit")) return 1;
        if (is_keyword_token(winner->tokens, "initial")) return 2;
        if (is_keyword_token(winner->tokens, "unset")) return inherited ? 1 : 2;
        (void)name;
        return 0;
    };

    /* 1. Resolve font-size first so `em` on other properties uses element's own font-size */
    {
        auto it = prop_map.find("font-size");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("font-size", true, w);
        if (mode == 1) {
            style.font_size_px = parent_style.font_size_px;
        } else if (mode == 2) {
            style.font_size_px = initial_style.font_size_px;
        } else {
            GravityCssCalcContext ctx{opts.viewport_width_px, opts.viewport_height_px,
                                      opts.root_font_px, parent_style.font_size_px,
                                      parent_style.font_size_px};
            GravityCssLength len{};
            if (parse_length_from_tokens(w->tokens, ctx, false, len)) {
                if (len.unit == GRAVITY_LEN_PERCENT) {
                    style.font_size_px = parent_style.font_size_px * len.value / 100.0F;
                } else {
                    style.font_size_px = len.value;
                }
            }
        }
        if (style.font_size_px <= 0.0F) {
            style.font_size_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
        }
    }

    const GravityCssCalcContext elem_ctx{
        opts.viewport_width_px, opts.viewport_height_px, opts.root_font_px, style.font_size_px, 0.0F};

    /* 2. Inherited properties: color, font-weight, line-height, text-align, white-space, visibility */
    {
        auto it = prop_map.find("color");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("color", true, w);
        if (mode == 1) style.color = parent_style.color;
        else if (mode == 2) style.color = initial_style.color;
        else parse_color_from_tokens(w->tokens, parent_style.color, style.color);
    }
    {
        auto it = prop_map.find("font-weight");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("font-weight", true, w);
        if (mode == 1) style.font_weight = parent_style.font_weight;
        else if (mode == 2) style.font_weight = initial_style.font_weight;
        else {
            const std::string kw = ident_lower(w->tokens);
            int32_t num = 0;
            if (kw == "bold") style.font_weight = static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_BOLD);
            else if (kw == "normal") style.font_weight = static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_NORMAL);
            else if (parse_int_val(w->tokens, num)) {
                style.font_weight = static_cast<uint16_t>(std::clamp(num, 1, 1000));
            }
        }
    }
    {
        auto it = prop_map.find("line-height");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("line-height", true, w);
        if (mode == 1) {
            style.line_height_px =
                style.font_size_px * static_cast<float>(GRAVITY_CSS_LINE_HEIGHT_SCALE_NUM) /
                static_cast<float>(GRAVITY_CSS_LINE_HEIGHT_SCALE_DEN);
        } else if (mode == 2) {
            style.line_height_px = initial_style.line_height_px;
        } else {
            float mult = 0.0F;
            GravityCssLength len{};
            if (parse_float_val(w->tokens, mult)) {
                style.line_height_px = mult * style.font_size_px;
            } else if (parse_length_from_tokens(w->tokens, elem_ctx, false, len)) {
                style.line_height_px =
                    (len.unit == GRAVITY_LEN_PERCENT) ? (style.font_size_px * len.value / 100.0F) : len.value;
            }
        }
    }
    {
        auto it = prop_map.find("text-align");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("text-align", true, w);
        if (mode == 1) style.text_align = parent_style.text_align;
        else if (mode == 2) style.text_align = initial_style.text_align;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "left" || kw == "start") style.text_align = GRAVITY_TEXT_ALIGN_LEFT;
            else if (kw == "right" || kw == "end") style.text_align = GRAVITY_TEXT_ALIGN_RIGHT;
            else if (kw == "center") style.text_align = GRAVITY_TEXT_ALIGN_CENTER;
            else if (kw == "justify") style.text_align = GRAVITY_TEXT_ALIGN_JUSTIFY;
        }
    }
    {
        auto it = prop_map.find("white-space");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("white-space", true, w);
        if (mode == 1) style.white_space = parent_style.white_space;
        else if (mode == 2) style.white_space = initial_style.white_space;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "normal") style.white_space = GRAVITY_WHITE_SPACE_NORMAL;
            else if (kw == "nowrap") style.white_space = GRAVITY_WHITE_SPACE_NOWRAP;
            else if (kw == "pre") style.white_space = GRAVITY_WHITE_SPACE_PRE;
            else if (kw == "pre-wrap") style.white_space = GRAVITY_WHITE_SPACE_PRE_WRAP;
            else if (kw == "pre-line") style.white_space = GRAVITY_WHITE_SPACE_PRE_LINE;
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

    /* 3. Non-inherited scalar, box, flex, grid properties */
    auto apply_len = [&](const std::string& prop, bool allow_auto,
                         GravityCssLength& dst, GravityCssLength init_val,
                         GravityCssLength parent_val) {
        auto it = prop_map.find(prop);
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword(prop, false, w);
        if (mode == 1) dst = parent_val;
        else if (mode == 2) dst = init_val;
        else parse_length_from_tokens(w->tokens, elem_ctx, allow_auto, dst);
    };

    apply_len("width", true, style.width, initial_style.width, parent_style.width);
    apply_len("height", true, style.height, initial_style.height, parent_style.height);
    apply_len("min-width", false, style.min_width, initial_style.min_width, parent_style.min_width);
    apply_len("max-width", false, style.max_width, initial_style.max_width, parent_style.max_width);
    apply_len("min-height", false, style.min_height, initial_style.min_height, parent_style.min_height);
    apply_len("max-height", false, style.max_height, initial_style.max_height, parent_style.max_height);

    apply_len("margin-top", true, style.margin.top, initial_style.margin.top, parent_style.margin.top);
    apply_len("margin-right", true, style.margin.right, initial_style.margin.right, parent_style.margin.right);
    apply_len("margin-bottom", true, style.margin.bottom, initial_style.margin.bottom, parent_style.margin.bottom);
    apply_len("margin-left", true, style.margin.left, initial_style.margin.left, parent_style.margin.left);

    apply_len("padding-top", false, style.padding.top, initial_style.padding.top, parent_style.padding.top);
    apply_len("padding-right", false, style.padding.right, initial_style.padding.right, parent_style.padding.right);
    apply_len("padding-bottom", false, style.padding.bottom, initial_style.padding.bottom, parent_style.padding.bottom);
    apply_len("padding-left", false, style.padding.left, initial_style.padding.left, parent_style.padding.left);

    apply_len("border-top-width", false, style.border_width.top, initial_style.border_width.top, parent_style.border_width.top);
    apply_len("border-right-width", false, style.border_width.right, initial_style.border_width.right, parent_style.border_width.right);
    apply_len("border-bottom-width", false, style.border_width.bottom, initial_style.border_width.bottom, parent_style.border_width.bottom);
    apply_len("border-left-width", false, style.border_width.left, initial_style.border_width.left, parent_style.border_width.left);

    apply_len("top", true, style.inset.top, initial_style.inset.top, parent_style.inset.top);
    apply_len("right", true, style.inset.right, initial_style.inset.right, parent_style.inset.right);
    apply_len("bottom", true, style.inset.bottom, initial_style.inset.bottom, parent_style.inset.bottom);
    apply_len("left", true, style.inset.left, initial_style.inset.left, parent_style.inset.left);

    auto apply_radius = [&](const std::string& prop, float& dst) {
        GravityCssLength len{GRAVITY_LEN_PX, dst, 0.0F};
        auto it = prop_map.find(prop);
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        if (w != nullptr && parse_length_from_tokens(w->tokens, elem_ctx, false, len)) {
            dst = len.value;
        }
    };
    apply_radius("border-top-left-radius", style.border_radius.top_left);
    apply_radius("border-top-right-radius", style.border_radius.top_right);
    apply_radius("border-bottom-right-radius", style.border_radius.bottom_right);
    apply_radius("border-bottom-left-radius", style.border_radius.bottom_left);

    auto apply_color_prop = [&](const std::string& prop, GravityCssColor& dst,
                                GravityCssColor init_val) {
        auto it = prop_map.find(prop);
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword(prop, false, w);
        if (mode == 2) dst = init_val;
        else if (mode == 0) parse_color_from_tokens(w->tokens, style.color, dst);
    };
    apply_color_prop("background-color", style.background_color, initial_style.background_color);
    apply_color_prop("border-top-color", style.border_top_color, style.color);
    apply_color_prop("border-right-color", style.border_right_color, style.color);
    apply_color_prop("border-bottom-color", style.border_bottom_color, style.color);
    apply_color_prop("border-left-color", style.border_left_color, style.color);

    static constexpr std::array<std::string_view, 4> kBorderStyleProps = {
        "border-top-style", "border-right-style", "border-bottom-style", "border-left-style"};
    for (size_t edge = 0U; edge < kBorderStyleProps.size(); ++edge) {
        if (auto it = prop_map.find(std::string(kBorderStyleProps[edge])); it != prop_map.end()) {
            if (const CandidateDecl* w = select_winning_candidate(it->second)) {
                style.border_style[edge] = parse_border_style_kw(ident_lower(w->tokens));
            }
        }
    }
    if (auto it = prop_map.find("background-image"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            parse_linear_gradient_from_tokens(w->tokens, style.color, style.background_gradient);
        }
    }
    if (auto it = prop_map.find("box-shadow"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            parse_box_shadow_from_tokens(w->tokens, style.color, elem_ctx, style.box_shadow);
        }
    }
    if (auto it = prop_map.find("transform"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            parse_transform_from_tokens(w->tokens, style.font_size_px, style.transform);
        }
    }
    if (auto it = prop_map.find("table-layout"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "fixed") style.table_layout = GRAVITY_TABLE_LAYOUT_FIXED;
            else if (kw == "auto") style.table_layout = GRAVITY_TABLE_LAYOUT_AUTO;
        }
    }
    if (auto it = prop_map.find("border-collapse"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "collapse") style.border_collapse = GRAVITY_BORDER_COLLAPSE_COLLAPSE;
            else if (kw == "separate") style.border_collapse = GRAVITY_BORDER_COLLAPSE_SEPARATE;
        }
    }
    if (auto it = prop_map.find("border-spacing"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            const auto parts = split_tokens_by_space(w->tokens);
            GravityCssLength lx{};
            GravityCssLength ly{};
            if (!parts.empty() && parse_length_from_tokens(parts[0], elem_ctx, false, lx)) {
                style.border_spacing_x_px = lx.value;
                style.border_spacing_y_px = lx.value;
            }
            if (parts.size() >= 2U && parse_length_from_tokens(parts[1], elem_ctx, false, ly)) {
                style.border_spacing_y_px = ly.value;
            }
        }
    }

    if (auto it = prop_map.find("display"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "none") style.display = GRAVITY_DISPLAY_NONE;
            else if (kw == "block" || kw == "flow-root") style.display = GRAVITY_DISPLAY_BLOCK;
            else if (kw == "inline") style.display = GRAVITY_DISPLAY_INLINE;
            else if (kw == "inline-block") style.display = GRAVITY_DISPLAY_INLINE_BLOCK;
            else if (kw == "flex") style.display = GRAVITY_DISPLAY_FLEX;
            else if (kw == "inline-flex") style.display = GRAVITY_DISPLAY_INLINE_FLEX;
            else if (kw == "grid") style.display = GRAVITY_DISPLAY_GRID;
            else if (kw == "inline-grid") style.display = GRAVITY_DISPLAY_INLINE_GRID;
            else if (kw == "list-item") style.display = GRAVITY_DISPLAY_LIST_ITEM;
            else if (kw == "table") style.display = GRAVITY_DISPLAY_TABLE;
            else if (kw == "table-row") style.display = GRAVITY_DISPLAY_TABLE_ROW;
            else if (kw == "table-cell") style.display = GRAVITY_DISPLAY_TABLE_CELL;
        }
    }
    if (auto it = prop_map.find("position"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "static") style.position = GRAVITY_POSITION_STATIC;
            else if (kw == "relative") style.position = GRAVITY_POSITION_RELATIVE;
            else if (kw == "absolute") style.position = GRAVITY_POSITION_ABSOLUTE;
            else if (kw == "fixed") style.position = GRAVITY_POSITION_FIXED;
            else if (kw == "sticky") style.position = GRAVITY_POSITION_STICKY;
        }
    }
    if (auto it = prop_map.find("box-sizing"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "border-box") style.box_sizing = GRAVITY_BOX_SIZING_BORDER_BOX;
            else if (kw == "content-box") style.box_sizing = GRAVITY_BOX_SIZING_CONTENT_BOX;
        }
    }
    if (auto it = prop_map.find("float"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "left") style.float_mode = GRAVITY_FLOAT_LEFT;
            else if (kw == "right") style.float_mode = GRAVITY_FLOAT_RIGHT;
            else if (kw == "none") style.float_mode = GRAVITY_FLOAT_NONE;
        }
    }
    if (auto it = prop_map.find("clear"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "left") style.clear_mode = GRAVITY_CLEAR_LEFT;
            else if (kw == "right") style.clear_mode = GRAVITY_CLEAR_RIGHT;
            else if (kw == "both") style.clear_mode = GRAVITY_CLEAR_BOTH;
            else if (kw == "none") style.clear_mode = GRAVITY_CLEAR_NONE;
        }
    }
    if (auto it = prop_map.find("overflow"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            const std::string kw = ident_lower(w->tokens);
            GravityCssOverflow ov = GRAVITY_OVERFLOW_VISIBLE;
            if (kw == "hidden") ov = GRAVITY_OVERFLOW_HIDDEN;
            else if (kw == "scroll") ov = GRAVITY_OVERFLOW_SCROLL;
            else if (kw == "auto") ov = GRAVITY_OVERFLOW_AUTO;
            style.overflow_x = ov;
            style.overflow_y = ov;
        }
    }
    if (auto it = prop_map.find("opacity"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            float op = 1.0F;
            if (parse_float_val(w->tokens, op)) {
                style.opacity = std::clamp(op, 0.0F, 1.0F);
            }
        }
    }
    if (auto it = prop_map.find("z-index"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            int32_t zi = 0;
            if (parse_int_val(w->tokens, zi)) {
                style.z_index = zi;
                style.has_z_index = true;
            }
        }
    }
    /* Flex properties */
    if (auto it = prop_map.find("flex-direction"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "row") style.flex_direction = GRAVITY_FLEX_ROW;
            else if (kw == "row-reverse") style.flex_direction = GRAVITY_FLEX_ROW_REVERSE;
            else if (kw == "column") style.flex_direction = GRAVITY_FLEX_COLUMN;
            else if (kw == "column-reverse") style.flex_direction = GRAVITY_FLEX_COLUMN_REVERSE;
        }
    }
    if (auto it = prop_map.find("flex-wrap"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "nowrap") style.flex_wrap = GRAVITY_FLEX_NOWRAP;
            else if (kw == "wrap") style.flex_wrap = GRAVITY_FLEX_WRAP;
            else if (kw == "wrap-reverse") style.flex_wrap = GRAVITY_FLEX_WRAP_REVERSE;
        }
    }
    if (auto it = prop_map.find("justify-content"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            style.justify_content = parse_align_kw(ident_lower(w->tokens), GRAVITY_ALIGN_FLEX_START);
        }
    }
    if (auto it = prop_map.find("align-items"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            style.align_items = parse_align_kw(ident_lower(w->tokens), GRAVITY_ALIGN_STRETCH);
        }
    }
    if (auto it = prop_map.find("align-content"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            style.align_content = parse_align_kw(ident_lower(w->tokens), GRAVITY_ALIGN_STRETCH);
        }
    }
    if (auto it = prop_map.find("align-self"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            const std::string kw = ident_lower(w->tokens);
            if (kw != "auto") {
                style.align_self = parse_align_kw(kw, GRAVITY_ALIGN_STRETCH);
                style.has_align_self = true;
            }
        }
    }
    if (auto it = prop_map.find("flex-grow"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            float fg = 0.0F;
            if (parse_float_val(w->tokens, fg)) style.flex_grow = std::max(0.0F, fg);
        }
    }
    if (auto it = prop_map.find("flex-shrink"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            float fs = 1.0F;
            if (parse_float_val(w->tokens, fs)) style.flex_shrink = std::max(0.0F, fs);
        }
    }
    if (auto it = prop_map.find("order"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            parse_int_val(w->tokens, style.order);
        }
    }
    apply_len("flex-basis", true, style.flex_basis, initial_style.flex_basis, parent_style.flex_basis);
    apply_len("row-gap", false, style.row_gap, initial_style.row_gap, parent_style.row_gap);
    apply_len("column-gap", false, style.column_gap, initial_style.column_gap, parent_style.column_gap);

    /* Grid template tracks & placement */
    if (auto it = prop_map.find("grid-template-columns"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            std::vector<GravityCssGridTrack> tracks;
            parse_grid_track_list(w->tokens, elem_ctx, tracks);
            if (!tracks.empty()) {
                style.grid_cols_offset = static_cast<uint32_t>(out_tree->grid_tracks.size());
                style.grid_cols_count = static_cast<uint32_t>(tracks.size());
                for (const auto& tr : tracks) out_tree->grid_tracks.push_back(tr);
            }
        }
    }
    if (auto it = prop_map.find("grid-template-rows"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            std::vector<GravityCssGridTrack> tracks;
            parse_grid_track_list(w->tokens, elem_ctx, tracks);
            if (!tracks.empty()) {
                style.grid_rows_offset = static_cast<uint32_t>(out_tree->grid_tracks.size());
                style.grid_rows_count = static_cast<uint32_t>(tracks.size());
                for (const auto& tr : tracks) out_tree->grid_tracks.push_back(tr);
            }
        }
    }
    if (auto it = prop_map.find("grid-column"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            parse_grid_line_pair(w->tokens, style.grid_col_start, style.grid_col_end);
        }
    }
    if (auto it = prop_map.find("grid-row"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            parse_grid_line_pair(w->tokens, style.grid_row_start, style.grid_row_end);
        }
    }
    if (auto it = prop_map.find("grid-auto-flow"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            for (const auto& tk : w->tokens) {
                if (tk.kind == TokenKind::Ident && ascii_lower(tk.text) == "dense") {
                    style.grid_auto_flow_dense = true;
                }
            }
        }
    }
    if (out_own_grid_areas != nullptr) {
        if (auto it = prop_map.find("grid-template-areas"); it != prop_map.end()) {
            if (const CandidateDecl* w = select_winning_candidate(it->second)) {
                parse_grid_template_areas(w->tokens, *out_own_grid_areas);
            }
        }
    }
    if (auto it = prop_map.find("grid-area"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            if (w->tokens.size() == 1U && w->tokens[0].kind == TokenKind::Ident) {
                auto git = parent_grid_areas.find(w->tokens[0].text);
                if (git != parent_grid_areas.end()) {
                    style.grid_row_start = git->second.row_start;
                    style.grid_row_end = git->second.row_end;
                    style.grid_col_start = git->second.col_start;
                    style.grid_col_end = git->second.col_end;
                }
            }
        }
    }
    if (auto it = prop_map.find("animation-name"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            if (w->tokens.size() == 1U && w->tokens[0].kind == TokenKind::Ident &&
                ascii_lower(w->tokens[0].text) != "none") {
                const std::string& nm = w->tokens[0].text;
                const size_t n = std::min(nm.size(), static_cast<size_t>(GRAVITY_CSS_ANIM_NAME_MAX - 1));
                std::memcpy(style.animation_name, nm.data(), n);
                style.animation_name[n] = '\0';
            }
        }
    }
    if (auto it = prop_map.find("animation-duration"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            parse_duration_sec(w->tokens, style.animation_duration_sec);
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
    apply_keyframe_animation(sheets, opts, elem_ctx, style);
}

void resolve_pseudo_element_for_node(const GravityDocument* doc,
                                     GravityNodeId node,
                                     uint64_t parent_bloom,
                                     PseudoElementKind target_pseudo,
                                     const GravityComputedStyle& parent_style,
                                     const VarMap& parent_vars,
                                     const GravityComputedStyle& initial_style,
                                     const GravityCssResolveOptions& opts,
                                     const GridAreaMap& parent_grid_areas,
                                     const std::vector<const GravityCssStylesheet*>& sheets,
                                     GravityStyleTree* out_tree,
                                     bool& out_has_pseudo,
                                     GravityComputedStyle& out_pseudo_style,
                                     std::string& out_pseudo_text) {
    out_has_pseudo = false;
    out_pseudo_text.clear();

    PropMap prop_map;
    size_t total_expansions = 0U;
    for (size_t si = 0U; si < sheets.size(); ++si) {
        const GravityCssStylesheet* sheet = sheets[si];
        if (sheet == nullptr) continue;
        for (const StyleRule& rule : sheet->rules) {
            if (!rule.media_query.empty() && !eval_media_query(rule.media_query, opts)) continue;
            GravityCssSpecificity best_spec{};
            bool matched = false;
            for (const ComplexSelector& sel : rule.selectors) {
                if (selector_matches_element_with_state(
                        sel, doc, node, parent_bloom, target_pseudo,
                        opts.interaction_states, opts.interaction_state_count)) {
                    if (!matched || gravity_css_specificity_pack(sel.specificity) >
                                        gravity_css_specificity_pack(best_spec)) {
                        best_spec = sel.specificity;
                    }
                    matched = true;
                }
            }
            if (!matched) continue;
            const uint64_t spec_u64 = gravity_css_specificity_pack(best_spec);
            for (uint32_t di = 0U; di < rule.declarations.size(); ++di) {
                const Declaration& d = rule.declarations[di];
                if (d.name_lower.starts_with("--")) continue;
                CascadeKey k;
                k.tier = compute_tier(rule.origin, d.important, false);
                k.layer_rank = rule.layer_rank;
                k.is_layered = !rule.layer_name.empty();
                k.important = d.important;
                k.specificity = spec_u64;
                k.sheet_index = static_cast<uint32_t>(si);
                k.source_order = rule.source_order;
                k.decl_index = di;
                std::vector<Token> expanded;
                std::unordered_set<std::string> visiting;
                if (substitute_vars(d.value_tokens, parent_vars, 0U, opts.max_var_expansions,
                                    total_expansions, visiting, expanded)) {
                    collect_expanded_declaration(prop_map, d.name_lower, expanded, k);
                }
            }
        }
    }

    auto content_it = prop_map.find("content");
    if (content_it == prop_map.end()) return;
    const CandidateDecl* content_win = select_winning_candidate(content_it->second);
    if (content_win == nullptr || content_win->tokens.empty()) return;
    if (is_keyword_token(content_win->tokens, "none") ||
        is_keyword_token(content_win->tokens, "normal")) {
        return;
    }
    for (const Token& ct : content_win->tokens) {
        if (ct.kind == TokenKind::String) out_pseudo_text.append(ct.text);
    }

    out_has_pseudo = true;
    out_pseudo_style = initial_style;
    out_pseudo_style.color = parent_style.color;
    out_pseudo_style.font_size_px = parent_style.font_size_px;
    out_pseudo_style.line_height_px = parent_style.line_height_px;
    out_pseudo_style.font_weight = parent_style.font_weight;
    out_pseudo_style.direction = parent_style.direction;
    apply_resolved_properties(prop_map, parent_style, initial_style, opts, parent_grid_areas,
                              sheets, out_tree, nullptr, out_pseudo_style);
}

void resolve_node_recursive(const GravityDocument* doc,
                            GravityNodeId node,
                            const GravityComputedStyle& parent_style,
                            const VarMap& parent_vars,
                            uint64_t parent_bloom,
                            const GridAreaMap& parent_grid_areas,
                            const std::vector<const GravityCssStylesheet*>& sheets,
                            const GravityCssResolveOptions& opts,
                            const GravityComputedStyle& initial_style,
                            GravityStyleTree* out_tree) {
    if (node == GRAVITY_NODE_INVALID) return;
    const GravityNodeKind kind = gravity_dom_node_kind(doc, node);

    GravityComputedStyle style = initial_style;
    VarMap node_vars = parent_vars;
    uint64_t self_bloom = parent_bloom;
    GridAreaMap own_grid_areas;

    if (kind == GRAVITY_NODE_ELEMENT) {
        const std::string tag = ascii_lower(
            gravity_dom_node_tag_name(doc, node).data != nullptr
                ? std::string_view{gravity_dom_node_tag_name(doc, node).data,
                                   gravity_dom_node_tag_name(doc, node).length}
                : std::string_view{});
        bloom_add_string(self_bloom, tag);

        /* HTML `dir="rtl|ltr"` presentational fallback before CSS declarations */
        GravityComputedStyle inherited_base = parent_style;
        const size_t nattrs = gravity_dom_element_attr_count(doc, node);
        for (size_t ai = 0U; ai < nattrs; ++ai) {
            GravityAttrView av{};
            if (gravity_dom_element_attr_at(doc, node, ai, &av) &&
                av.name_str.data != nullptr &&
                gravity_str_eq_ascii_ci(av.name_str, GravityStrSpan{"dir", 3U}) &&
                av.value.data != nullptr) {
                if (gravity_str_eq_ascii_ci(av.value, GravityStrSpan{"rtl", 3U})) {
                    inherited_base.direction = GRAVITY_DIRECTION_RTL;
                } else if (gravity_str_eq_ascii_ci(av.value, GravityStrSpan{"ltr", 3U})) {
                    inherited_base.direction = GRAVITY_DIRECTION_LTR;
                }
                break;
            }
        }

        struct RawCand {
            CascadeKey key;
            const Declaration* decl;
            Declaration inline_storage;
            bool is_custom = false;
        };
        std::vector<std::pair<std::string, RawCand>> raw_decls;

        /* Match stylesheet rules using precomputed ancestor Bloom mask */
        for (size_t si = 0U; si < sheets.size(); ++si) {
            const GravityCssStylesheet* sheet = sheets[si];
            if (sheet == nullptr) continue;
            for (const StyleRule& rule : sheet->rules) {
                if (!rule.media_query.empty() && !eval_media_query(rule.media_query, opts)) {
                    continue;
                }
                GravityCssSpecificity best_spec{};
                bool matched = false;
                for (const ComplexSelector& sel : rule.selectors) {
                    if (selector_matches_element_with_state(
                            sel, doc, node, parent_bloom, PseudoElementKind::None,
                            opts.interaction_states, opts.interaction_state_count)) {
                        if (!matched || gravity_css_specificity_pack(sel.specificity) >
                                            gravity_css_specificity_pack(best_spec)) {
                            best_spec = sel.specificity;
                        }
                        matched = true;
                    }
                }
                if (!matched) continue;

                const uint64_t spec_u64 = gravity_css_specificity_pack(best_spec);
                for (uint32_t di = 0U; di < rule.declarations.size(); ++di) {
                    const Declaration& d = rule.declarations[di];
                    CascadeKey k;
                    k.tier = compute_tier(rule.origin, d.important, false);
                    k.layer_rank = rule.layer_rank;
                    k.is_layered = !rule.layer_name.empty();
                    k.important = d.important;
                    k.specificity = spec_u64;
                    k.sheet_index = static_cast<uint32_t>(si);
                    k.source_order = rule.source_order;
                    k.decl_index = di;
                    raw_decls.push_back({d.name_lower, RawCand{k, &d, {}, d.name_lower.starts_with("--")}});
                }
            }
        }

        /* Inline style="" attribute */
        std::vector<Declaration> inline_decls;
        GravityStrSpan inline_sp{};
        if (gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_STYLE, &inline_sp) &&
            inline_sp.length > 0U) {
            std::vector<Token> itoks;
            tokenize_css(std::string_view(inline_sp.data, inline_sp.length), itoks);
            parse_declaration_tokens(itoks, inline_decls);
            for (uint32_t di = 0U; di < inline_decls.size(); ++di) {
                CascadeKey k;
                k.tier = compute_tier(GRAVITY_CSS_ORIGIN_AUTHOR, inline_decls[di].important, true);
                k.important = inline_decls[di].important;
                k.sheet_index = UINT32_MAX;
                k.decl_index = di;
                const std::string nm = inline_decls[di].name_lower;
                raw_decls.push_back(
                    {nm, RawCand{k, nullptr, inline_decls[di], nm.starts_with("--")}});
            }
        }

        /* Pass A: resolve winning custom properties (--*) before var() expansion */
        std::unordered_map<std::string, std::vector<CandidateDecl>> custom_cands;
        for (const auto& entry : raw_decls) {
            if (!entry.second.is_custom) continue;
            const Declaration& d = entry.second.decl != nullptr ? *entry.second.decl
                                                                : entry.second.inline_storage;
            custom_cands[entry.first].push_back(CandidateDecl{entry.second.key, d.value_tokens});
        }
        for (auto& [var_name, cvec] : custom_cands) {
            if (const CandidateDecl* w = select_winning_candidate(cvec)) {
                node_vars[var_name] = w->tokens;
            }
        }

        /* Pass B: expand var() tokens and flatten shorthands into PropMap */
        PropMap prop_map;
        size_t total_expansions = 0U;
        for (const auto& entry : raw_decls) {
            if (entry.second.is_custom) continue;
            const Declaration& d = entry.second.decl != nullptr ? *entry.second.decl
                                                                : entry.second.inline_storage;
            std::vector<Token> expanded;
            std::unordered_set<std::string> visiting;
            if (!substitute_vars(d.value_tokens, node_vars, 0U, opts.max_var_expansions,
                                 total_expansions, visiting, expanded)) {
                continue;
            }
            collect_expanded_declaration(prop_map, entry.first, expanded, entry.second.key);
        }

        apply_resolved_properties(prop_map, inherited_base, initial_style, opts, parent_grid_areas,
                                  sheets, out_tree, &own_grid_areas, style);
        if (node < out_tree->styles.size()) {
            out_tree->styles[node] = style;
            if (style.display != GRAVITY_DISPLAY_NONE) {
                bool hb = false;
                resolve_pseudo_element_for_node(
                    doc, node, parent_bloom, PseudoElementKind::Before, style, node_vars,
                    initial_style, opts, parent_grid_areas, sheets, out_tree, hb,
                    out_tree->before_styles[node], out_tree->before_texts[node]);
                out_tree->has_before[node] = hb;

                bool ha = false;
                resolve_pseudo_element_for_node(
                    doc, node, parent_bloom, PseudoElementKind::After, style, node_vars,
                    initial_style, opts, parent_grid_areas, sheets, out_tree, ha,
                    out_tree->after_styles[node], out_tree->after_texts[node]);
                out_tree->has_after[node] = ha;
            }
        }
    } else if (kind == GRAVITY_NODE_TEXT) {
        style = parent_style;
        if (node < out_tree->styles.size()) {
            out_tree->styles[node] = style;
        }
    } else {
        if (node < out_tree->styles.size()) {
            out_tree->styles[node] = parent_style;
        }
    }

    /* Update Bloom filter with element id/classes before visiting children */
    if (kind == GRAVITY_NODE_ELEMENT) {
        GravityStrSpan id_sp{};
        if (gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_ID, &id_sp) &&
            id_sp.length > 0U) {
            bloom_add_string(self_bloom, std::string("#").append(id_sp.data, id_sp.length));
        }
        GravityStrSpan cls_sp{};
        if (gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_CLASS, &cls_sp) &&
            cls_sp.length > 0U) {
            const std::string_view csv(cls_sp.data, cls_sp.length);
            size_t p = 0U;
            while (p < csv.size()) {
                while (p < csv.size() && csv[p] == ' ') ++p;
                const size_t s = p;
                while (p < csv.size() && csv[p] != ' ') ++p;
                if (p > s) bloom_add_string(self_bloom, std::string(".").append(csv.substr(s, p - s)));
            }
        }
    }

    for (GravityNodeId ch = gravity_dom_node_first_child(doc, node);
         ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_next_sibling(doc, ch)) {
        resolve_node_recursive(doc, ch, style, node_vars, self_bloom, own_grid_areas, sheets,
                               opts, initial_style, out_tree);
    }
}

void collect_style_elements(const GravityDocument* doc,
                            GravityNodeId node,
                            std::vector<std::string>& out_css) {
    if (node == GRAVITY_NODE_INVALID) return;
    if (gravity_dom_node_kind(doc, node) == GRAVITY_NODE_ELEMENT &&
        gravity_dom_node_local_name(doc, node) == GRAVITY_ATOM_STYLE) {
        std::string buf;
        for (GravityNodeId ch = gravity_dom_node_first_child(doc, node);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_next_sibling(doc, ch)) {
            if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_TEXT) {
                const GravityStrSpan sp = gravity_dom_node_text(doc, ch);
                if (sp.data != nullptr && sp.length > 0U) buf.append(sp.data, sp.length);
            }
        }
        if (!buf.empty()) out_css.push_back(std::move(buf));
    }
    for (GravityNodeId ch = gravity_dom_node_first_child(doc, node);
         ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_next_sibling(doc, ch)) {
        collect_style_elements(doc, ch, out_css);
    }
}

} /* namespace */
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
    st.border_style[0] = GRAVITY_BORDER_SOLID;
    st.border_style[1] = GRAVITY_BORDER_SOLID;
    st.border_style[2] = GRAVITY_BORDER_SOLID;
    st.border_style[3] = GRAVITY_BORDER_SOLID;
    st.transform = GravityCssTransform2D{false, 1.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F};
    st.animation_iteration_count = 1.0F;
    st.opacity = 1.0F;
    st.font_size_px = fs;
    st.line_height_px = fs * static_cast<float>(GRAVITY_CSS_LINE_HEIGHT_SCALE_NUM) /
                        static_cast<float>(GRAVITY_CSS_LINE_HEIGHT_SCALE_DEN);
    st.font_weight = static_cast<uint16_t>(GRAVITY_CSS_FONT_WEIGHT_NORMAL);
    st.flex_shrink = 1.0F;
    st.flex_basis = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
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
    if (doc == nullptr || out_styles == nullptr || (sheets == nullptr && sheet_count > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    *out_styles = nullptr;

    const GravityCssResolveOptions opts =
        options != nullptr ? *options : gravity_css_default_resolve_options();
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();

    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityStyleTree), alignof(GravityStyleTree));
    if (mem == nullptr) return GRAVITY_ERR_OOM;
    auto* tree = new (mem) GravityStyleTree();
    tree->allocator = alloc;
    tree->fallback_style = gravity_css_initial_computed_style(opts.root_font_px);

    const size_t node_cap = gravity_document_node_count(doc) + 1U;
    tree->styles.assign(node_cap, tree->fallback_style);
    tree->before_styles.assign(node_cap, tree->fallback_style);
    tree->after_styles.assign(node_cap, tree->fallback_style);
    tree->has_before.assign(node_cap, false);
    tree->has_after.assign(node_cap, false);
    tree->before_texts.resize(node_cap);
    tree->after_texts.resize(node_cap);

    GravityCssStylesheet* ua_sheet = nullptr;
    std::vector<const GravityCssStylesheet*> merged_sheets;
    if (opts.apply_ua_stylesheet) {
        if (gravity_css_parse_stylesheet(gravity::css_internal::kUserAgentCss,
                                         std::strlen(gravity::css_internal::kUserAgentCss),
                                         GRAVITY_CSS_ORIGIN_USER_AGENT, alloc, &ua_sheet) == GRAVITY_OK) {
            merged_sheets.push_back(ua_sheet);
        }
    }
    for (size_t i = 0U; i < sheet_count; ++i) {
        if (sheets[i] != nullptr) merged_sheets.push_back(sheets[i]);
    }

    const GravityComputedStyle initial = tree->fallback_style;
    const gravity::css_internal::VarMap empty_vars;
    const gravity::css_internal::GridAreaMap empty_areas;
    gravity::css_internal::resolve_node_recursive(doc, gravity_document_root(doc), initial,
                                                  empty_vars, 0ULL, empty_areas, merged_sheets, opts,
                                                  initial, tree);

    gravity_css_stylesheet_destroy(ua_sheet);
    *out_styles = tree;
    return GRAVITY_OK;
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

    std::vector<std::string> style_texts;
    gravity::css_internal::collect_style_elements(doc, gravity_document_root(doc), style_texts);

    std::vector<GravityCssStylesheet*> parsed_doc_sheets;
    std::vector<const GravityCssStylesheet*> combined;
    for (const std::string& css : style_texts) {
        GravityCssStylesheet* s = nullptr;
        if (gravity_css_parse_stylesheet(css.data(), css.size(), GRAVITY_CSS_ORIGIN_AUTHOR, alloc, &s) ==
            GRAVITY_OK) {
            parsed_doc_sheets.push_back(s);
            combined.push_back(s);
        }
    }
    for (size_t i = 0U; i < extra_sheet_count; ++i) {
        if (extra_sheets != nullptr && extra_sheets[i] != nullptr) combined.push_back(extra_sheets[i]);
    }

    const GravityStatus st = gravity_css_resolve_styles(
        doc, combined.data(), combined.size(), options, alloc, out_styles);
    for (GravityCssStylesheet* s : parsed_doc_sheets) {
        gravity_css_stylesheet_destroy(s);
    }
    return st;
}

void gravity_css_style_tree_destroy(GravityStyleTree* tree) {
    if (tree == nullptr) return;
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

const GravityCssGridTrack* gravity_css_grid_cols_for_node(const GravityStyleTree* tree,
                                                          GravityNodeId node,
                                                          size_t* out_count) {
    if (out_count != nullptr) *out_count = 0U;
    if (tree == nullptr || node >= tree->styles.size()) return nullptr;
    const GravityComputedStyle& st = tree->styles[node];
    if (st.grid_cols_count == 0U ||
        static_cast<size_t>(st.grid_cols_offset) + st.grid_cols_count > tree->grid_tracks.size()) {
        return nullptr;
    }
    if (out_count != nullptr) *out_count = st.grid_cols_count;
    return &tree->grid_tracks[st.grid_cols_offset];
}

const GravityCssGridTrack* gravity_css_grid_rows_for_node(const GravityStyleTree* tree,
                                                          GravityNodeId node,
                                                          size_t* out_count) {
    if (out_count != nullptr) *out_count = 0U;
    if (tree == nullptr || node >= tree->styles.size()) return nullptr;
    const GravityComputedStyle& st = tree->styles[node];
    if (st.grid_rows_count == 0U ||
        static_cast<size_t>(st.grid_rows_offset) + st.grid_rows_count > tree->grid_tracks.size()) {
        return nullptr;
    }
    if (out_count != nullptr) *out_count = st.grid_rows_count;
    return &tree->grid_tracks[st.grid_rows_offset];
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

} /* extern "C" */
