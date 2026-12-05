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
[hidden], head, style, script, meta, link, title, template, noscript {
    display: none;
}
table { display: table; }
thead { display: table-header-group; }
tbody { display: table-row-group; }
tfoot { display: table-footer-group; }
caption { display: table-caption; }
tr { display: table-row; }
td, th { display: table-cell; }
li { display: list-item; }
strong, b, th, h1, h2, h3, h4, h5, h6 { font-weight: 700; }
em, i, cite, var, dfn, address { font-style: italic; }
bdo { unicode-bidi: bidi-override; }
u, ins { text-decoration-line: underline; }
s, strike, del { text-decoration-line: line-through; }
pre, code, kbd, samp { font-family: monospace; }
h1 { font-size: 32px; margin-top: 12px; margin-bottom: 12px; }
h2 { font-size: 24px; margin-top: 10px; margin-bottom: 10px; }
h3 { font-size: 20px; margin-top: 8px; margin-bottom: 8px; }
h4 { font-size: 16px; margin-top: 6px; margin-bottom: 6px; }
p, ul, ol, pre, blockquote { margin-top: 8px; margin-bottom: 8px; }
ul, ol { padding-left: 40px; }
ul { list-style-type: disc; }
ol { list-style-type: decimal; }
blockquote { margin-left: 40px; margin-right: 40px; }
dd { margin-left: 40px; }
a[href] { color: #0000EE; text-decoration-line: underline; }
hr { border-top-width: 1px; border-top-style: solid; }
body { margin: 8px; }
)CSS";

struct CascadeKey {
    uint8_t tier = 0U; /* 0:UA, 1:User, 2:Author, 3:Inline, 4:Author!imp, 5:Inline!imp, 6:User!imp, 7:UA!imp */
    uint32_t layer_rank = UINT32_MAX;
    uint32_t layer_uid = UINT32_MAX;
    bool is_layered = false;
    bool important = false;
    uint64_t specificity = 0ULL;
    uint32_t sheet_index = 0U;
    uint32_t source_order = 0U;
    uint32_t decl_index = 0U;
};

struct GlobalLayerNode {
    std::string segment;
    uint32_t uid = 0U;
    uint32_t post_rank = UINT32_MAX;
    std::vector<size_t> children;
};

struct GlobalLayerRegistry {
    std::vector<GlobalLayerNode> nodes;
    std::vector<std::unordered_map<std::string, uint32_t>> sheet_layer_ranks;
    std::vector<std::unordered_map<std::string, uint32_t>> sheet_layer_uids;

    size_t find_or_add_child(size_t parent_idx, std::string_view seg) {
        for (size_t ch : nodes[parent_idx].children) {
            if (nodes[ch].segment == seg) return ch;
        }
        const size_t ni = nodes.size();
        GlobalLayerNode node;
        node.segment = std::string(seg);
        node.uid = static_cast<uint32_t>(ni);
        nodes.push_back(std::move(node));
        nodes[parent_idx].children.push_back(ni);
        return ni;
    }

    size_t walk_path(size_t base_idx,
                     std::string_view dotted_path,
                     size_t sheet_idx,
                     std::vector<size_t>* pushed_path = nullptr) {
        size_t cur = base_idx;
        size_t pos = 0U;
        while (pos < dotted_path.size()) {
            const size_t dot = dotted_path.find('.', pos);
            const std::string_view raw_seg =
                (dot == std::string_view::npos) ? dotted_path.substr(pos)
                                                : dotted_path.substr(pos, dot - pos);
            std::string seg(raw_seg);
            if (seg.starts_with("__anon_")) {
                seg = "__s" + std::to_string(sheet_idx) + "_" + seg;
            }
            if (!seg.empty()) {
                cur = find_or_add_child(cur, seg);
                if (pushed_path != nullptr) pushed_path->push_back(cur);
            }
            if (dot == std::string_view::npos) break;
            pos = dot + 1U;
        }
        return cur;
    }

    void assign_postorder(size_t idx, uint32_t& next_rank) {
        for (size_t ch : nodes[idx].children) {
            assign_postorder(ch, next_rank);
        }
        if (idx != 0U) {
            nodes[idx].post_rank = next_rank++;
        }
    }

    void build(const std::vector<const GravityCssStylesheet*>& sheets) {
        nodes.clear();
        nodes.push_back(GlobalLayerNode{"<root>", 0U, UINT32_MAX, {}});
        sheet_layer_ranks.assign(sheets.size(), {});
        sheet_layer_uids.assign(sheets.size(), {});

        std::vector<std::unordered_map<std::string, size_t>> sheet_raw_node(sheets.size());
        for (size_t si = 0U; si < sheets.size(); ++si) {
            const GravityCssStylesheet* sh = sheets[si];
            if (sh == nullptr) continue;
            std::vector<size_t> node_stack{0U};
            std::vector<std::string> raw_stack{""};
            std::vector<size_t> block_depths;
            for (const LayerOp& op : sh->layer_ops) {
                if (op.kind == LayerOp::Kind::DeclareName) {
                    const size_t target = walk_path(node_stack.back(), op.raw_name, si);
                    const std::string full_raw =
                        raw_stack.back().empty() ? op.raw_name
                                                 : (raw_stack.back() + "." + op.raw_name);
                    sheet_raw_node[si][full_raw] = target;
                } else if (op.kind == LayerOp::Kind::EnterBlock) {
                    std::vector<size_t> pushed;
                    const size_t target = walk_path(node_stack.back(), op.raw_name, si, &pushed);
                    const std::string full_raw =
                        raw_stack.back().empty() ? op.raw_name
                                                 : (raw_stack.back() + "." + op.raw_name);
                    sheet_raw_node[si][full_raw] = target;
                    block_depths.push_back(pushed.size());
                    for (size_t ni : pushed) node_stack.push_back(ni);
                    raw_stack.push_back(full_raw);
                } else if (op.kind == LayerOp::Kind::ExitBlock) {
                    const size_t pop_n = block_depths.empty() ? 0U : block_depths.back();
                    if (!block_depths.empty()) block_depths.pop_back();
                    for (size_t p = 0U; p < pop_n && node_stack.size() > 1U; ++p) {
                        node_stack.pop_back();
                    }
                    if (raw_stack.size() > 1U) raw_stack.pop_back();
                }
            }
            /* Also ensure any rule.layer_name without explicit op is registered */
            for (const StyleRule& r : sh->rules) {
                if (!r.layer_name.empty() && !sheet_raw_node[si].contains(r.layer_name)) {
                    sheet_raw_node[si][r.layer_name] = walk_path(0U, r.layer_name, si);
                }
            }
        }
        uint32_t next_rank = 0U;
        assign_postorder(0U, next_rank);
        for (size_t si = 0U; si < sheets.size(); ++si) {
            for (const auto& [raw_nm, ni] : sheet_raw_node[si]) {
                sheet_layer_ranks[si][raw_nm] = nodes[ni].post_rank;
                sheet_layer_uids[si][raw_nm] = nodes[ni].uid;
            }
        }
    }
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
    if (name_lower == "all") {
        static constexpr std::array<std::string_view, 60> kAllLonghands = {{
            "align-content", "align-items", "align-self", "aspect-ratio",
            "background-color", "background-image", "border-bottom-color",
            "border-bottom-left-radius", "border-bottom-right-radius",
            "border-bottom-style", "border-bottom-width", "border-collapse",
            "border-left-color", "border-left-style", "border-left-width",
            "border-right-color", "border-right-style", "border-right-width",
            "border-spacing", "border-top-color", "border-top-left-radius",
            "border-top-right-radius", "border-top-style", "border-top-width",
            "bottom", "box-shadow", "box-sizing", "clear", "color", "column-gap",
            "display", "flex-basis", "flex-direction", "flex-grow", "flex-shrink",
            "flex-wrap", "float", "font-family", "font-size", "font-style",
            "font-weight", "grid-auto-flow", "grid-column", "grid-row",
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
        static constexpr std::array<std::string_view, 18> kAllLonghands3 = {{
            "background-position", "background-repeat", "background-size",
            "clip-path", "filter", "isolation", "mask-image", "mix-blend-mode",
            "text-decoration-line", "text-overflow", "text-shadow", "top", "transform",
            "visibility", "white-space", "width", "z-index", "word-spacing"
        }};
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
    if (name_lower == "mask") {
        push_candidate(map, "mask-image", key, resolved_tokens);
        return;
    }
    if (name_lower == "background") {
        GravityCssGradient grad{};
        GravityCssGradientKind gk{};
        bool rep = false;
        float cx = 50.0F, cy = 50.0F;
        if (parse_gradient_ex_from_tokens(
                resolved_tokens, GravityCssColor{0, 0, 0, 255}, grad, gk, rep, cx, cy)) {
            push_candidate(map, "background-image", key, resolved_tokens);
            return;
        }
        const auto parts = split_tokens_by_space(resolved_tokens);
        for (const auto& grp : parts) {
            GravityCssColor dummy{};
            if (!grp.empty() && grp[0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(grp[0].text);
                if (lw == "repeat" || lw == "no-repeat" || lw == "repeat-x" || lw == "repeat-y") {
                    push_candidate(map, "background-repeat", key, grp);
                    continue;
                }
            }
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
    if (name_lower == "flex-flow") {
        const auto parts = split_tokens_by_space(resolved_tokens);
        for (const auto& grp : parts) {
            if (grp.empty() || grp[0].kind != TokenKind::Ident) continue;
            const std::string lw = ascii_lower(grp[0].text);
            if (lw == "row" || lw == "row-reverse" || lw == "column" || lw == "column-reverse") {
                push_candidate(map, "flex-direction", key, grp);
            } else if (lw == "nowrap" || lw == "wrap" || lw == "wrap-reverse") {
                push_candidate(map, "flex-wrap", key, grp);
            }
        }
        return;
    }
    if (name_lower == "place-content" || name_lower == "place-items" || name_lower == "place-self") {
        const auto parts = split_tokens_by_space(resolved_tokens);
        std::string first_prop = (name_lower == "place-content")
                                     ? "align-content"
                                     : (name_lower == "place-items" ? "align-items" : "align-self");
        std::string second_prop = (name_lower == "place-content")
                                      ? "justify-content"
                                      : (name_lower == "place-items" ? "justify-items" : "justify-self");
        if (!parts.empty()) {
            push_candidate(map, first_prop, key, parts[0]);
            push_candidate(map, second_prop, key, (parts.size() >= 2U) ? parts[1] : parts[0]);
        }
        return;
    }
    if (name_lower == "overflow") {
        const auto parts = split_tokens_by_space(resolved_tokens);
        if (!parts.empty()) {
            push_candidate(map, "overflow-x", key, parts[0]);
            push_candidate(map, "overflow-y", key, (parts.size() >= 2U) ? parts[1] : parts[0]);
        }
        return;
    }
    if (name_lower == "outline") {
        const auto parts = split_tokens_by_space(resolved_tokens);
        for (const auto& grp : parts) {
            if (grp.empty()) continue;
            GravityCssColor dummy{};
            if (grp[0].kind == TokenKind::Dimension || grp[0].kind == TokenKind::Number) {
                push_candidate(map, "outline-width", key, grp);
            } else if (grp[0].kind == TokenKind::Ident &&
                       (ascii_lower(grp[0].text) == "none" ||
                        parse_border_style_kw(ascii_lower(grp[0].text)) != GRAVITY_BORDER_NONE)) {
                push_candidate(map, "outline-style", key, grp);
            } else if (parse_color_from_tokens(grp, GravityCssColor{0, 0, 0, 255}, dummy)) {
                push_candidate(map, "outline-color", key, grp);
            }
        }
        return;
    }
    if (name_lower == "text-decoration") {
        const auto parts = split_tokens_by_space(resolved_tokens);
        std::vector<Token> line_toks;
        for (const auto& grp : parts) {
            if (grp.empty()) continue;
            GravityCssColor dummy{};
            if (grp[0].kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(grp[0].text);
                if (lw == "none" || lw == "underline" || lw == "overline" || lw == "line-through") {
                    line_toks.push_back(grp[0]);
                    continue;
                }
            }
            if (parse_color_from_tokens(grp, GravityCssColor{0, 0, 0, 255}, dummy)) {
                push_candidate(map, "text-decoration-color", key, grp);
            }
        }
        if (!line_toks.empty()) push_candidate(map, "text-decoration-line", key, line_toks);
        return;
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
        return;
    }
    if (name_lower == "font") {
        /* Shorthand: [style] [weight] size[/line-height] family... */
        const auto comma_split = split_tokens_by_comma(resolved_tokens);
        const auto head_parts = split_tokens_by_space(comma_split.empty() ? resolved_tokens : comma_split[0]);
        bool saw_size = false;
        std::vector<Token> family_tokens;
        for (size_t hi = 0U; hi < head_parts.size(); ++hi) {
            const auto& grp = head_parts[hi];
            if (grp.empty()) continue;
            if (!saw_size) {
                if (grp[0].kind == TokenKind::Ident) {
                    const std::string lw = ascii_lower(grp[0].text);
                    if (lw == "italic" || lw == "oblique" || lw == "normal") {
                        push_candidate(map, "font-style", key, grp);
                        continue;
                    }
                    if (lw == "bold") {
                        push_candidate(map, "font-weight", key, grp);
                        continue;
                    }
                }
                if (grp[0].kind == TokenKind::Number && grp[0].number_value >= 100.0 &&
                    grp[0].number_value <= 1000.0) {
                    push_candidate(map, "font-weight", key, grp);
                    continue;
                }
                /* Check size or size/line-height */
                size_t slash_idx = grp.size();
                for (size_t k = 0U; k < grp.size(); ++k) {
                    if (grp[k].kind == TokenKind::Delim && grp[k].delim == '/') {
                        slash_idx = k;
                        break;
                    }
                }
                std::vector<Token> sz(grp.begin(), grp.begin() + static_cast<ptrdiff_t>(slash_idx));
                push_candidate(map, "font-size", key, sz);
                if (slash_idx + 1U < grp.size()) {
                    std::vector<Token> lh(grp.begin() + static_cast<ptrdiff_t>(slash_idx + 1U), grp.end());
                    push_candidate(map, "line-height", key, lh);
                }
                saw_size = true;
            } else {
                for (const Token& tk : grp) family_tokens.push_back(tk);
                family_tokens.push_back(Token{TokenKind::Whitespace, " ", {}, 0.0, false, false, '\0'});
            }
        }
        if (comma_split.size() > 1U) {
            for (size_t ci = 1U; ci < comma_split.size(); ++ci) {
                family_tokens.push_back(Token{TokenKind::Comma, ",", {}, 0.0, false, false, ','});
                for (const Token& tk : comma_split[ci]) family_tokens.push_back(tk);
            }
        }
        if (!family_tokens.empty()) push_candidate(map, "font-family", key, family_tokens);
        return;
    }
    if (name_lower == "grid-template" || name_lower == "grid") {
        size_t slash = resolved_tokens.size();
        for (size_t i = 0U; i < resolved_tokens.size(); ++i) {
            if (resolved_tokens[i].kind == TokenKind::Delim && resolved_tokens[i].delim == '/') {
                slash = i;
                break;
            }
        }
        if (slash < resolved_tokens.size()) {
            std::vector<Token> r_toks(resolved_tokens.begin(),
                                      resolved_tokens.begin() + static_cast<ptrdiff_t>(slash));
            std::vector<Token> c_toks(resolved_tokens.begin() + static_cast<ptrdiff_t>(slash + 1U),
                                      resolved_tokens.end());
            push_candidate(map, "grid-template-rows", key, r_toks);
            push_candidate(map, "grid-template-columns", key, c_toks);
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
                const uint32_t cur_uid = cands[idx].key.layer_uid;
                const uint8_t cur_tier = cands[idx].key.tier;
                const bool cur_layered = cands[idx].key.is_layered;
                ++idx;
                while (idx < cands.size() &&
                       cands[idx].key.tier == cur_tier &&
                       cands[idx].key.is_layered == cur_layered &&
                       cands[idx].key.layer_uid == cur_uid) {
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

void parse_grid_line_pair_ex(const std::vector<Token>& tokens,
                             int32_t& out_start,
                             int32_t& out_end,
                             bool& out_end_is_span) {
    /* Handles: `<int>`, `<int> / <int>`, `<int> / span <int>`, `span <int>` */
    out_end_is_span = false;
    size_t slash = tokens.size();
    for (size_t i = 0U; i < tokens.size(); ++i) {
        if (tokens[i].kind == TokenKind::Delim && tokens[i].delim == '/') {
            slash = i;
            break;
        }
    }
    auto parse_side = [](const std::vector<Token>& toks, size_t lo, size_t hi, int32_t& target,
                         bool is_end_side, bool& is_span) {
        bool saw_span = false;
        for (size_t k = lo; k < hi; ++k) {
            if (toks[k].kind == TokenKind::Ident && ascii_lower(toks[k].text) == "span") {
                saw_span = true;
            } else if (toks[k].kind == TokenKind::Number) {
                const int32_t n = static_cast<int32_t>(std::lround(toks[k].number_value));
                if (saw_span) {
                    if (is_end_side) {
                        target = -std::max(1, n);
                        is_span = true;
                    }
                } else {
                    target = n;
                }
                return;
            }
        }
    };
    bool start_span = false;
    parse_side(tokens, 0U, slash, out_start, false, start_span);
    if (slash < tokens.size()) {
        parse_side(tokens, slash + 1U, tokens.size(), out_end, true, out_end_is_span);
    } else {
        /* Also tolerate space-separated `1 span 2` without slash or leading `span 2` */
        bool saw_span = false;
        for (size_t i = 0U; i < tokens.size(); ++i) {
            if (tokens[i].kind == TokenKind::Ident && ascii_lower(tokens[i].text) == "span") {
                saw_span = true;
            } else if (tokens[i].kind == TokenKind::Number && saw_span) {
                out_end = -std::max(1, static_cast<int32_t>(std::lround(tokens[i].number_value)));
                out_end_is_span = true;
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
                               GravityNodeId node,
                               const GravityComputedStyle& parent_style,
                               const GravityComputedStyleExt& parent_ext,
                               const GravityComputedStyle& initial_style,
                               const GravityComputedStyleExt& initial_ext,
                               const GravityCssResolveOptions& opts,
                               const GridAreaMap& parent_grid_areas,
                               const std::vector<const GravityCssStylesheet*>& sheets,
                               GravityStyleTree* out_tree,
                               GridAreaMap* out_own_grid_areas,
                               GravityComputedStyle& style,
                               GravityComputedStyleExt& ext) {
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
            } else {
                style.font_size_px = parent_style.font_size_px;
            }
        }
        if (style.font_size_px <= 0.0F) {
            style.font_size_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
        }
    }

    const GravityCssCalcContext elem_ctx{
        opts.viewport_width_px, opts.viewport_height_px, opts.root_font_px, style.font_size_px, 0.0F};

    /* 2. Inherited properties: color, font-weight, font-style, font-family, line-height, text-align, white-space, visibility, letter/word-spacing */
    {
        auto it = prop_map.find("color");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("color", true, w);
        if (mode == 1) style.color = parent_style.color;
        else if (mode == 2) style.color = initial_style.color;
        else if (!parse_color_with_scheme(w->tokens, parent_style.color,
                                          opts.prefers_dark_color_scheme, style.color)) {
            style.color = parent_style.color;
        }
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
            } else {
                style.font_weight = parent_style.font_weight;
            }
        }
    }
    {
        auto it = prop_map.find("font-style");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("font-style", true, w);
        if (mode == 1) ext.font_italic = parent_ext.font_italic;
        else if (mode == 2) ext.font_italic = initial_ext.font_italic;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "italic" || kw == "oblique") ext.font_italic = true;
            else if (kw == "normal") ext.font_italic = false;
            else ext.font_italic = parent_ext.font_italic;
        }
    }
    {
        auto it = prop_map.find("font-family");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("font-family", true, w);
        if (mode == 1) {
            std::memcpy(ext.font_family, parent_ext.font_family, sizeof(ext.font_family));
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
            } else {
                style.line_height_px = parent_style.line_height_px;
            }
        }
    }
    {
        auto it = prop_map.find("letter-spacing");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("letter-spacing", true, w);
        if (mode == 1) ext.letter_spacing_px = parent_ext.letter_spacing_px;
        else if (mode == 2) ext.letter_spacing_px = initial_ext.letter_spacing_px;
        else if (is_keyword_token(w->tokens, "normal")) ext.letter_spacing_px = 0.0F;
        else {
            GravityCssLength len{};
            if (parse_length_from_tokens(w->tokens, elem_ctx, false, len)) ext.letter_spacing_px = len.value;
            else ext.letter_spacing_px = parent_ext.letter_spacing_px;
        }
    }
    {
        auto it = prop_map.find("word-spacing");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("word-spacing", true, w);
        if (mode == 1) ext.word_spacing_px = parent_ext.word_spacing_px;
        else if (mode == 2) ext.word_spacing_px = initial_ext.word_spacing_px;
        else if (is_keyword_token(w->tokens, "normal")) ext.word_spacing_px = 0.0F;
        else {
            GravityCssLength len{};
            if (parse_length_from_tokens(w->tokens, elem_ctx, false, len)) ext.word_spacing_px = len.value;
            else ext.word_spacing_px = parent_ext.word_spacing_px;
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
        else {
            bool is_deferred = false;
            if (!parse_length_or_deferred_calc(w->tokens, elem_ctx, allow_auto, dst, is_deferred)) {
                dst = init_val;
            } else if (is_deferred && out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                DeferredCalcEntry dce;
                dce.tokens = w->tokens;
                dce.ctx = elem_ctx;
                dce.allow_auto = allow_auto;
                out_tree->deferred_calcs[node][prop] = std::move(dce);
                if (prop == "width") ext.has_calc_width = true;
                else if (prop == "height") ext.has_calc_height = true;
            }
        }
    };

    apply_len("width", true, style.width, initial_style.width, parent_style.width);
    apply_len("height", true, style.height, initial_style.height, parent_style.height);
    apply_len("min-width", false, style.min_width, initial_style.min_width, parent_style.min_width);
    if (auto it = prop_map.find("min-width"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        if (w != nullptr && !is_keyword_token(w->tokens, "auto") &&
            !is_keyword_token(w->tokens, "initial") && !is_keyword_token(w->tokens, "unset")) {
            ext.has_explicit_min_width = true;
        }
    }
    apply_len("max-width", false, style.max_width, initial_style.max_width, parent_style.max_width);
    apply_len("min-height", false, style.min_height, initial_style.min_height, parent_style.min_height);
    if (auto it = prop_map.find("min-height"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        if (w != nullptr && !is_keyword_token(w->tokens, "auto") &&
            !is_keyword_token(w->tokens, "initial") && !is_keyword_token(w->tokens, "unset")) {
            ext.has_explicit_min_height = true;
        }
    }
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

    auto apply_radius = [&](const std::string& prop, float& dst, float init_val, float parent_val) {
        auto it = prop_map.find(prop);
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword(prop, false, w);
        if (mode == 1) dst = parent_val;
        else if (mode == 2) dst = init_val;
        else {
            GravityCssLength len{GRAVITY_LEN_PX, dst, 0.0F};
            if (parse_length_from_tokens(w->tokens, elem_ctx, false, len)) dst = len.value;
            else dst = init_val;
        }
    };
    apply_radius("border-top-left-radius", style.border_radius.top_left,
                 initial_style.border_radius.top_left, parent_style.border_radius.top_left);
    apply_radius("border-top-right-radius", style.border_radius.top_right,
                 initial_style.border_radius.top_right, parent_style.border_radius.top_right);
    apply_radius("border-bottom-right-radius", style.border_radius.bottom_right,
                 initial_style.border_radius.bottom_right, parent_style.border_radius.bottom_right);
    apply_radius("border-bottom-left-radius", style.border_radius.bottom_left,
                 initial_style.border_radius.bottom_left, parent_style.border_radius.bottom_left);

    auto apply_color_prop = [&](const std::string& prop, GravityCssColor& dst,
                                GravityCssColor init_val, GravityCssColor parent_val) {
        auto it = prop_map.find(prop);
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword(prop, false, w);
        if (mode == 1) dst = parent_val;
        else if (mode == 2) dst = init_val;
        else if (!parse_color_with_scheme(w->tokens, style.color,
                                          opts.prefers_dark_color_scheme, dst)) {
            dst = init_val;
        }
    };
    apply_color_prop("background-color", style.background_color, initial_style.background_color,
                     parent_style.background_color);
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

    static constexpr std::array<std::string_view, 4> kBorderStyleProps = {
        "border-top-style", "border-right-style", "border-bottom-style", "border-left-style"};
    for (size_t edge = 0U; edge < kBorderStyleProps.size(); ++edge) {
        auto it = prop_map.find(std::string(kBorderStyleProps[edge]));
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword(std::string(kBorderStyleProps[edge]), false, w);
        if (mode == 1) style.border_style[edge] = parent_style.border_style[edge];
        else if (mode == 2) style.border_style[edge] = initial_style.border_style[edge];
        else style.border_style[edge] = parse_border_style_kw(ident_lower(w->tokens));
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
        } else if (mode == 2) {
            style.background_gradient = initial_style.background_gradient;
            ext.gradient_kind = initial_ext.gradient_kind;
            ext.gradient_repeating = initial_ext.gradient_repeating;
            ext.gradient_cx_pct = initial_ext.gradient_cx_pct;
            ext.gradient_cy_pct = initial_ext.gradient_cy_pct;
            ext.extra_bg_layer_count = 0U;
        } else {
            const auto layers = split_tokens_by_comma(w->tokens);
            bool set_primary = false;
            ext.extra_bg_layer_count = 0U;
            for (const auto& layer_toks : layers) {
                GravityCssGradient g{};
                GravityCssGradientKind gk = GRAVITY_GRADIENT_LINEAR;
                bool rep = false;
                float cx = 50.0F, cy = 50.0F;
                if (!parse_gradient_ex_from_tokens(layer_toks, style.color, g, gk, rep, cx, cy)) {
                    continue;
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
                    l.size_kind = GRAVITY_BG_SIZE_AUTO;
                    l.repeat = GRAVITY_BG_REPEAT;
                }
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
    if (auto it = prop_map.find("background-position"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            const auto ws = split_tokens_by_space(w->tokens);
            float px = 0.0F, py = 0.0F;
            auto parse_p = [&](const std::vector<Token>& vt, bool horiz, float& outp) {
                if (vt.empty()) return;
                if (vt[0].kind == TokenKind::Percentage) outp = static_cast<float>(vt[0].number_value);
                else if (vt[0].kind == TokenKind::Ident) {
                    const std::string kw = ascii_lower(vt[0].text);
                    if (kw == "center") outp = 50.0F;
                    else if ((horiz && kw == "right") || (!horiz && kw == "bottom")) outp = 100.0F;
                }
            };
            if (!ws.empty()) parse_p(ws[0], true, px);
            if (ws.size() >= 2U) parse_p(ws[1], false, py);
            for (uint8_t li = 0U; li < ext.extra_bg_layer_count; ++li) {
                ext.bg_layers[li].pos_x_pct = px;
                ext.bg_layers[li].pos_y_pct = py;
            }
        }
    }
    if (auto it = prop_map.find("background-size"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            const auto ws = split_tokens_by_space(w->tokens);
            GravityCssBgSizeKind sk = GRAVITY_BG_SIZE_AUTO;
            float sw = 0.0F, sh = 0.0F;
            if (!ws.empty() && ws[0].size() == 1U && ws[0][0].kind == TokenKind::Ident) {
                const std::string kw = ascii_lower(ws[0][0].text);
                if (kw == "cover") sk = GRAVITY_BG_SIZE_COVER;
                else if (kw == "contain") sk = GRAVITY_BG_SIZE_CONTAIN;
            } else if (!ws.empty()) {
                GravityCssLength lw{}, lh{};
                if (parse_length_from_tokens(ws[0], elem_ctx, false, lw)) {
                    sk = GRAVITY_BG_SIZE_EXPLICIT;
                    sw = lw.value;
                    sh = lw.value;
                    if (ws.size() >= 2U && parse_length_from_tokens(ws[1], elem_ctx, false, lh)) {
                        sh = lh.value;
                    }
                }
            }
            for (uint8_t li = 0U; li < ext.extra_bg_layer_count; ++li) {
                ext.bg_layers[li].size_kind = sk;
                ext.bg_layers[li].size_w_px = sw;
                ext.bg_layers[li].size_h_px = sh;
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
        if (mode == 1) ext.filter = parent_ext.filter;
        else if (mode == 2) ext.filter = initial_ext.filter;
        else parse_filter_from_tokens(w->tokens, style.color, elem_ctx, ext.filter);
    }
    if (auto it = prop_map.find("mask-image"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("mask-image", false, w);
        if (mode == 1) {
            ext.has_mask_gradient = parent_ext.has_mask_gradient;
            ext.mask_gradient = parent_ext.mask_gradient;
        } else if (mode == 2) {
            ext.has_mask_gradient = false;
            ext.mask_gradient = GravityCssGradient{};
        } else {
            GravityCssGradientKind mk{};
            bool mrep = false;
            float mcx = 50.0F, mcy = 50.0F;
            ext.has_mask_gradient = parse_gradient_ex_from_tokens(
                w->tokens, style.color, ext.mask_gradient, mk, mrep, mcx, mcy);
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
                w->tokens, style.font_size_px, style.transform, ext.transform_3d);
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
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("display", false, w);
        if (mode == 1) style.display = parent_style.display;
        else if (mode == 2) style.display = initial_style.display;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "none") style.display = GRAVITY_DISPLAY_NONE;
            else if (kw == "block") style.display = GRAVITY_DISPLAY_BLOCK;
            else if (kw == "flow-root") style.display = GRAVITY_DISPLAY_FLOW_ROOT;
            else if (kw == "inline") style.display = GRAVITY_DISPLAY_INLINE;
            else if (kw == "inline-block") style.display = GRAVITY_DISPLAY_INLINE_BLOCK;
            else if (kw == "flex") style.display = GRAVITY_DISPLAY_FLEX;
            else if (kw == "inline-flex") style.display = GRAVITY_DISPLAY_INLINE_FLEX;
            else if (kw == "grid") style.display = GRAVITY_DISPLAY_GRID;
            else if (kw == "inline-grid") style.display = GRAVITY_DISPLAY_INLINE_GRID;
            else if (kw == "list-item") style.display = GRAVITY_DISPLAY_LIST_ITEM;
            else if (kw == "table") style.display = GRAVITY_DISPLAY_TABLE;
            else if (kw == "inline-table") style.display = GRAVITY_DISPLAY_INLINE_TABLE;
            else if (kw == "table-row") style.display = GRAVITY_DISPLAY_TABLE_ROW;
            else if (kw == "table-cell") style.display = GRAVITY_DISPLAY_TABLE_CELL;
            else if (kw == "table-header-group") style.display = GRAVITY_DISPLAY_TABLE_HEADER_GROUP;
            else if (kw == "table-row-group") style.display = GRAVITY_DISPLAY_TABLE_ROW_GROUP;
            else if (kw == "table-footer-group") style.display = GRAVITY_DISPLAY_TABLE_FOOTER_GROUP;
            else if (kw == "table-caption") style.display = GRAVITY_DISPLAY_TABLE_CAPTION;
            else if (kw == "contents") style.display = GRAVITY_DISPLAY_CONTENTS;
        }
    }
    if (auto it = prop_map.find("position"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("position", false, w);
        if (mode == 1) style.position = parent_style.position;
        else if (mode == 2) style.position = initial_style.position;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "static") style.position = GRAVITY_POSITION_STATIC;
            else if (kw == "relative") style.position = GRAVITY_POSITION_RELATIVE;
            else if (kw == "absolute") style.position = GRAVITY_POSITION_ABSOLUTE;
            else if (kw == "fixed") style.position = GRAVITY_POSITION_FIXED;
            else if (kw == "sticky") style.position = GRAVITY_POSITION_STICKY;
        }
    }
    if (auto it = prop_map.find("box-sizing"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("box-sizing", false, w);
        if (mode == 1) style.box_sizing = parent_style.box_sizing;
        else if (mode == 2) style.box_sizing = initial_style.box_sizing;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "border-box") style.box_sizing = GRAVITY_BOX_SIZING_BORDER_BOX;
            else if (kw == "content-box") style.box_sizing = GRAVITY_BOX_SIZING_CONTENT_BOX;
        }
    }
    if (auto it = prop_map.find("float"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("float", false, w);
        if (mode == 1) style.float_mode = parent_style.float_mode;
        else if (mode == 2) style.float_mode = initial_style.float_mode;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "left") style.float_mode = GRAVITY_FLOAT_LEFT;
            else if (kw == "right") style.float_mode = GRAVITY_FLOAT_RIGHT;
            else if (kw == "none") style.float_mode = GRAVITY_FLOAT_NONE;
        }
    }
    if (auto it = prop_map.find("clear"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("clear", false, w);
        if (mode == 1) style.clear_mode = parent_style.clear_mode;
        else if (mode == 2) style.clear_mode = initial_style.clear_mode;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "left") style.clear_mode = GRAVITY_CLEAR_LEFT;
            else if (kw == "right") style.clear_mode = GRAVITY_CLEAR_RIGHT;
            else if (kw == "both") style.clear_mode = GRAVITY_CLEAR_BOTH;
            else if (kw == "none") style.clear_mode = GRAVITY_CLEAR_NONE;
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
    if (auto it = prop_map.find("aspect-ratio"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            float ar = 0.0F;
            if (parse_aspect_ratio_tokens(w->tokens, ar) && ar > 0.0F) {
                ext.aspect_ratio = ar;
                ext.has_aspect_ratio = true;
            }
        }
    }
    if (auto it = prop_map.find("outline-width"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            parse_length_from_tokens(w->tokens, elem_ctx, false, ext.outline_width);
        }
    }
    if (auto it = prop_map.find("outline-style"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            ext.outline_style = parse_border_style_kw(ident_lower(w->tokens));
        }
    }
    if (auto it = prop_map.find("outline-offset"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            GravityCssLength l{};
            if (parse_length_from_tokens(w->tokens, elem_ctx, false, l)) {
                ext.outline_offset_px = l.value;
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
    if (auto it = prop_map.find("opacity"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("opacity", false, w);
        if (mode == 1) style.opacity = parent_style.opacity;
        else if (mode == 2) style.opacity = initial_style.opacity;
        else {
            float op = 1.0F;
            if (parse_float_val(w->tokens, op)) style.opacity = std::clamp(op, 0.0F, 1.0F);
            else style.opacity = initial_style.opacity;
        }
    }
    if (auto it = prop_map.find("z-index"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("z-index", false, w);
        if (mode == 1) { style.z_index = parent_style.z_index; style.has_z_index = parent_style.has_z_index; }
        else if (mode == 2) { style.z_index = 0; style.has_z_index = false; }
        else {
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
    if (auto it = prop_map.find("justify-items"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            ext.justify_items = parse_align_kw(ident_lower(w->tokens), GRAVITY_ALIGN_STRETCH);
        }
    }
    if (auto it = prop_map.find("justify-self"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            const std::string kw = ident_lower(w->tokens);
            if (kw != "auto") {
                ext.justify_self = parse_align_kw(kw, GRAVITY_ALIGN_STRETCH);
                ext.has_justify_self = true;
            }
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

    if (auto it = prop_map.find("unicode-bidi"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            const std::string lw = ident_lower(w->tokens);
            ext.unicode_bidi_override = (lw == "bidi-override" || lw == "isolate-override");
        }
    }
    /* Grid template tracks & placement */
    if (auto it = prop_map.find("grid-template-columns"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            std::vector<GravityCssGridTrack> tracks;
            parse_grid_track_list_ex(w->tokens, elem_ctx, tracks, ext.grid_col_auto_repeat_mode,
                                     ext.grid_col_auto_repeat_track, ext.grid_is_subgrid_cols);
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
            uint8_t dummy_m = 0U;
            GravityCssGridTrack dummy_t{};
            parse_grid_track_list_ex(w->tokens, elem_ctx, tracks, dummy_m, dummy_t,
                                     ext.grid_is_subgrid_rows);
            if (!tracks.empty()) {
                style.grid_rows_offset = static_cast<uint32_t>(out_tree->grid_tracks.size());
                style.grid_rows_count = static_cast<uint32_t>(tracks.size());
                for (const auto& tr : tracks) out_tree->grid_tracks.push_back(tr);
            }
        }
    }
    if (auto it = prop_map.find("grid-column"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            parse_grid_line_pair_ex(w->tokens, style.grid_col_start, style.grid_col_end,
                                    ext.grid_col_end_is_span);
        }
    }
    if (auto it = prop_map.find("grid-column-start"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            int32_t dummy_e = 0;
            bool dummy_sp = false;
            parse_grid_line_pair_ex(w->tokens, style.grid_col_start, dummy_e, dummy_sp);
        }
    }
    if (auto it = prop_map.find("grid-column-end"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            int32_t val = 0;
            bool sp = false;
            parse_grid_line_pair_ex(w->tokens, val, style.grid_col_end, sp);
            if (!sp && val != 0) style.grid_col_end = val;
            if (sp) ext.grid_col_end_is_span = true;
        }
    }
    if (auto it = prop_map.find("grid-row"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            parse_grid_line_pair_ex(w->tokens, style.grid_row_start, style.grid_row_end,
                                    ext.grid_row_end_is_span);
        }
    }
    if (auto it = prop_map.find("grid-row-start"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            int32_t dummy_e = 0;
            bool dummy_sp = false;
            parse_grid_line_pair_ex(w->tokens, style.grid_row_start, dummy_e, dummy_sp);
        }
    }
    if (auto it = prop_map.find("grid-row-end"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            int32_t val = 0;
            bool sp = false;
            parse_grid_line_pair_ex(w->tokens, val, style.grid_row_end, sp);
            if (!sp && val != 0) style.grid_row_end = val;
            if (sp) ext.grid_row_end_is_span = true;
        }
    }
    if (auto it = prop_map.find("grid-auto-flow"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            for (const auto& tk : w->tokens) {
                if (tk.kind == TokenKind::Ident) {
                    const std::string lw = ascii_lower(tk.text);
                    if (lw == "dense") style.grid_auto_flow_dense = true;
                    else if (lw == "column") ext.grid_auto_flow_column = true;
                }
            }
        }
    }
    if (auto it = prop_map.find("grid-auto-columns"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            std::vector<GravityCssGridTrack> tracks;
            parse_grid_track_list(w->tokens, elem_ctx, tracks);
            if (!tracks.empty() && out_tree != nullptr) {
                ext.grid_auto_cols_offset = static_cast<uint32_t>(out_tree->grid_auto_tracks.size());
                ext.grid_auto_cols_count = static_cast<uint32_t>(tracks.size());
                for (const auto& tr : tracks) out_tree->grid_auto_tracks.push_back(tr);
            }
        }
    }
    if (auto it = prop_map.find("grid-auto-rows"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            std::vector<GravityCssGridTrack> tracks;
            parse_grid_track_list(w->tokens, elem_ctx, tracks);
            if (!tracks.empty() && out_tree != nullptr) {
                ext.grid_auto_rows_offset = static_cast<uint32_t>(out_tree->grid_auto_tracks.size());
                ext.grid_auto_rows_count = static_cast<uint32_t>(tracks.size());
                for (const auto& tr : tracks) out_tree->grid_auto_tracks.push_back(tr);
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

using CounterTable = std::unordered_map<std::string, std::vector<int32_t>>;
using PropertyRuleMap = std::unordered_map<std::string, PropertyRule>;

bool validate_property_value_syntax(std::string_view syntax_in,
                                    const std::vector<Token>& tokens,
                                    bool prefers_dark) {
    const std::string syn = trim_ascii_ws(syntax_in);
    if (syn.empty() || syn == "*") return true;
    size_t pos = 0U;
    while (pos <= syn.size()) {
        size_t bar = syn.find('|', pos);
        if (bar == std::string::npos) bar = syn.size();
        const std::string part = ascii_lower(trim_ascii_ws(std::string_view(syn).substr(pos, bar - pos)));
        GravityCssCalcContext ctx{};
        ctx.viewport_width_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_WIDTH);
        ctx.viewport_height_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT);
        ctx.root_font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
        ctx.font_px = ctx.root_font_px;
        if (part == "<color>") {
            GravityCssColor c{};
            if (parse_color_with_scheme(tokens, GravityCssColor{0, 0, 0, 255}, prefers_dark, c)) {
                return true;
            }
        } else if (part == "<length>" || part == "<length-percentage>") {
            GravityCssLength l{};
            if (parse_length_from_tokens(tokens, ctx, false, l)) {
                if (part == "<length>" && l.unit == GRAVITY_LEN_PERCENT) {
                    /* percentage rejected for strict <length> */
                } else {
                    return true;
                }
            }
        } else if (part == "<percentage>") {
            if (tokens.size() == 1U && tokens[0].kind == TokenKind::Percentage) return true;
        } else if (part == "<number>") {
            if (tokens.size() == 1U && tokens[0].kind == TokenKind::Number) return true;
        } else if (part == "<integer>") {
            if (tokens.size() == 1U && tokens[0].kind == TokenKind::Number &&
                tokens[0].number_is_int) {
                return true;
            }
        } else if (part == "<custom-ident>") {
            if (tokens.size() == 1U && tokens[0].kind == TokenKind::Ident) return true;
        } else {
            /* Keyword literal or unhandled syntax component */
            if (tokens.size() == 1U && tokens[0].kind == TokenKind::Ident &&
                ascii_lower(tokens[0].text) == part) {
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

void apply_counter_ops(PropMap& prop_map,
                       CounterTable& counters,
                       std::vector<std::string>& scope_created_names) {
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
            }
            out.emplace_back(nm, val);
        }
        return out;
    };

    if (auto it = prop_map.find("counter-reset"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            for (const auto& [name, val] : parse_counter_pairs(w->tokens, 0)) {
                counters[name].push_back(val);
                scope_created_names.push_back(name);
            }
        }
    }
    if (auto it = prop_map.find("counter-set"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            for (const auto& [name, val] : parse_counter_pairs(w->tokens, 0)) {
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
            for (const auto& [name, inc] : parse_counter_pairs(w->tokens, 1)) {
                auto& vec = counters[name];
                if (vec.empty()) {
                    vec.push_back(inc);
                    scope_created_names.push_back(name);
                } else {
                    vec.back() += inc;
                }
            }
        }
    }
}

std::string eval_content_tokens(const std::vector<Token>& tokens,
                                const GravityDocument* doc,
                                GravityNodeId elem,
                                const CounterTable& counters) {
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
                                style_kw = ascii_lower(st.text);
                                break;
                            }
                        }
                    }
                    auto cit = counters.find(cname);
                    const int32_t val = (cit != counters.end() && !cit->second.empty())
                                            ? cit->second.back()
                                            : 0;
                    out.append(format_counter_value(val, style_kw));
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
                                style_kw = ascii_lower(st.text);
                                break;
                            }
                        }
                    }
                    auto cit = counters.find(cname);
                    if (cit == counters.end() || cit->second.empty()) {
                        out.append(format_counter_value(0, style_kw));
                    } else {
                        for (size_t vi = 0U; vi < cit->second.size(); ++vi) {
                            if (vi > 0U) out.append(sep);
                            out.append(format_counter_value(cit->second[vi], style_kw));
                        }
                    }
                }
            }
        }
    }
    return out;
}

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
                                     GravityStyleTree* out_tree,
                                     bool require_content,
                                     bool& out_has_pseudo,
                                     GravityComputedStyle& out_pseudo_style,
                                     std::string& out_pseudo_text) {
    out_has_pseudo = false;
    out_pseudo_text.clear();

    PropMap prop_map;
    size_t total_expansions = 0U;
    bool any_rule_matched = false;
    const std::string_view target_frag(
        opts.target_fragment.data != nullptr ? opts.target_fragment.data : "",
        opts.target_fragment.length);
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
                        opts.interaction_states, opts.interaction_state_count, target_frag)) {
                    if (!matched || gravity_css_specificity_pack(sel.specificity) >
                                        gravity_css_specificity_pack(best_spec)) {
                        best_spec = sel.specificity;
                    }
                    matched = true;
                }
            }
            if (!matched) continue;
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
            for (uint32_t di = 0U; di < rule.declarations.size(); ++di) {
                const Declaration& d = rule.declarations[di];
                if (d.name_lower.starts_with("--")) continue;
                CascadeKey k;
                k.tier = compute_tier(rule.origin, d.important, false);
                k.layer_rank = lrank;
                k.layer_uid = luid;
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
                } else {
                    collect_expanded_declaration(
                        prop_map, d.name_lower,
                        {Token{TokenKind::Ident, "unset", {}, 0.0, false, false, '\0'}}, k);
                }
            }
        }
    }

    if (require_content) {
        auto content_it = prop_map.find("content");
        if (content_it == prop_map.end()) return;
        const CandidateDecl* content_win = select_winning_candidate(content_it->second);
        if (content_win == nullptr || content_win->tokens.empty()) return;
        if (is_keyword_token(content_win->tokens, "none") ||
            is_keyword_token(content_win->tokens, "normal")) {
            return;
        }
        apply_counter_ops(prop_map, counters, scope_created);
        out_pseudo_text = eval_content_tokens(content_win->tokens, doc, node, counters);
    } else {
        if (!any_rule_matched) return;
        if (auto content_it = prop_map.find("content"); content_it != prop_map.end()) {
            const CandidateDecl* cw = select_winning_candidate(content_it->second);
            if (cw != nullptr && !cw->tokens.empty() &&
                !is_keyword_token(cw->tokens, "none") &&
                !is_keyword_token(cw->tokens, "normal")) {
                out_pseudo_text = eval_content_tokens(cw->tokens, doc, node, counters);
            }
        }
    }

    out_has_pseudo = true;
    out_pseudo_style = initial_style;
    out_pseudo_style.color = parent_style.color;
    out_pseudo_style.font_size_px = parent_style.font_size_px;
    out_pseudo_style.line_height_px = parent_style.line_height_px;
    out_pseudo_style.font_weight = parent_style.font_weight;
    out_pseudo_style.direction = parent_style.direction;
    GravityComputedStyleExt pseudo_ext = parent_ext;
    apply_resolved_properties(prop_map, GRAVITY_NODE_INVALID, parent_style, parent_ext,
                              initial_style, initial_ext, opts, parent_grid_areas, sheets,
                              out_tree, nullptr, out_pseudo_style, pseudo_ext);
}

void resolve_node_recursive(const GravityDocument* doc,
                            GravityNodeId node,
                            const GravityComputedStyle& parent_style,
                            const GravityComputedStyleExt& parent_ext,
                            const VarMap& parent_vars,
                            uint64_t parent_bloom,
                            const GridAreaMap& parent_grid_areas,
                            const GlobalLayerRegistry& layer_reg,
                            const PropertyRuleMap& prop_rules,
                            CounterTable& counters,
                            std::vector<std::string>& parent_scope_created,
                            const std::vector<const GravityCssStylesheet*>& sheets,
                            const GravityCssResolveOptions& opts,
                            const GravityComputedStyle& initial_style,
                            const GravityComputedStyleExt& initial_ext,
                            GravityStyleTree* out_tree) {
    if (node == GRAVITY_NODE_INVALID) return;
    const GravityNodeKind kind = gravity_dom_node_kind(doc, node);

    GravityComputedStyle style = initial_style;
    GravityComputedStyleExt ext = initial_ext;
    VarMap node_vars = parent_vars;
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

    uint64_t self_bloom = parent_bloom;
    GridAreaMap own_grid_areas;
    std::vector<std::string> child_created_counters;
    const std::string_view target_frag(
        opts.target_fragment.data != nullptr ? opts.target_fragment.data : "",
        opts.target_fragment.length);

    if (kind == GRAVITY_NODE_ELEMENT) {
        const std::string tag = ascii_lower(
            gravity_dom_node_tag_name(doc, node).data != nullptr
                ? std::string_view{gravity_dom_node_tag_name(doc, node).data,
                                   gravity_dom_node_tag_name(doc, node).length}
                : std::string_view{});
        bloom_add_string(self_bloom, tag);

        /* HTML `dir="rtl|ltr"` presentational fallback before CSS declarations */
        GravityComputedStyle inherited_base = parent_style;
        GravityComputedStyleExt inherited_ext_base = parent_ext;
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
                            opts.interaction_states, opts.interaction_state_count, target_frag)) {
                        if (!matched || gravity_css_specificity_pack(sel.specificity) >
                                            gravity_css_specificity_pack(best_spec)) {
                            best_spec = sel.specificity;
                        }
                        matched = true;
                    }
                }
                if (!matched) continue;

                const uint64_t spec_u64 = gravity_css_specificity_pack(best_spec);
                uint32_t lrank = UINT32_MAX;
                uint32_t luid = UINT32_MAX;
                if (!rule.layer_name.empty() && si < layer_reg.sheet_layer_ranks.size()) {
                    auto rit = layer_reg.sheet_layer_ranks[si].find(rule.layer_name);
                    if (rit != layer_reg.sheet_layer_ranks[si].end()) lrank = rit->second;
                    auto uit = layer_reg.sheet_layer_uids[si].find(rule.layer_name);
                    if (uit != layer_reg.sheet_layer_uids[si].end()) luid = uit->second;
                }
                for (uint32_t di = 0U; di < rule.declarations.size(); ++di) {
                    const Declaration& d = rule.declarations[di];
                    CascadeKey k;
                    k.tier = compute_tier(rule.origin, d.important, false);
                    k.layer_rank = lrank;
                    k.layer_uid = luid;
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

        /* Pass A: resolve winning custom properties (--*) + validate @property syntax */
        std::unordered_map<std::string, std::vector<CandidateDecl>> custom_cands;
        for (const auto& entry : raw_decls) {
            if (!entry.second.is_custom) continue;
            const Declaration& d = entry.second.decl != nullptr ? *entry.second.decl
                                                                : entry.second.inline_storage;
            custom_cands[entry.first].push_back(CandidateDecl{entry.second.key, d.value_tokens});
        }
        for (auto& [var_name, cvec] : custom_cands) {
            if (const CandidateDecl* w = select_winning_candidate(cvec)) {
                auto prit = prop_rules.find(var_name);
                if (prit == prop_rules.end() ||
                    validate_property_value_syntax(prit->second.syntax, w->tokens,
                                                   opts.prefers_dark_color_scheme)) {
                    node_vars[var_name] = w->tokens;
                }
            }
        }

        /* Pass B: expand var() tokens (record IACVT as unset!) and flatten shorthands into PropMap */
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
                collect_expanded_declaration(
                    prop_map, entry.first,
                    {Token{TokenKind::Ident, "unset", {}, 0.0, false, false, '\0'}},
                    entry.second.key);
                continue;
            }
            collect_expanded_declaration(prop_map, entry.first, expanded, entry.second.key);
        }

        apply_counter_ops(prop_map, counters, parent_scope_created);
        apply_resolved_properties(prop_map, node, inherited_base, inherited_ext_base,
                                  initial_style, initial_ext, opts, parent_grid_areas, sheets,
                                  out_tree, &own_grid_areas, style, ext);
        if (node < out_tree->styles.size()) {
            out_tree->styles[node] = style;
            out_tree->ext_styles[node] = ext;
            if (style.display != GRAVITY_DISPLAY_NONE) {
                bool hb = false;
                resolve_pseudo_element_for_node(
                    doc, node, parent_bloom, PseudoElementKind::Before, style, ext, node_vars,
                    initial_style, initial_ext, opts, parent_grid_areas, layer_reg, counters,
                    child_created_counters, sheets, out_tree, true, hb,
                    out_tree->before_styles[node], out_tree->before_texts[node]);
                out_tree->has_before[node] = hb;

                bool ha = false;
                resolve_pseudo_element_for_node(
                    doc, node, parent_bloom, PseudoElementKind::After, style, ext, node_vars,
                    initial_style, initial_ext, opts, parent_grid_areas, layer_reg, counters,
                    child_created_counters, sheets, out_tree, true, ha,
                    out_tree->after_styles[node], out_tree->after_texts[node]);
                out_tree->has_after[node] = ha;

                bool hm = false;
                GravityComputedStyle mstyle{};
                std::string mtext;
                resolve_pseudo_element_for_node(
                    doc, node, parent_bloom, PseudoElementKind::Marker, style, ext, node_vars,
                    initial_style, initial_ext, opts, parent_grid_areas, layer_reg, counters,
                    child_created_counters, sheets, out_tree, false, hm, mstyle, mtext);
                if (hm) {
                    out_tree->marker_styles[node] = mstyle;
                    if (!mtext.empty()) out_tree->marker_texts[node] = std::move(mtext);
                }

                bool hp = false;
                GravityComputedStyle pstyle{};
                std::string ptext;
                resolve_pseudo_element_for_node(
                    doc, node, parent_bloom, PseudoElementKind::Placeholder, style, ext, node_vars,
                    initial_style, initial_ext, opts, parent_grid_areas, layer_reg, counters,
                    child_created_counters, sheets, out_tree, false, hp, pstyle, ptext);
                if (hp) out_tree->placeholder_styles[node] = pstyle;

                bool hfl = false;
                GravityComputedStyle flstyle{};
                std::string fltext;
                resolve_pseudo_element_for_node(
                    doc, node, parent_bloom, PseudoElementKind::FirstLine, style, ext, node_vars,
                    initial_style, initial_ext, opts, parent_grid_areas, layer_reg, counters,
                    child_created_counters, sheets, out_tree, false, hfl, flstyle, fltext);
                if (hfl) out_tree->first_line_styles[node] = flstyle;

                bool hflet = false;
                GravityComputedStyle fletstyle{};
                std::string flettext;
                resolve_pseudo_element_for_node(
                    doc, node, parent_bloom, PseudoElementKind::FirstLetter, style, ext, node_vars,
                    initial_style, initial_ext, opts, parent_grid_areas, layer_reg, counters,
                    child_created_counters, sheets, out_tree, false, hflet, fletstyle, flettext);
                if (hflet) out_tree->first_letter_styles[node] = fletstyle;
            }
        }
    } else if (kind == GRAVITY_NODE_TEXT) {
        style = parent_style;
        ext = parent_ext;
        if (node < out_tree->styles.size()) {
            out_tree->styles[node] = style;
            out_tree->ext_styles[node] = ext;
        }
    } else {
        if (node < out_tree->styles.size()) {
            out_tree->styles[node] = parent_style;
            out_tree->ext_styles[node] = parent_ext;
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
        resolve_node_recursive(doc, ch, style, ext, node_vars, self_bloom, own_grid_areas,
                               layer_reg, prop_rules, counters, child_created_counters, sheets,
                               opts, initial_style, initial_ext, out_tree);
    }
    /* Pop counter scopes created by immediate children of this node */
    for (const std::string& cn : child_created_counters) {
        auto it = counters.find(cn);
        if (it != counters.end() && !it->second.empty()) it->second.pop_back();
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

    tree->fallback_ext = GravityComputedStyleExt{};
    tree->fallback_ext.justify_items = GRAVITY_ALIGN_STRETCH;
    tree->fallback_ext.outline_color = tree->fallback_style.color;
    tree->fallback_ext.text_decoration_color = tree->fallback_style.color;
    tree->fallback_ext.gradient_cx_pct = 50.0F;
    tree->fallback_ext.gradient_cy_pct = 50.0F;
    tree->fallback_ext.filter.brightness = 1.0F;
    tree->fallback_ext.filter.contrast = 1.0F;
    tree->fallback_ext.filter.opacity = 1.0F;
    tree->fallback_ext.transform_3d.m[0] = 1.0F;
    tree->fallback_ext.transform_3d.m[5] = 1.0F;
    tree->fallback_ext.transform_3d.m[10] = 1.0F;
    tree->fallback_ext.transform_3d.m[15] = 1.0F;

    const size_t node_cap = gravity_document_node_count(doc) + 1U;
    tree->styles.assign(node_cap, tree->fallback_style);
    tree->ext_styles.assign(node_cap, tree->fallback_ext);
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

    gravity::css_internal::GlobalLayerRegistry layer_reg;
    layer_reg.build(merged_sheets);

    gravity::css_internal::PropertyRuleMap prop_rules;
    for (const GravityCssStylesheet* sh : merged_sheets) {
        if (sh == nullptr) continue;
        for (const auto& pr : sh->property_rules) {
            prop_rules[pr.name] = pr;
        }
        for (const auto& ff : sh->font_faces) {
            GravityCssFontFaceRule out_ff{};
            const size_t fn = std::min(ff.font_family.size(), static_cast<size_t>(GRAVITY_CSS_FONT_FAMILY_MAX - 1));
            std::memcpy(out_ff.font_family, ff.font_family.data(), fn);
            out_ff.font_family[fn] = '\0';
            const size_t un = std::min(ff.src_url.size(), static_cast<size_t>(GRAVITY_CSS_URL_MAX - 1));
            std::memcpy(out_ff.src_url, ff.src_url.data(), un);
            out_ff.src_url[un] = '\0';
            out_ff.font_weight = ff.font_weight;
            out_ff.italic = ff.italic;
            out_ff.has_src = ff.has_src;
            tree->font_faces.push_back(out_ff);
        }
    }

    const GravityComputedStyle initial = tree->fallback_style;
    const GravityComputedStyleExt initial_ext = tree->fallback_ext;
    const gravity::css_internal::VarMap empty_vars;
    const gravity::css_internal::GridAreaMap empty_areas;
    gravity::css_internal::CounterTable counters;
    std::vector<std::string> root_counters;
    gravity::css_internal::resolve_node_recursive(doc, gravity_document_root(doc), initial,
                                                  initial_ext, empty_vars, 0ULL, empty_areas,
                                                  layer_reg, prop_rules, counters, root_counters,
                                                  merged_sheets, opts, initial, initial_ext, tree);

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

const GravityComputedStyleExt* gravity_css_style_ext_for_node(const GravityStyleTree* tree,
                                                                GravityNodeId node) {
    if (tree == nullptr) return nullptr;
    if (node == GRAVITY_NODE_INVALID || node >= tree->ext_styles.size()) {
        return &tree->fallback_ext;
    }
    return &tree->ext_styles[node];
}

const GravityCssGridTrack* gravity_css_grid_auto_cols_for_node(const GravityStyleTree* tree,
                                                                GravityNodeId node,
                                                                size_t* out_count) {
    if (out_count != nullptr) *out_count = 0U;
    if (tree == nullptr || node >= tree->ext_styles.size()) return nullptr;
    const GravityComputedStyleExt& ex = tree->ext_styles[node];
    if (ex.grid_auto_cols_count == 0U ||
        static_cast<size_t>(ex.grid_auto_cols_offset) + ex.grid_auto_cols_count >
            tree->grid_auto_tracks.size()) {
        return nullptr;
    }
    if (out_count != nullptr) *out_count = ex.grid_auto_cols_count;
    return &tree->grid_auto_tracks[ex.grid_auto_cols_offset];
}

const GravityCssGridTrack* gravity_css_grid_auto_rows_for_node(const GravityStyleTree* tree,
                                                                GravityNodeId node,
                                                                size_t* out_count) {
    if (out_count != nullptr) *out_count = 0U;
    if (tree == nullptr || node >= tree->ext_styles.size()) return nullptr;
    const GravityComputedStyleExt& ex = tree->ext_styles[node];
    if (ex.grid_auto_rows_count == 0U ||
        static_cast<size_t>(ex.grid_auto_rows_offset) + ex.grid_auto_rows_count >
            tree->grid_auto_tracks.size()) {
        return nullptr;
    }
    if (out_count != nullptr) *out_count = ex.grid_auto_rows_count;
    return &tree->grid_auto_tracks[ex.grid_auto_rows_offset];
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
                pit->second.tokens, 0U, pit->second.tokens.size() - 1U, merged, *out_result);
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
    else matched = false;
    if (!matched) return false;

    if (len.unit == GRAVITY_LEN_CALC && merged.percentage_basis_px > 0.0F) {
        const float px = len.value + (len.percent / 100.0F) * merged.percentage_basis_px;
        *out_result = GravityCssLength{GRAVITY_LEN_PX, px, 0.0F};
        return true;
    }
    if (len.unit == GRAVITY_LEN_PERCENT && merged.percentage_basis_px > 0.0F) {
        *out_result = GravityCssLength{GRAVITY_LEN_PX,
                                       (len.value / 100.0F) * merged.percentage_basis_px, 0.0F};
        return true;
    }
    *out_result = len;
    return true;
}

GravityStatus gravity_css_serialize_computed_style(const GravityComputedStyle* style,
                                                   const GravityComputedStyleExt* ext,
                                                   char* out_buf,
                                                   size_t out_cap,
                                                   size_t* out_len) {
    if (style == nullptr || out_buf == nullptr || out_cap == 0U) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const char* disp_s = "block";
    switch (style->display) {
        case GRAVITY_DISPLAY_INLINE: disp_s = "inline"; break;
        case GRAVITY_DISPLAY_BLOCK: disp_s = "block"; break;
        case GRAVITY_DISPLAY_INLINE_BLOCK: disp_s = "inline-block"; break;
        case GRAVITY_DISPLAY_FLEX: disp_s = "flex"; break;
        case GRAVITY_DISPLAY_INLINE_FLEX: disp_s = "inline-flex"; break;
        case GRAVITY_DISPLAY_GRID: disp_s = "grid"; break;
        case GRAVITY_DISPLAY_INLINE_GRID: disp_s = "inline-grid"; break;
        case GRAVITY_DISPLAY_LIST_ITEM: disp_s = "list-item"; break;
        case GRAVITY_DISPLAY_TABLE: disp_s = "table"; break;
        case GRAVITY_DISPLAY_INLINE_TABLE: disp_s = "inline-table"; break;
        case GRAVITY_DISPLAY_TABLE_ROW: disp_s = "table-row"; break;
        case GRAVITY_DISPLAY_TABLE_CELL: disp_s = "table-cell"; break;
        case GRAVITY_DISPLAY_TABLE_HEADER_GROUP: disp_s = "table-header-group"; break;
        case GRAVITY_DISPLAY_TABLE_ROW_GROUP: disp_s = "table-row-group"; break;
        case GRAVITY_DISPLAY_TABLE_FOOTER_GROUP: disp_s = "table-footer-group"; break;
        case GRAVITY_DISPLAY_TABLE_CAPTION: disp_s = "table-caption"; break;
        case GRAVITY_DISPLAY_NONE: disp_s = "none"; break;
        case GRAVITY_DISPLAY_CONTENTS: disp_s = "contents"; break;
        case GRAVITY_DISPLAY_FLOW_ROOT: disp_s = "flow-root"; break;
    }
    std::string ser;
    ser.reserve(512U);
    ser.append("display: "); ser.append(disp_s); ser.append("; ");
    ser.append("color: rgba(");
    ser.append(std::to_string(style->color.r)); ser.append(", ");
    ser.append(std::to_string(style->color.g)); ser.append(", ");
    ser.append(std::to_string(style->color.b)); ser.append(", ");
    ser.append(std::to_string(style->color.a)); ser.append("); ");
    ser.append("background-color: rgba(");
    ser.append(std::to_string(style->background_color.r)); ser.append(", ");
    ser.append(std::to_string(style->background_color.g)); ser.append(", ");
    ser.append(std::to_string(style->background_color.b)); ser.append(", ");
    ser.append(std::to_string(style->background_color.a)); ser.append("); ");
    ser.append("font-size: ");
    ser.append(std::to_string(static_cast<int>(std::lround(style->font_size_px))));
    ser.append("px; ");
    ser.append("font-weight: ");
    ser.append(std::to_string(style->font_weight));
    ser.append("; ");
    ser.append("opacity: ");
    ser.append(std::to_string(style->opacity));
    ser.push_back(';');
    if (ext != nullptr && ext->font_family[0] != '\0') {
        ser.append(" font-family: ");
        ser.append(ext->font_family);
        ser.push_back(';');
    }
    const size_t copy_n = std::min(ser.size(), out_cap - 1U);
    std::memcpy(out_buf, ser.data(), copy_n);
    out_buf[copy_n] = '\0';
    if (out_len != nullptr) *out_len = ser.size();
    return (ser.size() >= out_cap) ? GRAVITY_ERR_OVERFLOW : GRAVITY_OK;
}

} /* extern "C" */
