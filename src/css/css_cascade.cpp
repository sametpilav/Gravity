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
button, marquee {
    display: inline-block;
}
[hidden], head, style, script, meta, link, title, template, noscript {
    display: none;
}
table { display: table; box-sizing: border-box; border-spacing: 2px; border-color: gray; }
slot { display: contents; }
colgroup { display: table-column-group; }
col { display: table-column; }
thead { display: table-header-group; }
tbody { display: table-row-group; }
tfoot { display: table-footer-group; }
caption { display: table-caption; }
tr { display: table-row; }
td, th { display: table-cell; padding: 1px; }
li { display: list-item; }
caption { text-align: center; }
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
:focus-visible { outline-style: auto; }
* { overlay: none !important; }
)CSS";

struct CascadeKey {
    uint8_t tier = 0U; /* 0:UA, 1:User, 2:Author, 3:Inline, 4:Author!imp, 5:Inline!imp, 6:User!imp, 7:UA!imp */
    uint32_t layer_rank = UINT32_MAX;
    uint32_t layer_uid = UINT32_MAX;
    bool is_layered = false;
    bool important = false;
    bool is_pres_hint = false;
    uint64_t specificity = 0ULL;
    uint32_t scope_proximity = UINT32_MAX;
    uint32_t sheet_index = 0U;
    uint32_t source_order = 0U;
    uint32_t decl_index = 0U;
    uint64_t rule_uid = 0ULL;
    bool from_visited = false;
    bool from_part_rule = false;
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
            /* Also ensure any rule/at-rule layer_name without explicit op is registered */
            for (const StyleRule& r : sh->rules) {
                if (!r.layer_name.empty() && !sheet_raw_node[si].contains(r.layer_name)) {
                    sheet_raw_node[si][r.layer_name] = walk_path(0U, r.layer_name, si);
                }
            }
            for (const KeyframeRule& kf : sh->keyframes) {
                if (!kf.layer_name.empty() && !sheet_raw_node[si].contains(kf.layer_name)) {
                    sheet_raw_node[si][kf.layer_name] = walk_path(0U, kf.layer_name, si);
                }
            }
            for (const CounterStyleRule& cs : sh->counter_styles) {
                if (!cs.layer_name.empty() && !sheet_raw_node[si].contains(cs.layer_name)) {
                    sheet_raw_node[si][cs.layer_name] = walk_path(0U, cs.layer_name, si);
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

struct CandidateDecl {
    CascadeKey key;
    std::vector<Token> tokens;
};

using PropMap = std::unordered_map<std::string, std::vector<CandidateDecl>>;
using VarMap = std::unordered_map<std::string, std::vector<Token>>;

static std::string reconstruct_attr_syntax_str(const std::vector<Token>& inner) {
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
    static constexpr std::array<std::string_view, 17> kAttrUnits = {{
        "string", "raw-string", "number", "integer", "color", "length",
        "%", "em", "ex", "ch", "rem", "vw", "vh", "vmin", "vmax", "px", "pt"
    }};
    for (std::string_view u : kAttrUnits) {
        if (kw == u) return true;
    }
    return false;
}

bool validate_property_value_syntax(std::string_view syntax_in,
                                    const std::vector<Token>& tokens,
                                    bool prefers_dark);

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
                              const std::unordered_set<std::string>* inherited_flag_vars = nullptr);

namespace {

std::vector<Token> strip_ws_tokens(const std::vector<Token>& toks) {
    std::vector<Token> out;
    for (const Token& t : toks) {
        if (t.kind != TokenKind::Whitespace && t.kind != TokenKind::Eof) out.push_back(t);
    }
    return out;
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
                           const std::unordered_set<std::string>* inherited_flag_vars) {
    const auto trimmed = trim_ws_token_edges(toks);
    if (trimmed.empty()) return false;
    /* Split on top-level ':' */
    size_t colon_pos = SIZE_MAX;
    size_t pdepth = 0U;
    for (size_t i = 0U; i < trimmed.size(); ++i) {
        if (trimmed[i].kind == TokenKind::Function || trimmed[i].kind == TokenKind::LeftParen) {
            ++pdepth;
        } else if (trimmed[i].kind == TokenKind::RightParen && pdepth > 0U) {
            --pdepth;
        } else if (trimmed[i].kind == TokenKind::Colon && pdepth == 0U) {
            colon_pos = i;
            break;
        }
    }
    if (colon_pos == SIZE_MAX) {
        /* style(--var) */
        if (trimmed.size() != 1U || trimmed[0].kind != TokenKind::Ident ||
            !trimmed[0].text.starts_with("--")) {
            return false;
        }
        auto it = vars.find(trimmed[0].text);
        return it != vars.end() && !trim_ws_token_edges(it->second).empty();
    }
    if (colon_pos == 0U) return false;
    std::vector<Token> lhs(trimmed.begin(), trimmed.begin() + static_cast<ptrdiff_t>(colon_pos));
    lhs = strip_ws_tokens(lhs);
    if (lhs.size() != 1U || lhs[0].kind != TokenKind::Ident || !lhs[0].text.starts_with("--")) {
        return false;
    }
    const std::string& prop_name = lhs[0].text;
    std::vector<Token> rhs(trimmed.begin() + static_cast<ptrdiff_t>(colon_pos + 1U), trimmed.end());
    rhs = trim_ws_token_edges(rhs);
    if (rhs.empty()) {
        auto it = vars.find(prop_name);
        return it != vars.end() && trim_ws_token_edges(it->second).empty();
    }
    /* Expand var()/attr()/if() in query RHS cleanly */
    std::vector<Token> rhs_exp;
    if (!substitute_vars_and_attr(rhs, vars, doc, elem, prefers_dark, depth + 1U, max_expansions,
                                  expansion_count, visiting, rhs_exp, parent_vars, inherited_flag_vars)) {
        return false;
    }
    const std::vector<Token> rhs_clean = trim_ws_token_edges(rhs_exp);
    auto vit = vars.find(prop_name);
    if (rhs_clean.size() == 1U && rhs_clean[0].kind == TokenKind::Ident) {
        const std::string rkw = ascii_lower(rhs_clean[0].text);
        if (rkw == "initial") {
            return vit == vars.end();
        }
        if (rkw == "inherit") {
            if (inherited_flag_vars != nullptr && inherited_flag_vars->contains(prop_name)) {
                return true;
            }
            if (parent_vars == nullptr) return vit == vars.end();
            auto pit = parent_vars->find(prop_name);
            if (pit == parent_vars->end()) return vit == vars.end();
            if (vit == vars.end()) return false;
            const auto ac = trim_ws_token_edges(vit->second);
            const auto pc = trim_ws_token_edges(pit->second);
            return serialize_token_slice(ac, 0U, ac.size()) ==
                   serialize_token_slice(pc, 0U, pc.size());
        }
        if (rkw == "unset") {
            if (inherited_flag_vars != nullptr && inherited_flag_vars->contains(prop_name)) {
                return true;
            }
            if (parent_vars != nullptr) {
                auto pit = parent_vars->find(prop_name);
                if (pit != parent_vars->end() && vit != vars.end()) {
                    const auto ac = trim_ws_token_edges(vit->second);
                    const auto pc = trim_ws_token_edges(pit->second);
                    if (serialize_token_slice(ac, 0U, ac.size()) ==
                        serialize_token_slice(pc, 0U, pc.size())) {
                        return true;
                    }
                }
            }
            return vit == vars.end();
        }
    }
    if (vit == vars.end()) return false;
    const auto ac = trim_ws_token_edges(vit->second);
    return serialize_token_slice(ac, 0U, ac.size()) ==
           serialize_token_slice(rhs_clean, 0U, rhs_clean.size());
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
                             const std::unordered_set<std::string>* inherited_flag_vars) {
    const auto t = trim_ws_token_edges(toks);
    if (t.empty()) return false;
    /* Split top-level by boolean ops `or` / `and` or leading `not (...)` */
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
                return !eval_style_boolean_expr(inner, vars, doc, elem, prefers_dark, depth,
                                                max_expansions, expansion_count, visiting,
                                                parent_vars, inherited_flag_vars);
            }
            return false;
        }
        if (c.size() >= 2U && c[0].kind == TokenKind::LeftParen && c.back().kind == TokenKind::RightParen) {
            std::vector<Token> inner(c.begin() + 1U, c.end() - 1U);
            return eval_style_boolean_expr(inner, vars, doc, elem, prefers_dark, depth,
                                           max_expansions, expansion_count, visiting,
                                           parent_vars, inherited_flag_vars);
        }
        return eval_style_query_atom(c, vars, doc, elem, prefers_dark, depth, max_expansions,
                                     expansion_count, visiting, parent_vars, inherited_flag_vars);
    }
    if (clauses.size() != ops.size() + 1U) return false;
    bool res = eval_style_boolean_expr(clauses[0], vars, doc, elem, prefers_dark, depth,
                                       max_expansions, expansion_count, visiting,
                                       parent_vars, inherited_flag_vars);
    for (size_t oi = 0U; oi < ops.size(); ++oi) {
        const bool rhs_v = eval_style_boolean_expr(clauses[oi + 1U], vars, doc, elem, prefers_dark,
                                                   depth, max_expansions, expansion_count,
                                                   visiting, parent_vars, inherited_flag_vars);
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
                       const std::unordered_set<std::string>* inherited_flag_vars) {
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
            return !eval_if_condition(sub, vars, doc, elem, prefers_dark, depth, max_expansions,
                                      expansion_count, visiting, parent_vars, inherited_flag_vars);
        }
        if (s.size() >= 2U && s[0].kind == TokenKind::LeftParen && s.back().kind == TokenKind::RightParen) {
            std::vector<Token> inner(s.begin() + 1U, s.end() - 1U);
            return eval_if_condition(inner, vars, doc, elem, prefers_dark, depth, max_expansions,
                                     expansion_count, visiting, parent_vars, inherited_flag_vars);
        }
        if (s.size() >= 2U && s[0].kind == TokenKind::Function && s.back().kind == TokenKind::RightParen) {
            const std::string fn = ascii_lower(s[0].text);
            std::vector<Token> inner(s.begin() + 1U, s.end() - 1U);
            if (fn == "style") {
                return eval_style_boolean_expr(inner, vars, doc, elem, prefers_dark, depth,
                                               max_expansions, expansion_count, visiting,
                                               parent_vars, inherited_flag_vars);
            }
            if (fn == "supports") {
                const std::string cond_str = serialize_token_slice(inner, 0U, inner.size());
                return gravity_css_supports_condition(cond_str.data(), cond_str.size());
            }
            if (fn == "media") {
                GravityCssResolveOptions mopts = gravity_css_default_resolve_options();
                mopts.prefers_dark_color_scheme = prefers_dark ? 1U : 0U;
                const std::string mq = serialize_token_slice(inner, 0U, inner.size());
                return gravity_css_eval_media_query(mq.data(), mq.size(), &mopts);
            }
        }
        return false;
    }
    if (clauses.size() != ops.size() + 1U) return false;
    bool res = eval_if_condition(clauses[0], vars, doc, elem, prefers_dark, depth, max_expansions,
                                 expansion_count, visiting, parent_vars, inherited_flag_vars);
    for (size_t oi = 0U; oi < ops.size(); ++oi) {
        const bool rhs_v = eval_if_condition(clauses[oi + 1U], vars, doc, elem, prefers_dark, depth,
                                             max_expansions, expansion_count, visiting,
                                             parent_vars, inherited_flag_vars);
        if (ops[oi] == "and") res = res && rhs_v;
        else res = res || rhs_v;
    }
    return res;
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
                              const std::unordered_set<std::string>* inherited_flag_vars) {
    if (depth > GRAVITY_CSS_VAR_DEPTH_LIMIT) return false;
    out_tokens.clear();
    for (size_t i = 0U; i < in_tokens.size(); ++i) {
        const Token& t = in_tokens[i];
        if (t.kind == TokenKind::Function) {
            const std::string fn = ascii_lower(t.text);
            if (fn != "var" && fn != "attr" && fn != "if") {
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
            if (paren_depth != 0U) return false;

            std::vector<Token> inner(in_tokens.begin() + static_cast<ptrdiff_t>(i + 1U),
                                     in_tokens.begin() + static_cast<ptrdiff_t>(j));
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
                bool matched_branch = false;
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
                    std::vector<Token> val_toks(br.begin() + static_cast<ptrdiff_t>(col + 1U), br.end());
                    size_t vs = 0U;
                    while (vs < val_toks.size() && val_toks[vs].kind == TokenKind::Whitespace) ++vs;
                    val_toks.erase(val_toks.begin(), val_toks.begin() + static_cast<ptrdiff_t>(vs));
                    if (eval_if_condition(cond_toks, vars, doc, elem, prefers_dark, depth,
                                          max_expansions, expansion_count, visiting,
                                          parent_vars, inherited_flag_vars)) {
                        std::vector<Token> expanded;
                        if (!substitute_vars_and_attr(val_toks, vars, doc, elem, prefers_dark,
                                                      depth + 1U, max_expansions, expansion_count,
                                                      visiting, expanded, parent_vars,
                                                      inherited_flag_vars)) {
                            return false;
                        }
                        for (auto& et : expanded) out_tokens.push_back(std::move(et));
                        matched_branch = true;
                        break;
                    }
                }
                if (!matched_branch) {
                    /* IACVT when no branch matched */
                    return false;
                }
                i = j;
                continue;
            }
            const auto comma_split = split_tokens_by_comma(inner);
            bool substituted = false;

            if (fn == "var") {
                std::string var_name;
                if (!comma_split.empty()) {
                    for (const Token& nt : comma_split[0]) {
                        if (nt.kind == TokenKind::Ident) {
                            var_name = nt.text;
                            break;
                        }
                    }
                }
                if (!var_name.empty() && var_name.starts_with("--")) {
                    if (visiting.contains(var_name)) return false;
                    auto it = vars.find(var_name);
                    if (it != vars.end()) {
                        visiting.insert(var_name);
                        std::vector<Token> expanded;
                        const bool ok = substitute_vars_and_attr(
                            it->second, vars, doc, elem, prefers_dark, depth + 1U,
                            max_expansions, expansion_count, visiting, expanded,
                            parent_vars, inherited_flag_vars);
                        visiting.erase(var_name);
                        if (ok) {
                            for (auto& et : expanded) out_tokens.push_back(std::move(et));
                            substituted = true;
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
                    const auto& head = comma_split[0];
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
                                has_explicit_type = true;
                                is_raw_string_type = (syntax_str == "<string>");
                                hk = close_t + 1U;
                            } else {
                                parse_error = true;
                            }
                        } else if (head[hk].kind == TokenKind::Ident) {
                            const std::string uw = ascii_lower(head[hk].text);
                            if (uw == "raw-string" || uw == "string") {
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
                    if (found_attr) {
                        if (!has_explicit_type || is_raw_string_type) {
                            Token st{};
                            st.kind = TokenKind::String;
                            st.text = raw_val;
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
                                        Token{TokenKind::Percentage, trimmed, "%", num, false, false, '\0'});
                                    substituted = true;
                                } else if (legacy_unit == "number" || legacy_unit == "integer") {
                                    out_tokens.push_back(
                                        Token{TokenKind::Number, trimmed, {}, num,
                                              trimmed.find('.') == std::string::npos, false, '\0'});
                                    substituted = true;
                                } else {
                                    out_tokens.push_back(
                                        Token{TokenKind::Dimension, trimmed, legacy_unit, num, false, false, '\0'});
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
                                    for (auto& ct : clean_toks) out_tokens.push_back(std::move(ct));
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
                            if (!trimmed_toks.empty() &&
                                (syntax_str == "*" ||
                                 validate_property_value_syntax(syntax_str, trimmed_toks, prefers_dark))) {
                                const bool norm_unit = (syntax_str != "*" && syntax_str != "<string>");
                                for (auto& ct : trimmed_toks) {
                                    if (norm_unit && ct.kind == TokenKind::Dimension) {
                                        ct.unit = ascii_lower(ct.unit);
                                        if (!ct.text.empty()) {
                                            std::string num_part = ct.text;
                                            if (num_part.size() > ct.unit.size()) {
                                                num_part.resize(num_part.size() - ct.unit.size());
                                                ct.text = num_part + ct.unit;
                                            }
                                        }
                                    }
                                    out_tokens.push_back(std::move(ct));
                                }
                                substituted = true;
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
                std::vector<Token> expanded;
                if (!substitute_vars_and_attr(fallback_raw, vars, doc, elem, prefers_dark,
                                              depth + 1U, max_expansions, expansion_count,
                                              visiting, expanded, parent_vars,
                                              inherited_flag_vars)) {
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

void collect_expanded_declaration(PropMap& map,
                                  const std::string& raw_name_lower,
                                  const std::vector<Token>& resolved_tokens,
                                  const CascadeKey& key) {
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
            "anchor-name", "backdrop-filter", "background-clip", "background-position",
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
            "grid-auto-rows", "-webkit-box-orient", "-webkit-box-direction",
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
    auto extract_line_box_parts = [](const std::vector<Token>& toks,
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
    };
    auto is_css_wide_kw_toks = [](const std::vector<Token>& toks) -> bool {
        if (toks.size() != 1U || toks[0].kind != TokenKind::Ident) return false;
        const std::string lw = ascii_lower(toks[0].text);
        return lw == "initial" || lw == "inherit" || lw == "unset" ||
               lw == "revert" || lw == "revert-layer" || lw == "revert-rule";
    };
    auto make_ident_toks = [](std::string kw) {
        return std::vector<Token>{Token{TokenKind::Ident, std::move(kw), {}, 0.0, false, false, '\0'}};
    };
    if (name_lower == "outline") {
        if (is_css_wide_kw_toks(resolved_tokens)) {
            push_candidate(map, "outline-width", key, resolved_tokens);
            push_candidate(map, "outline-style", key, resolved_tokens);
            push_candidate(map, "outline-color", key, resolved_tokens);
            return;
        }
        std::vector<Token> wt, st, ct;
        extract_line_box_parts(resolved_tokens, wt, st, ct, true);
        if (!wt.empty() || !st.empty() || !ct.empty()) {
            push_candidate(map, "outline-width", key, wt.empty() ? make_ident_toks("medium") : wt);
            push_candidate(map, "outline-style", key, st.empty() ? make_ident_toks("none") : st);
            push_candidate(map, "outline-color", key, ct.empty() ? make_ident_toks("currentcolor") : ct);
        }
        return;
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
            return;
        }
        std::vector<Token> width_toks, style_toks, color_toks;
        extract_line_box_parts(resolved_tokens, width_toks, style_toks, color_toks, false);
        if (width_toks.empty() && style_toks.empty() && color_toks.empty()) {
            return;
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
        return;
    }
    if (name_lower == "column-rule") {
        if (is_css_wide_kw_toks(resolved_tokens)) {
            push_candidate(map, "column-rule-width", key, resolved_tokens);
            push_candidate(map, "column-rule-style", key, resolved_tokens);
            push_candidate(map, "column-rule-color", key, resolved_tokens);
            return;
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
        return;
    }
    if (name_lower == "columns") {
        if (is_css_wide_kw_toks(resolved_tokens)) {
            push_candidate(map, "column-width", key, resolved_tokens);
            push_candidate(map, "column-count", key, resolved_tokens);
            return;
        }
        const auto parts = split_tokens_by_space(resolved_tokens);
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
        const Token auto_tok{TokenKind::Ident, "auto", {}, 0.0, false, false, '\0'};
        if (!set_w) push_candidate(map, "column-width", key, {auto_tok});
        if (!set_c) push_candidate(map, "column-count", key, {auto_tok});
        return;
    }
    if (name_lower == "container") {
        if (is_css_wide_kw_toks(resolved_tokens)) {
            push_candidate(map, "container-name", key, resolved_tokens);
            push_candidate(map, "container-type", key, resolved_tokens);
            return;
        }
        size_t slash = resolved_tokens.size();
        for (size_t i = 0U; i < resolved_tokens.size(); ++i) {
            if (resolved_tokens[i].kind == TokenKind::Delim && resolved_tokens[i].delim == '/') {
                slash = i;
                break;
            }
        }
        if (slash < resolved_tokens.size()) {
            std::vector<Token> lhs(resolved_tokens.begin(),
                                   resolved_tokens.begin() + static_cast<ptrdiff_t>(slash));
            std::vector<Token> rhs(resolved_tokens.begin() + static_cast<ptrdiff_t>(slash + 1U),
                                   resolved_tokens.end());
            push_candidate(map, "container-name", key, lhs);
            push_candidate(map, "container-type", key, rhs);
        } else {
            push_candidate(map, "container-name", key, resolved_tokens);
            const Token norm_tok{TokenKind::Ident, "normal", {}, 0.0, false, false, '\0'};
            push_candidate(map, "container-type", key, {norm_tok});
        }
        return;
    }
    if (name_lower == "text-wrap") {
        push_candidate(map, "text-wrap-mode", key, resolved_tokens);
        return;
    }
    if (name_lower == "border-inline-width" || name_lower == "border-inline-style" ||
        name_lower == "border-inline-color") {
        const std::string suf = name_lower.substr(13U); /* -width / -style / -color */
        const auto parts = split_tokens_by_space(resolved_tokens);
        if (parts.size() >= 1U) {
            push_candidate(map, "border-inline-start" + suf, key, parts[0]);
            push_candidate(map, "border-inline-end" + suf, key, (parts.size() >= 2U) ? parts[1] : parts[0]);
        }
        return;
    }
    if (name_lower == "border-block-width" || name_lower == "border-block-style" ||
        name_lower == "border-block-color") {
        const std::string suf = name_lower.substr(12U);
        const auto parts = split_tokens_by_space(resolved_tokens);
        if (parts.size() >= 1U) {
            push_candidate(map, "border-block-start" + suf, key, parts[0]);
            push_candidate(map, "border-block-end" + suf, key, (parts.size() >= 2U) ? parts[1] : parts[0]);
        }
        return;
    }
    if (name_lower == "border-block-start-width" || name_lower == "border-block-start-style" ||
        name_lower == "border-block-start-color" || name_lower == "border-block-end-width" ||
        name_lower == "border-block-end-style" || name_lower == "border-block-end-color") {
        push_candidate(map, name_lower, key, resolved_tokens);
        return;
    }
    if (name_lower == "inline-size" || name_lower == "block-size" ||
        name_lower == "min-inline-size" || name_lower == "max-inline-size" ||
        name_lower == "min-block-size" || name_lower == "max-block-size" ||
        name_lower == "margin-block-start" || name_lower == "margin-block-end" ||
        name_lower == "padding-block-start" || name_lower == "padding-block-end" ||
        name_lower == "inset-block-start" || name_lower == "inset-block-end") {
        push_candidate(map, name_lower, key, resolved_tokens);
        return;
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
        return;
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
        return;
    }
    if (name_lower == "border-radius") {
        std::vector<Token> left_toks, right_toks;
        bool saw_slash = false;
        size_t pd = 0U;
        for (const Token& tk : resolved_tokens) {
            if (tk.kind == TokenKind::Function || tk.kind == TokenKind::LeftParen) ++pd;
            else if (tk.kind == TokenKind::RightParen && pd > 0U) --pd;
            if (pd == 0U && tk.kind == TokenKind::Delim && tk.delim == '/') {
                if (saw_slash) return;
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
        return;
    }
    if (name_lower == "grid-column-gap") {
        push_candidate(map, "column-gap", key, resolved_tokens);
        return;
    }
    if (name_lower == "grid-row-gap") {
        push_candidate(map, "row-gap", key, resolved_tokens);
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
                return;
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
            return;
        }
        const auto parts = split_tokens_by_space(resolved_tokens);
        bool saw_color = false;
        bool saw_repeat = false;
        bool saw_clip = false;
        bool saw_none = false;
        std::vector<Token> bg_image_toks;
        for (const auto& grp : parts) {
            GravityCssColor dummy{};
            if (!extract_first_url_token(grp).empty()) {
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
    if (name_lower == "flex") {
        const auto parts = split_tokens_by_space(resolved_tokens);
        const Token tok_zero_num{TokenKind::Number, "0", {}, 0.0, true, false, '\0'};
        const Token tok_one_num{TokenKind::Number, "1", {}, 1.0, true, false, '\0'};
        const Token tok_zero_pct{TokenKind::Percentage, "0%", {}, 0.0, false, false, '\0'};
        const Token tok_auto{TokenKind::Ident, "auto", {}, 0.0, false, false, '\0'};
        auto is_flex_num = [](const std::vector<Token>& grp) noexcept -> bool {
            if (grp.size() == 1U && grp[0].kind == TokenKind::Number && grp[0].number_value >= 0.0) {
                return true;
            }
            return token_slice_is_calc(grp);
        };
        if (parts.size() == 1U && parts[0].size() == 1U && parts[0][0].kind == TokenKind::Ident) {
            const std::string kw = ascii_lower(parts[0][0].text);
            if (kw == "none") {
                push_candidate(map, "flex-grow", key, {tok_zero_num});
                push_candidate(map, "flex-shrink", key, {tok_zero_num});
                push_candidate(map, "flex-basis", key, {tok_auto});
                return;
            }
            if (kw == "auto") {
                push_candidate(map, "flex-grow", key, {tok_one_num});
                push_candidate(map, "flex-shrink", key, {tok_one_num});
                push_candidate(map, "flex-basis", key, {tok_auto});
                return;
            }
            if (kw == "initial") {
                push_candidate(map, "flex-grow", key, {tok_zero_num});
                push_candidate(map, "flex-shrink", key, {tok_one_num});
                push_candidate(map, "flex-basis", key, {tok_auto});
                return;
            }
            if (kw == "inherit" || kw == "unset" || kw == "revert" ||
                kw == "revert-layer" || kw == "revert-rule") {
                push_candidate(map, "flex-grow", key, parts[0]);
                push_candidate(map, "flex-shrink", key, parts[0]);
                push_candidate(map, "flex-basis", key, parts[0]);
                return;
            }
        }
        if (parts.size() == 1U) {
            if (is_flex_num(parts[0])) {
                push_candidate(map, "flex-grow", key, parts[0]);
                push_candidate(map, "flex-shrink", key, {tok_one_num});
                push_candidate(map, "flex-basis", key, {tok_zero_pct});
            } else {
                push_candidate(map, "flex-grow", key, {tok_one_num});
                push_candidate(map, "flex-shrink", key, {tok_one_num});
                push_candidate(map, "flex-basis", key, parts[0]);
            }
            return;
        }
        if (parts.size() == 2U || parts.size() == 3U) {
            /* CSS Flexbox 1 §7.1.1: none | [ <'flex-grow'> <'flex-shrink'>? || <'flex-basis'> ] */
            if (!is_flex_num(parts[0]) && is_flex_num(parts[1])) {
                if (parts.size() == 2U || is_flex_num(parts[2])) {
                    push_candidate(map, "flex-basis", key, parts[0]);
                    push_candidate(map, "flex-grow", key, parts[1]);
                    push_candidate(map, "flex-shrink", key,
                                   (parts.size() == 3U) ? parts[2]
                                                        : std::vector<Token>{tok_one_num});
                }
            } else if (is_flex_num(parts[0])) {
                if (parts.size() == 2U && is_flex_num(parts[1])) {
                    push_candidate(map, "flex-grow", key, parts[0]);
                    push_candidate(map, "flex-shrink", key, parts[1]);
                    push_candidate(map, "flex-basis", key, {tok_zero_pct});
                } else if (parts.size() == 2U) {
                    push_candidate(map, "flex-grow", key, parts[0]);
                    push_candidate(map, "flex-shrink", key, {tok_one_num});
                    push_candidate(map, "flex-basis", key, parts[1]);
                } else if (is_flex_num(parts[1]) &&
                           (!is_flex_num(parts[2]) ||
                            (parts[2].size() == 1U && parts[2][0].kind == TokenKind::Number &&
                             parts[2][0].number_value == 0.0))) {
                    push_candidate(map, "flex-grow", key, parts[0]);
                    push_candidate(map, "flex-shrink", key, parts[1]);
                    push_candidate(map, "flex-basis", key, parts[2]);
                }
            }
        }
        return;
    }
    if (name_lower == "flex-flow") {
        if (is_css_wide_kw_toks(resolved_tokens)) {
            push_candidate(map, "flex-direction", key, resolved_tokens);
            push_candidate(map, "flex-wrap", key, resolved_tokens);
            return;
        }
        const auto parts = split_tokens_by_space(resolved_tokens);
        std::vector<Token> dir_toks;
        std::vector<Token> wrap_toks;
        for (const auto& grp : parts) {
            if (grp.empty() || grp[0].kind != TokenKind::Ident) continue;
            const std::string lw = ascii_lower(grp[0].text);
            if (lw == "row" || lw == "row-reverse" || lw == "column" || lw == "column-reverse") {
                dir_toks = grp;
            } else if (lw == "nowrap" || lw == "wrap" || lw == "wrap-reverse" || lw == "balance") {
                wrap_toks.push_back(grp[0]);
            }
        }
        if (dir_toks.empty()) dir_toks.push_back(make_ident_toks("row")[0]);
        if (wrap_toks.empty()) wrap_toks.push_back(make_ident_toks("nowrap")[0]);
        push_candidate(map, "flex-direction", key, dir_toks);
        push_candidate(map, "flex-wrap", key, wrap_toks);
        return;
    }
    if (name_lower == "place-content" || name_lower == "place-items" || name_lower == "place-self") {
        const auto parts = split_tokens_by_space(resolved_tokens);
        const std::string first_prop = (name_lower == "place-content")
                                           ? "align-content"
                                           : (name_lower == "place-items" ? "align-items" : "align-self");
        const std::string second_prop = (name_lower == "place-content")
                                            ? "justify-content"
                                            : (name_lower == "place-items" ? "justify-items" : "justify-self");
        if (!parts.empty()) {
            auto consume_align_part = [&](size_t start_idx, std::vector<Token>& out_toks, size_t& next_idx) {
                out_toks.clear();
                next_idx = start_idx;
                if (start_idx >= parts.size() || parts[start_idx].empty()) return;
                for (const Token& tk : parts[start_idx]) out_toks.push_back(tk);
                next_idx = start_idx + 1U;
                if (parts[start_idx][0].kind == TokenKind::Ident && next_idx < parts.size() &&
                    !parts[next_idx].empty() && parts[next_idx][0].kind == TokenKind::Ident) {
                    const std::string kw0 = ascii_lower(parts[start_idx][0].text);
                    const std::string kw1 = ascii_lower(parts[next_idx][0].text);
                    if (((kw0 == "first" || kw0 == "last") && kw1 == "baseline") ||
                        (kw0 == "safe" || kw0 == "unsafe")) {
                        for (const Token& tk : parts[next_idx]) out_toks.push_back(tk);
                        ++next_idx;
                    }
                }
            };
            std::vector<Token> first_toks;
            std::vector<Token> second_toks;
            size_t idx2 = 0U;
            size_t idx_end = 0U;
            consume_align_part(0U, first_toks, idx2);
            if (idx2 < parts.size()) {
                consume_align_part(idx2, second_toks, idx_end);
            } else {
                second_toks = first_toks;
                idx_end = idx2;
            }
            if (idx_end == parts.size() && !first_toks.empty() && !second_toks.empty()) {
                push_candidate(map, first_prop, key, first_toks);
                push_candidate(map, second_prop, key, second_toks);
            }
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
        if (resolved_tokens.size() == 1U && resolved_tokens[0].kind == TokenKind::Ident) {
            const std::string kw = ascii_lower(resolved_tokens[0].text);
            if (kw == "initial" || kw == "inherit" || kw == "unset" || kw == "revert" ||
                kw == "revert-layer" || kw == "revert-rule") {
                push_candidate(map, "font-style", key, resolved_tokens);
                push_candidate(map, "font-weight", key, resolved_tokens);
                push_candidate(map, "font-size", key, resolved_tokens);
                push_candidate(map, "line-height", key, resolved_tokens);
                push_candidate(map, "font-family", key, resolved_tokens);
                return;
            }
        }
        /* Shorthand: [style] [variant] [weight] size[/line-height] family... */
        const auto comma_split = split_tokens_by_comma(resolved_tokens);
        const auto head_parts = split_tokens_by_space(comma_split.empty() ? resolved_tokens : comma_split[0]);
        bool saw_size = false;
        bool expect_line_height = false;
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
                    if (lw == "small-caps") {
                        continue;
                    }
                    if (lw == "bold" || lw == "bolder" || lw == "lighter") {
                        push_candidate(map, "font-weight", key, grp);
                        continue;
                    }
                }
                if (grp[0].kind == TokenKind::Number && grp[0].number_value >= 100.0 &&
                    grp[0].number_value <= 1000.0) {
                    push_candidate(map, "font-weight", key, grp);
                    continue;
                }
                /* Check size or size/line-height (including optional whitespace around `/`) */
                size_t slash_idx = grp.size();
                for (size_t k = 0U; k < grp.size(); ++k) {
                    if (grp[k].kind == TokenKind::Delim && grp[k].delim == '/') {
                        slash_idx = k;
                        break;
                    }
                }
                std::vector<Token> sz(grp.begin(), grp.begin() + static_cast<ptrdiff_t>(slash_idx));
                if (!sz.empty()) push_candidate(map, "font-size", key, sz);
                if (slash_idx + 1U < grp.size()) {
                    std::vector<Token> lh(grp.begin() + static_cast<ptrdiff_t>(slash_idx + 1U), grp.end());
                    push_candidate(map, "line-height", key, lh);
                } else if (slash_idx + 1U == grp.size()) {
                    expect_line_height = true;
                }
                saw_size = true;
            } else if (grp.size() == 1U && grp[0].kind == TokenKind::Delim && grp[0].delim == '/' &&
                       !expect_line_height && family_tokens.empty()) {
                expect_line_height = true;
            } else if (expect_line_height) {
                push_candidate(map, "line-height", key, grp);
                expect_line_height = false;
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
    if (name_lower == "grid-column" || name_lower == "grid-row") {
        size_t slash = resolved_tokens.size();
        for (size_t i = 0U; i < resolved_tokens.size(); ++i) {
            if (resolved_tokens[i].kind == TokenKind::Delim && resolved_tokens[i].delim == '/') {
                slash = i;
                break;
            }
        }
        const std::string p_start = name_lower + "-start";
        const std::string p_end = name_lower + "-end";
        const Token auto_tok{TokenKind::Ident, "auto", {}, 0.0, false, false, '\0'};
        if (slash < resolved_tokens.size()) {
            std::vector<Token> lhs(resolved_tokens.begin(),
                                   resolved_tokens.begin() + static_cast<ptrdiff_t>(slash));
            std::vector<Token> rhs(resolved_tokens.begin() + static_cast<ptrdiff_t>(slash + 1U),
                                   resolved_tokens.end());
            push_candidate(map, p_start, key, lhs.empty() ? std::vector<Token>{auto_tok} : lhs);
            push_candidate(map, p_end, key, rhs.empty() ? std::vector<Token>{auto_tok} : rhs);
        } else {
            size_t span_idx = resolved_tokens.size();
            for (size_t i = 0U; i < resolved_tokens.size(); ++i) {
                if (resolved_tokens[i].kind == TokenKind::Ident &&
                    ascii_lower(resolved_tokens[i].text) == "span") {
                    span_idx = i;
                    break;
                }
            }
            if (span_idx < resolved_tokens.size()) {
                std::vector<Token> lhs(resolved_tokens.begin(),
                                       resolved_tokens.begin() + static_cast<ptrdiff_t>(span_idx));
                std::vector<Token> rhs(resolved_tokens.begin() + static_cast<ptrdiff_t>(span_idx),
                                       resolved_tokens.end());
                push_candidate(map, p_start, key, lhs.empty() ? std::vector<Token>{auto_tok} : lhs);
                push_candidate(map, p_end, key, rhs);
            } else {
                push_candidate(map, p_start, key, resolved_tokens);
                const bool is_custom_ident =
                    (resolved_tokens.size() == 1U && resolved_tokens[0].kind == TokenKind::Ident &&
                     ascii_lower(resolved_tokens[0].text) != "auto");
                push_candidate(map, p_end, key,
                               is_custom_ident ? resolved_tokens : std::vector<Token>{auto_tok});
            }
        }
        return;
    }
    if (name_lower == "grid-area") {
        std::vector<std::vector<Token>> parts(1U);
        for (const Token& tk : resolved_tokens) {
            if (tk.kind == TokenKind::Delim && tk.delim == '/') {
                parts.emplace_back();
            } else {
                parts.back().push_back(tk);
            }
        }
        auto is_custom_ident = [](const std::vector<Token>& tks) -> bool {
            size_t cnt = 0U;
            const Token* lone = nullptr;
            for (const Token& t : tks) {
                if (t.kind == TokenKind::Whitespace) continue;
                lone = &t;
                ++cnt;
            }
            return cnt == 1U && lone != nullptr && lone->kind == TokenKind::Ident &&
                   ascii_lower(lone->text) != "auto" && ascii_lower(lone->text) != "span";
        };
        if (parts.size() == 1U && is_custom_ident(parts[0])) {
            push_candidate(map, "grid-area", key, resolved_tokens);
            return;
        }
        if (parts.size() <= 4U) {
            const Token auto_tok{TokenKind::Ident, "auto", {}, 0.0, false, false, '\0'};
            const std::vector<Token> r_start =
                parts[0].empty() ? std::vector<Token>{auto_tok} : parts[0];
            const std::vector<Token> c_start =
                (parts.size() >= 2U && !parts[1].empty())
                    ? parts[1]
                    : (is_custom_ident(r_start) ? r_start : std::vector<Token>{auto_tok});
            const std::vector<Token> r_end =
                (parts.size() >= 3U && !parts[2].empty())
                    ? parts[2]
                    : (is_custom_ident(r_start) ? r_start : std::vector<Token>{auto_tok});
            std::vector<Token> c_end{auto_tok};
            if (parts.size() >= 4U && !parts[3].empty()) {
                c_end = parts[3];
            } else if (parts.size() >= 2U && is_custom_ident(c_start)) {
                c_end = c_start;
            } else if (parts.size() == 1U && is_custom_ident(r_start)) {
                c_end = r_start;
            }
            push_candidate(map, "grid-row-start", key, r_start);
            push_candidate(map, "grid-column-start", key, c_start);
            push_candidate(map, "grid-row-end", key, r_end);
            push_candidate(map, "grid-column-end", key, c_end);
        }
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
            std::vector<Token> raw_r(resolved_tokens.begin(),
                                     resolved_tokens.begin() + static_cast<ptrdiff_t>(slash));
            std::vector<Token> c_toks(resolved_tokens.begin() + static_cast<ptrdiff_t>(slash + 1U),
                                      resolved_tokens.end());
            std::vector<Token> areas_toks;
            std::vector<Token> r_toks;
            for (const Token& tk : raw_r) {
                if (tk.kind == TokenKind::String) areas_toks.push_back(tk);
                else r_toks.push_back(tk);
            }
            if (!areas_toks.empty()) {
                push_candidate(map, "grid-template-areas", key, areas_toks);
            }
            bool any_track_tok = false;
            for (const Token& tk : r_toks) {
                if (tk.kind != TokenKind::Whitespace && tk.kind != TokenKind::Eof) {
                    any_track_tok = true;
                    break;
                }
            }
            if (any_track_tok) push_candidate(map, "grid-template-rows", key, r_toks);
            push_candidate(map, "grid-template-columns", key, c_toks);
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

const CandidateDecl* select_winning_candidate(std::vector<CandidateDecl>& cands) {
    if (cands.empty()) return nullptr;
    std::sort(cands.begin(), cands.end(), [](const CandidateDecl& a, const CandidateDecl& b) {
        return compare_cascade_key(a.key, b.key) > 0;
    });

    size_t idx = 0U;
    while (idx < cands.size()) {
        if (cands[idx].tokens.size() == 1U && cands[idx].tokens[0].kind == TokenKind::Ident) {
            const std::string kw = ascii_lower(cands[idx].tokens[0].text);
            if (kw == "revert-rule") {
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
    if (tokens.size() == 1U && tokens[0].kind == TokenKind::Number && tokens[0].number_is_int) {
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

bool parse_display_kw(std::string_view kw, GravityCssDisplay& out) noexcept {
    if (kw == "none") { out = GRAVITY_DISPLAY_NONE; return true; }
    if (kw == "block") { out = GRAVITY_DISPLAY_BLOCK; return true; }
    if (kw == "flow-root") { out = GRAVITY_DISPLAY_FLOW_ROOT; return true; }
    if (kw == "inline") { out = GRAVITY_DISPLAY_INLINE; return true; }
    if (kw == "inline-block") { out = GRAVITY_DISPLAY_INLINE_BLOCK; return true; }
    if (kw == "flex" || kw == "-webkit-box") { out = GRAVITY_DISPLAY_FLEX; return true; }
    if (kw == "inline-flex" || kw == "-webkit-inline-box") { out = GRAVITY_DISPLAY_INLINE_FLEX; return true; }
    if (kw == "grid" || kw == "grid-lanes") { out = GRAVITY_DISPLAY_GRID; return true; }
    if (kw == "inline-grid" || kw == "inline-grid-lanes") { out = GRAVITY_DISPLAY_INLINE_GRID; return true; }
    if (kw == "list-item") { out = GRAVITY_DISPLAY_LIST_ITEM; return true; }
    if (kw == "table") { out = GRAVITY_DISPLAY_TABLE; return true; }
    if (kw == "inline-table") { out = GRAVITY_DISPLAY_INLINE_TABLE; return true; }
    if (kw == "table-row") { out = GRAVITY_DISPLAY_TABLE_ROW; return true; }
    if (kw == "table-cell") { out = GRAVITY_DISPLAY_TABLE_CELL; return true; }
    if (kw == "table-header-group") { out = GRAVITY_DISPLAY_TABLE_HEADER_GROUP; return true; }
    if (kw == "table-row-group") { out = GRAVITY_DISPLAY_TABLE_ROW_GROUP; return true; }
    if (kw == "table-footer-group") { out = GRAVITY_DISPLAY_TABLE_FOOTER_GROUP; return true; }
    if (kw == "table-caption") { out = GRAVITY_DISPLAY_TABLE_CAPTION; return true; }
    if (kw == "table-column") { out = GRAVITY_DISPLAY_TABLE_COLUMN; return true; }
    if (kw == "table-column-group") { out = GRAVITY_DISPLAY_TABLE_COLUMN_GROUP; return true; }
    if (kw == "contents") { out = GRAVITY_DISPLAY_CONTENTS; return true; }
    return false;
}

bool parse_display_tokens(const std::vector<Token>& tokens,
                          GravityCssDisplay& out,
                          bool& out_grid_lanes,
                          bool& out_legacy_box) noexcept {
    out_grid_lanes = false;
    out_legacy_box = false;
    std::vector<std::string> kws;
    for (const Token& t : tokens) {
        if (t.kind == TokenKind::Ident) kws.push_back(ascii_lower(t.text));
        else if (t.kind != TokenKind::Whitespace && t.kind != TokenKind::Eof) return false;
    }
    if (kws.size() == 1U) {
        const std::string& kw = kws[0];
        if (!parse_display_kw(kw, out)) return false;
        out_grid_lanes = (kw == "grid-lanes" || kw == "inline-grid-lanes");
        out_legacy_box = (kw == "-webkit-box" || kw == "-webkit-inline-box");
        return true;
    }
    if (kws.size() == 2U) {
        bool has_inline = false;
        bool has_block = false;
        std::string inner;
        for (const std::string& w : kws) {
            if (w == "inline") {
                if (has_inline || has_block) return false;
                has_inline = true;
            } else if (w == "block") {
                if (has_inline || has_block) return false;
                has_block = true;
            } else if (inner.empty()) {
                inner = w;
            } else {
                return false;
            }
        }
        if ((!has_inline && !has_block) || inner.empty()) return false;
        if (inner == "flow") { out = has_inline ? GRAVITY_DISPLAY_INLINE : GRAVITY_DISPLAY_BLOCK; return true; }
        if (inner == "flow-root") { out = has_inline ? GRAVITY_DISPLAY_INLINE_BLOCK : GRAVITY_DISPLAY_FLOW_ROOT; return true; }
        if (inner == "flex") { out = has_inline ? GRAVITY_DISPLAY_INLINE_FLEX : GRAVITY_DISPLAY_FLEX; return true; }
        if (inner == "table") { out = has_inline ? GRAVITY_DISPLAY_INLINE_TABLE : GRAVITY_DISPLAY_TABLE; return true; }
        if (inner == "grid" || inner == "grid-lanes") {
            out = has_inline ? GRAVITY_DISPLAY_INLINE_GRID : GRAVITY_DISPLAY_GRID;
            out_grid_lanes = (inner == "grid-lanes");
            return true;
        }
    }
    return false;
}

GravityCssAlign parse_align_kw(std::string_view kw, GravityCssAlign fallback) noexcept {
    if (kw == "stretch" || kw == "normal") return GRAVITY_ALIGN_STRETCH;
    if (kw == "flex-start" || kw == "flow-start" || kw == "start" || kw == "self-start" || kw == "left") {
        return GRAVITY_ALIGN_FLEX_START;
    }
    if (kw == "flex-end" || kw == "flow-end" || kw == "end" || kw == "self-end" || kw == "right") {
        return GRAVITY_ALIGN_FLEX_END;
    }
    if (kw == "center") return GRAVITY_ALIGN_CENTER;
    if (kw == "space-between") return GRAVITY_ALIGN_SPACE_BETWEEN;
    if (kw == "space-around") return GRAVITY_ALIGN_SPACE_AROUND;
    if (kw == "space-evenly") return GRAVITY_ALIGN_SPACE_EVENLY;
    if (kw == "baseline") return GRAVITY_ALIGN_BASELINE;
    return fallback;
}

bool parse_align_value(const std::vector<Token>& tokens,
                       GravityCssAlign fallback,
                       bool allow_left_right,
                       GravityCssAlign& out_align,
                       uint8_t& out_flags) noexcept {
    out_align = fallback;
    out_flags = GRAVITY_ALIGN_FLAG_NONE;
    std::vector<std::string> idents;
    for (const Token& t : tokens) {
        if (t.kind == TokenKind::Ident) {
            idents.push_back(ascii_lower(t.text));
        }
    }
    if (idents.empty()) return false;
    if (idents.size() >= 2U && idents[1] == "baseline") {
        out_align = GRAVITY_ALIGN_BASELINE;
        if (idents[0] == "last") out_flags |= GRAVITY_ALIGN_FLAG_LAST_BASELINE;
        return true;
    }
    size_t idx = 0U;
    if ((idents[0] == "safe" || idents[0] == "unsafe") && idents.size() >= 2U) {
        if (idents[0] == "safe") out_flags |= GRAVITY_ALIGN_FLAG_SAFE;
        idx = 1U;
    }
    const std::string& kw = idents[idx];
    if (kw == "normal") {
        out_align = GRAVITY_ALIGN_STRETCH;
        out_flags |= GRAVITY_ALIGN_FLAG_NORMAL;
        return true;
    }
    if (kw == "stretch") {
        out_align = GRAVITY_ALIGN_STRETCH;
        return true;
    }
    if (kw == "self-start") {
        out_align = GRAVITY_ALIGN_FLEX_START;
        out_flags |= GRAVITY_ALIGN_FLAG_SELF_DIR;
        return true;
    }
    if (kw == "self-end") {
        out_align = GRAVITY_ALIGN_FLEX_END;
        out_flags |= GRAVITY_ALIGN_FLAG_SELF_DIR;
        return true;
    }
    if (kw == "left") {
        if (!allow_left_right) return false;
        out_align = GRAVITY_ALIGN_FLEX_START;
        out_flags |= GRAVITY_ALIGN_FLAG_PHYSICAL_LR;
        return true;
    }
    if (kw == "right") {
        if (!allow_left_right) return false;
        out_align = GRAVITY_ALIGN_FLEX_END;
        out_flags |= GRAVITY_ALIGN_FLAG_PHYSICAL_LR;
        return true;
    }
    if (kw == "start") {
        out_align = GRAVITY_ALIGN_FLEX_START;
        out_flags |= GRAVITY_ALIGN_FLAG_LOGICAL_START_END;
        return true;
    }
    if (kw == "end") {
        out_align = GRAVITY_ALIGN_FLEX_END;
        out_flags |= GRAVITY_ALIGN_FLAG_LOGICAL_START_END;
        return true;
    }
    if (kw == "flex-start" || kw == "flow-start" || kw == "flex-end" || kw == "flow-end" ||
        kw == "center" || kw == "space-between" || kw == "space-around" ||
        kw == "space-evenly" || kw == "baseline") {
        out_align = parse_align_kw(kw, fallback);
        return true;
    }
    return false;
}

struct GridAreaRect {
    int32_t row_start = 0;
    int32_t row_end = 0;
    int32_t col_start = 0;
    int32_t col_end = 0;
};
using GridAreaMap = std::unordered_map<std::string, GridAreaRect>;

struct ParsedPlacementSide {
    int32_t num = 0;
    bool is_span = false;
    bool is_auto = false;
    bool has_explicit_num = false;
    std::string ident;
};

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

void parse_grid_line_side_tokens(const std::vector<Token>& toks,
                                 size_t lo,
                                 size_t hi,
                                 ParsedPlacementSide& out,
                                 const GravityCssCalcContext* calc_ctx = nullptr) {
    out = ParsedPlacementSide{};
    bool saw_span = false;
    bool saw_num = false;
    int32_t num_val = 0;
    std::string ident_val;
    bool saw_auto = false;
    for (size_t k = lo; k < hi; ++k) {
        if (toks[k].kind == TokenKind::Whitespace) continue;
        if (toks[k].kind == TokenKind::Ident) {
            const std::string lw = ascii_lower(toks[k].text);
            if (lw == "span") {
                saw_span = true;
            } else if (lw == "auto") {
                saw_auto = true;
            } else {
                ident_val = toks[k].text;
            }
        } else if (toks[k].kind == TokenKind::Number) {
            num_val = static_cast<int32_t>(std::lround(toks[k].number_value));
            saw_num = true;
        } else if (toks[k].kind == TokenKind::Function &&
                   is_css_math_function_name(ascii_lower(toks[k].text))) {
            size_t depth = 1U;
            size_t cp = k + 1U;
            while (cp < hi && depth > 0U) {
                if (toks[cp].kind == TokenKind::Function || toks[cp].kind == TokenKind::LeftParen) {
                    ++depth;
                } else if (toks[cp].kind == TokenKind::RightParen) {
                    --depth;
                    if (depth == 0U) break;
                }
                ++cp;
            }
            if (cp < hi && depth == 0U) {
                GravityCssCalcContext cctx{};
                if (calc_ctx != nullptr) {
                    cctx = *calc_ctx;
                } else {
                    cctx.viewport_width_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_WIDTH);
                    cctx.viewport_height_px = static_cast<float>(GRAVITY_DEFAULT_VIEWPORT_HEIGHT);
                    cctx.root_font_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
                    cctx.font_px = cctx.root_font_px;
                }
                const std::vector<Token> sub_toks(toks.begin() + static_cast<ptrdiff_t>(k),
                                                  toks.begin() + static_cast<ptrdiff_t>(cp + 1U));
                double dv = 0.0;
                if (parse_scalar_number_ex(sub_toks, cctx, false, dv) && std::isfinite(dv)) {
                    num_val = static_cast<int32_t>(std::lround(dv));
                    saw_num = true;
                }
                k = cp;
            }
        }
    }
    if (saw_auto && !saw_span && !saw_num && ident_val.empty()) {
        out.is_auto = true;
        return;
    }
    out.is_span = saw_span;
    out.has_explicit_num = saw_num;
    out.ident = std::move(ident_val);
    if (saw_span) {
        out.num = saw_num ? std::max(1, num_val) : 1;
    } else if (!out.ident.empty()) {
        out.num = saw_num ? (num_val == 0 ? 1 : num_val) : 1;
    } else {
        out.num = saw_num ? num_val : 0;
        if (!saw_num) out.is_auto = true;
    }
}

void parse_grid_line_pair_ex(const std::vector<Token>& tokens,
                             int32_t& out_start,
                             int32_t& out_end,
                             bool& out_end_is_span,
                             ParsedPlacementSide* out_start_spec = nullptr,
                             ParsedPlacementSide* out_end_spec = nullptr,
                             const GravityCssCalcContext* calc_ctx = nullptr) {
    /* Handles: `<int>`, `<ident>`, `<ident> <int>`, `span <int|ident>`, `... / ...` */
    out_end_is_span = false;
    size_t slash = tokens.size();
    for (size_t i = 0U; i < tokens.size(); ++i) {
        if (tokens[i].kind == TokenKind::Delim && tokens[i].delim == '/') {
            slash = i;
            break;
        }
    }
    ParsedPlacementSide s_spec{};
    ParsedPlacementSide e_spec{};
    e_spec.is_auto = true;
    parse_grid_line_side_tokens(tokens, 0U, slash, s_spec, calc_ctx);
    if (slash < tokens.size()) {
        parse_grid_line_side_tokens(tokens, slash + 1U, tokens.size(), e_spec, calc_ctx);
    } else if (s_spec.is_span) {
        /* Single `span ...` without `/` maps start=auto, end=span */
        e_spec = s_spec;
        s_spec = ParsedPlacementSide{};
        s_spec.is_auto = true;
    } else if (!e_spec.is_span && !s_spec.ident.empty()) {
        /* CSS Grid §8.4: `grid-column: <custom-ident>` sets end to `<custom-ident>` too */
        e_spec = s_spec;
    }
    if (s_spec.ident.empty() && !s_spec.is_auto && !s_spec.is_span) {
        out_start = s_spec.num;
    }
    if (e_spec.is_span && e_spec.ident.empty()) {
        out_end = -std::max(1, e_spec.num);
        out_end_is_span = true;
    } else if (e_spec.ident.empty() && !e_spec.is_auto) {
        out_end = e_spec.num;
        out_end_is_span = false;
    }
    if (out_start_spec != nullptr) *out_start_spec = std::move(s_spec);
    if (out_end_spec != nullptr) *out_end_spec = std::move(e_spec);
}

void parse_grid_template_areas(const std::vector<Token>& tokens,
                               GridAreaMap& out_areas,
                               size_t* out_cols = nullptr,
                               size_t* out_rows = nullptr,
                               std::string* out_canon_css = nullptr) {
    out_areas.clear();
    if (out_cols != nullptr) *out_cols = 0U;
    if (out_rows != nullptr) *out_rows = 0U;
    if (out_canon_css != nullptr) out_canon_css->clear();
    std::unordered_map<std::string, int32_t> cell_counts;
    int32_t row = 1;
    int32_t expected_cols = -1;
    std::string canon_all;
    auto is_area_ws = [](unsigned char ch) noexcept {
        return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f';
    };
    auto is_area_name_ch = [](unsigned char ch) noexcept {
        return (ch >= 0x80U) || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
               (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
    };
    for (const Token& t : tokens) {
        if (t.kind == TokenKind::Whitespace) continue;
        if (t.kind != TokenKind::String || t.text.empty()) {
            out_areas.clear();
            return;
        }
        int32_t col = 1;
        std::string row_str;
        size_t i = 0U;
        while (i < t.text.size()) {
            while (i < t.text.size() && is_area_ws(static_cast<unsigned char>(t.text[i]))) ++i;
            if (i >= t.text.size()) break;
            if (t.text[i] == '.') {
                while (i < t.text.size() && t.text[i] == '.') ++i;
                if (!row_str.empty()) row_str.push_back(' ');
                row_str.push_back('.');
                ++col;
            } else if (is_area_name_ch(static_cast<unsigned char>(t.text[i]))) {
                const size_t s = i;
                while (i < t.text.size() && is_area_name_ch(static_cast<unsigned char>(t.text[i]))) ++i;
                const std::string cell = t.text.substr(s, i - s);
                auto it = out_areas.find(cell);
                if (it == out_areas.end()) {
                    out_areas[cell] = GridAreaRect{row, row + 1, col, col + 1};
                } else {
                    it->second.row_start = std::min(it->second.row_start, row);
                    it->second.row_end = std::max(it->second.row_end, row + 1);
                    it->second.col_start = std::min(it->second.col_start, col);
                    it->second.col_end = std::max(it->second.col_end, col + 1);
                }
                ++cell_counts[cell];
                if (!row_str.empty()) row_str.push_back(' ');
                row_str.append(cell);
                ++col;
            } else {
                out_areas.clear();
                return;
            }
        }
        const int32_t row_cols = col - 1;
        if (row_cols <= 0 || (expected_cols >= 0 && row_cols != expected_cols)) {
            out_areas.clear();
            return;
        }
        expected_cols = row_cols;
        if (out_canon_css != nullptr) {
            if (!canon_all.empty()) canon_all.push_back(' ');
            canon_all.push_back('"');
            canon_all.append(row_str);
            canon_all.push_back('"');
        }
        ++row;
    }
    if (expected_cols <= 0 || row <= 1) {
        out_areas.clear();
        return;
    }
    for (const auto& [name, rect] : out_areas) {
        const int64_t expected_cells =
            static_cast<int64_t>(rect.row_end - rect.row_start) *
            static_cast<int64_t>(rect.col_end - rect.col_start);
        if (static_cast<int64_t>(cell_counts[name]) != expected_cells) {
            out_areas.clear();
            return;
        }
    }
    if (out_cols != nullptr) *out_cols = static_cast<size_t>(expected_cols);
    if (out_rows != nullptr) *out_rows = static_cast<size_t>(row - 1);
    if (out_canon_css != nullptr) *out_canon_css = std::move(canon_all);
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
    const KeyframeRule* matched = nullptr;
    size_t matched_si = 0U;
    for (size_t si = 0U; si < sheets.size(); ++si) {
        const GravityCssStylesheet* sh = sheets[si];
        if (sh == nullptr) continue;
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
                               const GravityCssResolveOptions& opts,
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
                               uint32_t pre_sib_cnt = 0U) {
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

    const float fallback_root_font =
        opts.root_font_px > 0.0F ? opts.root_font_px
                                 : static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
    const float incoming_root_font =
        resolved_root_font_px > 0.0F ? resolved_root_font_px : fallback_root_font;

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

    uint32_t sib_idx = 1U;
    uint32_t sib_cnt = 1U;
    if (pre_sib_cnt > 0U) {
        sib_idx = pre_sib_idx;
        sib_cnt = pre_sib_cnt;
    } else {
        compute_elem_sibling_pos(doc, node, sib_idx, sib_cnt);
    }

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
                                      incoming_root_font, parent_style.font_size_px,
                                      parent_style.font_size_px, wm_is_vert_flag, upright_flag,
                                      sib_idx, sib_cnt};
            bool parsed_fs = false;
            if (it != prop_map.end()) {
                for (const CandidateDecl& cand : it->second) {
                    const int cm = eval_keyword("font-size", true, &cand);
                    if (cm == 1) {
                        style.font_size_px = parent_style.font_size_px;
                        parsed_fs = true;
                        break;
                    }
                    if (cm == 2) {
                        style.font_size_px = initial_style.font_size_px;
                        parsed_fs = true;
                        break;
                    }
                    GravityCssLength len{};
                    if (parse_length_from_tokens(cand.tokens, ctx, false, len) && len.value >= 0.0F) {
                        if (len.unit == GRAVITY_LEN_PERCENT) {
                            style.font_size_px = parent_style.font_size_px * len.value / 100.0F;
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
                style.font_size_px = parent_style.font_size_px;
            }
        }
        if (style.font_size_px < 0.0F) {
            style.font_size_px = static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX);
        }
    }

    const float elem_root_font = is_root_element ? style.font_size_px : incoming_root_font;
    float elem_cq_w = 0.0F;
    float elem_cq_h = 0.0F;
    if (doc != nullptr && node != GRAVITY_NODE_INVALID && out_tree != nullptr) {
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
                    elem_cq_h = csit->second.height_px;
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
    constexpr float kCssComputedInfClamp = 1.0e7F;
    const GravityCssCalcContext elem_ctx{
        opts.viewport_width_px, opts.viewport_height_px, elem_root_font, style.font_size_px, -1.0F,
        wm_is_vert_flag, upright_flag, sib_idx, sib_cnt, elem_cq_w, elem_cq_h};
    GravityStyleTree::ExtraCssValues parent_extra_vals{};
    if (out_tree != nullptr && doc != nullptr && node != GRAVITY_NODE_INVALID) {
        const GravityNodeId fp = gravity_dom_flat_parent(doc, node);
        if (fp != GRAVITY_NODE_INVALID) {
            if (const auto peit = out_tree->extra_css_values.find(fp);
                peit != out_tree->extra_css_values.end()) {
                parent_extra_vals = peit->second;
            }
        }
    }
    GravityStyleTree::ExtraCssValues extra_vals{};
    extra_vals.has_tab_size = parent_extra_vals.has_tab_size;
    extra_vals.tab_size_is_len = parent_extra_vals.tab_size_is_len;
    extra_vals.tab_size_val = parent_extra_vals.tab_size_val;
    extra_vals.has_letter_spacing = parent_extra_vals.has_letter_spacing;
    extra_vals.letter_spacing_len = parent_extra_vals.letter_spacing_len;
    extra_vals.has_word_spacing = parent_extra_vals.has_word_spacing;
    extra_vals.orphans = parent_extra_vals.orphans;
    extra_vals.widows = parent_extra_vals.widows;
    extra_vals.has_image_resolution = parent_extra_vals.has_image_resolution;
    extra_vals.image_resolution_dppx = parent_extra_vals.image_resolution_dppx;
    auto clamp_css_float = [kCssComputedInfClamp](float v, bool clamp_nonneg) noexcept -> float {
        if (std::isnan(v)) return 0.0F;
        if (std::isinf(v)) return (v > 0.0F) ? kCssComputedInfClamp : (clamp_nonneg ? 0.0F : -kCssComputedInfClamp);
        return (clamp_nonneg && v < 0.0F) ? 0.0F : v;
    };
    auto ctx_for_cand = [&](const CandidateDecl* cd) noexcept -> GravityCssCalcContext {
        GravityCssCalcContext c = elem_ctx;
        if (cd != nullptr && cd->key.from_part_rule) {
            c.sibling_index = 1U;
            c.sibling_count = 1U;
        }
        return c;
    };
    auto parse_float_ctx = [&](const std::vector<Token>& tokens, float& out,
                               const GravityCssCalcContext* custom_ctx = nullptr) -> bool {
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
    };
    auto parse_int_ctx = [&](const std::vector<Token>& tokens, int32_t& out,
                             const GravityCssCalcContext* custom_ctx = nullptr) -> bool {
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
    };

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
            const GravityCssCalcContext cand_ctx = ctx_for_cand(w);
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
                if (evaluate_angle_calc_deg(parts[1], 0U, parts[1].size(), elem_ctx, deg) &&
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
    const std::string resolved_fam_lower = ascii_lower(ext.font_family);
    const bool is_ahem_font = (resolved_fam_lower.find("ahem") != std::string::npos);
    float default_ch_ratio =
        is_ahem_font ? (static_cast<float>(GRAVITY_AHEM_ADVANCE_NUM) /
                        static_cast<float>(GRAVITY_AHEM_ADVANCE_DEN))
                     : (static_cast<float>(GRAVITY_LAYOUT_GLYPH_ADVANCE_NUM) /
                        static_cast<float>(GRAVITY_LAYOUT_GLYPH_ADVANCE_DEN));
    bool is_unloaded_webfont = false;
    if (!is_ahem_font && out_tree != nullptr && !resolved_fam_lower.empty()) {
        for (const auto& ff : out_tree->font_faces) {
            if (ff.has_src && ascii_lower(ff.font_family) == resolved_fam_lower) {
                is_unloaded_webfont = true;
                break;
            }
        }
    }
    if (is_unloaded_webfont) {
        default_ch_ratio = static_cast<float>(GRAVITY_CSS_CH_FALLBACK_RATIO_NUM) /
                           static_cast<float>(GRAVITY_CSS_CH_FALLBACK_RATIO_DEN);
    } else if (!is_ahem_font && opts.measure_ch_px != nullptr && style.font_size_px > 0.0F) {
        const float ch_w = opts.measure_ch_px(style.font_size_px, style.font_weight,
                                              ext.font_family, opts.measure_ch_user_ctx);
        if (ch_w > 0.0F) default_ch_ratio = ch_w / style.font_size_px;
    }
    CssFontMetricHint font_metric_hint{
        default_ch_ratio,
        is_ahem_font ? (static_cast<float>(GRAVITY_AHEM_ASCENT_NUM) /
                        static_cast<float>(GRAVITY_AHEM_ASCENT_DEN))
                     : (static_cast<float>(GRAVITY_CSS_EX_HEIGHT_RATIO_NUM) /
                        static_cast<float>(GRAVITY_CSS_EX_HEIGHT_RATIO_DEN)),
        1.0F,
        is_ahem_font ? (static_cast<float>(GRAVITY_AHEM_ASCENT_NUM) /
                        static_cast<float>(GRAVITY_AHEM_ASCENT_DEN))
                     : (static_cast<float>(GRAVITY_CSS_CAP_HEIGHT_RATIO_NUM) /
                        static_cast<float>(GRAVITY_CSS_CAP_HEIGHT_RATIO_DEN)),
        0.0F,
        resolved_root_lh_px};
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
        const float normal_lh =
            is_ahem_font
                ? (style.font_size_px *
                   static_cast<float>(GRAVITY_AHEM_ASCENT_NUM + GRAVITY_AHEM_DESCENT_NUM) /
                   static_cast<float>(GRAVITY_AHEM_ASCENT_DEN))
                : (style.font_size_px * static_cast<float>(GRAVITY_CSS_LINE_HEIGHT_SCALE_NUM) /
                   static_cast<float>(GRAVITY_CSS_LINE_HEIGHT_SCALE_DEN));
        if (mode == 1) {
            if (w == nullptr && parent_ext.line_height_number > 0.0F) {
                ext.line_height_number = parent_ext.line_height_number;
                style.line_height_px = ext.line_height_number * style.font_size_px;
            } else {
                const float parent_normal_lh =
                    parent_style.font_size_px * static_cast<float>(GRAVITY_CSS_LINE_HEIGHT_SCALE_NUM) /
                    static_cast<float>(GRAVITY_CSS_LINE_HEIGHT_SCALE_DEN);
                const bool explicit_inherit = (w != nullptr);
                if (explicit_inherit && parent_ext.line_height_number > 0.0F) {
                    ext.line_height_number = parent_ext.line_height_number;
                    style.line_height_px = ext.line_height_number * style.font_size_px;
                } else if (explicit_inherit ||
                           std::fabs(parent_style.line_height_px - parent_normal_lh) > 0.01F) {
                    style.line_height_px = parent_style.line_height_px;
                } else {
                    style.line_height_px = normal_lh;
                }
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
            } else if (is_calc_lh && parse_float_ctx(w->tokens, mult) &&
                       (!std::isfinite(mult) || mult >= 0.0F || is_calc_lh)) {
                ext.line_height_number = clamp_css_float(mult, true);
                style.line_height_px = ext.line_height_number * style.font_size_px;
            } else if (parse_length_from_tokens(w->tokens, elem_ctx, false, len, &font_metric_hint) &&
                       (len.value >= 0.0F || !std::isfinite(len.value) || is_calc_lh)) {
                ext.line_height_number = -1.0F;
                if (len.unit == GRAVITY_LEN_PERCENT) {
                    const float p = clamp_css_float(len.value, true);
                    style.line_height_px = style.font_size_px * p / 100.0F;
                } else {
                    style.line_height_px = clamp_css_float(len.value, true);
                }
            } else if (parent_ext.line_height_number > 0.0F) {
                ext.line_height_number = parent_ext.line_height_number;
                style.line_height_px = ext.line_height_number * style.font_size_px;
            } else {
                ext.line_height_number = -1.0F;
                style.line_height_px = parent_style.line_height_px;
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
    if (auto it = prop_map.find("caption-side"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("caption-side", true, w);
        if (mode == 1) ext.caption_side_bottom = parent_ext.caption_side_bottom;
        else if (mode == 2) ext.caption_side_bottom = initial_ext.caption_side_bottom;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "bottom" || kw == "block-end") ext.caption_side_bottom = true;
            else if (kw == "top" || kw == "block-start") ext.caption_side_bottom = false;
        }
    } else {
        ext.caption_side_bottom = parent_ext.caption_side_bottom;
    }
    if (auto it = prop_map.find("empty-cells"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("empty-cells", true, w);
        if (mode == 1) ext.empty_cells_hide = parent_ext.empty_cells_hide;
        else if (mode == 2) ext.empty_cells_hide = initial_ext.empty_cells_hide;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "hide") ext.empty_cells_hide = true;
            else if (kw == "show") ext.empty_cells_hide = false;
            else ext.empty_cells_hide = parent_ext.empty_cells_hide;
        }
    } else {
        ext.empty_cells_hide = parent_ext.empty_cells_hide;
    }
    if (auto it = prop_map.find("vertical-align"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("vertical-align", false, w);
        if (mode == 1) ext.vertical_align = parent_ext.vertical_align;
        else if (mode == 2) ext.vertical_align = 0U;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "top" || kw == "text-top") ext.vertical_align = 1U;
            else if (kw == "middle") ext.vertical_align = 2U;
            else if (kw == "bottom" || kw == "text-bottom") ext.vertical_align = 3U;
            else ext.vertical_align = 0U;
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
    {
        auto it = prop_map.find("interpolate-size");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("interpolate-size", true, w);
        if (mode == 1) ext.interpolate_size = parent_ext.interpolate_size;
        else if (mode == 2) ext.interpolate_size = initial_ext.interpolate_size;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "allow-keywords") ext.interpolate_size = GRAVITY_INTERPOLATE_SIZE_ALLOW_KEYWORDS;
            else if (kw == "numeric-only") ext.interpolate_size = GRAVITY_INTERPOLATE_SIZE_NUMERIC_ONLY;
            else ext.interpolate_size = parent_ext.interpolate_size;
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

    /* 3. Non-inherited scalar, box, flex, grid properties */
    auto apply_len = [&](const std::string& prop, bool allow_auto,
                         GravityCssLength& dst, GravityCssLength init_val,
                         GravityCssLength parent_val,
                         bool* out_explicit_non_auto = nullptr,
                         GravityCssAnchorSpec* out_anchor = nullptr,
                         bool is_anchor_size = false) {
        if (out_explicit_non_auto != nullptr) *out_explicit_non_auto = false;
        if (out_anchor != nullptr) *out_anchor = GravityCssAnchorSpec{};
        auto it = prop_map.find(prop);
        if (it == prop_map.end() || it->second.empty()) {
            dst = init_val;
            return;
        }
        (void)select_winning_candidate(it->second);
        for (const CandidateDecl& cand : it->second) {
            const int mode = eval_keyword(prop, false, &cand);
            if (mode == 1) {
                dst = parent_val;
                return;
            }
            if (mode == 2) {
                dst = init_val;
                return;
            }
            if (out_anchor != nullptr) {
                GravityCssAnchorSpec aspec{};
                GravityCssLength fb_len{};
                bool has_fb = false;
                if (parse_anchor_function_tokens(cand.tokens, elem_ctx, is_anchor_size, aspec, fb_len,
                                                 has_fb)) {
                    *out_anchor = aspec;
                    dst = has_fb ? fb_len : init_val;
                    return;
                }
            }
            auto calc_size_slot_for_prop = [](std::string_view pname) noexcept -> int {
                if (pname == "width") return GRAVITY_CALCSIZE_SLOT_WIDTH;
                if (pname == "height") return GRAVITY_CALCSIZE_SLOT_HEIGHT;
                if (pname == "min-width") return GRAVITY_CALCSIZE_SLOT_MIN_WIDTH;
                if (pname == "max-width") return GRAVITY_CALCSIZE_SLOT_MAX_WIDTH;
                if (pname == "min-height") return GRAVITY_CALCSIZE_SLOT_MIN_HEIGHT;
                if (pname == "max-height") return GRAVITY_CALCSIZE_SLOT_MAX_HEIGHT;
                if (pname == "flex-basis") return GRAVITY_CALCSIZE_SLOT_FLEX_BASIS;
                return -1;
            };
            const GravityCssCalcContext cand_ctx = ctx_for_cand(&cand);
            const int cs_slot = calc_size_slot_for_prop(prop);
            if (cs_slot >= 0 && !cand.tokens.empty() &&
                cand.tokens[0].kind == TokenKind::Function &&
                ascii_lower(cand.tokens[0].text) == "calc-size") {
                bool is_any = false;
                GravityCssLength cs_basis{};
                std::vector<Token> cs_expr;
                std::vector<CalcSizeStep> cs_steps;
                const bool allow_content = (prop == "flex-basis");
                const bool allow_auto_kw = (prop != "max-width" && prop != "max-height");
                if (extract_calc_size_parts(cand.tokens, cand_ctx, is_any, cs_basis, cs_expr,
                                            allow_content, allow_auto_kw, &cs_steps)) {
                    const bool is_single_any = (is_any && cs_steps.size() <= 1U);
                    if (is_single_any) {
                        double px = 0.0;
                        bool has_def_pct = false;
                        if (evaluate_calc_size_expr(cs_expr, cand_ctx, false, 0.0, px, &has_def_pct)) {
                            if (has_def_pct && out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                                auto& slot_data = out_tree->calc_size_extras[node].slots[cs_slot];
                                slot_data.active = true;
                                slot_data.is_any = true;
                                slot_data.is_content = false;
                                slot_data.basis = cs_basis;
                                slot_data.expr_tokens = std::move(cs_expr);
                                slot_data.steps = std::move(cs_steps);
                                slot_data.calc_ctx = cand_ctx;
                                ext.calc_size_mask |= static_cast<uint8_t>(1U << cs_slot);
                                dst = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                            } else {
                                dst = GravityCssLength{GRAVITY_LEN_PX,
                                                       static_cast<float>(std::max(0.0, px)), 0.0F};
                            }
                            if (out_explicit_non_auto != nullptr) *out_explicit_non_auto = true;
                            return;
                        }
                    } else if (out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                        auto& slot_data = out_tree->calc_size_extras[node].slots[cs_slot];
                        slot_data.active = true;
                        slot_data.is_any = is_any;
                        slot_data.is_content = (!cs_steps.empty() && cs_steps[0].is_content);
                        slot_data.basis = cs_basis;
                        slot_data.expr_tokens = std::move(cs_expr);
                        slot_data.steps = std::move(cs_steps);
                        slot_data.calc_ctx = cand_ctx;
                        ext.calc_size_mask |= static_cast<uint8_t>(1U << cs_slot);
                        if (prop == "flex-basis" && slot_data.is_content) {
                            ext.flex_basis_content = true;
                        }
                        dst = cs_basis;
                        if (out_explicit_non_auto != nullptr) *out_explicit_non_auto = true;
                        return;
                    }
                }
            }
            bool is_deferred = false;
            GravityCssLength candidate_len{};
            if (parse_length_or_deferred_calc(cand.tokens, cand_ctx, allow_auto, candidate_len,
                                              is_deferred, &font_metric_hint)) {
                const bool nonneg_prop =
                    (prop == "width" || prop == "height" || prop == "min-width" ||
                     prop == "max-width" || prop == "min-height" || prop == "max-height" ||
                     prop == "flex-basis" || prop.starts_with("padding") ||
                     prop == "row-gap" || prop == "column-gap");
                if (candidate_len.unit == GRAVITY_LEN_CALC &&
                    (!std::isfinite(candidate_len.value) || !std::isfinite(candidate_len.percent))) {
                    float resolved_px = 0.0F;
                    if (!std::isnan(candidate_len.value) && !std::isnan(candidate_len.percent)) {
                        const float sig = std::isinf(candidate_len.percent) ? candidate_len.percent
                                                                            : candidate_len.value;
                        resolved_px = (sig > 0.0F) ? kCssComputedInfClamp : -kCssComputedInfClamp;
                    }
                    if (nonneg_prop && resolved_px < 0.0F) resolved_px = 0.0F;
                    candidate_len = GravityCssLength{GRAVITY_LEN_PX, resolved_px, 0.0F};
                    is_deferred = false;
                } else if (candidate_len.unit == GRAVITY_LEN_PERCENT) {
                    candidate_len.value = clamp_css_float(candidate_len.value, nonneg_prop);
                } else if (candidate_len.unit == GRAVITY_LEN_PX) {
                    candidate_len.value = clamp_css_float(candidate_len.value, nonneg_prop);
                }
                dst = candidate_len;
                if (out_explicit_non_auto != nullptr &&
                    !is_keyword_token(cand.tokens, "auto") &&
                    !is_keyword_token(cand.tokens, "initial") &&
                    !is_keyword_token(cand.tokens, "unset")) {
                    *out_explicit_non_auto = true;
                }
                if (is_deferred && out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                    DeferredCalcEntry dce;
                    dce.tokens = cand.tokens;
                    dce.ctx = elem_ctx;
                    dce.metric_hint = font_metric_hint;
                    dce.allow_auto = allow_auto;
                    out_tree->deferred_calcs[node][prop] = std::move(dce);
                    if (prop == "width") ext.has_calc_width = true;
                    else if (prop == "height") ext.has_calc_height = true;
                }
                return;
            }
        }
        dst = init_val;
    };

    apply_len("width", true, style.width, initial_style.width, parent_style.width,
              nullptr, &ext.anchor_sizes[0], true);
    apply_len("height", true, style.height, initial_style.height, parent_style.height,
              nullptr, &ext.anchor_sizes[1], true);
    apply_len("min-width", true, style.min_width, initial_style.min_width, parent_style.min_width,
              &ext.has_explicit_min_width);
    apply_len("max-width", false, style.max_width, initial_style.max_width, parent_style.max_width);
    apply_len("min-height", true, style.min_height, initial_style.min_height, parent_style.min_height,
              &ext.has_explicit_min_height);
    apply_len("max-height", false, style.max_height, initial_style.max_height, parent_style.max_height);

    apply_len("margin-top", true, style.margin.top, initial_style.margin.top, parent_style.margin.top);
    apply_len("margin-right", true, style.margin.right, initial_style.margin.right, parent_style.margin.right);
    apply_len("margin-bottom", true, style.margin.bottom, initial_style.margin.bottom, parent_style.margin.bottom);
    apply_len("margin-left", true, style.margin.left, initial_style.margin.left, parent_style.margin.left);

    apply_len("padding-top", false, style.padding.top, initial_style.padding.top, parent_style.padding.top);
    apply_len("padding-right", false, style.padding.right, initial_style.padding.right, parent_style.padding.right);
    apply_len("padding-bottom", false, style.padding.bottom, initial_style.padding.bottom, parent_style.padding.bottom);
    apply_len("padding-left", false, style.padding.left, initial_style.padding.left, parent_style.padding.left);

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

    apply_len("top", true, style.inset.top, initial_style.inset.top, parent_style.inset.top,
              nullptr, &ext.anchor_insets[0], false);
    apply_len("right", true, style.inset.right, initial_style.inset.right, parent_style.inset.right,
              nullptr, &ext.anchor_insets[1], false);
    apply_len("bottom", true, style.inset.bottom, initial_style.inset.bottom, parent_style.inset.bottom,
              nullptr, &ext.anchor_insets[2], false);
    apply_len("left", true, style.inset.left, initial_style.inset.left, parent_style.inset.left,
              nullptr, &ext.anchor_insets[3], false);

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
        } else {
            const auto layers = split_tokens_by_comma(w->tokens);
            bool set_primary = false;
            ext.extra_bg_layer_count = 0U;
            ext.bg_layers[0].pos_x = GravityCssLength{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
            ext.bg_layers[0].pos_y = GravityCssLength{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
            ext.bg_layers[0].size_w = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
            ext.bg_layers[0].size_h = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
            ext.bg_layers[0].size_kind = GRAVITY_BG_SIZE_AUTO;
            ext.background_image_url[0] = '\0';
            for (const auto& layer_toks : layers) {
                GravityCssGradient g{};
                GravityCssGradientKind gk = GRAVITY_GRADIENT_LINEAR;
                bool rep = false;
                float cx = 50.0F, cy = 50.0F;
                if (!parse_gradient_ex_from_tokens(layer_toks, style.color, g, gk, rep, cx, cy,
                                                   &elem_ctx)) {
                    const std::string bg_url = extract_first_url_token(layer_toks);
                    if (!bg_url.empty()) {
                        if (ext.background_image_url[0] == '\0') {
                            const size_t n = std::min(bg_url.size(),
                                                      static_cast<size_t>(GRAVITY_CSS_URL_MAX - 1));
                            std::memcpy(ext.background_image_url, bg_url.data(), n);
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
                    }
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
                    l.pos_x = GravityCssLength{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                    l.pos_y = GravityCssLength{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                    l.size_w = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
                    l.size_h = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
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
    {
        auto parse_bg_pos_comp = [&](const std::vector<Token>& vt,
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
                if (parse_length_from_tokens(vt, elem_ctx, false, lv)) {
                    out_px = lv.value;
                    out_is_px = (lv.unit != GRAVITY_LEN_PERCENT);
                    out_len = lv;
                }
            }
        };
        if (auto it = prop_map.find("background-position"); it != prop_map.end()) {
            if (const CandidateDecl* w = select_winning_candidate(it->second)) {
                const auto ws = split_tokens_by_space(w->tokens);
                float px = 0.0F, py = 0.0F, px_px = 0.0F, py_px = 0.0F;
                bool x_is_px = false, y_is_px = false;
                GravityCssLength lx{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                GravityCssLength ly{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                if (!ws.empty()) parse_bg_pos_comp(ws[0], true, px, px_px, x_is_px, lx);
                if (ws.size() >= 2U) {
                    parse_bg_pos_comp(ws[1], false, py, py_px, y_is_px, ly);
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
        if (auto it = prop_map.find("background-position-x"); it != prop_map.end()) {
            if (const CandidateDecl* w = select_winning_candidate(it->second)) {
                const auto ws = split_tokens_by_space(w->tokens);
                if (!ws.empty()) {
                    float px = 0.0F, px_px = 0.0F;
                    bool x_is_px = false;
                    GravityCssLength lx{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
                    parse_bg_pos_comp(ws[0], true, px, px_px, x_is_px, lx);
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
                    parse_bg_pos_comp(ws[0], false, py, py_px, y_is_px, ly);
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
                if (parse_length_from_tokens(ws[0], elem_ctx, true, lw) && is_nonneg_bg_len(lw)) {
                    valid_size = true;
                    if (ws.size() >= 2U) {
                        if (!parse_length_from_tokens(ws[1], elem_ctx, true, lh) ||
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
            for (const Token& tk : w->tokens) {
                if (tk.kind != TokenKind::Ident) continue;
                const std::string kw = ascii_lower(tk.text);
                if (kw == "transform" || kw == "filter" || kw == "backdrop-filter" ||
                    kw == "perspective" || kw == "contain" || kw == "scale" ||
                    kw == "rotate" || kw == "translate") {
                    cb = true;
                    break;
                }
            }
            ext.will_change_cb = cb;
        }
    }
    if (auto it = prop_map.find("color-scheme"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("color-scheme", true, w);
        if (mode == 1) ext.color_scheme_flags = parent_ext.color_scheme_flags;
        else if (mode == 2) ext.color_scheme_flags = initial_ext.color_scheme_flags;
        else {
            uint8_t cf = 0U;
            for (const Token& tk : w->tokens) {
                if (tk.kind != TokenKind::Ident) continue;
                const std::string kw = ascii_lower(tk.text);
                if (kw == "normal") cf |= 1U;
                else if (kw == "light") cf |= 2U;
                else if (kw == "dark") cf |= 4U;
                else if (kw == "only") cf |= 8U;
            }
            ext.color_scheme_flags = (cf == 0U) ? 1U : cf;
        }
    } else {
        ext.color_scheme_flags = parent_ext.color_scheme_flags;
    }
    if (auto it = prop_map.find("contain"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("contain", false, w);
        if (mode == 1) ext.contain_flags = parent_ext.contain_flags;
        else if (mode == 2) ext.contain_flags = initial_ext.contain_flags;
        else {
            uint8_t flags = GRAVITY_CONTAIN_NONE;
            for (const Token& tk : w->tokens) {
                if (tk.kind != TokenKind::Ident) continue;
                const std::string kw = ascii_lower(tk.text);
                if (kw == "none") { flags = GRAVITY_CONTAIN_NONE; break; }
                if (kw == "strict") {
                    flags = static_cast<uint8_t>(GRAVITY_CONTAIN_LAYOUT | GRAVITY_CONTAIN_PAINT |
                                                 GRAVITY_CONTAIN_SIZE | GRAVITY_CONTAIN_STYLE);
                    break;
                }
                if (kw == "content") {
                    flags = static_cast<uint8_t>(GRAVITY_CONTAIN_LAYOUT | GRAVITY_CONTAIN_PAINT |
                                                 GRAVITY_CONTAIN_STYLE);
                    break;
                }
                if (kw == "layout") flags = static_cast<uint8_t>(flags | GRAVITY_CONTAIN_LAYOUT);
                else if (kw == "paint") flags = static_cast<uint8_t>(flags | GRAVITY_CONTAIN_PAINT);
                else if (kw == "size") flags = static_cast<uint8_t>(flags | GRAVITY_CONTAIN_SIZE);
                else if (kw == "style") flags = static_cast<uint8_t>(flags | GRAVITY_CONTAIN_STYLE);
                else if (kw == "inline-size") flags = static_cast<uint8_t>(flags | GRAVITY_CONTAIN_INLINE_SIZE);
            }
            ext.contain_flags = flags;
        }
    }
    if (auto it = prop_map.find("container-type"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("container-type", false, w);
        if (mode == 1) ext.container_type = parent_ext.container_type;
        else if (mode == 2) ext.container_type = initial_ext.container_type;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "inline-size") ext.container_type = GRAVITY_CONTAINER_INLINE_SIZE;
            else if (kw == "size") ext.container_type = GRAVITY_CONTAINER_SIZE;
            else if (kw == "normal") ext.container_type = GRAVITY_CONTAINER_NORMAL;
            else if (kw == "none") ext.container_type = GRAVITY_CONTAINER_NONE;
        }
    }
    if (auto it = prop_map.find("container-name"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("container-name", false, w);
        if (mode == 1) std::memcpy(ext.container_name, parent_ext.container_name, sizeof(ext.container_name));
        else if (mode == 2) ext.container_name[0] = '\0';
        else if (is_keyword_token(w->tokens, "none")) {
            ext.container_name[0] = '\0';
        } else {
            std::string joined;
            for (const Token& tk : w->tokens) {
                if (tk.kind == TokenKind::Ident) {
                    if (!joined.empty()) joined.push_back(' ');
                    joined.append(ascii_lower(tk.text));
                }
            }
            const size_t cn = std::min(joined.size(), static_cast<size_t>(GRAVITY_CSS_CONTAINER_NAME_MAX - 1));
            std::memcpy(ext.container_name, joined.data(), cn);
            ext.container_name[cn] = '\0';
        }
    }
    if (auto it = prop_map.find("column-count"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("column-count", false, w);
        if (mode == 1) ext.column_count = parent_ext.column_count;
        else if (mode == 2 || is_keyword_token(w->tokens, "auto")) ext.column_count = 0U;
        else {
            int32_t cc = 0;
            if (parse_int_val(w->tokens, cc) && cc >= 1) {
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
                len.value > 0.0F) {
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
        else if (mode == 2) ext.column_rule_width_px = 0.0F;
        else if (is_keyword_token(w->tokens, "thin")) ext.column_rule_width_px = static_cast<float>(GRAVITY_CSS_BORDER_THIN_PX);
        else if (is_keyword_token(w->tokens, "medium")) ext.column_rule_width_px = static_cast<float>(GRAVITY_CSS_BORDER_MEDIUM_PX);
        else if (is_keyword_token(w->tokens, "thick")) ext.column_rule_width_px = static_cast<float>(GRAVITY_CSS_BORDER_THICK_PX);
        else {
            GravityCssLength len{};
            if (parse_length_from_tokens(w->tokens, elem_ctx, false, len, &font_metric_hint) &&
                len.unit == GRAVITY_LEN_PX && len.value >= 0.0F) {
                ext.column_rule_width_px = len.value;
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
            if (parse_color_with_scheme(w->tokens, style.color, opts.prefers_dark_color_scheme, c)) {
                ext.column_rule_color = c;
            }
        }
    } else {
        ext.column_rule_color = style.color;
    }
    if (auto it = prop_map.find("anchor-name"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("anchor-name", false, w);
        if (mode == 1) std::memcpy(ext.anchor_name, parent_ext.anchor_name, sizeof(ext.anchor_name));
        else if (mode == 2 || is_keyword_token(w->tokens, "none")) ext.anchor_name[0] = '\0';
        else if (w->tokens.size() == 1U && w->tokens[0].kind == TokenKind::Ident &&
                 w->tokens[0].text.starts_with("--")) {
            const size_t n = std::min(w->tokens[0].text.size(),
                                      static_cast<size_t>(GRAVITY_CSS_ANCHOR_NAME_MAX - 1));
            std::memcpy(ext.anchor_name, w->tokens[0].text.data(), n);
            ext.anchor_name[n] = '\0';
        }
    }
    if (auto it = prop_map.find("position-anchor"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("position-anchor", false, w);
        if (mode == 1) std::memcpy(ext.position_anchor, parent_ext.position_anchor, sizeof(ext.position_anchor));
        else if (mode == 2 || is_keyword_token(w->tokens, "none") || is_keyword_token(w->tokens, "auto")) {
            ext.position_anchor[0] = '\0';
        } else if (w->tokens.size() == 1U && w->tokens[0].kind == TokenKind::Ident &&
                   w->tokens[0].text.starts_with("--")) {
            const size_t n = std::min(w->tokens[0].text.size(),
                                      static_cast<size_t>(GRAVITY_CSS_ANCHOR_NAME_MAX - 1));
            std::memcpy(ext.position_anchor, w->tokens[0].text.data(), n);
            ext.position_anchor[n] = '\0';
        }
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
                w->tokens, style.color, ext.mask_gradient, mk, mrep, mcx, mcy, &elem_ctx);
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
                if (pts.size() == 1U && pts[0].kind == TokenKind::Number) {
                    out_s = static_cast<float>(pts[0].number_value);
                    return true;
                }
                if (pts.size() == 1U && pts[0].kind == TokenKind::Percentage) {
                    out_s = static_cast<float>(pts[0].number_value / 100.0);
                    return true;
                }
                double dv = 0.0;
                if (parse_scalar_number_ex(pts, elem_ctx, true, dv)) {
                    out_s = static_cast<float>(dv);
                    return true;
                }
                return false;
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
    if (auto it = prop_map.find("table-layout"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("table-layout", false, w);
        if (mode == 1) style.table_layout = parent_style.table_layout;
        else if (mode == 2) style.table_layout = initial_style.table_layout;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "fixed") style.table_layout = GRAVITY_TABLE_LAYOUT_FIXED;
            else if (kw == "auto") style.table_layout = GRAVITY_TABLE_LAYOUT_AUTO;
        }
    }
    {
        auto it = prop_map.find("border-collapse");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("border-collapse", true, w);
        if (mode == 1) style.border_collapse = parent_style.border_collapse;
        else if (mode == 2) style.border_collapse = initial_style.border_collapse;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "collapse") style.border_collapse = GRAVITY_BORDER_COLLAPSE_COLLAPSE;
            else if (kw == "separate") style.border_collapse = GRAVITY_BORDER_COLLAPSE_SEPARATE;
            else style.border_collapse = parent_style.border_collapse;
        }
    }
    {
        auto it = prop_map.find("border-spacing");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
        const int mode = eval_keyword("border-spacing", true, w);
        if (mode == 1) {
            style.border_spacing_x_px = parent_style.border_spacing_x_px;
            style.border_spacing_y_px = parent_style.border_spacing_y_px;
        } else if (mode == 2) {
            style.border_spacing_x_px = initial_style.border_spacing_x_px;
            style.border_spacing_y_px = initial_style.border_spacing_y_px;
        } else {
            const auto parts = split_tokens_by_space(w->tokens);
            GravityCssLength lx{};
            GravityCssLength ly{};
            if (!parts.empty() && parse_length_from_tokens(parts[0], elem_ctx, false, lx)) {
                style.border_spacing_x_px = std::max(0.0F, lx.value);
                style.border_spacing_y_px = std::max(0.0F, lx.value);
            }
            if (parts.size() >= 2U && parse_length_from_tokens(parts[1], elem_ctx, false, ly)) {
                style.border_spacing_y_px = std::max(0.0F, ly.value);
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
                if (out_l.unit == GRAVITY_LEN_PX || out_l.unit == GRAVITY_LEN_PERCENT) {
                    out_l.value = clamp_css_float(out_l.value, false);
                } else if (out_l.unit == GRAVITY_LEN_CALC &&
                           (!std::isfinite(out_l.value) || !std::isfinite(out_l.percent))) {
                    const float sig = std::isinf(out_l.percent) ? out_l.percent : out_l.value;
                    out_l = GravityCssLength{
                        GRAVITY_LEN_PX,
                        (std::isnan(out_l.value) || std::isnan(out_l.percent))
                            ? 0.0F
                            : ((sig > 0.0F) ? kCssComputedInfClamp : -kCssComputedInfClamp),
                        0.0F};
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
    constexpr int32_t kDefaultTabSize = 8;
    constexpr int32_t kDefaultOrphansWidows = 2;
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
    bool is_legacy_webkit_box = false;
    if (auto it = prop_map.find("display"); it != prop_map.end()) {
        (void)select_winning_candidate(it->second);
        for (const CandidateDecl& cand : it->second) {
            const int mode = eval_keyword("display", false, &cand);
            if (mode == 1) { style.display = parent_style.display; break; }
            if (mode == 2) { style.display = initial_style.display; break; }
            GravityCssDisplay parsed = style.display;
            bool is_gl = false;
            bool is_lwb = false;
            if (parse_display_tokens(cand.tokens, parsed, is_gl, is_lwb)) {
                style.display = parsed;
                ext.is_grid_lanes = is_gl;
                is_legacy_webkit_box = is_lwb;
                break;
            }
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
    if (gravity_dom_is_top_layer(doc, node) &&
        (style.position == GRAVITY_POSITION_STATIC ||
         style.position == GRAVITY_POSITION_RELATIVE ||
         style.position == GRAVITY_POSITION_STICKY)) {
        style.position = GRAVITY_POSITION_ABSOLUTE;
    }
    if (in_display_none || style.display == GRAVITY_DISPLAY_NONE || !in_flex_or_grid_fc) {
        if (style.min_width.unit == GRAVITY_LEN_AUTO) {
            style.min_width = GravityCssLength{GRAVITY_LEN_PX, 0.0F, 0.0F};
        }
        if (style.min_height.unit == GRAVITY_LEN_AUTO) {
            style.min_height = GravityCssLength{GRAVITY_LEN_PX, 0.0F, 0.0F};
        }
    }
    if (auto it = prop_map.find("fit-tolerance"); it != prop_map.end()) {
        (void)select_winning_candidate(it->second);
        for (const CandidateDecl& cand : it->second) {
            const int mode = eval_keyword("fit-tolerance", false, &cand);
            if (mode == 1) {
                ext.fit_tolerance_mode = parent_ext.fit_tolerance_mode;
                ext.fit_tolerance = parent_ext.fit_tolerance;
                break;
            }
            if (mode == 2) {
                ext.fit_tolerance_mode = initial_ext.fit_tolerance_mode;
                ext.fit_tolerance = initial_ext.fit_tolerance;
                break;
            }
            const std::string kw = ident_lower(cand.tokens);
            if (kw == "normal") {
                ext.fit_tolerance_mode = 0U;
                ext.fit_tolerance = GravityCssLength{};
                break;
            }
            if (kw == "infinite") {
                ext.fit_tolerance_mode = 1U;
                ext.fit_tolerance = GravityCssLength{};
                break;
            }
            bool is_def = false;
            GravityCssLength flen{};
            if (parse_length_or_deferred_calc(cand.tokens, elem_ctx, false, flen, is_def,
                                              &font_metric_hint)) {
                if ((flen.unit == GRAVITY_LEN_PX || flen.unit == GRAVITY_LEN_PERCENT) &&
                    flen.value < 0.0F) {
                    flen.value = 0.0F;
                }
                ext.fit_tolerance_mode = 2U;
                ext.fit_tolerance = flen;
                break;
            }
        }
    }
    {
        const bool parent_is_flex_or_grid =
            (parent_style.display == GRAVITY_DISPLAY_FLEX ||
             parent_style.display == GRAVITY_DISPLAY_INLINE_FLEX ||
             parent_style.display == GRAVITY_DISPLAY_GRID ||
             parent_style.display == GRAVITY_DISPLAY_INLINE_GRID);
        const bool is_inline_pre_block =
            (style.display == GRAVITY_DISPLAY_INLINE ||
             style.display == GRAVITY_DISPLAY_INLINE_BLOCK ||
             style.display == GRAVITY_DISPLAY_INLINE_TABLE ||
             style.display == GRAVITY_DISPLAY_INLINE_FLEX ||
             style.display == GRAVITY_DISPLAY_INLINE_GRID);
        ext.was_inline_display = is_inline_pre_block;
        const bool is_oof_box = (style.position == GRAVITY_POSITION_ABSOLUTE ||
                                 style.position == GRAVITY_POSITION_FIXED);
        const bool is_floated_box = (style.float_mode != GRAVITY_FLOAT_NONE);
        if (is_oof_box || is_floated_box || parent_is_flex_or_grid) {
            switch (style.display) {
                case GRAVITY_DISPLAY_INLINE:
                case GRAVITY_DISPLAY_INLINE_BLOCK:
                    style.display = GRAVITY_DISPLAY_BLOCK;
                    break;
                case GRAVITY_DISPLAY_INLINE_TABLE:
                    style.display = GRAVITY_DISPLAY_TABLE;
                    break;
                case GRAVITY_DISPLAY_INLINE_FLEX:
                    style.display = GRAVITY_DISPLAY_FLEX;
                    break;
                case GRAVITY_DISPLAY_INLINE_GRID:
                    style.display = GRAVITY_DISPLAY_GRID;
                    break;
                default:
                    break;
            }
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
    if (auto it = prop_map.find("aspect-ratio"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            float ar = 0.0F;
            if (parse_aspect_ratio_tokens(w->tokens, ar) && ar > 0.0F) {
                ext.aspect_ratio = ar;
                ext.has_aspect_ratio = true;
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
            } else if (parse_color_with_scheme(w->tokens, style.color, opts.prefers_dark_color_scheme,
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
            float op = 1.0F;
            if (parse_float_ctx(w->tokens, op)) style.opacity = std::clamp(op, 0.0F, 1.0F);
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
            const GravityCssCalcContext cand_ctx = ctx_for_cand(w);
            if (parse_int_ctx(w->tokens, zi, &cand_ctx)) {
                style.z_index = zi;
                style.has_z_index = true;
            }
        }
    }
    /* Flex properties (with legacy -webkit-box-* mapping before standard overrides) */
    if (is_legacy_webkit_box) {
        bool wb_col = false;
        bool wb_rev = false;
        if (auto it = prop_map.find("-webkit-box-orient"); it != prop_map.end()) {
            const CandidateDecl* w = select_winning_candidate(it->second);
            if (w != nullptr) {
                const std::string kw = ident_lower(w->tokens);
                wb_col = (kw == "vertical" || kw == "block-axis");
            }
        }
        if (auto it = prop_map.find("-webkit-box-direction"); it != prop_map.end()) {
            const CandidateDecl* w = select_winning_candidate(it->second);
            if (w != nullptr) {
                wb_rev = (ident_lower(w->tokens) == "reverse");
            }
        }
        style.flex_direction = wb_col ? (wb_rev ? GRAVITY_FLEX_COLUMN_REVERSE : GRAVITY_FLEX_COLUMN)
                                      : (wb_rev ? GRAVITY_FLEX_ROW_REVERSE : GRAVITY_FLEX_ROW);
        if (auto it = prop_map.find("-webkit-box-pack"); it != prop_map.end()) {
            const CandidateDecl* w = select_winning_candidate(it->second);
            if (w != nullptr) {
                const std::string kw = ident_lower(w->tokens);
                if (kw == "start") style.justify_content = GRAVITY_ALIGN_FLEX_START;
                else if (kw == "end") style.justify_content = GRAVITY_ALIGN_FLEX_END;
                else if (kw == "center") style.justify_content = GRAVITY_ALIGN_CENTER;
                else if (kw == "justify") style.justify_content = GRAVITY_ALIGN_SPACE_BETWEEN;
            }
        }
        if (auto it = prop_map.find("-webkit-box-align"); it != prop_map.end()) {
            const CandidateDecl* w = select_winning_candidate(it->second);
            if (w != nullptr) {
                const std::string kw = ident_lower(w->tokens);
                if (kw == "start") style.align_items = GRAVITY_ALIGN_FLEX_START;
                else if (kw == "end") style.align_items = GRAVITY_ALIGN_FLEX_END;
                else if (kw == "center") style.align_items = GRAVITY_ALIGN_CENTER;
                else if (kw == "baseline") style.align_items = GRAVITY_ALIGN_BASELINE;
                else if (kw == "stretch") style.align_items = GRAVITY_ALIGN_STRETCH;
            }
        }
    }
    if (auto it = prop_map.find("flex-direction"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("flex-direction", false, w);
        if (mode == 1) style.flex_direction = parent_style.flex_direction;
        else if (mode == 2) style.flex_direction = initial_style.flex_direction;
        else {
            const std::string kw = ident_lower(w->tokens);
            if (kw == "row") style.flex_direction = GRAVITY_FLEX_ROW;
            else if (kw == "row-reverse") style.flex_direction = GRAVITY_FLEX_ROW_REVERSE;
            else if (kw == "column") style.flex_direction = GRAVITY_FLEX_COLUMN;
            else if (kw == "column-reverse") style.flex_direction = GRAVITY_FLEX_COLUMN_REVERSE;
        }
    }
    if (auto it = prop_map.find("flex-wrap"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("flex-wrap", false, w);
        if (mode == 1) style.flex_wrap = parent_style.flex_wrap;
        else if (mode == 2) style.flex_wrap = initial_style.flex_wrap;
        else {
            const auto parts = split_tokens_by_space(w->tokens);
            bool has_nowrap = false;
            bool has_wrap = false;
            bool has_wrap_rev = false;
            bool has_balance = false;
            bool invalid_tok = parts.empty();
            for (const auto& grp : parts) {
                const std::string kw = ident_lower(grp);
                if (kw == "nowrap" && !has_nowrap && !has_wrap && !has_wrap_rev) has_nowrap = true;
                else if (kw == "wrap" && !has_nowrap && !has_wrap && !has_wrap_rev) has_wrap = true;
                else if (kw == "wrap-reverse" && !has_nowrap && !has_wrap && !has_wrap_rev) has_wrap_rev = true;
                else if (kw == "balance" && !has_balance) has_balance = true;
                else { invalid_tok = true; break; }
            }
            if (!invalid_tok) {
                if (has_nowrap) style.flex_wrap = GRAVITY_FLEX_NOWRAP;
                else if (has_wrap_rev && has_balance) style.flex_wrap = GRAVITY_FLEX_WRAP_REVERSE_BALANCE;
                else if (has_wrap_rev) style.flex_wrap = GRAVITY_FLEX_WRAP_REVERSE;
                else if (has_balance) style.flex_wrap = GRAVITY_FLEX_WRAP_BALANCE;
                else if (has_wrap) style.flex_wrap = GRAVITY_FLEX_WRAP;
            }
        }
    }
    if (auto it = prop_map.find("flex-line-count"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("flex-line-count", false, w);
        if (mode == 1) ext.flex_line_count = parent_ext.flex_line_count;
        else if (mode == 2) ext.flex_line_count = initial_ext.flex_line_count;
        else if (is_keyword_token(w->tokens, "none") || is_keyword_token(w->tokens, "auto")) {
            ext.flex_line_count = 0U;
        } else {
            const GravityCssCalcContext cand_ctx = ctx_for_cand(w);
            int32_t flc = 0;
            if (parse_int_ctx(w->tokens, flc, &cand_ctx)) {
                if (flc >= 1) ext.flex_line_count = static_cast<uint32_t>(flc);
                else if (token_slice_is_calc(w->tokens)) ext.flex_line_count = 1U;
            }
        }
    }
    if (auto it = prop_map.find("justify-content"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("justify-content", false, w);
        if (mode == 1) {
            style.justify_content = parent_style.justify_content;
            ext.justify_content_flags = parent_ext.justify_content_flags;
        } else if (mode == 2 || w == nullptr) {
            style.justify_content = initial_style.justify_content;
            ext.justify_content_flags = GRAVITY_ALIGN_FLAG_NORMAL;
        } else {
            for (const CandidateDecl& cand : it->second) {
                const int cm = eval_keyword("justify-content", false, &cand);
                if (cm == 1) {
                    style.justify_content = parent_style.justify_content;
                    ext.justify_content_flags = parent_ext.justify_content_flags;
                    break;
                }
                if (cm == 2) {
                    style.justify_content = initial_style.justify_content;
                    ext.justify_content_flags = GRAVITY_ALIGN_FLAG_NORMAL;
                    break;
                }
                GravityCssAlign a{};
                uint8_t fl{};
                if (parse_align_value(cand.tokens, GRAVITY_ALIGN_FLEX_START, true, a, fl)) {
                    style.justify_content = a;
                    ext.justify_content_flags = fl;
                    break;
                }
            }
        }
    }
    if (auto it = prop_map.find("align-items"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("align-items", false, w);
        if (mode == 1) {
            style.align_items = parent_style.align_items;
            ext.align_items_flags = parent_ext.align_items_flags;
        } else if (mode == 2) {
            style.align_items = initial_style.align_items;
            ext.align_items_flags = GRAVITY_ALIGN_FLAG_NORMAL;
        } else {
            for (const CandidateDecl& cand : it->second) {
                const int cm = eval_keyword("align-items", false, &cand);
                if (cm == 1) {
                    style.align_items = parent_style.align_items;
                    ext.align_items_flags = parent_ext.align_items_flags;
                    break;
                }
                if (cm == 2) {
                    style.align_items = initial_style.align_items;
                    ext.align_items_flags = GRAVITY_ALIGN_FLAG_NORMAL;
                    break;
                }
                GravityCssAlign a{};
                uint8_t fl{};
                if (parse_align_value(cand.tokens, GRAVITY_ALIGN_STRETCH, false, a, fl)) {
                    style.align_items = a;
                    ext.align_items_flags = fl;
                    break;
                }
            }
        }
    }
    if (auto it = prop_map.find("align-content"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("align-content", false, w);
        if (mode == 1) {
            style.align_content = parent_style.align_content;
            ext.align_content_flags = parent_ext.align_content_flags;
        } else if (mode == 2 || w == nullptr) {
            style.align_content = initial_style.align_content;
            ext.align_content_flags = GRAVITY_ALIGN_FLAG_NORMAL;
        } else {
            for (const CandidateDecl& cand : it->second) {
                const int cm = eval_keyword("align-content", false, &cand);
                if (cm == 1) {
                    style.align_content = parent_style.align_content;
                    ext.align_content_flags = parent_ext.align_content_flags;
                    break;
                }
                if (cm == 2) {
                    style.align_content = initial_style.align_content;
                    ext.align_content_flags = GRAVITY_ALIGN_FLAG_NORMAL;
                    break;
                }
                GravityCssAlign a{};
                uint8_t fl = GRAVITY_ALIGN_FLAG_NONE;
                if (parse_align_value(cand.tokens, GRAVITY_ALIGN_STRETCH, false, a, fl)) {
                    style.align_content = a;
                    ext.align_content_flags = fl;
                    break;
                }
            }
        }
    }
    if (auto it = prop_map.find("justify-items"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("justify-items", false, w);
        if (mode == 1) {
            ext.justify_items = parent_ext.justify_items;
            ext.justify_items_flags = parent_ext.justify_items_flags;
        } else if (mode == 2) {
            ext.justify_items = initial_ext.justify_items;
            ext.justify_items_flags = GRAVITY_ALIGN_FLAG_NORMAL;
        } else {
            for (const CandidateDecl& cand : it->second) {
                const int cm = eval_keyword("justify-items", false, &cand);
                if (cm == 1) {
                    ext.justify_items = parent_ext.justify_items;
                    ext.justify_items_flags = parent_ext.justify_items_flags;
                    break;
                }
                if (cm == 2) {
                    ext.justify_items = initial_ext.justify_items;
                    ext.justify_items_flags = GRAVITY_ALIGN_FLAG_NORMAL;
                    break;
                }
                GravityCssAlign a{};
                uint8_t fl{};
                if (parse_align_value(cand.tokens, GRAVITY_ALIGN_STRETCH, true, a, fl)) {
                    ext.justify_items = a;
                    ext.justify_items_flags = fl;
                    break;
                }
            }
        }
    }
    if (auto it = prop_map.find("justify-self"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("justify-self", false, w);
        if (mode == 1) {
            ext.justify_self = parent_ext.justify_self;
            ext.justify_self_flags = parent_ext.justify_self_flags;
            ext.has_justify_self = parent_ext.has_justify_self;
        } else if (mode == 2) {
            ext.justify_self = initial_ext.justify_self;
            ext.justify_self_flags = GRAVITY_ALIGN_FLAG_NORMAL;
            ext.has_justify_self = false;
        } else {
            for (const CandidateDecl& cand : it->second) {
                const int cm = eval_keyword("justify-self", false, &cand);
                if (cm == 1) {
                    ext.justify_self = parent_ext.justify_self;
                    ext.justify_self_flags = parent_ext.justify_self_flags;
                    ext.has_justify_self = parent_ext.has_justify_self;
                    break;
                }
                if (cm == 2 || ident_lower(cand.tokens) == "auto") {
                    ext.justify_self = initial_ext.justify_self;
                    ext.justify_self_flags = GRAVITY_ALIGN_FLAG_NORMAL;
                    ext.has_justify_self = false;
                    break;
                }
                GravityCssAlign a{};
                uint8_t fl{};
                if (parse_align_value(cand.tokens, GRAVITY_ALIGN_STRETCH, true, a, fl)) {
                    ext.justify_self = a;
                    ext.justify_self_flags = fl;
                    ext.has_justify_self = true;
                    break;
                }
            }
        }
    }
    if (auto it = prop_map.find("align-self"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("align-self", false, w);
        if (mode == 1) {
            style.align_self = parent_style.align_self;
            ext.align_self_flags = parent_ext.align_self_flags;
            style.has_align_self = parent_style.has_align_self;
        } else if (mode == 2) {
            style.align_self = initial_style.align_self;
            ext.align_self_flags = GRAVITY_ALIGN_FLAG_NORMAL;
            style.has_align_self = false;
        } else {
            for (const CandidateDecl& cand : it->second) {
                const int cm = eval_keyword("align-self", false, &cand);
                if (cm == 1) {
                    style.align_self = parent_style.align_self;
                    ext.align_self_flags = parent_ext.align_self_flags;
                    style.has_align_self = parent_style.has_align_self;
                    break;
                }
                if (cm == 2 || ident_lower(cand.tokens) == "auto") {
                    style.align_self = initial_style.align_self;
                    ext.align_self_flags = GRAVITY_ALIGN_FLAG_NORMAL;
                    style.has_align_self = false;
                    break;
                }
                GravityCssAlign a{};
                uint8_t fl{};
                if (parse_align_value(cand.tokens, GRAVITY_ALIGN_STRETCH, false, a, fl)) {
                    style.align_self = a;
                    ext.align_self_flags = fl;
                    style.has_align_self = true;
                    break;
                }
            }
        }
    }
    if (auto it = prop_map.find("flex-grow"); it != prop_map.end()) {
        (void)select_winning_candidate(it->second);
        for (const CandidateDecl& cand : it->second) {
            const int mode = eval_keyword("flex-grow", false, &cand);
            if (mode == 1) { style.flex_grow = parent_style.flex_grow; break; }
            if (mode == 2) { style.flex_grow = initial_style.flex_grow; break; }
            const GravityCssCalcContext cand_ctx = ctx_for_cand(&cand);
            float fg = 0.0F;
            if (parse_float_ctx(cand.tokens, fg, &cand_ctx)) {
                if (fg >= 0.0F) {
                    style.flex_grow = fg;
                    break;
                }
                if (token_slice_is_calc(cand.tokens)) {
                    style.flex_grow = 0.0F;
                    break;
                }
            }
        }
    }
    if (auto it = prop_map.find("flex-shrink"); it != prop_map.end()) {
        (void)select_winning_candidate(it->second);
        for (const CandidateDecl& cand : it->second) {
            const int mode = eval_keyword("flex-shrink", false, &cand);
            if (mode == 1) { style.flex_shrink = parent_style.flex_shrink; break; }
            if (mode == 2) { style.flex_shrink = initial_style.flex_shrink; break; }
            const GravityCssCalcContext cand_ctx = ctx_for_cand(&cand);
            float fs = 1.0F;
            if (parse_float_ctx(cand.tokens, fs, &cand_ctx)) {
                if (fs >= 0.0F) {
                    style.flex_shrink = fs;
                    break;
                }
                if (token_slice_is_calc(cand.tokens)) {
                    style.flex_shrink = 0.0F;
                    break;
                }
            }
        }
    }
    if (auto it = prop_map.find("order"); it != prop_map.end()) {
        (void)select_winning_candidate(it->second);
        for (const CandidateDecl& cand : it->second) {
            const int mode = eval_keyword("order", false, &cand);
            if (mode == 1) { style.order = parent_style.order; break; }
            if (mode == 2) { style.order = initial_style.order; break; }
            const GravityCssCalcContext cand_ctx = ctx_for_cand(&cand);
            if (parse_int_ctx(cand.tokens, style.order, &cand_ctx)) break;
        }
    }
    apply_len("flex-basis", true, style.flex_basis, initial_style.flex_basis, parent_style.flex_basis);
    ext.flex_basis_fn_kind = 0U;
    ext.flex_basis_fn_arg = GravityCssLength{};
    if (auto it = prop_map.find("flex-basis"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("flex-basis", false, w);
        if (mode == 1) {
            ext.flex_basis_content = parent_ext.flex_basis_content;
            ext.flex_basis_fn_kind = parent_ext.flex_basis_fn_kind;
            ext.flex_basis_fn_arg = parent_ext.flex_basis_fn_arg;
        } else if (mode == 2) {
            ext.flex_basis_content = false;
        } else if (w != nullptr && is_keyword_token(w->tokens, "content")) {
            ext.flex_basis_content = true;
        } else {
            if (w != nullptr && w->tokens.size() >= 2U && w->tokens[0].kind == TokenKind::Function &&
                w->tokens.back().kind == TokenKind::RightParen) {
                const std::string fn = ascii_lower(w->tokens[0].text);
                if (fn == "fit-content" || fn == "stretch") {
                    std::vector<Token> inner(w->tokens.begin() + 1U, w->tokens.end() - 1U);
                    const GravityCssCalcContext cand_ctx = ctx_for_cand(w);
                    GravityCssLength arg_len{};
                    if (parse_length_from_tokens(inner, cand_ctx, false, arg_len, &font_metric_hint)) {
                        if (arg_len.unit == GRAVITY_LEN_PX && arg_len.value < 0.0F) arg_len.value = 0.0F;
                        ext.flex_basis_fn_kind = (fn == "fit-content") ? 1U : 2U;
                        ext.flex_basis_fn_arg = arg_len;
                        style.flex_basis = GravityCssLength{
                            (fn == "fit-content") ? GRAVITY_LEN_FIT_CONTENT : GRAVITY_LEN_STRETCH,
                            0.0F, 0.0F};
                    }
                }
            }
            if ((ext.calc_size_mask & static_cast<uint8_t>(1U << GRAVITY_CALCSIZE_SLOT_FLEX_BASIS)) == 0U) {
                ext.flex_basis_content = false;
            }
        }
    } else {
        ext.flex_basis_content = false;
    }
    apply_len("row-gap", false, style.row_gap, initial_style.row_gap, parent_style.row_gap);
    apply_len("column-gap", false, style.column_gap, initial_style.column_gap, parent_style.column_gap);
    ext.column_gap = style.column_gap;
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
            bool is_def = false;
            GravityCssLength tmp{};
            if (parse_length_or_deferred_calc(cand.tokens, elem_ctx, false, tmp, is_def,
                                              &font_metric_hint)) {
                ext.text_indent = tmp;
                if (is_def && out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                    DeferredCalcEntry dce;
                    dce.tokens = cand.tokens;
                    dce.ctx = elem_ctx;
                    dce.metric_hint = font_metric_hint;
                    dce.allow_auto = false;
                    out_tree->deferred_calcs[node]["text-indent"] = std::move(dce);
                }
                break;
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
    /* Grid template tracks & placement */
    auto store_node_axis_lines = [&](const GridParsedLineNames& src,
                                     GravityStyleTree::NodeGridAxisNamedLines& dst) {
        dst.owned_names.clear();
        dst.abi_lines.clear();
        dst.repeat_pattern_len = src.repeat_pattern_len;
        dst.explicit_before_repeat = src.explicit_before_repeat;
        dst.explicit_after_repeat = src.explicit_after_repeat;
        dst.area_lines_begin = 0U;
        if (src.lines.empty()) return;
        dst.owned_names.reserve(src.lines.size());
        dst.abi_lines.reserve(src.lines.size());
        for (const auto& gl : src.lines) {
            dst.owned_names.push_back(gl.name);
            const std::string& stored = dst.owned_names.back();
            dst.abi_lines.push_back(GravityCssGridNamedLine{
                stored.data(), stored.size(), gl.line_index, gl.is_in_repeat, gl.is_after_repeat});
        }
        dst.area_lines_begin = dst.abi_lines.size();
    };
    auto set_placement_side = [&](bool is_col, bool is_end, const ParsedPlacementSide& s) {
        if (out_tree == nullptr || node == GRAVITY_NODE_INVALID) return;
        if (s.ident.empty() && !s.is_span && !s.is_auto) return;
        auto& nx = out_tree->node_grid_extras[node];
        GravityStyleTree::NodeGridPlacementSide& dst =
            is_col ? (is_end ? nx.col_end : nx.col_start)
                   : (is_end ? nx.row_end : nx.row_start);
        dst.num = s.num;
        dst.is_span = s.is_span;
        dst.is_auto = s.is_auto;
        dst.has_explicit_num = s.has_explicit_num;
        dst.ident = s.ident;
    };
    auto serialize_subgrid_decl = [](const std::vector<Token>& toks) -> std::string {
        std::string s = "subgrid";
        size_t i = 0U;
        while (i < toks.size() && (toks[i].kind == TokenKind::Whitespace ||
               (toks[i].kind == TokenKind::Ident && ascii_lower(toks[i].text) == "subgrid"))) {
            ++i;
        }
        bool in_paren = false;
        while (i < toks.size()) {
            const Token& tk = toks[i++];
            if (tk.kind == TokenKind::Whitespace) continue;
            if (tk.kind == TokenKind::LeftSquare) {
                if (!s.empty() && s.back() != ' ') s.push_back(' ');
                s.push_back('[');
                bool first_nm = true;
                while (i < toks.size() && toks[i].kind != TokenKind::RightSquare) {
                    if (toks[i].kind == TokenKind::Ident) {
                        if (!first_nm) s.push_back(' ');
                        s.append(toks[i].text);
                        first_nm = false;
                    }
                    ++i;
                }
                if (i < toks.size() && toks[i].kind == TokenKind::RightSquare) ++i;
                s.push_back(']');
            } else if (tk.kind == TokenKind::Function) {
                s.push_back(' ');
                s.append(ascii_lower(tk.text));
                s.push_back('(');
                in_paren = true;
            } else if (tk.kind == TokenKind::Comma) {
                s.append(", ");
            } else if (tk.kind == TokenKind::RightParen) {
                s.push_back(')');
                in_paren = false;
            } else if (tk.kind == TokenKind::Ident) {
                if (!in_paren || (!s.empty() && s.back() != '(' && s.back() != ' ')) s.push_back(' ');
                s.append(ascii_lower(tk.text));
            } else if (tk.kind == TokenKind::Number) {
                if (!in_paren) s.push_back(' ');
                s.append(tk.text);
            }
        }
        return s;
    };
    auto copy_node_axis_lines = [](const GravityStyleTree::NodeGridAxisNamedLines& src,
                                    GravityStyleTree::NodeGridAxisNamedLines& dst) {
        dst.owned_names = src.owned_names;
        dst.abi_lines = src.abi_lines;
        dst.repeat_pattern_len = src.repeat_pattern_len;
        dst.explicit_before_repeat = src.explicit_before_repeat;
        dst.explicit_after_repeat = src.explicit_after_repeat;
        dst.area_lines_begin = src.area_lines_begin;
        const size_t n = std::min(dst.owned_names.size(), dst.abi_lines.size());
        for (size_t i = 0U; i < n; ++i) {
            dst.abi_lines[i].name = dst.owned_names[i].data();
            dst.abi_lines[i].name_len = dst.owned_names[i].size();
        }
    };
    auto inherit_axis_lines = [&](bool is_col) {
        if (out_tree == nullptr || node == GRAVITY_NODE_INVALID) return;
        const GravityNodeId pnode = gravity_dom_node_parent(doc, node);
        if (pnode == GRAVITY_NODE_INVALID) return;
        const auto pit = out_tree->node_grid_extras.find(pnode);
        if (pit == out_tree->node_grid_extras.end()) return;
        const GravityStyleTree::NodeGridAxisNamedLines src_ln =
            is_col ? pit->second.col_lines : pit->second.row_lines;
        const std::string src_sg =
            is_col ? pit->second.col_subgrid_spec : pit->second.row_subgrid_spec;
        if (src_ln.abi_lines.empty() && src_ln.repeat_pattern_len == 0U && src_sg.empty()) return;
        auto& nx = out_tree->node_grid_extras[node];
        if (!src_ln.abi_lines.empty() || src_ln.repeat_pattern_len > 0U) {
            copy_node_axis_lines(src_ln, is_col ? nx.col_lines : nx.row_lines);
        }
        if (!src_sg.empty()) {
            if (is_col) nx.col_subgrid_spec = src_sg;
            else nx.row_subgrid_spec = src_sg;
        }
    };
    if (auto it = prop_map.find("grid-template-columns"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("grid-template-columns", false, w);
        if (mode == 1 && out_tree != nullptr) {
            size_t pc = 0U;
            const GravityCssGridTrack* pt =
                gravity_css_grid_cols_for_node(out_tree, gravity_dom_node_parent(doc, node), &pc);
            if (pt != nullptr && pc > 0U) {
                style.grid_cols_offset = static_cast<uint32_t>(out_tree->grid_tracks.size());
                style.grid_cols_count = static_cast<uint32_t>(pc);
                for (size_t i = 0U; i < pc; ++i) out_tree->grid_tracks.push_back(pt[i]);
            }
            ext.grid_col_auto_repeat = parent_ext.grid_col_auto_repeat;
            ext.grid_is_subgrid_cols = parent_ext.grid_is_subgrid_cols;
            inherit_axis_lines(true);
        } else if (mode == 0 && w != nullptr) {
            std::vector<GravityCssGridTrack> tracks;
            GridParsedLineNames col_ln{};
            parse_grid_track_list_ex(w->tokens, elem_ctx, tracks, ext.grid_col_auto_repeat,
                                     ext.grid_is_subgrid_cols, &ext.grid_cols_masonry, &col_ln);
            if (!tracks.empty()) {
                style.grid_cols_offset = static_cast<uint32_t>(out_tree->grid_tracks.size());
                style.grid_cols_count = static_cast<uint32_t>(tracks.size());
                for (const auto& tr : tracks) out_tree->grid_tracks.push_back(tr);
            }
            if (ext.grid_is_subgrid_cols && out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                out_tree->node_grid_extras[node].col_subgrid_spec = serialize_subgrid_decl(w->tokens);
            }
            if ((!col_ln.lines.empty() || col_ln.repeat_pattern_len > 0U || col_ln.explicit_after_repeat > 0U) &&
                out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                store_node_axis_lines(col_ln, out_tree->node_grid_extras[node].col_lines);
            }
        }
    }
    if (auto it = prop_map.find("grid-template-rows"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("grid-template-rows", false, w);
        if (mode == 1 && out_tree != nullptr) {
            size_t pc = 0U;
            const GravityCssGridTrack* pt =
                gravity_css_grid_rows_for_node(out_tree, gravity_dom_node_parent(doc, node), &pc);
            if (pt != nullptr && pc > 0U) {
                style.grid_rows_offset = static_cast<uint32_t>(out_tree->grid_tracks.size());
                style.grid_rows_count = static_cast<uint32_t>(pc);
                for (size_t i = 0U; i < pc; ++i) out_tree->grid_tracks.push_back(pt[i]);
            }
            ext.grid_row_auto_repeat = parent_ext.grid_row_auto_repeat;
            ext.grid_is_subgrid_rows = parent_ext.grid_is_subgrid_rows;
            inherit_axis_lines(false);
        } else if (mode == 0 && w != nullptr) {
            std::vector<GravityCssGridTrack> tracks;
            GridParsedLineNames row_ln{};
            parse_grid_track_list_ex(w->tokens, elem_ctx, tracks, ext.grid_row_auto_repeat,
                                     ext.grid_is_subgrid_rows, &ext.grid_rows_masonry, &row_ln);
            if (!tracks.empty()) {
                style.grid_rows_offset = static_cast<uint32_t>(out_tree->grid_tracks.size());
                style.grid_rows_count = static_cast<uint32_t>(tracks.size());
                for (const auto& tr : tracks) out_tree->grid_tracks.push_back(tr);
            }
            if (ext.grid_is_subgrid_rows && out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                out_tree->node_grid_extras[node].row_subgrid_spec = serialize_subgrid_decl(w->tokens);
            }
            if ((!row_ln.lines.empty() || row_ln.repeat_pattern_len > 0U || row_ln.explicit_after_repeat > 0U) &&
                out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                store_node_axis_lines(row_ln, out_tree->node_grid_extras[node].row_lines);
            }
        }
    }
    auto inherit_parent_placement_side = [&](bool is_col, bool is_end, int32_t parent_legacy,
                                             bool parent_legacy_span) -> ParsedPlacementSide {
        ParsedPlacementSide out{};
        const GravityNodeId pnode =
            (doc != nullptr && node != GRAVITY_NODE_INVALID) ? gravity_dom_node_parent(doc, node)
                                                             : GRAVITY_NODE_INVALID;
        if (out_tree != nullptr && pnode != GRAVITY_NODE_INVALID) {
            const auto pit = out_tree->node_grid_extras.find(pnode);
            if (pit != out_tree->node_grid_extras.end()) {
                const auto& src = is_col ? (is_end ? pit->second.col_end : pit->second.col_start)
                                         : (is_end ? pit->second.row_end : pit->second.row_start);
                if (!src.ident.empty() || src.is_span || src.is_auto || src.num != 0) {
                    out.num = src.num;
                    out.is_span = src.is_span;
                    out.is_auto = src.is_auto;
                    out.has_explicit_num = src.has_explicit_num;
                    out.ident = src.ident;
                    return out;
                }
            }
        }
        if (parent_legacy == 0) {
            out.is_auto = true;
        } else if (parent_legacy_span) {
            out.is_span = true;
            out.num = std::max(1, -parent_legacy);
        } else {
            out.num = parent_legacy;
            out.has_explicit_num = true;
        }
        return out;
    };
    auto apply_single_grid_side = [&](const char* prop,
                                      bool is_col,
                                      bool is_end,
                                      int32_t& dst_num,
                                      bool* dst_is_span,
                                      int32_t parent_num,
                                      bool parent_is_span) {
        auto it = prop_map.find(prop);
        if (it == prop_map.end()) return;
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword(prop, false, w);
        if (mode == 1) {
            dst_num = parent_num;
            if (dst_is_span != nullptr) *dst_is_span = parent_is_span;
            set_placement_side(is_col, is_end,
                               inherit_parent_placement_side(is_col, is_end, parent_num, parent_is_span));
        } else if (mode == 2) {
            dst_num = 0;
            if (dst_is_span != nullptr) *dst_is_span = false;
            ParsedPlacementSide auto_sp{};
            auto_sp.is_auto = true;
            set_placement_side(is_col, is_end, auto_sp);
        } else if (w != nullptr) {
            if (is_keyword_token(w->tokens, "auto")) {
                dst_num = 0;
                if (dst_is_span != nullptr) *dst_is_span = false;
                ParsedPlacementSide auto_sp{};
                auto_sp.is_auto = true;
                set_placement_side(is_col, is_end, auto_sp);
            } else {
                ParsedPlacementSide sp{};
                parse_grid_line_side_tokens(w->tokens, 0U, w->tokens.size(), sp, &elem_ctx);
                if (sp.ident.empty()) {
                    if (is_end && sp.is_span) {
                        dst_num = -std::max(1, sp.num);
                        if (dst_is_span != nullptr) *dst_is_span = true;
                    } else if (!sp.is_auto && !sp.is_span) {
                        dst_num = sp.num;
                        if (dst_is_span != nullptr) *dst_is_span = false;
                    } else {
                        dst_num = 0;
                        if (dst_is_span != nullptr) *dst_is_span = false;
                    }
                } else {
                    dst_num = 0;
                    if (dst_is_span != nullptr) *dst_is_span = false;
                }
                set_placement_side(is_col, is_end, sp);
            }
        }
    };
    auto apply_grid_pair_prop = [&](const char* prop,
                                    bool is_col,
                                    int32_t& dst_s,
                                    int32_t& dst_e,
                                    bool& dst_e_span,
                                    int32_t parent_s,
                                    int32_t parent_e,
                                    bool parent_e_span) {
        auto it = prop_map.find(prop);
        if (it == prop_map.end()) return;
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword(prop, false, w);
        if (mode == 1) {
            dst_s = parent_s;
            dst_e = parent_e;
            dst_e_span = parent_e_span;
            set_placement_side(is_col, false, inherit_parent_placement_side(is_col, false, parent_s, false));
            set_placement_side(is_col, true, inherit_parent_placement_side(is_col, true, parent_e, parent_e_span));
        } else if (mode == 2) {
            dst_s = 0;
            dst_e = 0;
            dst_e_span = false;
            ParsedPlacementSide auto_sp{};
            auto_sp.is_auto = true;
            set_placement_side(is_col, false, auto_sp);
            set_placement_side(is_col, true, auto_sp);
        } else if (w != nullptr) {
            ParsedPlacementSide s_sp{};
            ParsedPlacementSide e_sp{};
            parse_grid_line_pair_ex(w->tokens, dst_s, dst_e, dst_e_span, &s_sp, &e_sp, &elem_ctx);
            set_placement_side(is_col, false, s_sp);
            set_placement_side(is_col, true, e_sp);
        }
    };
    apply_grid_pair_prop("grid-column", true, style.grid_col_start, style.grid_col_end,
                         ext.grid_col_end_is_span, parent_style.grid_col_start, parent_style.grid_col_end,
                         parent_ext.grid_col_end_is_span);
    apply_single_grid_side("grid-column-start", true, false, style.grid_col_start, nullptr,
                           parent_style.grid_col_start, false);
    apply_single_grid_side("grid-column-end", true, true, style.grid_col_end, &ext.grid_col_end_is_span,
                           parent_style.grid_col_end, parent_ext.grid_col_end_is_span);
    apply_grid_pair_prop("grid-row", false, style.grid_row_start, style.grid_row_end,
                         ext.grid_row_end_is_span, parent_style.grid_row_start, parent_style.grid_row_end,
                         parent_ext.grid_row_end_is_span);
    apply_single_grid_side("grid-row-start", false, false, style.grid_row_start, nullptr,
                           parent_style.grid_row_start, false);
    apply_single_grid_side("grid-row-end", false, true, style.grid_row_end, &ext.grid_row_end_is_span,
                           parent_style.grid_row_end, parent_ext.grid_row_end_is_span);
    if (auto it = prop_map.find("grid-auto-flow"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("grid-auto-flow", false, w);
        if (mode == 1) {
            style.grid_auto_flow_dense = parent_style.grid_auto_flow_dense;
            ext.grid_auto_flow_column = parent_ext.grid_auto_flow_column;
        } else if (mode == 2) {
            style.grid_auto_flow_dense = initial_style.grid_auto_flow_dense;
            ext.grid_auto_flow_column = initial_ext.grid_auto_flow_column;
        } else {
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
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("grid-auto-columns", false, w);
        if (mode == 1 && out_tree != nullptr) {
            size_t pc = 0U;
            const GravityCssGridTrack* pt =
                gravity_css_grid_auto_cols_for_node(out_tree, gravity_dom_node_parent(doc, node), &pc);
            if (pt != nullptr && pc > 0U) {
                ext.grid_auto_cols_offset = static_cast<uint32_t>(out_tree->grid_auto_tracks.size());
                ext.grid_auto_cols_count = static_cast<uint32_t>(pc);
                for (size_t i = 0U; i < pc; ++i) out_tree->grid_auto_tracks.push_back(pt[i]);
            }
        } else if (mode == 0 && w != nullptr) {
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
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("grid-auto-rows", false, w);
        if (mode == 1 && out_tree != nullptr) {
            size_t pc = 0U;
            const GravityCssGridTrack* pt =
                gravity_css_grid_auto_rows_for_node(out_tree, gravity_dom_node_parent(doc, node), &pc);
            if (pt != nullptr && pc > 0U) {
                ext.grid_auto_rows_offset = static_cast<uint32_t>(out_tree->grid_auto_tracks.size());
                ext.grid_auto_rows_count = static_cast<uint32_t>(pc);
                for (size_t i = 0U; i < pc; ++i) out_tree->grid_auto_tracks.push_back(pt[i]);
            }
        } else if (mode == 0 && w != nullptr) {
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
            const CandidateDecl* w = select_winning_candidate(it->second);
            const int mode = eval_keyword("grid-template-areas", false, w);
            if (mode == 1) {
                *out_own_grid_areas = parent_grid_areas;
                const GravityNodeId pnode =
                    (doc != nullptr && node != GRAVITY_NODE_INVALID)
                        ? gravity_dom_node_parent(doc, node)
                        : GRAVITY_NODE_INVALID;
                if (out_tree != nullptr && node != GRAVITY_NODE_INVALID &&
                    pnode != GRAVITY_NODE_INVALID) {
                    const auto pit = out_tree->node_grid_extras.find(pnode);
                    if (pit != out_tree->node_grid_extras.end() &&
                        !pit->second.area_css_str.empty()) {
                        const std::string p_area = pit->second.area_css_str;
                        const size_t p_cols = pit->second.area_cols;
                        const size_t p_rows = pit->second.area_rows;
                        auto& nx = out_tree->node_grid_extras[node];
                        nx.area_css_str = p_area;
                        nx.area_cols = p_cols;
                        nx.area_rows = p_rows;
                    }
                }
            } else if (mode == 0 && w != nullptr) {
                size_t area_cols = 0U;
                size_t area_rows = 0U;
                std::string area_css;
                parse_grid_template_areas(w->tokens, *out_own_grid_areas, &area_cols, &area_rows,
                                          &area_css);
                if (out_tree != nullptr && node != GRAVITY_NODE_INVALID &&
                    (!out_own_grid_areas->empty() || (area_cols > 0U && area_rows > 0U))) {
                    auto append_area_line = [&](GravityStyleTree::NodeGridAxisNamedLines& dst,
                                                const std::string& nm,
                                                int32_t line0) {
                        dst.owned_names.push_back(nm);
                        GravityCssGridNamedLine nl{};
                        nl.line_index = line0;
                        dst.abi_lines.push_back(nl);
                        for (size_t i = 0U; i < dst.abi_lines.size(); ++i) {
                            dst.abi_lines[i].name = dst.owned_names[i].data();
                            dst.abi_lines[i].name_len = dst.owned_names[i].size();
                        }
                    };
                    auto& nx = out_tree->node_grid_extras[node];
                    nx.area_cols = area_cols;
                    nx.area_rows = area_rows;
                    nx.area_css_str = std::move(area_css);
                    for (const auto& [aname, arect] : *out_own_grid_areas) {
                        if (arect.col_start > 0) append_area_line(nx.col_lines, aname + "-start", arect.col_start - 1);
                        if (arect.col_end > 0) append_area_line(nx.col_lines, aname + "-end", arect.col_end - 1);
                        if (arect.row_start > 0) append_area_line(nx.row_lines, aname + "-start", arect.row_start - 1);
                        if (arect.row_end > 0) append_area_line(nx.row_lines, aname + "-end", arect.row_end - 1);
                    }
                }
            }
        }
    }
    if (auto it = prop_map.find("grid-area"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("grid-area", false, w);
        if (mode == 1) {
            style.grid_row_start = parent_style.grid_row_start;
            style.grid_col_start = parent_style.grid_col_start;
            style.grid_row_end = parent_style.grid_row_end;
            style.grid_col_end = parent_style.grid_col_end;
            ext.grid_row_end_is_span = parent_ext.grid_row_end_is_span;
            ext.grid_col_end_is_span = parent_ext.grid_col_end_is_span;
            set_placement_side(false, false, inherit_parent_placement_side(false, false, parent_style.grid_row_start, false));
            set_placement_side(true, false, inherit_parent_placement_side(true, false, parent_style.grid_col_start, false));
            set_placement_side(false, true, inherit_parent_placement_side(false, true, parent_style.grid_row_end, parent_ext.grid_row_end_is_span));
            set_placement_side(true, true, inherit_parent_placement_side(true, true, parent_style.grid_col_end, parent_ext.grid_col_end_is_span));
        } else if (mode == 2) {
            style.grid_row_start = 0; style.grid_col_start = 0;
            style.grid_row_end = 0; style.grid_col_end = 0;
            ext.grid_row_end_is_span = false; ext.grid_col_end_is_span = false;
            ParsedPlacementSide auto_sp{}; auto_sp.is_auto = true;
            set_placement_side(false, false, auto_sp); set_placement_side(true, false, auto_sp);
            set_placement_side(false, true, auto_sp); set_placement_side(true, true, auto_sp);
        } else if (w != nullptr) {
            if (w->tokens.size() == 1U && w->tokens[0].kind == TokenKind::Ident) {
                auto git = parent_grid_areas.find(w->tokens[0].text);
                if (git != parent_grid_areas.end()) {
                    style.grid_row_start = git->second.row_start;
                    style.grid_row_end = git->second.row_end;
                    style.grid_col_start = git->second.col_start;
                    style.grid_col_end = git->second.col_end;
                } else if (out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                    ParsedPlacementSide s1{}, e1{}, s2{}, e2{};
                    s1.num = 1; s1.ident = w->tokens[0].text + "-start";
                    e1.num = 1; e1.ident = w->tokens[0].text + "-end";
                    s2 = s1; e2 = e1;
                    set_placement_side(true, false, s1);
                    set_placement_side(true, true, e1);
                    set_placement_side(false, false, s2);
                    set_placement_side(false, true, e2);
                }
            }
        }
    }
    if (auto it = prop_map.find("content"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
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
                else out_tree->content_values.erase(node);
            }
        } else if (out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
            out_tree->content_values.erase(node);
        }
    } else if (out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
        out_tree->content_values.erase(node);
    }
    /* CSS Grid Level 2 §2.1: A grid item that establishes an independent formatting context
     * (contain: layout/paint, container-type: size/inline-size, or out-of-flow absolute/fixed)
     * cannot be a subgrid; `subgrid` behaves as `none`. */
    const bool self_is_grid =
        (style.display == GRAVITY_DISPLAY_GRID || style.display == GRAVITY_DISPLAY_INLINE_GRID);
    const bool parent_is_grid =
        (parent_style.display == GRAVITY_DISPLAY_GRID || parent_style.display == GRAVITY_DISPLAY_INLINE_GRID);
    if (ext.is_grid_lanes && !ext.grid_rows_masonry && !ext.grid_cols_masonry) {
        const bool has_cols = (style.grid_cols_count > 0U || ext.grid_col_auto_repeat.mode != 0U ||
                               ext.grid_is_subgrid_cols);
        const bool has_rows = (style.grid_rows_count > 0U || ext.grid_row_auto_repeat.mode != 0U ||
                               ext.grid_is_subgrid_rows);
        if (has_cols && !has_rows) {
            ext.grid_rows_masonry = true;
        } else if (has_rows && !has_cols) {
            ext.grid_cols_masonry = true;
        } else {
            ext.grid_rows_masonry = true;
        }
    }
    if ((ext.grid_is_subgrid_cols || ext.grid_is_subgrid_rows) &&
        ((self_is_grid && !parent_is_grid) ||
         style.position == GRAVITY_POSITION_ABSOLUTE || style.position == GRAVITY_POSITION_FIXED ||
         (ext.contain_flags & (GRAVITY_CONTAIN_LAYOUT | GRAVITY_CONTAIN_PAINT)) != 0U ||
         ext.container_type == GRAVITY_CONTAINER_SIZE ||
         ext.container_type == GRAVITY_CONTAINER_INLINE_SIZE)) {
        if (out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
            auto git = out_tree->node_grid_extras.find(node);
            if (git != out_tree->node_grid_extras.end()) {
                if (ext.grid_is_subgrid_cols) git->second.col_lines = {};
                if (ext.grid_is_subgrid_rows) git->second.row_lines = {};
            }
        }
        ext.grid_is_subgrid_cols = false;
        ext.grid_is_subgrid_rows = false;
    }
    if (auto it = prop_map.find("animation-name"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            std::string nm;
            if (w->tokens.size() == 1U && w->tokens[0].kind == TokenKind::Ident &&
                ascii_lower(w->tokens[0].text) != "none") {
                nm = w->tokens[0].text;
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
            if (!nm.empty()) {
                const size_t n = std::min(nm.size(), static_cast<size_t>(GRAVITY_CSS_ANIM_NAME_MAX - 1));
                std::memcpy(style.animation_name, nm.data(), n);
                style.animation_name[n] = '\0';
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
    float anim_delay_sec = 0.0F;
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
    if (gravity_dom_is_top_layer(doc, node) || gravity_dom_is_popover_open(doc, node)) {
        ext.overlay_auto = true;
    } else if (auto it = prop_map.find("overlay"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            const std::string ov = ident_lower(w->tokens);
            if (ov == "auto") ext.overlay_auto = true;
            else if (ov == "none") ext.overlay_auto = false;
        }
    }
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
    if (out_tree != nullptr && node != GRAVITY_NODE_INVALID && style.animation_name[0] != '\0') {
        out_tree->pre_anim_styles[node] = style;
    }
    apply_keyframe_animation(prop_map, sheets, opts, elem_ctx, font_metric_hint, anim_delay_sec,
                             node, out_tree, style, ext, layer_reg);
    if (auto it = prop_map.find("scroll-snap-type"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            std::vector<std::string> kws;
            for (const Token& tk : w->tokens) {
                if (tk.kind == TokenKind::Ident) kws.push_back(ascii_lower(tk.text));
            }
            if (!kws.empty() && kws[0] != "none") {
                const bool vert = (ext.writing_mode != GRAVITY_WM_HORIZONTAL_TB);
                uint8_t ax = static_cast<uint8_t>(GRAVITY_SCROLL_SNAP_AXIS_NONE);
                if (kws[0] == "x") ax = static_cast<uint8_t>(GRAVITY_SCROLL_SNAP_AXIS_X);
                else if (kws[0] == "y") ax = static_cast<uint8_t>(GRAVITY_SCROLL_SNAP_AXIS_Y);
                else if (kws[0] == "inline") {
                    ax = static_cast<uint8_t>(vert ? GRAVITY_SCROLL_SNAP_AXIS_Y
                                                   : GRAVITY_SCROLL_SNAP_AXIS_X);
                } else if (kws[0] == "block") {
                    ax = static_cast<uint8_t>(vert ? GRAVITY_SCROLL_SNAP_AXIS_X
                                                   : GRAVITY_SCROLL_SNAP_AXIS_Y);
                } else if (kws[0] == "both") {
                    ax = static_cast<uint8_t>(GRAVITY_SCROLL_SNAP_AXIS_X |
                                              GRAVITY_SCROLL_SNAP_AXIS_Y);
                }
                ext.scroll_snap_axis = ax;
                ext.scroll_snap_strictness = static_cast<uint8_t>(
                    (kws.size() >= 2U && kws[1] == "mandatory")
                        ? GRAVITY_SCROLL_SNAP_STRICT_MANDATORY
                        : GRAVITY_SCROLL_SNAP_STRICT_PROXIMITY);
            }
        }
    }
    if (auto it = prop_map.find("scroll-snap-align"); it != prop_map.end()) {
        if (const CandidateDecl* w = select_winning_candidate(it->second)) {
            auto parse_align = [](const std::string& s) -> uint8_t {
                if (s == "start") return static_cast<uint8_t>(GRAVITY_SCROLL_SNAP_ALIGN_START);
                if (s == "center") return static_cast<uint8_t>(GRAVITY_SCROLL_SNAP_ALIGN_CENTER);
                if (s == "end") return static_cast<uint8_t>(GRAVITY_SCROLL_SNAP_ALIGN_END);
                return static_cast<uint8_t>(GRAVITY_SCROLL_SNAP_ALIGN_NONE);
            };
            std::vector<std::string> kws;
            for (const Token& tk : w->tokens) {
                if (tk.kind == TokenKind::Ident) kws.push_back(ascii_lower(tk.text));
            }
            if (!kws.empty()) {
                const uint8_t b_al = parse_align(kws[0]);
                const uint8_t i_al = (kws.size() >= 2U) ? parse_align(kws[1]) : b_al;
                const bool vert = (ext.writing_mode != GRAVITY_WM_HORIZONTAL_TB);
                ext.scroll_snap_align_y = vert ? i_al : b_al;
                ext.scroll_snap_align_x = vert ? b_al : i_al;
            }
        }
    }
    if (out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
        const bool any_extra =
            extra_vals.has_tab_size || extra_vals.has_letter_spacing || extra_vals.has_word_spacing ||
            extra_vals.orphans != 2 || extra_vals.widows != 2 ||
            extra_vals.has_image_resolution || extra_vals.has_translate;
        if (any_extra) {
            out_tree->extra_css_values[node] = extra_vals;
        } else {
            out_tree->extra_css_values.erase(node);
        }
    }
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
                       std::vector<std::string>& scope_created_names,
                       const GravityCssCalcContext* calc_ctx = nullptr,
                       std::string* out_counter_increment = nullptr) {
    if (out_counter_increment != nullptr) out_counter_increment->clear();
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
            const auto pairs = parse_counter_pairs(w->tokens, 1);
            for (size_t pi = 0U; pi < pairs.size(); ++pi) {
                const auto& [name, inc] = pairs[pi];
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
}

std::string format_counter_value_resolved(int32_t value,
                                          std::string_view style_name,
                                          const std::vector<const GravityCssStylesheet*>* sheets,
                                          const GlobalLayerRegistry* layer_reg) {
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

bool eval_container_queries_for_node(
    const StyleRule& rule,
    const GravityDocument* doc,
    GravityNodeId node,
    const GravityStyleTree* tree,
    const std::unordered_map<GravityNodeId, GravityCssContainerSizeEntry>* container_sizes,
    const GravityCssResolveOptions& opts) {
    if (rule.container_queries.empty()) return true;
    if (container_sizes == nullptr || tree == nullptr) return false;
    for (const ContainerConditionClause& clause : rule.container_queries) {
        bool matched_clause = false;
        for (GravityNodeId anc = gravity_dom_node_parent(doc, node);
             anc != GRAVITY_NODE_INVALID;
             anc = gravity_dom_node_parent(doc, anc)) {
            if (gravity_dom_node_kind(doc, anc) != GRAVITY_NODE_ELEMENT ||
                anc >= tree->ext_styles.size()) {
                continue;
            }
            const GravityComputedStyleExt& aext = tree->ext_styles[anc];
            if (aext.container_type != GRAVITY_CONTAINER_INLINE_SIZE &&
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
            auto sit = container_sizes->find(anc);
            if (sit == container_sizes->end()) return false;
            const GravityCssContainerSizeEntry& ce = sit->second;
            matched_clause = eval_container_query(
                clause.query_text, ce.width_px, ce.height_px, ce.vertical_writing_mode, opts);
            break;
        }
        if (!matched_clause) return false;
    }
    return true;
}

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
    bool* out_from_part = nullptr) {
    out_spec = GravityCssSpecificity{};
    out_visited = false;
    out_scope_prox = UINT32_MAX;
    if (out_from_part != nullptr) *out_from_part = false;
    if (!rule.media_query.empty() && !eval_media_query(rule.media_query, opts)) {
        return false;
    }
    if (!eval_container_queries_for_node(rule, doc, node, tree, container_sizes, opts)) {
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
            if (selector_matches_element_with_state(
                    sel, doc, node, parent_bloom, target_pseudo,
                    opts.interaction_states, opts.interaction_state_count, target_frag,
                    GRAVITY_NODE_INVALID, eff_shadow_scope, has_cache)) {
                if (!matched || gravity_css_specificity_pack(sel.specificity) >
                                    gravity_css_specificity_pack(out_spec)) {
                    out_spec = sel.specificity;
                    out_visited = selector_contains_visited(sel);
                    if (out_from_part != nullptr) {
                        *out_from_part = (sel.pseudo_element == PseudoElementKind::Part);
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
                                     VarMap* out_pseudo_vars = nullptr) {
    out_has_pseudo = false;
    out_pseudo_text.clear();
    out_pseudo_url.clear();

    PropMap prop_map;
    size_t total_expansions = 0U;
    bool any_rule_matched = false;
    VarMap pseudo_vars = parent_vars;
    const VarMap& active_vars =
        (target_pseudo == PseudoElementKind::Backdrop) ? pseudo_vars : parent_vars;
    const std::string_view target_frag(
        opts.target_fragment.data != nullptr ? opts.target_fragment.data : "",
        opts.target_fragment.length);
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
    for (size_t si = 0U; si < sheets.size(); ++si) {
        const GravityCssStylesheet* sheet = sheets[si];
        if (sheet == nullptr) continue;
        const GravityNodeId sh_scope = (si < sheet_scopes.size()) ? sheet_scopes[si] : GRAVITY_NODE_INVALID;
        for (size_t ri = 0U; ri < sheet->rules.size(); ++ri) {
            const StyleRule& rule = sheet->rules[ri];
            if (rule.is_starting_style) continue;
            GravityCssSpecificity best_spec{};
            bool unused_visited = false;
            uint32_t scope_prox = UINT32_MAX;
            if (!match_style_rule_on_node(
                    rule, doc, node, parent_bloom, target_pseudo, opts, target_frag, out_tree,
                    container_sizes, best_spec, unused_visited, scope_prox, sh_scope, has_cache)) {
                continue;
            }
            any_rule_matched = true;
            if (target_pseudo == PseudoElementKind::Backdrop) {
                for (const Declaration& d : rule.declarations) {
                    if (!d.name_lower.starts_with("--")) continue;
                    std::vector<Token> expanded;
                    std::unordered_set<std::string> visiting;
                    if (substitute_vars_and_attr(d.value_tokens, pseudo_vars, doc, node,
                                                 opts.prefers_dark_color_scheme, 0U,
                                                 opts.max_var_expansions, total_expansions,
                                                 visiting, expanded)) {
                        pseudo_vars[d.name_lower] = std::move(expanded);
                    }
                }
            }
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
                k.scope_proximity = scope_prox;
                k.sheet_index = static_cast<uint32_t>(si);
                k.source_order = rule.source_order;
                k.decl_index = di;
                k.rule_uid = (static_cast<uint64_t>(si + 1U) << 32U) | static_cast<uint64_t>(ri + 1U);
                std::vector<Token> expanded;
                std::unordered_set<std::string> visiting;
                if (substitute_vars_and_attr(d.value_tokens, active_vars, doc, node,
                                             opts.prefers_dark_color_scheme, 0U,
                                             opts.max_var_expansions, total_expansions,
                                             visiting, expanded)) {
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

    if (require_content) {
        auto content_it = prop_map.find("content");
        if (content_it == prop_map.end()) return;
        const CandidateDecl* content_win = select_winning_candidate(content_it->second);
        if (content_win == nullptr || !is_valid_content_value(content_win->tokens)) return;
        if (is_keyword_token(content_win->tokens, "none") ||
            is_keyword_token(content_win->tokens, "normal") ||
            is_keyword_token(content_win->tokens, "unset") ||
            is_keyword_token(content_win->tokens, "initial")) {
            return;
        }
        apply_counter_ops(prop_map, counters, scope_created);
        out_pseudo_text = eval_content_tokens(content_win->tokens, doc, node, counters, &sheets, &layer_reg);
        out_pseudo_url = extract_first_url_token(content_win->tokens);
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

    out_has_pseudo = true;
    out_pseudo_style = initial_style;
    out_pseudo_style.color = parent_style.color;
    out_pseudo_style.font_size_px = parent_style.font_size_px;
    out_pseudo_style.line_height_px = parent_style.line_height_px;
    out_pseudo_style.font_weight = parent_style.font_weight;
    out_pseudo_style.direction = parent_style.direction;
    GravityComputedStyleExt pseudo_ext = parent_ext;
    apply_resolved_properties(prop_map, node, parent_style, parent_ext,
                              initial_style, initial_ext, opts, parent_grid_areas, sheets,
                              nullptr, nullptr, out_pseudo_style, pseudo_ext,
                              opts.root_font_px > 0.0F ? opts.root_font_px
                                                       : static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX),
                              false, false, doc, false, false, 0.0F, &layer_reg);
    if (out_pseudo_ext != nullptr) *out_pseudo_ext = pseudo_ext;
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

void resolve_single_node_styles(const GravityDocument* doc,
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
                                const std::vector<GravityNodeId>& sheet_scopes,
                                const std::unordered_map<GravityNodeId, GravityCssContainerSizeEntry>* container_sizes,
                                const GravityCssResolveOptions& opts,
                                const GravityComputedStyle& initial_style,
                                const GravityComputedStyleExt& initial_ext,
                                GravityStyleTree* out_tree,
                                std::unordered_map<GravityNodeId, VarMap>& slot_var_map,
                                bool in_html_border_table,
                                float resolved_root_font_px,
                                HtmlTableRulesKind in_table_rules,
                                float in_table_cellpadding_px,
                                bool in_display_none,
                                bool in_flex_or_grid_fc,
                                VarMap& out_node_vars,
                                uint64_t& out_self_bloom,
                                GridAreaMap& out_grid_areas,
                                std::vector<std::string>& child_created_counters,
                                bool& out_child_in_html_border_table,
                                float& out_child_root_font_px,
                                HtmlTableRulesKind& out_child_table_rules,
                                float& out_child_table_cellpadding_px,
                                bool& out_child_in_display_none,
                                bool& out_child_in_flex_or_grid_fc,
                                HasEvalCache* has_cache,
                                uint32_t pre_sib_idx = 0U,
                                uint32_t pre_sib_cnt = 0U) {
    if (node == GRAVITY_NODE_INVALID) return;
    const GravityNodeKind kind = gravity_dom_node_kind(doc, node);

    GravityComputedStyle style = initial_style;
    GravityComputedStyleExt ext = initial_ext;
    VarMap& node_vars = out_node_vars;
    node_vars = parent_vars;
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
    GridAreaMap& own_grid_areas = out_grid_areas;
    own_grid_areas.clear();
    child_created_counters.clear();
    const std::string_view target_frag(
        opts.target_fragment.data != nullptr ? opts.target_fragment.data : "",
        opts.target_fragment.length);
    bool child_in_html_border_table = in_html_border_table;
    float child_root_font_px = resolved_root_font_px;
    HtmlTableRulesKind child_table_rules = in_table_rules;
    float child_table_cellpadding_px = in_table_cellpadding_px;

    if (kind == GRAVITY_NODE_ELEMENT) {
        const std::string tag = ascii_lower(
            gravity_dom_node_tag_name(doc, node).data != nullptr
                ? std::string_view{gravity_dom_node_tag_name(doc, node).data,
                                   gravity_dom_node_tag_name(doc, node).length}
                : std::string_view{});
        bloom_add_string(self_bloom, tag);

        /* HTML presentational fallbacks (`dir`, `table border/cellspacing/cellpadding/rules/frame`) */
        GravityComputedStyle inherited_base = parent_style;
        GravityComputedStyleExt inherited_ext_base = parent_ext;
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
            const Declaration* decl;
            Declaration inline_storage;
            bool is_custom = false;
        };
        std::vector<std::pair<std::string, RawCand>> raw_decls;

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
             tag == "video" || tag == "canvas" || tag == "table" || tag == "td" || tag == "th");
        auto try_push_dim_attr = [&](std::string_view attr_val, const char* css_prop) {
            std::string trimmed(attr_val);
            size_t b = 0U;
            while (b < trimmed.size() && (trimmed[b] == ' ' || trimmed[b] == '\t' || trimmed[b] == '\n' || trimmed[b] == '\r')) ++b;
            size_t e = trimmed.size();
            while (e > b && (trimmed[e - 1U] == ' ' || trimmed[e - 1U] == '\t' || trimmed[e - 1U] == '\n' || trimmed[e - 1U] == '\r')) --e;
            if (b >= e) return;
            const std::string_view sv(trimmed.data() + b, e - b);
            char* ep = nullptr;
            const double num = std::strtod(std::string(sv).c_str(), &ep);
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
        for (uint32_t pi = 0U; pi < pres_decls.size(); ++pi) {
            CascadeKey pk{};
            pk.tier = compute_tier(GRAVITY_CSS_ORIGIN_AUTHOR, false, false);
            pk.is_pres_hint = true;
            pk.decl_index = pi;
            pk.rule_uid = static_cast<uint64_t>(pi + 1U);
            raw_decls.push_back(
                {pres_decls[pi].name_lower, RawCand{pk, nullptr, pres_decls[pi], false}});
        }

        /* Match stylesheet rules using precomputed ancestor Bloom mask, @container, and @scope */
        std::vector<std::pair<std::string, RawCand>> starting_raw_decls;
        bool has_starting_match = false;
        for (size_t si = 0U; si < sheets.size(); ++si) {
            const GravityCssStylesheet* sheet = sheets[si];
            if (sheet == nullptr) continue;
            const GravityNodeId sh_scope = (si < sheet_scopes.size()) ? sheet_scopes[si] : GRAVITY_NODE_INVALID;
            for (size_t ri = 0U; ri < sheet->rules.size(); ++ri) {
                const StyleRule& rule = sheet->rules[ri];
                GravityCssSpecificity best_spec{};
                bool best_visited = false;
                bool best_from_part = false;
                uint32_t scope_prox = UINT32_MAX;
                if (!match_style_rule_on_node(
                        rule, doc, node, parent_bloom, PseudoElementKind::None, opts, target_frag,
                        out_tree, container_sizes, best_spec, best_visited, scope_prox, sh_scope,
                        has_cache, &best_from_part)) {
                    continue;
                }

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
                    dst_vec.push_back({d.name_lower, RawCand{k, &d, {}, d.name_lower.starts_with("--")}});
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
                k.rule_uid = UINT64_MAX;
                const std::string nm = inline_decls[di].name_lower;
                raw_decls.push_back(
                    {nm, RawCand{k, nullptr, inline_decls[di], nm.starts_with("--")}});
            }
        }

        /* Pass A: resolve winning custom properties (--*) + validate @property syntax + expand var()/attr()/if() */
        std::unordered_map<std::string, std::vector<CandidateDecl>> custom_cands;
        for (const auto& entry : raw_decls) {
            if (!entry.second.is_custom) continue;
            const Declaration& d = entry.second.decl != nullptr ? *entry.second.decl
                                                                : entry.second.inline_storage;
            custom_cands[entry.first].push_back(CandidateDecl{entry.second.key, d.value_tokens});
        }
        auto has_subst_fn = [](const std::vector<Token>& toks) -> bool {
            for (const Token& tk : toks) {
                if (tk.kind == TokenKind::Function) {
                    const std::string fn = ascii_lower(tk.text);
                    if (fn == "var" || fn == "attr" || fn == "if") return true;
                }
            }
            return false;
        };
        std::unordered_set<std::string> inherited_flag_vars;
        std::vector<std::string> set_var_order;
        for (auto& [var_name, cvec] : custom_cands) {
            if (const CandidateDecl* w = select_winning_candidate(cvec)) {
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
        for (size_t pass = 0U; pass < 4U && !set_var_order.empty(); ++pass) {
            bool changed = false;
            for (const std::string& vname : set_var_order) {
                auto it = node_vars.find(vname);
                if (it == node_vars.end()) continue;
                if (!has_subst_fn(it->second)) continue;
                std::vector<Token> expanded;
                std::unordered_set<std::string> visiting_c;
                visiting_c.insert(vname);
                size_t exp_cnt = 0U;
                if (substitute_vars_and_attr(it->second, node_vars, doc, node,
                                             opts.prefers_dark_color_scheme, 0U,
                                             opts.max_var_expansions, exp_cnt, visiting_c,
                                             expanded, &parent_vars, &inherited_flag_vars)) {
                    auto prit = prop_rules.find(vname);
                    if (prit == prop_rules.end() ||
                        validate_property_value_syntax(prit->second.syntax, expanded,
                                                       opts.prefers_dark_color_scheme)) {
                        it->second = std::move(expanded);
                        changed = true;
                    } else {
                        node_vars.erase(it);
                    }
                } else {
                    node_vars.erase(it);
                }
            }
            if (!changed) break;
        }
        if (out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
            if (node_vars.empty()) {
                out_tree->custom_vars.erase(node);
            } else {
                auto& cv_map = out_tree->custom_vars[node];
                cv_map.clear();
                for (const auto& [vn, vtoks] : node_vars) {
                    const auto tc = trim_ws_token_edges(vtoks);
                    cv_map[vn] = serialize_token_slice(tc, 0U, tc.size());
                }
            }
        }

        /* Apply active @keyframes custom property interpolation before Pass B substitution */
        {
            PropMap anim_probe;
            for (const auto& entry : raw_decls) {
                if (entry.first == "animation" || entry.first == "animation-name" ||
                    entry.first == "animation-duration" || entry.first == "animation-delay" ||
                    entry.first == "animation-iteration-count") {
                    const Declaration& d = entry.second.decl != nullptr ? *entry.second.decl
                                                                        : entry.second.inline_storage;
                    collect_expanded_declaration(anim_probe, entry.first, d.value_tokens,
                                                 entry.second.key);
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
                            kf_sib_idx, kf_sib_cnt};
                        for (const Declaration& kd0 : ks0->declarations) {
                            if (!kd0.name_lower.starts_with("--")) continue;
                            const std::string& vname = kd0.name_lower;
                            const Declaration* kd1 = nullptr;
                            for (const Declaration& d1c : ks1->declarations) {
                                if (d1c.name_lower == vname) kd1 = &d1c;
                            }
                            auto resolve_var_len = [&](const Declaration* d, float& out_px,
                                                       std::string& out_unit) -> bool {
                                const std::vector<Token>* toks = nullptr;
                                if (d == nullptr || is_keyword_token(d->value_tokens, "revert-layer") ||
                                    is_keyword_token(d->value_tokens, "revert")) {
                                    auto vit = node_vars.find(vname);
                                    if (vit == node_vars.end()) return false;
                                    toks = &vit->second;
                                } else {
                                    toks = &d->value_tokens;
                                }
                                GravityCssLength lv{};
                                if (parse_length_from_tokens(*toks, cctx, false, lv) &&
                                    lv.unit == GRAVITY_LEN_PX) {
                                    out_px = lv.value;
                                    out_unit = "px";
                                    return true;
                                }
                                return false;
                            };
                            float p0 = 0.0F, p1 = 0.0F;
                            std::string u0, u1;
                            if (resolve_var_len(&kd0, p0, u0) && resolve_var_len(kd1, p1, u1)) {
                                const float v = p0 + (p1 - p0) * lt;
                                node_vars[vname] = {Token{TokenKind::Dimension, std::to_string(v),
                                                          "px", static_cast<double>(v), false,
                                                          false, '\0'}};
                            }
                        }
                    }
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
            if (!substitute_vars_and_attr(d.value_tokens, node_vars, doc, node,
                                          opts.prefers_dark_color_scheme, 0U,
                                          opts.max_var_expansions, total_expansions,
                                          visiting, expanded)) {
                collect_expanded_declaration(
                    prop_map, entry.first,
                    {Token{TokenKind::Ident, "unset", {}, 0.0, false, false, '\0'}},
                    entry.second.key);
                continue;
            }
            collect_expanded_declaration(prop_map, entry.first, expanded, entry.second.key);
        }

        const bool is_root_elem =
            (gravity_dom_node_parent(doc, node) == gravity_document_root(doc));
        const bool is_th_elem =
            gravity_str_eq_ascii_ci(gravity_dom_node_tag_name(doc, node), GravityStrSpan{"th", 2U});
        uint32_t cnt_sib_idx = 1U;
        uint32_t cnt_sib_cnt = 1U;
        if (pre_sib_cnt > 0U) {
            cnt_sib_idx = pre_sib_idx;
            cnt_sib_cnt = pre_sib_cnt;
        } else {
            compute_elem_sibling_pos(doc, node, cnt_sib_idx, cnt_sib_cnt);
        }
        const GravityCssCalcContext cnt_ctx{
            opts.viewport_width_px, opts.viewport_height_px, resolved_root_font_px,
            style.font_size_px, 0.0F, 0U, 0U, cnt_sib_idx, cnt_sib_cnt};
        std::string counter_inc_text;
        apply_counter_ops(prop_map, counters, parent_scope_created, &cnt_ctx, &counter_inc_text);
        if (!counter_inc_text.empty() && out_tree != nullptr) {
            out_tree->counter_increment_texts[node] = std::move(counter_inc_text);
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
        apply_resolved_properties(prop_map, node, inherited_base, inherited_ext_base,
                                  initial_style, initial_ext, opts, parent_grid_areas, sheets,
                                  out_tree, &own_grid_areas, style, ext,
                                  resolved_root_font_px, is_root_elem, is_th_elem, doc,
                                  in_display_none, in_flex_or_grid_fc, root_lh_px, &layer_reg,
                                  container_sizes, pre_sib_idx, pre_sib_cnt);
        if (is_root_elem) {
            child_root_font_px = style.font_size_px;
        }
        if (node < out_tree->styles.size()) {
            out_tree->styles[node] = style;
            out_tree->ext_styles[node] = ext;
            if (has_starting_match) {
                ext.has_starting_style = true;
                out_tree->ext_styles[node].has_starting_style = true;
                PropMap st_map = prop_map;
                size_t st_exp = 0U;
                for (const auto& sentry : starting_raw_decls) {
                    if (sentry.second.is_custom) continue;
                    const Declaration& sd = sentry.second.decl != nullptr
                                                ? *sentry.second.decl
                                                : sentry.second.inline_storage;
                    std::vector<Token> expanded;
                    std::unordered_set<std::string> visiting;
                    if (substitute_vars_and_attr(sd.value_tokens, node_vars, doc, node,
                                                 opts.prefers_dark_color_scheme, 0U,
                                                 opts.max_var_expansions, st_exp, visiting, expanded)) {
                        collect_expanded_declaration(st_map, sentry.first, expanded, sentry.second.key);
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
            auto has_pm = [pm](PseudoElementKind k) noexcept -> bool {
                return (pm & (1U << static_cast<uint32_t>(k))) != 0U;
            };
            if (style.display != GRAVITY_DISPLAY_NONE) {
                if (has_pm(PseudoElementKind::Before)) {
                    bool hb = false;
                    resolve_pseudo_element_for_node(
                        doc, node, parent_bloom, PseudoElementKind::Before, style, ext, node_vars,
                        initial_style, initial_ext, opts, parent_grid_areas, layer_reg, counters,
                        child_created_counters, sheets, sheet_scopes, container_sizes, out_tree, true, hb,
                        out_tree->before_styles[node], out_tree->before_texts[node],
                        out_tree->before_content_urls[node], has_cache);
                    out_tree->has_before[node] = hb;
                }
                if (has_pm(PseudoElementKind::After)) {
                    bool ha = false;
                    resolve_pseudo_element_for_node(
                        doc, node, parent_bloom, PseudoElementKind::After, style, ext, node_vars,
                        initial_style, initial_ext, opts, parent_grid_areas, layer_reg, counters,
                        child_created_counters, sheets, sheet_scopes, container_sizes, out_tree, true, ha,
                        out_tree->after_styles[node], out_tree->after_texts[node],
                        out_tree->after_content_urls[node], has_cache);
                    out_tree->has_after[node] = ha;
                }
                if (has_pm(PseudoElementKind::Marker)) {
                    bool hm = false;
                    GravityComputedStyle mstyle{};
                    std::string mtext;
                    std::string murl;
                    resolve_pseudo_element_for_node(
                        doc, node, parent_bloom, PseudoElementKind::Marker, style, ext, node_vars,
                        initial_style, initial_ext, opts, parent_grid_areas, layer_reg, counters,
                        child_created_counters, sheets, sheet_scopes, container_sizes, out_tree, false, hm, mstyle, mtext, murl, has_cache);
                    if (hm) {
                        out_tree->marker_styles[node] = mstyle;
                        if (!mtext.empty()) out_tree->marker_texts[node] = std::move(mtext);
                    }
                }
                if (has_pm(PseudoElementKind::Placeholder)) {
                    bool hp = false;
                    GravityComputedStyle pstyle{};
                    std::string ptext;
                    std::string purl;
                    resolve_pseudo_element_for_node(
                        doc, node, parent_bloom, PseudoElementKind::Placeholder, style, ext, node_vars,
                        initial_style, initial_ext, opts, parent_grid_areas, layer_reg, counters,
                        child_created_counters, sheets, sheet_scopes, container_sizes, out_tree, false, hp, pstyle, ptext, purl, has_cache);
                    if (hp) out_tree->placeholder_styles[node] = pstyle;
                }
                if (has_pm(PseudoElementKind::FirstLine)) {
                    bool hfl = false;
                    GravityComputedStyle flstyle{};
                    std::string fltext;
                    std::string flurl;
                    resolve_pseudo_element_for_node(
                        doc, node, parent_bloom, PseudoElementKind::FirstLine, style, ext, node_vars,
                        initial_style, initial_ext, opts, parent_grid_areas, layer_reg, counters,
                        child_created_counters, sheets, sheet_scopes, container_sizes, out_tree, false, hfl, flstyle, fltext, flurl, has_cache);
                    if (hfl) out_tree->first_line_styles[node] = flstyle;
                }
                if (has_pm(PseudoElementKind::FirstLetter)) {
                    bool hflet = false;
                    GravityComputedStyle fletstyle{};
                    std::string flettext;
                    std::string fleturl;
                    resolve_pseudo_element_for_node(
                        doc, node, parent_bloom, PseudoElementKind::FirstLetter, style, ext, node_vars,
                        initial_style, initial_ext, opts, parent_grid_areas, layer_reg, counters,
                        child_created_counters, sheets, sheet_scopes, container_sizes, out_tree, false, hflet, fletstyle, flettext, fleturl, has_cache);
                    if (hflet) out_tree->first_letter_styles[node] = fletstyle;
                }
                if (has_pm(PseudoElementKind::Backdrop) ||
                    gravity_dom_is_top_layer(doc, node) ||
                    gravity_dom_is_popover_open(doc, node)) {
                    bool hbd = false;
                    GravityComputedStyle bdstyle{};
                    GravityComputedStyleExt bdext{};
                    VarMap bdvars;
                    std::string bdtext;
                    std::string bdurl;
                    resolve_pseudo_element_for_node(
                        doc, node, parent_bloom, PseudoElementKind::Backdrop, style, ext, node_vars,
                        initial_style, initial_ext, opts, parent_grid_areas, layer_reg, counters,
                        child_created_counters, sheets, sheet_scopes, container_sizes, out_tree, false,
                        hbd, bdstyle, bdtext, bdurl, has_cache, &bdext, &bdvars);
                    if (hbd) {
                        out_tree->backdrop_styles[node] = bdstyle;
                        out_tree->backdrop_ext_styles[node] = bdext;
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
        /* Text nodes inherit ONLY CSS inherited properties; never box/position/paint properties */
        style = initial_style;
        ext = initial_ext;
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
        ext.unicode_bidi_override = parent_ext.unicode_bidi_override;
        ext.list_style_type = parent_ext.list_style_type;
        ext.list_style_inside = parent_ext.list_style_inside;
        ext.writing_mode = parent_ext.writing_mode;
        ext.text_orientation = parent_ext.text_orientation;
        ext.text_wrap = parent_ext.text_wrap;
        ext.word_break_break_all = parent_ext.word_break_break_all;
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

    if (kind == GRAVITY_NODE_SHADOW_ROOT) {
        self_bloom = 0ULL;
    } else if (kind == GRAVITY_NODE_ELEMENT &&
               gravity_dom_node_local_name(doc, node) == GRAVITY_ATOM_SLOT) {
        slot_var_map[node] = node_vars;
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
    VarMap input_vars;
    GridAreaMap input_grid_areas;
    VarMap node_vars;
    GridAreaMap own_grid_areas;
    uint64_t self_bloom = 0ULL;
    std::vector<std::string> child_created_counters;
    bool in_html_border_table = false;
    float root_font_px = 0.0F;
    HtmlTableRulesKind table_rules = HtmlTableRulesKind::Unset;
    float table_cellpadding_px = -1.0F;
    bool in_display_none = false;
    bool in_flex_or_grid_fc = false;
    bool child_in_html_border_table = false;
    float child_root_font_px = 0.0F;
    HtmlTableRulesKind child_table_rules = HtmlTableRulesKind::Unset;
    float child_table_cellpadding_px = -1.0F;
    bool child_in_display_none = false;
    bool child_in_flex_or_grid_fc = false;
    uint32_t sibling_index = 1U;
    uint32_t sibling_count = 1U;
    bool expanded = false;
};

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
                            std::unordered_map<GravityNodeId, VarMap>& slot_var_map,
                            HasEvalCache* has_cache) {
    if (doc == nullptr || root_node == GRAVITY_NODE_INVALID) return;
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
            f.sibling_index, f.sibling_count);

        /* Release input maps on this frame early to minimize peak stack-frame heap footprint */
        f.input_vars.clear();
        f.input_grid_areas.clear();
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
        const VarMap vars_for_kids = stk[idx].node_vars;
        const GridAreaMap areas_for_kids = stk[idx].own_grid_areas;

        for (size_t ri = rev_children.size(); ri-- > 0U;) {
            const GravityNodeId ch = rev_children[ri];
            ResolveStackFrame cf;
            cf.node = ch;
            cf.parent_frame_idx = idx;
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

GravityStatus resolve_styles_core(
    const GravityDocument* doc,
    const GravityCssStylesheet* const* sheets,
    const GravityNodeId* sheet_scopes,
    size_t sheet_count,
    const GravityCssResolveOptions* options,
    const GravityCssContainerSizeEntry* container_sizes,
    size_t container_size_count,
    const GravityAllocator* allocator,
    GravityStyleTree** out_styles) {
    if (doc == nullptr || out_styles == nullptr || (sheets == nullptr && sheet_count > 0U) ||
        (container_sizes == nullptr && container_size_count > 0U)) {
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
    tree->fallback_ext.align_items_flags = GRAVITY_ALIGN_FLAG_NORMAL;
    tree->fallback_ext.align_self_flags = GRAVITY_ALIGN_FLAG_NORMAL;
    tree->fallback_ext.justify_items_flags = GRAVITY_ALIGN_FLAG_NORMAL;
    tree->fallback_ext.justify_self_flags = GRAVITY_ALIGN_FLAG_NORMAL;
    tree->fallback_ext.justify_content_flags = GRAVITY_ALIGN_FLAG_NORMAL;
    tree->fallback_ext.align_content_flags = GRAVITY_ALIGN_FLAG_NORMAL;
    tree->fallback_ext.outline_color = tree->fallback_style.color;
    tree->fallback_ext.text_decoration_color = tree->fallback_style.color;
    tree->fallback_ext.column_rule_color = tree->fallback_style.color;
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

    const size_t node_cap = gravity_document_node_count(doc) + 1U;
    tree->styles.assign(node_cap, tree->fallback_style);
    tree->ext_styles.assign(node_cap, tree->fallback_ext);
    tree->before_styles.assign(node_cap, tree->fallback_style);
    tree->after_styles.assign(node_cap, tree->fallback_style);
    tree->has_before.assign(node_cap, false);
    tree->has_after.assign(node_cap, false);
    tree->before_texts.resize(node_cap);
    tree->after_texts.resize(node_cap);
    tree->before_content_urls.resize(node_cap);
    tree->after_content_urls.resize(node_cap);

    GravityCssStylesheet* ua_sheet = nullptr;
    std::vector<const GravityCssStylesheet*> merged_sheets;
    std::vector<GravityNodeId> merged_scopes;
    if (opts.apply_ua_stylesheet) {
        if (gravity_css_parse_stylesheet(kUserAgentCss, std::strlen(kUserAgentCss),
                                         GRAVITY_CSS_ORIGIN_USER_AGENT, alloc, &ua_sheet) == GRAVITY_OK) {
            merged_sheets.push_back(ua_sheet);
            merged_scopes.push_back(GRAVITY_NODE_INVALID);
        }
    }
    for (size_t i = 0U; i < sheet_count; ++i) {
        if (sheets[i] != nullptr) {
            merged_sheets.push_back(sheets[i]);
            merged_scopes.push_back(sheet_scopes != nullptr ? sheet_scopes[i] : GRAVITY_NODE_INVALID);
        }
    }

    GlobalLayerRegistry layer_reg;
    layer_reg.build(merged_sheets);

    PropertyRuleMap prop_rules;
    std::unordered_map<std::string, uint32_t> prop_rule_ranks;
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

    std::unordered_map<GravityNodeId, GravityCssContainerSizeEntry> cq_map;
    if (container_sizes != nullptr && container_size_count > 0U) {
        cq_map.reserve(container_size_count);
        for (size_t i = 0U; i < container_size_count; ++i) {
            cq_map[container_sizes[i].container_node] = container_sizes[i];
        }
    }

    uint32_t active_pseudo_mask = 0U;
    bool has_visited_selector = false;
    for (const GravityCssStylesheet* sh : merged_sheets) {
        if (sh == nullptr) continue;
        for (const auto& r : sh->rules) {
            for (const auto& sel : r.selectors) {
                if (sel.pseudo_element != PseudoElementKind::None) {
                    active_pseudo_mask |= (1U << static_cast<uint32_t>(sel.pseudo_element));
                }
                if (selector_contains_visited(sel)) has_visited_selector = true;
            }
            for (const auto& sb : r.scopes) {
                for (const auto& ss : sb.start_selectors) {
                    if (selector_contains_visited(ss)) has_visited_selector = true;
                }
                for (const auto& ls : sb.limit_selectors) {
                    if (selector_contains_visited(ls)) has_visited_selector = true;
                }
            }
        }
    }
    tree->active_pseudo_mask = active_pseudo_mask;

    const GravityComputedStyle initial = tree->fallback_style;
    const GravityComputedStyleExt initial_ext = tree->fallback_ext;
    CounterTable counters;
    std::vector<std::string> root_counters;
    std::unordered_map<GravityNodeId, VarMap> slot_var_map;
    HasEvalCache has_cache;
    resolve_node_iterative(doc, gravity_document_root(doc), initial, initial_ext, layer_reg,
                           prop_rules, counters, root_counters, merged_sheets, merged_scopes,
                           cq_map.empty() ? nullptr : &cq_map, opts, tree, slot_var_map, &has_cache);

    static thread_local bool in_cssom_unvisited_pass = false;
    if (!in_cssom_unvisited_pass && has_visited_selector && opts.interaction_states != nullptr) {
        bool has_vis_node = false;
        for (size_t i = 0U; i < opts.interaction_state_count; ++i) {
            if ((opts.interaction_states[i].state_bits & GRAVITY_STATE_VISITED) != 0U) {
                has_vis_node = true;
                break;
            }
        }
        if (has_vis_node) {
            in_cssom_unvisited_pass = true;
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
            GravityStyleTree* unvis_tree = nullptr;
            if (resolve_styles_core(doc, sheets, sheet_scopes, sheet_count, &unvis_opts,
                                    container_sizes, container_size_count, allocator,
                                    &unvis_tree) == GRAVITY_OK) {
                tree->cssom_unvisited_tree = unvis_tree;
            }
            in_cssom_unvisited_pass = false;
        }
    }

    gravity_css_stylesheet_destroy(ua_sheet);
    *out_styles = tree;
    return GRAVITY_OK;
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
    st.border_style[0] = GRAVITY_BORDER_NONE;
    st.border_style[1] = GRAVITY_BORDER_NONE;
    st.border_style[2] = GRAVITY_BORDER_NONE;
    st.border_style[3] = GRAVITY_BORDER_NONE;
    st.transform = GravityCssTransform2D{false, 1.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F};
    st.animation_iteration_count = 1.0F;
    st.opacity = 1.0F;
    st.font_size_px = fs;
    st.line_height_px = fs * static_cast<float>(GRAVITY_CSS_LINE_HEIGHT_SCALE_NUM) /
                        static_cast<float>(GRAVITY_CSS_LINE_HEIGHT_SCALE_DEN);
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

void gravity_css_stylesheet_set_implicit_scope_root(GravityCssStylesheet* sheet,
                                                    GravityNodeId owner_parent) {
    gravity::css_internal::bind_implicit_scope_roots(sheet, owner_parent);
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
    cloned->rules = imported_sheet->rules;
    cloned->keyframes = imported_sheet->keyframes;
    cloned->imports = imported_sheet->imports;
    cloned->import_metas = imported_sheet->import_metas;
    cloned->layer_order = imported_sheet->layer_order;
    cloned->layer_ops = imported_sheet->layer_ops;
    cloned->property_rules = imported_sheet->property_rules;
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

size_t gravity_css_grid_named_lines(const GravityStyleTree* tree,
                                    GravityNodeId node,
                                    bool is_col,
                                    const GravityCssGridNamedLine** out_lines,
                                    size_t* out_repeat_pattern_len,
                                    size_t* out_explicit_before_repeat) {
    if (out_lines != nullptr) *out_lines = nullptr;
    if (out_repeat_pattern_len != nullptr) *out_repeat_pattern_len = 0U;
    if (out_explicit_before_repeat != nullptr) *out_explicit_before_repeat = 0U;
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return 0U;
    const auto it = tree->node_grid_extras.find(node);
    if (it == tree->node_grid_extras.end()) return 0U;
    const auto& axis = is_col ? it->second.col_lines : it->second.row_lines;
    if (out_repeat_pattern_len != nullptr) *out_repeat_pattern_len = axis.repeat_pattern_len;
    if (out_explicit_before_repeat != nullptr) *out_explicit_before_repeat = axis.explicit_before_repeat;
    if (axis.abi_lines.empty()) return 0U;
    if (out_lines != nullptr) *out_lines = axis.abi_lines.data();
    return axis.abi_lines.size();
}

bool gravity_css_grid_placement_spec(const GravityStyleTree* tree,
                                     GravityNodeId node,
                                     bool is_col,
                                     bool is_end,
                                     GravityCssGridPlacementToken* out_tok) {
    if (out_tok == nullptr) return false;
    *out_tok = GravityCssGridPlacementToken{};
    out_tok->is_auto = true;
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return false;
    const auto it = tree->node_grid_extras.find(node);
    if (it == tree->node_grid_extras.end()) return false;
    const auto& side = is_col ? (is_end ? it->second.col_end : it->second.col_start)
                              : (is_end ? it->second.row_end : it->second.row_start);
    if (side.ident.empty() && !side.is_span) return false;
    out_tok->num = side.num;
    out_tok->is_span = side.is_span;
    out_tok->is_auto = side.is_auto;
    out_tok->has_explicit_num = side.has_explicit_num;
    out_tok->ident = side.ident.data();
    out_tok->ident_len = side.ident.size();
    return true;
}

void gravity_css_grid_area_dimensions(const GravityStyleTree* tree,
                                    GravityNodeId node,
                                    size_t* out_cols,
                                    size_t* out_rows) {
    if (out_cols != nullptr) *out_cols = 0U;
    if (out_rows != nullptr) *out_rows = 0U;
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return;
    const auto it = tree->node_grid_extras.find(node);
    if (it == tree->node_grid_extras.end()) return;
    if (out_cols != nullptr) *out_cols = it->second.area_cols;
    if (out_rows != nullptr) *out_rows = it->second.area_rows;
}

void gravity_css_grid_subgrid_meta(const GravityStyleTree* tree,
                                   GravityNodeId node,
                                   bool is_col,
                                   size_t* out_after_repeat,
                                   size_t* out_area_lines_begin) {
    if (out_after_repeat != nullptr) *out_after_repeat = 0U;
    if (out_area_lines_begin != nullptr) *out_area_lines_begin = 0U;
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) return;
    const auto it = tree->node_grid_extras.find(node);
    if (it == tree->node_grid_extras.end()) return;
    const auto& axis = is_col ? it->second.col_lines : it->second.row_lines;
    if (out_after_repeat != nullptr) *out_after_repeat = axis.explicit_after_repeat;
    if (out_area_lines_begin != nullptr) *out_area_lines_begin = axis.area_lines_begin;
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
                                          const float* used_padding_trbl_px = nullptr) {
    if (style == nullptr || out_buf == nullptr || out_cap == 0U) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    static constexpr double kSerRoundScale = 100000.0;
    static constexpr double kSerIntEps = 1e-5;
    static constexpr double kSerAlphaMax = 255.0;
    static constexpr double kSerComputedInfClamp = 1.0e7;
    static constexpr size_t kSerInitialReserve = 3072U;
    static constexpr size_t kNumFmtBufCap = 32U;

    auto disp_str = [ext](decltype(style->display) d) noexcept -> const char* {
        switch (d) {
            case GRAVITY_DISPLAY_INLINE: return "inline";
            case GRAVITY_DISPLAY_BLOCK: return "block";
            case GRAVITY_DISPLAY_INLINE_BLOCK: return "inline-block";
            case GRAVITY_DISPLAY_FLEX: return "flex";
            case GRAVITY_DISPLAY_INLINE_FLEX: return "inline-flex";
            case GRAVITY_DISPLAY_GRID:
                return (ext != nullptr && ext->is_grid_lanes) ? "grid-lanes" : "grid";
            case GRAVITY_DISPLAY_INLINE_GRID:
                return (ext != nullptr && ext->is_grid_lanes) ? "inline-grid-lanes" : "inline-grid";
            case GRAVITY_DISPLAY_LIST_ITEM: return "list-item";
            case GRAVITY_DISPLAY_TABLE: return "table";
            case GRAVITY_DISPLAY_INLINE_TABLE: return "inline-table";
            case GRAVITY_DISPLAY_TABLE_ROW: return "table-row";
            case GRAVITY_DISPLAY_TABLE_CELL: return "table-cell";
            case GRAVITY_DISPLAY_TABLE_HEADER_GROUP: return "table-header-group";
            case GRAVITY_DISPLAY_TABLE_ROW_GROUP: return "table-row-group";
            case GRAVITY_DISPLAY_TABLE_FOOTER_GROUP: return "table-footer-group";
            case GRAVITY_DISPLAY_TABLE_CAPTION: return "table-caption";
            case GRAVITY_DISPLAY_NONE: return "none";
            case GRAVITY_DISPLAY_CONTENTS: return "contents";
            case GRAVITY_DISPLAY_TABLE_COLUMN: return "table-column";
            case GRAVITY_DISPLAY_TABLE_COLUMN_GROUP: return "table-column-group";
            case GRAVITY_DISPLAY_FLOW_ROOT: return "flow-root";
        }
        return "block";
    };
    auto append_num = [](std::string& dst, double v) {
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
    };
    auto format_color_str = [&](GravityCssColor c) -> std::string {
        std::string s;
        if (c.a == static_cast<uint8_t>(kSerAlphaMax)) {
            s.append("rgb(");
            s.append(std::to_string(c.r)); s.append(", ");
            s.append(std::to_string(c.g)); s.append(", ");
            s.append(std::to_string(c.b)); s.push_back(')');
        } else {
            s.append("rgba(");
            s.append(std::to_string(c.r)); s.append(", ");
            s.append(std::to_string(c.g)); s.append(", ");
            s.append(std::to_string(c.b)); s.append(", ");
            append_num(s, static_cast<double>(c.a) / kSerAlphaMax);
            s.push_back(')');
        }
        return s;
    };
    auto append_color = [&](std::string& dst, const char* name, GravityCssColor c) {
        dst.append(name);
        dst.append(": ");
        dst.append(format_color_str(c));
        dst.append("; ");
    };
    auto format_len_str = [&](GravityCssLength l, const char* none_str) -> std::string {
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
    };
    auto append_len = [&](std::string& dst, const char* name, GravityCssLength l, const char* none_str) {
        dst.append(name);
        dst.append(": ");
        dst.append(format_len_str(l, none_str));
        dst.append("; ");
    };
    const GravityStyleTree::ExtraCssValues* xtra = nullptr;
    if (tree != nullptr && node != GRAVITY_NODE_INVALID) {
        if (const auto xit = tree->extra_css_values.find(node); xit != tree->extra_css_values.end()) {
            xtra = &xit->second;
        }
    }
    auto format_prop_len_str = [&](const char* prop_name, GravityCssLength l, const char* none_str) -> std::string {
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
    };
    auto format_align_val = [](GravityCssAlign a, uint8_t flags, bool is_auto) -> std::string {
        if (is_auto) return "auto";
        if ((flags & GRAVITY_ALIGN_FLAG_NORMAL) != 0U) return "normal";
        std::string res;
        if ((flags & GRAVITY_ALIGN_FLAG_SAFE) != 0U) res.append("safe ");
        if (a == GRAVITY_ALIGN_BASELINE) {
            res.append(((flags & GRAVITY_ALIGN_FLAG_LAST_BASELINE) != 0U) ? "last baseline" : "baseline");
            return res;
        }
        switch (a) {
            case GRAVITY_ALIGN_STRETCH: res.append("stretch"); break;
            case GRAVITY_ALIGN_FLEX_START:
                if ((flags & GRAVITY_ALIGN_FLAG_SELF_DIR) != 0U) res.append("self-start");
                else if ((flags & GRAVITY_ALIGN_FLAG_PHYSICAL_LR) != 0U) res.append("left");
                else if ((flags & GRAVITY_ALIGN_FLAG_LOGICAL_START_END) != 0U) res.append("start");
                else res.append("flex-start");
                break;
            case GRAVITY_ALIGN_FLEX_END:
                if ((flags & GRAVITY_ALIGN_FLAG_SELF_DIR) != 0U) res.append("self-end");
                else if ((flags & GRAVITY_ALIGN_FLAG_PHYSICAL_LR) != 0U) res.append("right");
                else if ((flags & GRAVITY_ALIGN_FLAG_LOGICAL_START_END) != 0U) res.append("end");
                else res.append("flex-end");
                break;
            case GRAVITY_ALIGN_CENTER: res.append("center"); break;
            case GRAVITY_ALIGN_SPACE_BETWEEN: res.append("space-between"); break;
            case GRAVITY_ALIGN_SPACE_AROUND: res.append("space-around"); break;
            case GRAVITY_ALIGN_SPACE_EVENLY: res.append("space-evenly"); break;
            case GRAVITY_ALIGN_BASELINE: res.append("baseline"); break;
        }
        return res;
    };
    auto append_kv = [](std::string& dst, const char* k, std::string_view v) {
        dst.append(k);
        dst.append(": ");
        dst.append(v);
        dst.append("; ");
    };
    auto border_style_str = [](GravityCssBorderStyle bs) noexcept -> const char* {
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
    };
    auto overflow_str = [](GravityCssOverflow ov) noexcept -> const char* {
        switch (ov) {
            case GRAVITY_OVERFLOW_HIDDEN: return "hidden";
            case GRAVITY_OVERFLOW_SCROLL: return "scroll";
            case GRAVITY_OVERFLOW_AUTO: return "auto";
            case GRAVITY_OVERFLOW_CLIP: return "clip";
            default: return "visible";
        }
    };
    auto escape_ident = [](std::string_view raw) -> std::string {
        std::string out;
        out.reserve(raw.size() + 4U);
        for (size_t i = 0U; i < raw.size(); ++i) {
            const unsigned char ch = static_cast<unsigned char>(raw[i]);
            if (i == 0U && ch >= '0' && ch <= '9') {
                char esc[8];
                const int n = std::snprintf(esc, sizeof(esc), "\\%x ", static_cast<unsigned int>(ch));
                if (n > 0) out.append(esc, static_cast<size_t>(n));
            } else {
                out.push_back(static_cast<char>(ch));
            }
        }
        return out;
    };
    auto format_grid_track = [&](const GravityCssGridTrack& tr) -> std::string {
        auto clamp_track_len = [](GravityCssLength len) -> GravityCssLength {
            if ((len.unit == GRAVITY_LEN_PX || len.unit == GRAVITY_LEN_PERCENT ||
                 len.unit == GRAVITY_LEN_FR) &&
                len.value < 0.0F) {
                len.value = 0.0F;
            }
            return len;
        };
        if (tr.is_minmax) {
            std::string s = "minmax(";
            s.append(format_len_str(clamp_track_len(tr.min_size), "auto"));
            s.append(", ");
            s.append(format_len_str(clamp_track_len(tr.max_size), "auto"));
            s.push_back(')');
            return s;
        }
        if (tr.min_size.unit == GRAVITY_LEN_FIT_CONTENT &&
            tr.max_size.unit != GRAVITY_LEN_FIT_CONTENT) {
            std::string s = "fit-content(";
            s.append(format_len_str(clamp_track_len(tr.max_size), "0px"));
            s.push_back(')');
            return s;
        }
        return format_len_str(clamp_track_len(tr.max_size), "auto");
    };
    auto format_placement_side = [&](bool is_col, bool is_end, int32_t legacy_val, bool legacy_span) -> std::string {
        GravityCssGridPlacementToken tok{};
        if (tree != nullptr && node != GRAVITY_NODE_INVALID &&
            gravity_css_grid_placement_spec(tree, node, is_col, is_end, &tok)) {
            if (tok.is_auto) return "auto";
            std::string s;
            if (tok.is_span) s.append("span ");
            const bool has_ident = (tok.ident != nullptr && tok.ident_len > 0U);
            if (!has_ident) {
                s.append(std::to_string(tok.num));
            } else {
                if ((tok.is_span && tok.num != 1) || (!tok.is_span && (tok.has_explicit_num || tok.num != 1))) {
                    s.append(std::to_string(tok.num));
                    s.push_back(' ');
                }
                s.append(escape_ident(std::string_view(tok.ident, tok.ident_len)));
            }
            return s;
        }
        if (legacy_val == 0) return "auto";
        if (legacy_span) return "span " + std::to_string(std::max(1, -legacy_val));
        return std::to_string(legacy_val);
    };

    std::string ser;
    ser.reserve(kSerInitialReserve);
    append_kv(ser, "display", disp_str(style->display));
    const char* pos_s = "static";
    switch (style->position) {
        case GRAVITY_POSITION_RELATIVE: pos_s = "relative"; break;
        case GRAVITY_POSITION_ABSOLUTE: pos_s = "absolute"; break;
        case GRAVITY_POSITION_FIXED: pos_s = "fixed"; break;
        case GRAVITY_POSITION_STICKY: pos_s = "sticky"; break;
        default: break;
    }
    append_kv(ser, "position", pos_s);
    const char* vis_s = style->visibility == GRAVITY_VISIBILITY_HIDDEN ? "hidden"
                        : (style->visibility == GRAVITY_VISIBILITY_COLLAPSE ? "collapse" : "visible");
    append_kv(ser, "visibility", vis_s);
    const char* fl_s = style->float_mode == GRAVITY_FLOAT_LEFT ? "left"
                       : (style->float_mode == GRAVITY_FLOAT_RIGHT ? "right" : "none");
    append_kv(ser, "float", fl_s);
    const char* cl_s = "none";
    if (style->clear_mode == GRAVITY_CLEAR_LEFT) cl_s = "left";
    else if (style->clear_mode == GRAVITY_CLEAR_RIGHT) cl_s = "right";
    else if (style->clear_mode == GRAVITY_CLEAR_BOTH) cl_s = "both";
    append_kv(ser, "clear", cl_s);

    const GravityCssOverflow ox = (ext != nullptr) ? ext->overflow_x : style->overflow_x;
    const GravityCssOverflow oy = (ext != nullptr) ? ext->overflow_y : style->overflow_y;
    append_kv(ser, "overflow-x", overflow_str(ox));
    append_kv(ser, "overflow-y", overflow_str(oy));
    if (ox == oy) append_kv(ser, "overflow", overflow_str(ox));
    else append_kv(ser, "overflow", std::string(overflow_str(ox)) + " " + overflow_str(oy));

    append_color(ser, "color", style->color);
    append_color(ser, "background-color", style->background_color);
    append_kv(ser, "box-sizing", style->box_sizing == GRAVITY_BOX_SIZING_BORDER_BOX ? "border-box" : "content-box");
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
    append_kv(ser, "white-space", ws_s);
    const char* va_s = "baseline";
    if (ext != nullptr) {
        if (ext->vertical_align == 1U) va_s = "top";
        else if (ext->vertical_align == 2U) va_s = "middle";
        else if (ext->vertical_align == 3U) va_s = "bottom";
    }
    append_kv(ser, "vertical-align", va_s);
    ser.append("opacity: "); append_num(ser, style->opacity); ser.append("; ");
    append_kv(ser, "z-index", style->has_z_index ? std::to_string(style->z_index) : "auto");
    append_kv(ser, "table-layout", style->table_layout == GRAVITY_TABLE_LAYOUT_FIXED ? "fixed" : "auto");
    append_kv(ser, "border-collapse", style->border_collapse == GRAVITY_BORDER_COLLAPSE_COLLAPSE ? "collapse" : "separate");
    append_kv(ser, "caption-side", (ext != nullptr && ext->caption_side_bottom) ? "bottom" : "top");
    append_kv(ser, "empty-cells", (ext != nullptr && ext->empty_cells_hide) ? "hide" : "show");
    {
        std::string bs_s;
        append_num(bs_s, style->border_spacing_x_px); bs_s.append("px");
        if (std::abs(style->border_spacing_x_px - style->border_spacing_y_px) >= kSerIntEps) {
            bs_s.push_back(' ');
            append_num(bs_s, style->border_spacing_y_px); bs_s.append("px");
        }
        append_kv(ser, "border-spacing", bs_s);
    }
    if (ext != nullptr && ext->has_aspect_ratio && ext->aspect_ratio > 0.0F) {
        std::string ar_s;
        append_num(ar_s, ext->aspect_ratio);
        ar_s.append(" / 1");
        append_kv(ser, "aspect-ratio", ar_s);
    } else {
        append_kv(ser, "aspect-ratio", "auto");
    }

    const char* fd_s = "row";
    switch (style->flex_direction) {
        case GRAVITY_FLEX_ROW_REVERSE: fd_s = "row-reverse"; break;
        case GRAVITY_FLEX_COLUMN: fd_s = "column"; break;
        case GRAVITY_FLEX_COLUMN_REVERSE: fd_s = "column-reverse"; break;
        default: break;
    }
    append_kv(ser, "flex-direction", fd_s);
    const char* fw_s = "nowrap";
    switch (style->flex_wrap) {
        case GRAVITY_FLEX_WRAP: fw_s = "wrap"; break;
        case GRAVITY_FLEX_WRAP_REVERSE: fw_s = "wrap-reverse"; break;
        case GRAVITY_FLEX_WRAP_BALANCE: fw_s = "balance"; break;
        case GRAVITY_FLEX_WRAP_REVERSE_BALANCE: fw_s = "wrap-reverse balance"; break;
        default: break;
    }
    append_kv(ser, "flex-wrap", fw_s);
    append_kv(ser, "flex-flow", std::string(fd_s) + " " + fw_s);
    append_kv(ser, "flex-line-count",
              (ext != nullptr && ext->flex_line_count > 0U) ? std::to_string(ext->flex_line_count)
                                                           : std::string("none"));
    ser.append("flex-grow: "); append_num(ser, style->flex_grow); ser.append("; ");
    ser.append("flex-shrink: "); append_num(ser, style->flex_shrink); ser.append("; ");
    std::string fb_s;
    if (ext != nullptr && ext->flex_basis_content) {
        fb_s = "content";
    } else if (ext != nullptr && ext->flex_basis_fn_kind != 0U) {
        fb_s = (ext->flex_basis_fn_kind == 1U) ? "fit-content(" : "stretch(";
        fb_s.append(format_len_str(ext->flex_basis_fn_arg, "0px"));
        fb_s.push_back(')');
    } else {
        fb_s = format_prop_len_str("flex-basis", style->flex_basis, "auto");
    }
    append_kv(ser, "flex-basis", fb_s);
    {
        std::string flx;
        append_num(flx, style->flex_grow); flx.push_back(' ');
        append_num(flx, style->flex_shrink); flx.push_back(' ');
        flx.append(fb_s);
        append_kv(ser, "flex", flx);
    }
    ser.append("order: "); ser.append(std::to_string(style->order)); ser.append("; ");

    const uint8_t jc_f = (ext != nullptr) ? ext->justify_content_flags : GRAVITY_ALIGN_FLAG_NONE;
    const uint8_t ai_f = (ext != nullptr) ? ext->align_items_flags : GRAVITY_ALIGN_FLAG_NONE;
    const uint8_t ac_f = (ext != nullptr) ? ext->align_content_flags : GRAVITY_ALIGN_FLAG_NONE;
    const uint8_t as_f = (ext != nullptr) ? ext->align_self_flags : GRAVITY_ALIGN_FLAG_NONE;
    const uint8_t ji_f = (ext != nullptr) ? ext->justify_items_flags : GRAVITY_ALIGN_FLAG_NONE;
    const uint8_t js_f = (ext != nullptr) ? ext->justify_self_flags : GRAVITY_ALIGN_FLAG_NONE;
    const std::string jc_v = format_align_val(style->justify_content, jc_f, false);
    const std::string ai_v = format_align_val(style->align_items, ai_f, false);
    const std::string ac_v = format_align_val(style->align_content, ac_f, false);
    const std::string as_v = format_align_val(style->align_self, as_f, !style->has_align_self);
    const std::string ji_v = format_align_val(ext != nullptr ? ext->justify_items : GRAVITY_ALIGN_STRETCH, ji_f, false);
    const std::string js_v = format_align_val(ext != nullptr ? ext->justify_self : GRAVITY_ALIGN_STRETCH, js_f, ext == nullptr || !ext->has_justify_self);
    append_kv(ser, "justify-content", jc_v);
    append_kv(ser, "align-items", ai_v);
    append_kv(ser, "align-content", ac_v);
    append_kv(ser, "align-self", as_v);
    append_kv(ser, "justify-items", ji_v);
    append_kv(ser, "justify-self", js_v);
    append_kv(ser, "place-content", (ac_v == jc_v) ? ac_v : (ac_v + " " + jc_v));
    append_kv(ser, "place-items", (ai_v == ji_v) ? ai_v : (ai_v + " " + ji_v));
    append_kv(ser, "place-self", (as_v == js_v) ? as_v : (as_v + " " + js_v));

    if (has_used_width) {
        append_len(ser, "width", GravityCssLength{GRAVITY_LEN_PX, std::max(0.0F, used_width_px), 0.0F}, "auto");
    } else {
        append_kv(ser, "width", format_prop_len_str("width", style->width, "auto"));
    }
    if (has_used_height) {
        append_len(ser, "height", GravityCssLength{GRAVITY_LEN_PX, std::max(0.0F, used_height_px), 0.0F}, "auto");
    } else {
        append_kv(ser, "height", format_prop_len_str("height", style->height, "auto"));
    }
    append_kv(ser, "min-width", format_prop_len_str("min-width", style->min_width, "auto"));
    append_kv(ser, "max-width", format_prop_len_str("max-width", style->max_width, "none"));
    append_kv(ser, "min-height", format_prop_len_str("min-height", style->min_height, "auto"));
    append_kv(ser, "max-height", format_prop_len_str("max-height", style->max_height, "none"));
    if (ext != nullptr && ext->fit_tolerance_mode == 1U) {
        append_kv(ser, "fit-tolerance", "infinite");
    } else if (ext != nullptr && ext->fit_tolerance_mode == 2U) {
        append_len(ser, "fit-tolerance", ext->fit_tolerance, "normal");
    } else {
        append_kv(ser, "fit-tolerance", "normal");
    }

    const std::string mt = (used_margin_trbl_px != nullptr)
                               ? format_len_str(GravityCssLength{GRAVITY_LEN_PX, used_margin_trbl_px[0], 0.0F}, "0px")
                               : format_prop_len_str("margin-top", style->margin.top, "0px");
    const std::string mr = (used_margin_trbl_px != nullptr)
                               ? format_len_str(GravityCssLength{GRAVITY_LEN_PX, used_margin_trbl_px[1], 0.0F}, "0px")
                               : format_prop_len_str("margin-right", style->margin.right, "0px");
    const std::string mb = (used_margin_trbl_px != nullptr)
                               ? format_len_str(GravityCssLength{GRAVITY_LEN_PX, used_margin_trbl_px[2], 0.0F}, "0px")
                               : format_prop_len_str("margin-bottom", style->margin.bottom, "0px");
    const std::string ml = (used_margin_trbl_px != nullptr)
                               ? format_len_str(GravityCssLength{GRAVITY_LEN_PX, used_margin_trbl_px[3], 0.0F}, "0px")
                               : format_prop_len_str("margin-left", style->margin.left, "0px");
    append_kv(ser, "margin-top", mt); append_kv(ser, "margin-right", mr);
    append_kv(ser, "margin-bottom", mb); append_kv(ser, "margin-left", ml);
    append_kv(ser, "margin", mt + " " + mr + " " + mb + " " + ml);
    {
        std::string content_str = "normal";
        if (override_content != nullptr) {
            content_str = *override_content;
        } else if (tree != nullptr && node != GRAVITY_NODE_INVALID) {
            const auto cit = tree->content_values.find(node);
            if (cit != tree->content_values.end() && !cit->second.empty()) {
                content_str = cit->second;
            }
        }
        append_kv(ser, "content", content_str);
    }

    const std::string pt = (used_padding_trbl_px != nullptr)
                               ? format_len_str(GravityCssLength{GRAVITY_LEN_PX, std::max(0.0F, used_padding_trbl_px[0]), 0.0F}, "0px")
                               : format_prop_len_str("padding-top", style->padding.top, "0px");
    const std::string pr = (used_padding_trbl_px != nullptr)
                               ? format_len_str(GravityCssLength{GRAVITY_LEN_PX, std::max(0.0F, used_padding_trbl_px[1]), 0.0F}, "0px")
                               : format_prop_len_str("padding-right", style->padding.right, "0px");
    const std::string pb = (used_padding_trbl_px != nullptr)
                               ? format_len_str(GravityCssLength{GRAVITY_LEN_PX, std::max(0.0F, used_padding_trbl_px[2]), 0.0F}, "0px")
                               : format_prop_len_str("padding-bottom", style->padding.bottom, "0px");
    const std::string pl = (used_padding_trbl_px != nullptr)
                               ? format_len_str(GravityCssLength{GRAVITY_LEN_PX, std::max(0.0F, used_padding_trbl_px[3]), 0.0F}, "0px")
                               : format_prop_len_str("padding-left", style->padding.left, "0px");
    append_kv(ser, "padding-top", pt); append_kv(ser, "padding-right", pr);
    append_kv(ser, "padding-bottom", pb); append_kv(ser, "padding-left", pl);
    append_kv(ser, "padding", pt + " " + pr + " " + pb + " " + pl);

    auto format_inset_str = [&](GravityCssLength l, float basis_px) -> std::string {
        static constexpr float kInsetPctDiv = 100.0F;
        if (has_inset_basis && basis_px >= 0.0F) {
            if (l.unit == GRAVITY_LEN_PERCENT) {
                return format_len_str(
                    GravityCssLength{GRAVITY_LEN_PX, (l.value / kInsetPctDiv) * basis_px, 0.0F},
                    "auto");
            }
            if (l.unit == GRAVITY_LEN_CALC) {
                return format_len_str(
                    GravityCssLength{GRAVITY_LEN_PX,
                                     l.value + (l.percent / kInsetPctDiv) * basis_px, 0.0F},
                    "auto");
            }
        }
        return format_len_str(l, "auto");
    };
    const std::string it = format_inset_str(style->inset.top, inset_basis_h_px);
    const std::string ir = format_inset_str(style->inset.right, inset_basis_w_px);
    const std::string ib = format_inset_str(style->inset.bottom, inset_basis_h_px);
    const std::string il = format_inset_str(style->inset.left, inset_basis_w_px);
    append_kv(ser, "top", it); append_kv(ser, "right", ir);
    append_kv(ser, "bottom", ib); append_kv(ser, "left", il);
    append_kv(ser, "inset", it + " " + ir + " " + ib + " " + il);
    {
        const GravityCssWritingMode wm =
            (ext != nullptr) ? ext->writing_mode : GRAVITY_WM_HORIZONTAL_TB;
        const bool is_rtl_dir = (style->direction == GRAVITY_DIRECTION_RTL);
        const std::string* p_is = nullptr;
        const std::string* p_ie = nullptr;
        const std::string* p_bs = nullptr;
        const std::string* p_be = nullptr;
        if (wm == GRAVITY_WM_HORIZONTAL_TB) {
            p_bs = &it;
            p_be = &ib;
            p_is = is_rtl_dir ? &ir : &il;
            p_ie = is_rtl_dir ? &il : &ir;
        } else {
            const bool bot_is = (wm == GRAVITY_WM_SIDEWAYS_LR) ? !is_rtl_dir : is_rtl_dir;
            p_is = bot_is ? &ib : &it;
            p_ie = bot_is ? &it : &ib;
            const bool right_bs = (wm == GRAVITY_WM_VERTICAL_RL || wm == GRAVITY_WM_SIDEWAYS_RL);
            p_bs = right_bs ? &ir : &il;
            p_be = right_bs ? &il : &ir;
        }
        append_kv(ser, "inset-inline-start", *p_is);
        append_kv(ser, "inset-inline-end", *p_ie);
        append_kv(ser, "inset-block-start", *p_bs);
        append_kv(ser, "inset-block-end", *p_be);
    }

    const std::string rg = format_len_str(style->row_gap, "normal");
    const std::string cg = format_len_str(style->column_gap, "normal");
    append_kv(ser, "row-gap", rg);
    append_kv(ser, "column-gap", cg);
    append_kv(ser, "gap", (rg == cg) ? rg : (rg + " " + cg));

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
                append_kv(ser, kBrNames[i], (hs[i] == vs[i]) ? hs[i] : (hs[i] + " " + vs[i]));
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
            append_kv(ser, "border-top-left-radius", format_px_str(style->border_radius.top_left));
            append_kv(ser, "border-top-right-radius", format_px_str(style->border_radius.top_right));
            append_kv(ser, "border-bottom-right-radius", format_px_str(style->border_radius.bottom_right));
            append_kv(ser, "border-bottom-left-radius", format_px_str(style->border_radius.bottom_left));
        }
    } else {
        append_kv(ser, "border-top-left-radius", format_px_str(style->border_radius.top_left));
        append_kv(ser, "border-top-right-radius", format_px_str(style->border_radius.top_right));
        append_kv(ser, "border-bottom-right-radius", format_px_str(style->border_radius.bottom_right));
        append_kv(ser, "border-bottom-left-radius", format_px_str(style->border_radius.bottom_left));
    }
    if (ext != nullptr) {
        append_kv(ser, "outline-style", border_style_str(ext->outline_style));
        append_kv(ser, "outline-width", format_len_str(ext->outline_width, "0px"));
        append_color(ser, "outline-color", ext->outline_color);
        append_kv(ser, "outline-offset", format_px_str(ext->outline_offset_px));
    } else {
        append_kv(ser, "outline-style", "none");
        append_kv(ser, "outline-width", "0px");
        append_color(ser, "outline-color", style->color);
        append_kv(ser, "outline-offset", "0px");
    }

    /* CSS Grid placement & tracks */
    const std::string cs_s = format_placement_side(true, false, style->grid_col_start, false);
    const std::string ce_s = format_placement_side(true, true, style->grid_col_end, ext != nullptr && ext->grid_col_end_is_span);
    const std::string rs_s = format_placement_side(false, false, style->grid_row_start, false);
    const std::string re_s = format_placement_side(false, true, style->grid_row_end, ext != nullptr && ext->grid_row_end_is_span);
    auto is_bare_ident_side = [&](bool is_col, bool is_end, std::string_view str_v) noexcept -> bool {
        if (str_v == "auto") return false;
        GravityCssGridPlacementToken tok{};
        if (tree != nullptr && node != GRAVITY_NODE_INVALID &&
            gravity_css_grid_placement_spec(tree, node, is_col, is_end, &tok)) {
            return tok.ident != nullptr && tok.ident_len > 0U && !tok.is_span &&
                   !tok.has_explicit_num && tok.num == 1;
        }
        return false;
    };
    auto format_grid_pair = [&](bool is_col, const std::string& ss, const std::string& es) -> std::string {
        if (es == "auto" && !is_bare_ident_side(is_col, false, ss) && !ss.starts_with("span ")) return ss;
        if (ss == es && is_bare_ident_side(is_col, false, ss) && is_bare_ident_side(is_col, true, es)) {
            return ss;
        }
        return ss + " / " + es;
    };
    append_kv(ser, "grid-column-start", cs_s);
    append_kv(ser, "grid-column-end", ce_s);
    append_kv(ser, "grid-row-start", rs_s);
    append_kv(ser, "grid-row-end", re_s);
    append_kv(ser, "grid-column", format_grid_pair(true, cs_s, ce_s));
    append_kv(ser, "grid-row", format_grid_pair(false, rs_s, re_s));
    {
        const bool ce_dup = (ce_s == cs_s && is_bare_ident_side(true, false, cs_s)) ||
                            (!is_bare_ident_side(true, false, cs_s) && ce_s == "auto");
        const bool re_dup = (re_s == rs_s && is_bare_ident_side(false, false, rs_s)) ||
                            (!is_bare_ident_side(false, false, rs_s) && re_s == "auto");
        const bool cs_dup = (cs_s == rs_s && is_bare_ident_side(false, false, rs_s) &&
                             is_bare_ident_side(true, false, cs_s)) ||
                            (!is_bare_ident_side(false, false, rs_s) && cs_s == "auto");
        std::string ga_s = rs_s;
        if (!(ce_dup && re_dup && cs_dup)) {
            ga_s.append(" / "); ga_s.append(cs_s);
            if (!(ce_dup && re_dup)) {
                ga_s.append(" / "); ga_s.append(re_s);
                if (!ce_dup) {
                    ga_s.append(" / "); ga_s.append(ce_s);
                }
            }
        }
        append_kv(ser, "grid-area", ga_s);
    }
    {
        std::string gaf;
        if (ext != nullptr && ext->grid_auto_flow_column) {
            gaf = style->grid_auto_flow_dense ? "column dense" : "column";
        } else {
            gaf = style->grid_auto_flow_dense ? "dense" : "row";
        }
        append_kv(ser, "grid-auto-flow", gaf);
    }
    const GravityStyleTree::NodeGridExtras* node_gx = nullptr;
    if (tree != nullptr && node != GRAVITY_NODE_INVALID) {
        const auto nx_it = tree->node_grid_extras.find(node);
        if (nx_it != tree->node_grid_extras.end()) node_gx = &nx_it->second;
    }
    auto append_line_names_at = [](const GravityStyleTree::NodeGridAxisNamedLines* lns,
                                   size_t line_idx0,
                                   size_t total_tracks,
                                   std::string& dst,
                                   bool prefix_space) {
        if (lns == nullptr) return;
        const size_t limit = std::min(lns->area_lines_begin, lns->abi_lines.size());
        const size_t exp_before = lns->explicit_before_repeat;
        const size_t pat_len = lns->repeat_pattern_len;
        const size_t exp_after = lns->explicit_after_repeat;
        size_t reps = 0U;
        if (pat_len > 0U && total_tracks >= exp_before + exp_after) {
            reps = (total_tracks - exp_before - exp_after) / pat_len;
        }
        const size_t rep_end = exp_before + reps * pat_len;
        std::string names;
        auto push_name = [&](const GravityCssGridNamedLine& nl) {
            if (nl.name == nullptr || nl.name_len == 0U) return;
            if (!names.empty()) names.push_back(' ');
            names.append(nl.name, nl.name_len);
        };
        for (size_t i = 0U; i < limit; ++i) {
            const auto& nl = lns->abi_lines[i];
            if (!nl.is_in_repeat && !nl.is_after_repeat &&
                nl.line_index == static_cast<int32_t>(line_idx0)) {
                push_name(nl);
            }
        }
        if (pat_len > 0U && reps > 0U && line_idx0 >= exp_before && line_idx0 <= rep_end) {
            for (size_t r = 0U; r < reps; ++r) {
                const size_t rep_base = exp_before + r * pat_len;
                for (size_t i = 0U; i < limit; ++i) {
                    const auto& nl = lns->abi_lines[i];
                    if (nl.is_in_repeat && nl.line_index >= 0 &&
                        rep_base + static_cast<size_t>(nl.line_index) == line_idx0) {
                        push_name(nl);
                    }
                }
            }
        }
        for (size_t i = 0U; i < limit; ++i) {
            const auto& nl = lns->abi_lines[i];
            if (nl.is_after_repeat && nl.line_index >= 0 &&
                rep_end + static_cast<size_t>(nl.line_index) == line_idx0) {
                push_name(nl);
            }
        }
        if (!names.empty()) {
            if (prefix_space && !dst.empty()) dst.push_back(' ');
            dst.push_back('[');
            dst.append(names);
            dst.push_back(']');
        }
    };
    const GravityStyleTree::NodeGridAxisNamedLines* gx_cols =
        (node_gx != nullptr) ? &node_gx->col_lines : nullptr;
    const GravityStyleTree::NodeGridAxisNamedLines* gx_rows =
        (node_gx != nullptr) ? &node_gx->row_lines : nullptr;
    auto append_grid_track_list = [&](const char* prop, const GravityCssGridTrack* trs, size_t cnt,
                                     bool is_subgrid, bool is_col_axis, const char* empty_kw,
                                     const GravityStyleTree::NodeGridAxisNamedLines* lns = nullptr) {
        if (is_subgrid) {
            if (tree != nullptr && node != GRAVITY_NODE_INVALID) {
                const auto it = tree->node_grid_extras.find(node);
                if (it != tree->node_grid_extras.end()) {
                    const std::string& raw = is_col_axis ? it->second.col_subgrid_spec
                                                         : it->second.row_subgrid_spec;
                    if (!raw.empty()) { append_kv(ser, prop, raw); return; }
                }
            }
            append_kv(ser, prop, "subgrid");
            return;
        }
        if (trs == nullptr || cnt == 0U) { append_kv(ser, prop, empty_kw); return; }
        std::string s;
        for (size_t i = 0U; i < cnt; ++i) {
            append_line_names_at(lns, i, cnt, s, i > 0U);
            if (!s.empty()) s.push_back(' ');
            s.append(format_grid_track(trs[i]));
        }
        append_line_names_at(lns, cnt, cnt, s, true);
        append_kv(ser, prop, s);
    };
    size_t gc_cnt = 0U, gr_cnt = 0U;
    const GravityCssGridTrack* gc_trs = (tree != nullptr && node != GRAVITY_NODE_INVALID) ? gravity_css_grid_cols_for_node(tree, node, &gc_cnt) : nullptr;
    const GravityCssGridTrack* gr_trs = (tree != nullptr && node != GRAVITY_NODE_INVALID) ? gravity_css_grid_rows_for_node(tree, node, &gr_cnt) : nullptr;
    const bool is_grid_container =
        (style->display == GRAVITY_DISPLAY_GRID || style->display == GRAVITY_DISPLAY_INLINE_GRID);
    auto append_resolved_or_tracks = [&](const char* prop,
                                         const float* res_px,
                                         size_t res_cnt,
                                         const GravityCssGridTrack* trs,
                                         size_t cnt,
                                         bool is_subgrid,
                                         bool is_col_axis,
                                         const GravityStyleTree::NodeGridAxisNamedLines* lns) {
        if (is_grid_container && res_px != nullptr && res_cnt > 0U) {
            std::string s;
            for (size_t i = 0U; i < res_cnt; ++i) {
                append_line_names_at(lns, i, res_cnt, s, i > 0U);
                if (!s.empty()) s.push_back(' ');
                append_num(s, std::max(0.0F, res_px[i]));
                s.append("px");
            }
            append_line_names_at(lns, res_cnt, res_cnt, s, true);
            append_kv(ser, prop, s);
            return;
        }
        append_grid_track_list(prop, trs, cnt, is_subgrid, is_col_axis, "none", lns);
    };
    append_resolved_or_tracks("grid-template-columns", resolved_cols_px, resolved_col_count,
                              gc_trs, gc_cnt, ext != nullptr && ext->grid_is_subgrid_cols, true, gx_cols);
    append_resolved_or_tracks("grid-template-rows", resolved_rows_px, resolved_row_count,
                              gr_trs, gr_cnt, ext != nullptr && ext->grid_is_subgrid_rows, false, gx_rows);
    const GravityCssGridTrack* gac_trs = nullptr;
    size_t gac_cnt = 0U;
    const GravityCssGridTrack* gar_trs = nullptr;
    size_t gar_cnt = 0U;
    if (tree != nullptr && ext != nullptr) {
        if (ext->grid_auto_cols_count > 0U &&
            static_cast<size_t>(ext->grid_auto_cols_offset) + ext->grid_auto_cols_count <= tree->grid_auto_tracks.size()) {
            gac_trs = &tree->grid_auto_tracks[ext->grid_auto_cols_offset];
            gac_cnt = ext->grid_auto_cols_count;
        }
        if (ext->grid_auto_rows_count > 0U &&
            static_cast<size_t>(ext->grid_auto_rows_offset) + ext->grid_auto_rows_count <= tree->grid_auto_tracks.size()) {
            gar_trs = &tree->grid_auto_tracks[ext->grid_auto_rows_offset];
            gar_cnt = ext->grid_auto_rows_count;
        }
    }
    append_grid_track_list("grid-auto-columns", gac_trs, gac_cnt, false, true, "auto");
    append_grid_track_list("grid-auto-rows", gar_trs, gar_cnt, false, false, "auto");
    {
        std::string areas_v = "none";
        if (tree != nullptr && node != GRAVITY_NODE_INVALID) {
            const auto git = tree->node_grid_extras.find(node);
            if (git != tree->node_grid_extras.end() && !git->second.area_css_str.empty()) {
                areas_v = git->second.area_css_str;
            }
        }
        append_kv(ser, "grid-template-areas", areas_v);
        auto fmt_track_spec = [&](const GravityCssGridTrack* trs,
                                  size_t cnt,
                                  const GravityStyleTree::NodeGridAxisNamedLines* lns,
                                  std::string& out_s) {
            for (size_t i = 0U; i < cnt; ++i) {
                append_line_names_at(lns, i, cnt, out_s, true);
                if (!out_s.empty()) out_s.push_back(' ');
                const auto& t = trs[i];
                if (t.max_size.unit == GRAVITY_LEN_MIN_CONTENT) out_s.append("min-content");
                else if (t.max_size.unit == GRAVITY_LEN_MAX_CONTENT) out_s.append("max-content");
                else if (t.max_size.unit == GRAVITY_LEN_AUTO) out_s.append("auto");
                else if (t.max_size.unit == GRAVITY_LEN_FR) { append_num(out_s, t.max_size.value); out_s.append("fr"); }
                else if (t.max_size.unit == GRAVITY_LEN_PERCENT) { append_num(out_s, t.max_size.value); out_s.push_back('%'); }
                else { append_num(out_s, t.max_size.value); out_s.append("px"); }
            }
            append_line_names_at(lns, cnt, cnt, out_s, true);
        };
        auto fmt_resolved_spec = [&](const float* rpx,
                                     size_t rcnt,
                                     const GravityStyleTree::NodeGridAxisNamedLines* lns,
                                     std::string& out_s) {
            for (size_t i = 0U; i < rcnt; ++i) {
                append_line_names_at(lns, i, rcnt, out_s, true);
                if (!out_s.empty()) out_s.push_back(' ');
                append_num(out_s, std::max(0.0F, rpx[i]));
                out_s.append("px");
            }
            append_line_names_at(lns, rcnt, rcnt, out_s, true);
        };
        if (areas_v != "none" || gc_cnt > 0U || gr_cnt > 0U ||
            (is_grid_container && resolved_cols_px != nullptr && resolved_col_count > 0U &&
             resolved_rows_px != nullptr && resolved_row_count > 0U)) {
            std::string gt;
            if (areas_v != "none") {
                gt = areas_v;
                if (gr_cnt > 0U) fmt_track_spec(gr_trs, gr_cnt, gx_rows, gt);
            } else if (gr_cnt > 0U) {
                fmt_track_spec(gr_trs, gr_cnt, gx_rows, gt);
            } else if (is_grid_container && resolved_rows_px != nullptr && resolved_row_count > 0U) {
                fmt_resolved_spec(resolved_rows_px, resolved_row_count, gx_rows, gt);
            } else {
                gt = "none";
            }
            gt.append(" / ");
            if (gc_cnt > 0U) {
                std::string col_part;
                fmt_track_spec(gc_trs, gc_cnt, gx_cols, col_part);
                gt.append(col_part);
            } else if (is_grid_container && resolved_cols_px != nullptr && resolved_col_count > 0U) {
                std::string col_part;
                fmt_resolved_spec(resolved_cols_px, resolved_col_count, gx_cols, col_part);
                gt.append(col_part);
            } else {
                gt.append("none");
            }
            append_kv(ser, "grid-template", gt);
        } else {
            append_kv(ser, "grid-template", "none");
        }
    }

    /* Transforms, filters, and misc visual */
    if (style->transform.has_transform) {
        std::string xf = "matrix(";
        append_num(xf, style->transform.a); xf.append(", ");
        append_num(xf, style->transform.b); xf.append(", ");
        append_num(xf, style->transform.c); xf.append(", ");
        append_num(xf, style->transform.d); xf.append(", ");
        append_num(xf, style->transform.tx); xf.append(", ");
        append_num(xf, style->transform.ty); xf.push_back(')');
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
    append_kv(ser, "box-shadow", style->box_shadow.has_shadow ? "rgb(0, 0, 0) 0px 0px 0px 0px" : "none");
    append_kv(ser, "text-shadow", (ext != nullptr && ext->text_shadow.has_shadow) ? "rgb(0, 0, 0) 0px 0px 0px" : "none");
    if (ext != nullptr && ext->font_family[0] != '\0') {
        append_kv(ser, "font-family", ext->font_family);
    }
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
    } else {
        append_kv(ser, "counter-increment", "none");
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
        const uint8_t csf = (ext != nullptr) ? ext->color_scheme_flags : 0U;
        std::string cscheme_s;
        if ((csf & 8U) != 0U) cscheme_s = "only ";
        const bool has_l = (csf & 2U) != 0U;
        const bool has_d = (csf & 4U) != 0U;
        if (has_l && has_d) {
            cscheme_s.append("light dark");
        } else if (has_l) {
            cscheme_s.append("light");
        } else if (has_d) {
            cscheme_s.append("dark");
        } else {
            cscheme_s = "normal";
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
    {
        const GravityCssLength bg_px =
            (ext != nullptr && ext->bg_layers[0].pos_x.unit != GRAVITY_LEN_NONE)
                ? ext->bg_layers[0].pos_x
                : GravityCssLength{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
        const GravityCssLength bg_py =
            (ext != nullptr && ext->bg_layers[0].pos_y.unit != GRAVITY_LEN_NONE)
                ? ext->bg_layers[0].pos_y
                : GravityCssLength{GRAVITY_LEN_PERCENT, 0.0F, 0.0F};
        const std::string bpx_s = format_len_str(bg_px, "0%");
        const std::string bpy_s = format_len_str(bg_py, "0%");
        append_kv(ser, "background-position-x", bpx_s);
        append_kv(ser, "background-position-y", bpy_s);
        append_kv(ser, "background-position", bpx_s + " " + bpy_s);
        if (ext != nullptr && ext->bg_layers[0].size_kind == GRAVITY_BG_SIZE_COVER) {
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
    if (xtra != nullptr && xtra->has_translate) {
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
              format_prop_len_str("text-indent",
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
    const std::unordered_map<std::string, std::string>* cv_map_ptr = pseudo_custom_vars;
    if (cv_map_ptr == nullptr && tree != nullptr && node != GRAVITY_NODE_INVALID) {
        if (const auto cv_it = tree->custom_vars.find(node); cv_it != tree->custom_vars.end()) {
            cv_map_ptr = &cv_it->second;
        }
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
    if (tree == nullptr) return GRAVITY_ERR_INVALID_ARG;
    const GravityStyleTree* eff_tree =
        (tree->cssom_unvisited_tree != nullptr) ? tree->cssom_unvisited_tree : tree;
    const GravityComputedStyle* st = gravity_css_style_for_node(eff_tree, node);
    if (auto it = eff_tree->pre_anim_styles.find(node); it != eff_tree->pre_anim_styles.end()) {
        st = &it->second;
    }
    const GravityComputedStyleExt* ext = gravity_css_style_ext_for_node(eff_tree, node);
    return serialize_computed_style_impl(eff_tree, node, st, ext,
                                         resolved_cols_px, resolved_col_count,
                                         resolved_rows_px, resolved_row_count,
                                         used_width_px, used_height_px,
                                         has_used_width, has_used_height,
                                         inset_basis_w_px, inset_basis_h_px, has_inset_basis,
                                         out_buf, out_cap, out_len,
                                         nullptr, nullptr, used_margin_trbl_px, used_padding_trbl_px);
}

bool gravity_css_calc_size_basis(const GravityStyleTree* tree,
                                 GravityNodeId node,
                                 uint8_t slot,
                                 GravityCssLength* out_basis,
                                 bool* out_is_any) {
    if (out_basis != nullptr) *out_basis = GravityCssLength{GRAVITY_LEN_AUTO, 0.0F, 0.0F};
    if (out_is_any != nullptr) *out_is_any = false;
    if (tree == nullptr || node == GRAVITY_NODE_INVALID || slot >= GRAVITY_CALCSIZE_SLOT_COUNT) {
        return false;
    }
    const GravityComputedStyleExt* ext = gravity_css_style_ext_for_node(tree, node);
    if (ext == nullptr || (ext->calc_size_mask & static_cast<uint8_t>(1U << slot)) == 0U) {
        return false;
    }
    const auto it = tree->calc_size_extras.find(node);
    if (it == tree->calc_size_extras.end()) return false;
    const auto& sd = it->second.slots[slot];
    if (!sd.active) return false;
    if (out_basis != nullptr) *out_basis = sd.basis;
    if (out_is_any != nullptr) *out_is_any = sd.is_any;
    return true;
}

bool gravity_css_eval_calc_size_slot(const GravityStyleTree* tree,
                                     GravityNodeId node,
                                     uint8_t slot,
                                     float basis_resolved_px,
                                     float percentage_basis_px,
                                     float* out_px) {
    if (out_px == nullptr || tree == nullptr || node == GRAVITY_NODE_INVALID ||
        slot >= GRAVITY_CALCSIZE_SLOT_COUNT) {
        return false;
    }
    const GravityComputedStyleExt* ext = gravity_css_style_ext_for_node(tree, node);
    if (ext == nullptr || (ext->calc_size_mask & static_cast<uint8_t>(1U << slot)) == 0U) {
        return false;
    }
    const auto it = tree->calc_size_extras.find(node);
    if (it == tree->calc_size_extras.end()) return false;
    const auto& sd = it->second.slots[slot];
    if (!sd.active) return false;
    GravityCssCalcContext ctx = sd.calc_ctx;
    ctx.percentage_basis_px = std::max(0.0F, percentage_basis_px);
    double cur = static_cast<double>(basis_resolved_px);
    if (!sd.steps.empty()) {
        for (size_t si = 0U; si < sd.steps.size(); ++si) {
            const auto& step = sd.steps[si];
            const bool use_size = (si > 0U) || !step.is_any;
            double step_out = 0.0;
            if (!gravity::css_internal::evaluate_calc_size_expr(
                    step.expr_tokens, ctx, use_size, cur, step_out)) {
                return false;
            }
            cur = step_out;
        }
    } else {
        if (!gravity::css_internal::evaluate_calc_size_expr(
                sd.expr_tokens, ctx, !sd.is_any, cur, cur)) {
            return false;
        }
    }
    *out_px = static_cast<float>(std::max(0.0, cur));
    return std::isfinite(*out_px);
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
    tree = (tree->cssom_unvisited_tree != nullptr) ? tree->cssom_unvisited_tree : tree;
    if (pseudo_utf8 == nullptr || pseudo_len == 0U) {
        return gravity_css_serialize_node_computed_style(tree, node, out_buf, out_cap, out_len);
    }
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
        if (node < tree->has_before.size() && tree->has_before[node] && node < tree->before_styles.size()) {
            pst = &tree->before_styles[node];
            if (node < tree->before_texts.size() && !tree->before_texts[node].empty()) {
                set_quoted_content(tree->before_texts[node]);
            }
        }
    } else if (p == "after") {
        if (node < tree->has_after.size() && tree->has_after[node] && node < tree->after_styles.size()) {
            pst = &tree->after_styles[node];
            if (node < tree->after_texts.size() && !tree->after_texts[node].empty()) {
                set_quoted_content(tree->after_texts[node]);
            }
        }
    } else if (p == "marker") {
        auto mit = tree->marker_styles.find(node);
        if (mit != tree->marker_styles.end()) pst = &mit->second;
        auto mtit = tree->marker_texts.find(node);
        if (mtit != tree->marker_texts.end() && !mtit->second.empty()) {
            set_quoted_content(mtit->second);
        }
    } else if (p == "placeholder") {
        auto pit = tree->placeholder_styles.find(node);
        if (pit != tree->placeholder_styles.end()) pst = &pit->second;
    } else if (p == "first-line") {
        auto flit = tree->first_line_styles.find(node);
        if (flit != tree->first_line_styles.end()) pst = &flit->second;
    } else if (p == "first-letter") {
        auto flet = tree->first_letter_styles.find(node);
        if (flet != tree->first_letter_styles.end()) pst = &flet->second;
    } else if (p == "backdrop") {
        auto bdit = tree->backdrop_styles.find(node);
        if (bdit != tree->backdrop_styles.end()) pst = &bdit->second;
        auto bdeit = tree->backdrop_ext_styles.find(node);
        if (bdeit != tree->backdrop_ext_styles.end()) pext = &bdeit->second;
        auto bdvit = tree->backdrop_vars.find(node);
        if (bdvit != tree->backdrop_vars.end()) pvars = &bdvit->second;
    }
    const GravityComputedStyle* orig_st = gravity_css_style_for_node(tree, node);
    const GravityComputedStyleExt* orig_ext = gravity_css_style_ext_for_node(tree, node);
    GravityComputedStyle fallback_pseudo = tree->fallback_style;
    if (pst == nullptr && orig_st != nullptr) {
        fallback_pseudo.color = orig_st->color;
        fallback_pseudo.font_size_px = orig_st->font_size_px;
        fallback_pseudo.line_height_px = orig_st->line_height_px;
        fallback_pseudo.font_weight = orig_st->font_weight;
        fallback_pseudo.direction = orig_st->direction;
        pst = &fallback_pseudo;
    }
    if (pst == nullptr) pst = &tree->fallback_style;
    if (pext == nullptr) pext = (orig_ext != nullptr) ? orig_ext : &tree->fallback_ext;
    return serialize_computed_style_impl(nullptr, GRAVITY_NODE_INVALID, pst, pext,
                                         nullptr, 0U, nullptr, 0U, 0.0F, 0.0F, false, false,
                                         0.0F, 0.0F, false, out_buf, out_cap, out_len, pvars,
                                         has_pseudo_content ? &pseudo_content_str : nullptr);
}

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
