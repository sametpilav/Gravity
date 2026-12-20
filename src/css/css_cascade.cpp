#include "css_color.hpp"
#include "css_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <new>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gravity::css_internal {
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
    bool from_arbitrary_subst = false;
    GravityNodeId attr_origin_elem = GRAVITY_NODE_INVALID;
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

using PropertyRuleMap = std::unordered_map<std::string, PropertyRule>;
using CustomFunctionMap = std::unordered_map<std::string, CustomFunctionRule>;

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

inline bool tokens_have_random_fn(const std::vector<Token>& toks) noexcept {
    for (const Token& tk : toks) {
        if (tk.kind == TokenKind::Function && ascii_lower(tk.text) == "random") {
            return true;
        }
    }
    return false;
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

constexpr double kCssIntTolerance = 1e-4;
constexpr float kCssPercentDenominator = 100.0F;

void compute_elem_sibling_pos(const GravityDocument* doc,
                              GravityNodeId node,
                              uint32_t& out_idx,
                              uint32_t& out_cnt);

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

std::vector<Token> trim_ws_token_edges(const std::vector<Token>& toks);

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
        out = static_cast<int32_t>(std::lround(trimmed[0].number_value));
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

constexpr double kCssAlphaChannelMax = 255.0;
constexpr double kCssAlphaRoundScale = 1000000.0;
constexpr double kCssAlphaIntEps = 1e-6;
constexpr size_t kCssAlphaBufCap = 32U;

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
            push_candidate(map, "container-name", key, trim_ws_token_edges(lhs));
            push_candidate(map, "container-type", key, trim_ws_token_edges(rhs));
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
        if (name_lower == "grid-template-columns" || name_lower == "grid-template-rows") {
        bool in_br = false;
        for (const Token& tk : resolved_tokens) {
            if (tk.kind == TokenKind::LeftSquare) { in_br = true; continue; }
            if (tk.kind == TokenKind::RightSquare) { in_br = false; continue; }
            if (in_br && tk.kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(tk.text);
                if (lw == "span" || lw == "auto" || lw == "default" || lw == "initial" ||
                    lw == "inherit" || lw == "unset" || lw == "revert" ||
                    lw == "revert-layer" || lw == "revert-rule") {
                    return;
                }
            }
        }
    }
    push_candidate(map, name_lower, key, resolved_tokens);
        return;
    }
    if (name_lower == "inline-size" || name_lower == "block-size" ||
        name_lower == "min-inline-size" || name_lower == "max-inline-size" ||
        name_lower == "min-block-size" || name_lower == "max-block-size" ||
        name_lower == "margin-block-start" || name_lower == "margin-block-end" ||
        name_lower == "padding-block-start" || name_lower == "padding-block-end" ||
        name_lower == "inset-block-start" || name_lower == "inset-block-end") {
        if (name_lower == "grid-template-columns" || name_lower == "grid-template-rows") {
        bool in_br = false;
        for (const Token& tk : resolved_tokens) {
            if (tk.kind == TokenKind::LeftSquare) { in_br = true; continue; }
            if (tk.kind == TokenKind::RightSquare) { in_br = false; continue; }
            if (in_br && tk.kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(tk.text);
                if (lw == "span" || lw == "auto" || lw == "default" || lw == "initial" ||
                    lw == "inherit" || lw == "unset" || lw == "revert" ||
                    lw == "revert-layer" || lw == "revert-rule") {
                    return;
                }
            }
        }
    }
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
    if (name_lower == "mask" || name_lower == "-webkit-mask" ||
        name_lower == "-webkit-mask-image") {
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
                push_candidate(map, "font-variant", key, resolved_tokens);
                push_candidate(map, "font-weight", key, resolved_tokens);
                push_candidate(map, "font-width", key, resolved_tokens);
                push_candidate(map, "font-size", key, resolved_tokens);
                push_candidate(map, "line-height", key, resolved_tokens);
                push_candidate(map, "font-family", key, resolved_tokens);
                return;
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
                return;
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
            push_candidate(map, p_start, key, resolved_tokens);
            const bool is_custom_ident =
                (resolved_tokens.size() == 1U && resolved_tokens[0].kind == TokenKind::Ident &&
                 ascii_lower(resolved_tokens[0].text) != "auto");
            push_candidate(map, p_end, key,
                           is_custom_ident ? resolved_tokens : std::vector<Token>{auto_tok});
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
    if (name_lower == "grid-template-columns" || name_lower == "grid-template-rows") {
        bool in_br = false;
        for (const Token& tk : resolved_tokens) {
            if (tk.kind == TokenKind::LeftSquare) { in_br = true; continue; }
            if (tk.kind == TokenKind::RightSquare) { in_br = false; continue; }
            if (in_br && tk.kind == TokenKind::Ident) {
                const std::string lw = ascii_lower(tk.text);
                if (lw == "span" || lw == "auto" || lw == "default" || lw == "initial" ||
                    lw == "inherit" || lw == "unset" || lw == "revert" ||
                    lw == "revert-layer" || lw == "revert-rule") {
                    return;
                }
            }
        }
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
                               GravityStyleTree::ExtraCssValues* out_extra_vals = nullptr) {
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
        in_opts.root_font_px > 0.0F ? in_opts.root_font_px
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

    const bool quirks_table_reset =
        (doc != nullptr && node != GRAVITY_NODE_INVALID &&
         gravity_document_quirks_mode(doc) == GRAVITY_QUIRKS_YES &&
         gravity_dom_node_local_name(doc, node) == GRAVITY_ATOM_TABLE);

    /* 0a. Root scrollbar adjustment for viewport units (CSS Values 3/4 §6.1.2) & root zoom factor */
    GravityCssResolveOptions opts = in_opts;
    float root_effective_zoom = 1.0F;
    {
        GravityCssOverflow root_ox = GRAVITY_OVERFLOW_VISIBLE;
        GravityCssOverflow root_oy = GRAVITY_OVERFLOW_VISIBLE;
        if (is_root_element) {
            auto parse_root_ov = [](std::string_view kw) noexcept -> GravityCssOverflow {
                if (kw == "hidden") return GRAVITY_OVERFLOW_HIDDEN;
                if (kw == "scroll") return GRAVITY_OVERFLOW_SCROLL;
                if (kw == "auto") return GRAVITY_OVERFLOW_AUTO;
                if (kw == "clip") return GRAVITY_OVERFLOW_CLIP;
                return GRAVITY_OVERFLOW_VISIBLE;
            };
            if (auto itx = prop_map.find("overflow-x"); itx != prop_map.end()) {
                const CandidateDecl* w = select_winning_candidate(itx->second);
                const int m = eval_keyword("overflow-x", false, w);
                root_ox = (m == 1) ? parent_style.overflow_x
                                   : (m == 2 ? initial_style.overflow_x
                                             : parse_root_ov(ident_lower(w->tokens)));
            }
            if (auto ity = prop_map.find("overflow-y"); ity != prop_map.end()) {
                const CandidateDecl* w = select_winning_candidate(ity->second);
                const int m = eval_keyword("overflow-y", false, w);
                root_oy = (m == 1) ? parent_style.overflow_y
                                   : (m == 2 ? initial_style.overflow_y
                                             : parse_root_ov(ident_lower(w->tokens)));
            }
        } else if (out_tree != nullptr && doc != nullptr) {
            for (GravityNodeId ch = gravity_dom_node_first_child(doc, gravity_document_root(doc));
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_next_sibling(doc, ch)) {
                if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_ELEMENT &&
                    ch < out_tree->styles.size()) {
                    root_ox = out_tree->styles[ch].overflow_x;
                    root_oy = out_tree->styles[ch].overflow_y;
                    if (ch < out_tree->ext_styles.size() &&
                        out_tree->ext_styles[ch].effective_zoom > 0.0F) {
                        root_effective_zoom = out_tree->ext_styles[ch].effective_zoom;
                    }
                    break;
                }
            }
        }
        const float sb_px = static_cast<float>(GRAVITY_CLASSIC_SCROLLBAR_PX);
        if (root_oy == GRAVITY_OVERFLOW_SCROLL) {
            opts.viewport_width_px = std::max(0.0F, opts.viewport_width_px - sb_px);
        }
        if (root_ox == GRAVITY_OVERFLOW_SCROLL) {
            opts.viewport_height_px = std::max(0.0F, opts.viewport_height_px - sb_px);
        }
    }

    /* 0b. Resolve CSS zoom (CSS Viewport §2) before font-size & lengths */
    float own_zoom = 1.0F;
    {
        auto zit = prop_map.find("zoom");
        const CandidateDecl* zw = (zit != prop_map.end()) ? select_winning_candidate(zit->second) : nullptr;
        const int zmode = eval_keyword("zoom", false, zw);
        if (zmode == 1) {
            own_zoom = (parent_ext.zoom > 0.0F) ? parent_ext.zoom : 1.0F;
        } else if (zmode == 2 || zw == nullptr || is_keyword_token(zw->tokens, "normal")) {
            own_zoom = 1.0F;
        } else {
            const float parent_eff_tmp =
                (!is_root_element && parent_ext.effective_zoom > 0.0F) ? parent_ext.effective_zoom : 1.0F;
            GravityCssCalcContext zctx{opts.viewport_width_px, opts.viewport_height_px,
                                       incoming_root_font, parent_style.font_size_px,
                                       1.0F, wm_is_vert_flag, upright_flag,
                                       sib_idx, sib_cnt, 0.0F, 0.0F, parent_eff_tmp};
            double dv = 0.0;
            GravityCssLength zlen{};
            if (zw->tokens.size() == 1U && zw->tokens[0].kind == TokenKind::Percentage &&
                std::isfinite(zw->tokens[0].number_value) && zw->tokens[0].number_value >= 0.0) {
                own_zoom = static_cast<float>(zw->tokens[0].number_value / 100.0);
            } else if (!zw->tokens.empty() && token_slice_is_calc(zw->tokens) &&
                       evaluate_calc_token_range(zw->tokens, 0U, zw->tokens.size() - 1U, zctx, zlen) &&
                       zlen.unit == GRAVITY_LEN_PERCENT && std::isfinite(zlen.value) &&
                       zlen.value >= 0.0F) {
                own_zoom = zlen.value / 100.0F;
            } else if (parse_scalar_number_ex(zw->tokens, zctx, token_slice_is_calc(zw->tokens), dv) &&
                       std::isfinite(dv) && dv >= 0.0) {
                own_zoom = static_cast<float>(dv);
            }
            if (own_zoom <= 0.0F) own_zoom = 1.0F;
        }
        ext.zoom = own_zoom;
        const float parent_eff_z =
            (!is_root_element && parent_ext.effective_zoom > 0.0F) ? parent_ext.effective_zoom : 1.0F;
        ext.effective_zoom = parent_eff_z * own_zoom;
    }
    const float eff_zoom = (ext.effective_zoom > 0.0F) ? ext.effective_zoom : 1.0F;
    if (is_root_element) root_effective_zoom = eff_zoom;
    const float root_zoom_rel = (root_effective_zoom > 0.0F) ? (eff_zoom / root_effective_zoom) : eff_zoom;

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

    const float elem_root_font = is_root_element ? style.font_size_px : (incoming_root_font * root_zoom_rel);
    float elem_cq_w = -1.0F;
    float elem_cq_h = -1.0F;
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
    constexpr float kCssComputedInfClamp = 1.0e7F;
    const GravityCssCalcContext elem_ctx{
        opts.viewport_width_px, opts.viewport_height_px, elem_root_font, style.font_size_px, -1.0F,
        wm_is_vert_flag, upright_flag, sib_idx, sib_cnt, elem_cq_w, elem_cq_h, eff_zoom};
    GravityCssCalcContext font_prop_ctx = elem_ctx;
    font_prop_ctx.font_px = parent_style.font_size_px * own_zoom;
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
    extra_vals.extra_inh_props = parent_extra_vals.extra_inh_props;
    auto clamp_css_float = [](float v, bool clamp_nonneg) noexcept -> float {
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
    CssColorValue resolved_color_val = css_color_from_u8(parent_style.color);
    {
        auto pcit = parent_extra_vals.extra_ser_props.find("color");
        if (pcit != parent_extra_vals.extra_ser_props.end() && !pcit->second.empty()) {
            std::vector<Token> ptks;
            tokenize_css(pcit->second, ptks);
            CssColorValue pcv{};
            if (parse_css_color_value(ptks, resolved_color_val, opts.prefers_dark_color_scheme, pcv)) {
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
                                      opts.prefers_dark_color_scheme, cv, &font_prop_ctx)) {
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
                                                  opts.prefers_dark_color_scheme,
                                                  extra_vals.color_srgb01, style.color)) {
                extra_vals.has_color_srgb = true;
                resolved_color_val = css_color_from_u8(style.color);
            } else if (!parse_color_with_scheme(w->tokens, parent_style.color,
                                                opts.prefers_dark_color_scheme, style.color)) {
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
        const float normal_lh =
            (webfont_normal_lh_ratio > 0.0F)
                ? (style.font_size_px * webfont_normal_lh_ratio)
                : (is_ahem_font
                       ? (style.font_size_px *
                          static_cast<float>(GRAVITY_AHEM_ASCENT_NUM + GRAVITY_AHEM_DESCENT_NUM) /
                          static_cast<float>(GRAVITY_AHEM_ASCENT_DEN))
                       : std::round(style.font_size_px *
                                    static_cast<float>(GRAVITY_CSS_LINE_HEIGHT_SCALE_NUM) /
                                    static_cast<float>(GRAVITY_CSS_LINE_HEIGHT_SCALE_DEN)));
        if (mode == 1) {
            if (quirks_table_reset) {
                style.line_height_px = normal_lh;
            } else if (w == nullptr && parent_ext.line_height_number > 0.0F) {
                ext.line_height_number = parent_ext.line_height_number;
                style.line_height_px = ext.line_height_number * style.font_size_px;
            } else {
                const bool parent_ahem =
                    (std::string_view(parent_ext.font_family).find("Ahem") != std::string_view::npos);
                const float parent_normal_lh =
                    parent_ahem
                        ? (parent_style.font_size_px *
                           static_cast<float>(GRAVITY_AHEM_ASCENT_NUM + GRAVITY_AHEM_DESCENT_NUM) /
                           static_cast<float>(GRAVITY_AHEM_ASCENT_DEN))
                        : std::round(parent_style.font_size_px *
                                     static_cast<float>(GRAVITY_CSS_LINE_HEIGHT_SCALE_NUM) /
                                     static_cast<float>(GRAVITY_CSS_LINE_HEIGHT_SCALE_DEN));
                const bool explicit_inherit = (w != nullptr);
                if (explicit_inherit && parent_ext.line_height_number > 0.0F) {
                    ext.line_height_number = parent_ext.line_height_number;
                    style.line_height_px = ext.line_height_number * style.font_size_px;
                } else if (explicit_inherit ||
                           std::fabs(parent_style.line_height_px - parent_normal_lh) > 0.01F) {
                    style.line_height_px = parent_style.line_height_px * own_zoom;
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
                } else if (parent_ext.line_height_number > 0.0F) {
                    ext.line_height_number = parent_ext.line_height_number;
                    style.line_height_px = ext.line_height_number * style.font_size_px;
                } else {
                    ext.line_height_number = -1.0F;
                    style.line_height_px = parent_style.line_height_px;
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
        auto it = prop_map.find("white-space");
        const CandidateDecl* w = (it != prop_map.end()) ? select_winning_candidate(it->second) : nullptr;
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
            } else if (cs_slot >= 0 && cand.tokens.size() >= 3U &&
                       cand.tokens[0].kind == TokenKind::Function &&
                       ascii_lower(cand.tokens[0].text) == "fit-content" &&
                       cand.tokens.back().kind == TokenKind::RightParen) {
                std::vector<Token> fc_inner(cand.tokens.begin() + 1U, cand.tokens.end() - 1U);
                bool fc_deferred = false;
                GravityCssLength fc_arg{};
                if (parse_length_or_deferred_calc(fc_inner, cand_ctx, false, fc_arg, fc_deferred,
                                                  &font_metric_hint)) {
                    if ((fc_arg.unit == GRAVITY_LEN_PX || fc_arg.unit == GRAVITY_LEN_PERCENT) &&
                        fc_arg.value < 0.0F) {
                        fc_arg.value = 0.0F;
                    }
    if (out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                        auto& slot_data = out_tree->calc_size_extras[node].slots[cs_slot];
                        slot_data.active = true;
                        slot_data.is_any = false;
                        slot_data.is_content = false;
                        slot_data.is_fit_content = true;
                        slot_data.basis = fc_arg;
                        slot_data.expr_tokens.clear();
                        slot_data.steps.clear();
                        slot_data.calc_ctx = cand_ctx;
                    }
                    dst = GravityCssLength{GRAVITY_LEN_FIT_CONTENT, 0.0F, 0.0F};
                    if (out_explicit_non_auto != nullptr) *out_explicit_non_auto = true;
                    return;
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
                    candidate_len = GravityCssLength{
                        is_deferred ? GRAVITY_LEN_CALC : GRAVITY_LEN_PX, resolved_px, 0.0F};
                } else if (candidate_len.unit == GRAVITY_LEN_PERCENT &&
                           !std::isfinite(candidate_len.value)) {
                    float resolved_px =
                        std::isnan(candidate_len.value)
                            ? 0.0F
                            : ((candidate_len.value > 0.0F) ? kCssComputedInfClamp
                                                            : -kCssComputedInfClamp);
                    if (nonneg_prop && resolved_px < 0.0F) resolved_px = 0.0F;
                    candidate_len = GravityCssLength{
                        is_deferred ? GRAVITY_LEN_CALC : GRAVITY_LEN_PX, resolved_px, 0.0F};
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
            if (cand.key.from_arbitrary_subst) break;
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
                                      opts.prefers_dark_color_scheme, bgcv, &font_prop_ctx)) {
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
                                           opts.prefers_dark_color_scheme, ext.accent_color)) {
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
                                           format_gradient_computed_string(pt, style.color, opts.prefers_dark_color_scheme, &elem_ctx, gs)) {
                                    item_s = std::move(gs);
                                } else if (parse_color_with_scheme(pt, style.color, opts.prefers_dark_color_scheme, col, &elem_ctx)) {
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
                                        format_gradient_computed_string(pt, style.color, opts.prefers_dark_color_scheme, &elem_ctx, ig_ser)) {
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
                                                    opts.prefers_dark_color_scheme, &elem_ctx, grad_s)) {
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
    auto parse_cis_axis = [&](const std::vector<Token>& toks, GravityCssLength& out_len) {
        for (const Token& tk : toks) {
            if (tk.kind == TokenKind::Whitespace) continue;
            if (tk.kind == TokenKind::Ident) {
                const std::string kw = ascii_lower(tk.text);
                if (kw == "none") {
                    out_len = GravityCssLength{GRAVITY_LEN_NONE, 0.0F, 0.0F};
                    return;
                }
                if (kw == "auto") continue;
            }
            GravityCssLength parsed{};
            bool is_def = false;
            std::vector<Token> one{tk};
            if (parse_length_or_deferred_calc(one, elem_ctx, false, parsed, is_def, &font_metric_hint) &&
                parsed.unit == GRAVITY_LEN_PX && parsed.value >= 0.0F) {
                out_len = parsed;
                return;
            }
        }
    };
    if (auto it = prop_map.find("contain-intrinsic-size"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("contain-intrinsic-size", false, w);
        if (mode == 1) {
            ext.contain_intrinsic_width = parent_ext.contain_intrinsic_width;
            ext.contain_intrinsic_height = parent_ext.contain_intrinsic_height;
        } else if (mode == 2) {
            ext.contain_intrinsic_width = initial_ext.contain_intrinsic_width;
            ext.contain_intrinsic_height = initial_ext.contain_intrinsic_height;
        } else {
            std::vector<std::vector<Token>> groups;
            std::vector<Token> cur_g;
            for (const Token& tk : w->tokens) {
                if (tk.kind == TokenKind::Whitespace) continue;
                if (tk.kind == TokenKind::Ident && ascii_lower(tk.text) == "auto") {
                    cur_g.push_back(tk);
                    continue;
                }
                cur_g.push_back(tk);
                groups.push_back(std::move(cur_g));
                cur_g.clear();
            }
            if (groups.size() == 1U) {
                GravityCssLength both{};
                parse_cis_axis(groups[0], both);
                ext.contain_intrinsic_width = both;
                ext.contain_intrinsic_height = both;
            } else if (groups.size() >= 2U) {
                parse_cis_axis(groups[0], ext.contain_intrinsic_width);
                parse_cis_axis(groups[1], ext.contain_intrinsic_height);
            }
        }
    }
    if (auto it = prop_map.find("contain-intrinsic-width"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("contain-intrinsic-width", false, w);
        if (mode == 1) ext.contain_intrinsic_width = parent_ext.contain_intrinsic_width;
        else if (mode == 2) ext.contain_intrinsic_width = initial_ext.contain_intrinsic_width;
        else parse_cis_axis(w->tokens, ext.contain_intrinsic_width);
    }
    if (auto it = prop_map.find("contain-intrinsic-height"); it != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("contain-intrinsic-height", false, w);
        if (mode == 1) ext.contain_intrinsic_height = parent_ext.contain_intrinsic_height;
        else if (mode == 2) ext.contain_intrinsic_height = initial_ext.contain_intrinsic_height;
        else parse_cis_axis(w->tokens, ext.contain_intrinsic_height);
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
            std::memcpy(ext.mask_image_url, parent_ext.mask_image_url, sizeof(ext.mask_image_url));
        } else if (mode == 2) {
            ext.has_mask_gradient = false;
            ext.mask_gradient = GravityCssGradient{};
            ext.mask_image_url[0] = '\0';
        } else {
            ext.mask_image_url[0] = '\0';
            ext.has_mask_gradient = false;
            std::string mask_url;
            for (size_t ti = 0U; ti < w->tokens.size(); ++ti) {
                const Token& tk = w->tokens[ti];
                if (tk.kind == TokenKind::Url && !tk.text.empty()) {
                    mask_url = tk.text;
                    break;
                }
                if (tk.kind == TokenKind::Function && ascii_lower(tk.text) == "url") {
                    for (size_t tj = ti + 1U; tj < w->tokens.size(); ++tj) {
                        if (w->tokens[tj].kind == TokenKind::RightParen) break;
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
        if (style.min_width.unit == GRAVITY_LEN_AUTO &&
            (ext.calc_size_mask & static_cast<uint8_t>(1U << GRAVITY_CALCSIZE_SLOT_MIN_WIDTH)) == 0U) {
            style.min_width = GravityCssLength{GRAVITY_LEN_PX, 0.0F, 0.0F};
        }
        if (style.min_height.unit == GRAVITY_LEN_AUTO &&
            (ext.calc_size_mask & static_cast<uint8_t>(1U << GRAVITY_CALCSIZE_SLOT_MIN_HEIGHT)) == 0U) {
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
            /* CSS 2 §9.7 / CSS Display 3 §2.7: blockify inline and table-internal boxes. */
            switch (style.display) {
                case GRAVITY_DISPLAY_INLINE:
                case GRAVITY_DISPLAY_INLINE_BLOCK:
                case GRAVITY_DISPLAY_TABLE_ROW_GROUP:
                case GRAVITY_DISPLAY_TABLE_HEADER_GROUP:
                case GRAVITY_DISPLAY_TABLE_FOOTER_GROUP:
                case GRAVITY_DISPLAY_TABLE_ROW:
                case GRAVITY_DISPLAY_TABLE_COLUMN_GROUP:
                case GRAVITY_DISPLAY_TABLE_COLUMN:
                case GRAVITY_DISPLAY_TABLE_CELL:
                case GRAVITY_DISPLAY_TABLE_CAPTION:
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
            if (parse_aspect_ratio_tokens(w->tokens, ar)) {
                if (ar > 0.0F) {
                    ext.aspect_ratio = ar;
                    ext.has_aspect_ratio = true;
                }
                const auto ar_toks = trim_ws_token_edges(w->tokens);
                const bool ar_has_auto =
                    (!ar_toks.empty() && ar_toks[0].kind == TokenKind::Ident &&
                     ascii_lower(ar_toks[0].text) == "auto") ||
                    (!ar_toks.empty() && ar_toks.back().kind == TokenKind::Ident &&
                     ascii_lower(ar_toks.back().text) == "auto");
                const size_t num_start =
                    (!ar_toks.empty() && ar_toks[0].kind == TokenKind::Ident &&
                     ascii_lower(ar_toks[0].text) == "auto") ? 1U : 0U;
                const size_t num_end =
                    (ar_toks.size() > num_start && ar_toks.back().kind == TokenKind::Ident &&
                     ascii_lower(ar_toks.back().text) == "auto") ? (ar_toks.size() - 1U) : ar_toks.size();
                size_t slash_pos = num_end;
                for (size_t k = num_start; k < num_end; ++k) {
                    if (ar_toks[k].kind == TokenKind::Delim && ar_toks[k].delim == '/') {
                        slash_pos = k;
                        break;
                    }
                }
                auto fmt_ar_num = [](double v) -> std::string {
                    if (std::abs(v - std::round(v)) < 1e-6) {
                        return std::to_string(static_cast<long long>(std::llround(v)));
                    }
                    char buf[48];
                    std::snprintf(buf, sizeof(buf), "%.6g", v);
                    return std::string(buf);
                };
                if (slash_pos < num_end) {
                    std::vector<Token> num_t(ar_toks.begin() + static_cast<ptrdiff_t>(num_start),
                                             ar_toks.begin() + static_cast<ptrdiff_t>(slash_pos));
                    std::vector<Token> den_t(ar_toks.begin() + static_cast<ptrdiff_t>(slash_pos + 1U),
                                             ar_toks.begin() + static_cast<ptrdiff_t>(num_end));
                    double nv = 0.0, dv = 0.0;
                    if (parse_scalar_number_ex(trim_ws_token_edges(num_t), elem_ctx, false, nv) &&
                        parse_scalar_number_ex(trim_ws_token_edges(den_t), elem_ctx, false, dv) &&
                        std::isfinite(nv) && std::isfinite(dv) && nv >= 0.0 && dv >= 0.0) {
                        extra_vals.extra_ser_props["aspect-ratio"] =
                            (ar_has_auto ? std::string("auto ") : std::string{}) +
                            fmt_ar_num(nv) + " / " + fmt_ar_num(dv);
                    }
                } else if (ar_has_auto && ar > 0.0F) {
                    extra_vals.extra_ser_props["aspect-ratio"] =
                        "auto " + fmt_ar_num(static_cast<double>(ar)) + " / 1";
                }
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
                if (kw == "start") { style.justify_content = GRAVITY_ALIGN_FLEX_START; ext.justify_content_flags = 0U; }
                else if (kw == "end") { style.justify_content = GRAVITY_ALIGN_FLEX_END; ext.justify_content_flags = 0U; }
                else if (kw == "center") { style.justify_content = GRAVITY_ALIGN_CENTER; ext.justify_content_flags = 0U; }
                else if (kw == "justify") { style.justify_content = GRAVITY_ALIGN_SPACE_BETWEEN; ext.justify_content_flags = 0U; }
            }
        }
        if (auto it = prop_map.find("-webkit-box-align"); it != prop_map.end()) {
            const CandidateDecl* w = select_winning_candidate(it->second);
            if (w != nullptr) {
                const std::string kw = ident_lower(w->tokens);
                if (kw == "start") { style.align_items = GRAVITY_ALIGN_FLEX_START; ext.align_items_flags = 0U; }
                else if (kw == "end") { style.align_items = GRAVITY_ALIGN_FLEX_END; ext.align_items_flags = 0U; }
                else if (kw == "center") { style.align_items = GRAVITY_ALIGN_CENTER; ext.align_items_flags = 0U; }
                else if (kw == "baseline") { style.align_items = GRAVITY_ALIGN_BASELINE; ext.align_items_flags = 0U; }
                else if (kw == "stretch") { style.align_items = GRAVITY_ALIGN_STRETCH; ext.align_items_flags = 0U; }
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
    auto apply_gap_len = [&](const char* prop, GravityCssLength& dst,
                             GravityCssLength init_val, GravityCssLength parent_val) {
        auto it = prop_map.find(prop);
        if (it != prop_map.end() && !it->second.empty()) {
            const CandidateDecl* w = select_winning_candidate(it->second);
            if (w != nullptr && is_keyword_token(w->tokens, "normal")) {
                dst = init_val;
                return;
            }
        }
        apply_len(prop, false, dst, init_val, parent_val);
    };
    apply_gap_len("row-gap", style.row_gap, initial_style.row_gap, parent_style.row_gap);
    apply_gap_len("column-gap", style.column_gap, initial_style.column_gap, parent_style.column_gap);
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
    auto tokens_contain_repeat_fn = [](const std::vector<Token>& toks) noexcept -> bool {
        for (const Token& tk : toks) {
            if (tk.kind == TokenKind::Function && ascii_lower(tk.text) == "repeat") return true;
        }
        return false;
    };
    auto fmt_nogrid_num = [](double v) -> std::string {
        static constexpr double kZeroEps = 1e-6;
        static constexpr double kRoundScale = 100000.0;
        static constexpr size_t kBufCap = 32U;
        if (std::fabs(v) < kZeroEps) return "0";
        char buf[kBufCap]{};
        const double rounded = std::round(v * kRoundScale) / kRoundScale;
        const int n = std::snprintf(buf, sizeof(buf), "%.5f", rounded);
        const size_t max_len = kBufCap - 1U;
        std::string out(buf, (n > 0) ? static_cast<size_t>(std::min<int>(n, static_cast<int>(max_len))) : 0U);
        while (!out.empty() && out.back() == '0') out.pop_back();
        if (!out.empty() && out.back() == '.') out.pop_back();
        return (out == "-0" || out.empty()) ? "0" : out;
    };
    auto serialize_nogrid_track_tokens = [&](const std::vector<Token>& toks,
                                             const GravityCssCalcContext& ctx) -> std::string {
        std::string s;
        auto push_sep = [&]() {
            if (!s.empty() && s.back() != ' ' && s.back() != '(') s.push_back(' ');
        };
        auto emit_len_tok = [&](const std::vector<Token>& slice) -> bool {
            GravityCssLength ln{};
            if (!parse_length_from_tokens(slice, ctx, false, ln)) return false;
            if (ln.unit == GRAVITY_LEN_PX) {
                s.append(fmt_nogrid_num(static_cast<double>(ln.value)));
                s.append("px");
                return true;
            }
            if (ln.unit == GRAVITY_LEN_PERCENT) {
                s.append(fmt_nogrid_num(static_cast<double>(ln.value)));
                s.push_back('%');
                return true;
            }
            return false;
        };
        size_t i = 0U;
        while (i < toks.size()) {
            const Token& tk = toks[i];
            if (tk.kind == TokenKind::Whitespace) { ++i; continue; }
            if (tk.kind == TokenKind::LeftSquare) {
                ++i;
                std::string names;
                while (i < toks.size() && toks[i].kind != TokenKind::RightSquare) {
                    if (toks[i].kind == TokenKind::Ident) {
                        if (!names.empty()) names.push_back(' ');
                        names.append(toks[i].text);
                    }
                    ++i;
                }
                if (i < toks.size() && toks[i].kind == TokenKind::RightSquare) ++i;
                if (!names.empty()) {
                    push_sep();
                    s.push_back('[');
                    s.append(names);
                    s.push_back(']');
                }
                continue;
            }
            if (tk.kind == TokenKind::Comma) {
                s.append(", ");
                ++i;
                continue;
            }
            if (tk.kind == TokenKind::RightParen) {
                s.push_back(')');
                ++i;
                continue;
            }
            if (tk.kind == TokenKind::Function) {
                const std::string fn = ascii_lower(tk.text);
                if (fn == "repeat" || fn == "minmax" || fn == "fit-content") {
                    push_sep();
                    s.append(fn);
                    s.push_back('(');
                    ++i;
                    continue;
                }
                /* Math function (calc/min/max/clamp/etc.): collect balanced slice & resolve. */
                size_t j = i + 1U;
                int depth = 1;
                while (j < toks.size() && depth > 0) {
                    if (toks[j].kind == TokenKind::Function || toks[j].kind == TokenKind::LeftParen) ++depth;
                    else if (toks[j].kind == TokenKind::RightParen) --depth;
                    ++j;
                }
                std::vector<Token> slice(toks.begin() + static_cast<std::ptrdiff_t>(i),
                                         toks.begin() + static_cast<std::ptrdiff_t>(j));
                push_sep();
                if (!emit_len_tok(slice)) {
                    for (const Token& st : slice) s.append(st.text);
                }
                i = j;
                continue;
            }
            if (tk.kind == TokenKind::Dimension) {
                const std::string u = ascii_lower(tk.unit);
                push_sep();
                if (u == "fr") {
                    s.append(fmt_nogrid_num(tk.number_value));
                    s.append("fr");
                } else if (!emit_len_tok({tk})) {
                    s.append(tk.text);
                    s.append(u);
                }
                ++i;
                continue;
            }
            if (tk.kind == TokenKind::Percentage) {
                push_sep();
                s.append(fmt_nogrid_num(tk.number_value));
                s.push_back('%');
                ++i;
                continue;
            }
            if (tk.kind == TokenKind::Number) {
                push_sep();
                s.append(fmt_nogrid_num(tk.number_value));
                ++i;
                continue;
            }
            if (tk.kind == TokenKind::Ident) {
                push_sep();
                s.append(ascii_lower(tk.text));
                ++i;
                continue;
            }
            ++i;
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
        const std::string src_ng =
            is_col ? pit->second.col_nogrid_spec : pit->second.row_nogrid_spec;
        if (src_ln.abi_lines.empty() && src_ln.repeat_pattern_len == 0U && src_sg.empty() && src_ng.empty()) return;
        auto& nx = out_tree->node_grid_extras[node];
        if (!src_ln.abi_lines.empty() || src_ln.repeat_pattern_len > 0U) {
            copy_node_axis_lines(src_ln, is_col ? nx.col_lines : nx.row_lines);
        }
        if (!src_sg.empty()) {
            if (is_col) nx.col_subgrid_spec = src_sg;
            else nx.row_subgrid_spec = src_sg;
        }
        if (!src_ng.empty()) {
            if (is_col) nx.col_nogrid_spec = src_ng;
            else nx.row_nogrid_spec = src_ng;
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
            } else if (tokens_contain_repeat_fn(w->tokens) && out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                out_tree->node_grid_extras[node].col_nogrid_spec =
                    serialize_nogrid_track_tokens(w->tokens, elem_ctx);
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
            } else if (tokens_contain_repeat_fn(w->tokens) && out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                out_tree->node_grid_extras[node].row_nogrid_spec =
                    serialize_nogrid_track_tokens(w->tokens, elem_ctx);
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
    if (auto it = prop_map.find("object-position"); it != prop_map.end() && out_tree != nullptr) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("object-position", false, w);
        if (mode == 2) {
            out_tree->node_object_position_canon.erase(node);
        } else if (mode == 1) {
            if (doc != nullptr) {
                const GravityNodeId pnode = gravity_dom_node_parent(doc, node);
                if (const auto pit = out_tree->node_object_position_canon.find(pnode);
                    pit != out_tree->node_object_position_canon.end()) {
                    out_tree->node_object_position_canon[node] = pit->second;
                } else {
                    out_tree->node_object_position_canon.erase(node);
                }
            }
        } else if (w != nullptr) {
            gravity::css_internal::CssPositionValue pos{};
            std::string canon;
            if (gravity::css_internal::parse_css_position_tokens(w->tokens, pos, &canon)) {
                out_tree->node_object_position_canon[node] = std::move(canon);
            }
        }
    }
    if (auto it = prop_map.find("grid-lanes-pack"); it != prop_map.end() && out_tree != nullptr) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("grid-lanes-pack", false, w);
        if (mode == 0 && w != nullptr) {
            std::string pack_kw;
            size_t ident_cnt = 0U;
            bool ok = true;
            for (const auto& tk : w->tokens) {
                if (tk.kind == TokenKind::Whitespace) continue;
                if (tk.kind != TokenKind::Ident) { ok = false; break; }
                pack_kw = ascii_lower(tk.text);
                ++ident_cnt;
            }
            if (ok && ident_cnt == 1U && (pack_kw == "normal" || pack_kw == "dense")) {
                auto& gx = out_tree->node_grid_extras[node];
                gx.grid_lanes_pack = (pack_kw == "dense")
                                         ? GravityStyleTree::NodeGridExtras::kGridLanesPackDense
                                         : GravityStyleTree::NodeGridExtras::kGridLanesPackNormal;
                if (pack_kw == "dense") style.grid_auto_flow_dense = true;
            }
        }
    }
    if (auto it = prop_map.find("grid-lanes-direction"); it != prop_map.end() && out_tree != nullptr) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("grid-lanes-direction", false, w);
        if (mode == 0 && w != nullptr) {
            uint8_t axis = GravityStyleTree::NodeGridExtras::kGridLanesDirNormal;
            uint8_t flags = 0U;
            bool ok = true;
            bool saw_any = false;
            bool saw_normal = false;
            for (const auto& tk : w->tokens) {
                if (tk.kind == TokenKind::Whitespace) continue;
                if (tk.kind != TokenKind::Ident) { ok = false; break; }
                const std::string lw = ascii_lower(tk.text);
                saw_any = true;
                if (lw == "normal") {
                    if (saw_normal || axis != 0U || flags != 0U) { ok = false; break; }
                    saw_normal = true;
                } else if (lw == "row") {
                    if (saw_normal || axis != 0U) { ok = false; break; }
                    axis = GravityStyleTree::NodeGridExtras::kGridLanesDirRow;
                } else if (lw == "column") {
                    if (saw_normal || axis != 0U) { ok = false; break; }
                    axis = GravityStyleTree::NodeGridExtras::kGridLanesDirColumn;
                } else if (lw == "fill-reverse") {
                    if (saw_normal || (flags & GravityStyleTree::NodeGridExtras::kGridLanesDirFillReverse) != 0U) { ok = false; break; }
                    flags |= GravityStyleTree::NodeGridExtras::kGridLanesDirFillReverse;
                } else if (lw == "track-reverse") {
                    if (saw_normal || (flags & GravityStyleTree::NodeGridExtras::kGridLanesDirTrackReverse) != 0U) { ok = false; break; }
                    flags |= GravityStyleTree::NodeGridExtras::kGridLanesDirTrackReverse;
                } else {
                    ok = false;
                    break;
                }
            }
            if (ok && saw_any && (saw_normal || axis != 0U)) {
                auto& gx = out_tree->node_grid_extras[node];
                gx.grid_lanes_dir = saw_normal ? GravityStyleTree::NodeGridExtras::kGridLanesDirNormal
                                               : static_cast<uint8_t>(axis | flags);
            }
        }
    }
    if (auto it = prop_map.find("grid-lanes"); it != prop_map.end() && out_tree != nullptr) {
        const CandidateDecl* w = select_winning_candidate(it->second);
        const int mode = eval_keyword("grid-lanes", false, w);
        if (mode == 0 && w != nullptr) {
            uint8_t gl_axis = GravityStyleTree::NodeGridExtras::kGridLanesDirNormal;
            uint8_t gl_flags = 0U;
            bool gl_saw_dir = false;
            bool gl_saw_normal = false;
            std::string gl_area_str;
            std::vector<Token> track_toks;
            for (const auto& tk : w->tokens) {
                if (tk.kind == TokenKind::Whitespace) {
                    if (!track_toks.empty() && track_toks.back().kind != TokenKind::Whitespace) {
                        track_toks.push_back(tk);
                    }
                    continue;
                }
                if (tk.kind == TokenKind::String && gl_area_str.empty()) {
                    gl_area_str = tk.text;
                    continue;
                }
                if (tk.kind == TokenKind::Ident) {
                    const std::string lw = ascii_lower(tk.text);
                    if (lw == "normal" && !gl_saw_dir) {
                        gl_saw_dir = true;
                        gl_saw_normal = true;
                        continue;
                    }
                    if (lw == "row" && !gl_saw_normal && gl_axis == 0U) {
                        gl_saw_dir = true;
                        gl_axis = GravityStyleTree::NodeGridExtras::kGridLanesDirRow;
                        continue;
                    }
                    if (lw == "column" && !gl_saw_normal && gl_axis == 0U) {
                        gl_saw_dir = true;
                        gl_axis = GravityStyleTree::NodeGridExtras::kGridLanesDirColumn;
                        continue;
                    }
                    if (lw == "fill-reverse" && !gl_saw_normal) {
                        gl_saw_dir = true;
                        gl_flags |= GravityStyleTree::NodeGridExtras::kGridLanesDirFillReverse;
                        continue;
                    }
                    if (lw == "track-reverse" && !gl_saw_normal) {
                        gl_saw_dir = true;
                        gl_flags |= GravityStyleTree::NodeGridExtras::kGridLanesDirTrackReverse;
                        continue;
                    }
                }
                track_toks.push_back(tk);
            }
            while (!track_toks.empty() && track_toks.back().kind == TokenKind::Whitespace) {
                track_toks.pop_back();
            }
            const uint8_t eff_axis =
                gl_saw_normal ? GravityStyleTree::NodeGridExtras::kGridLanesDirNormal
                              : (gl_axis != 0U ? gl_axis : GravityStyleTree::NodeGridExtras::kGridLanesDirColumn);
            const uint8_t eff_dir =
                gl_saw_normal ? GravityStyleTree::NodeGridExtras::kGridLanesDirNormal
                              : static_cast<uint8_t>(eff_axis | gl_flags);
            auto& gx = out_tree->node_grid_extras[node];
            gx.grid_lanes_dir = eff_dir;
            gx.has_grid_lanes_shorthand = true;
            gx.grid_lanes_areas_raw = gl_area_str;
            gx.grid_lanes_tracks_raw.clear();
            for (const auto& tk : track_toks) {
                if (tk.kind == TokenKind::Whitespace) {
                    gx.grid_lanes_tracks_raw.push_back(' ');
                } else {
                    gx.grid_lanes_tracks_raw.append(tk.text);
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
                    s1.num = 1; s1.ident = w->tokens[0].text;
                    e1.num = 1; e1.ident = w->tokens[0].text;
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
            const int mode = eval_keyword("content", false, w);
            if (mode == 2 || is_keyword_token(w->tokens, "normal")) {
    if (out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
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
                    else out_tree->content_values.erase(node);
                }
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
    if (ext.is_grid_lanes) {
        uint8_t gl_dir_axis = GravityStyleTree::NodeGridExtras::kGridLanesDirNormal;
        if (out_tree != nullptr) {
            const auto gl_it = out_tree->node_grid_extras.find(node);
            if (gl_it != out_tree->node_grid_extras.end()) {
                gl_dir_axis = static_cast<uint8_t>(
                    gl_it->second.grid_lanes_dir & GravityStyleTree::NodeGridExtras::kGridLanesDirAxisMask);
            }
        }
        if (gl_dir_axis == GravityStyleTree::NodeGridExtras::kGridLanesDirRow) {
            ext.grid_cols_masonry = true;
            ext.grid_rows_masonry = false;
        } else if (gl_dir_axis == GravityStyleTree::NodeGridExtras::kGridLanesDirColumn) {
            ext.grid_rows_masonry = true;
            ext.grid_cols_masonry = false;
        } else if (!ext.grid_rows_masonry && !ext.grid_cols_masonry) {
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
    /* CSS Grid Lanes L3 §2.2: A grid child of a grid-lanes container can subgrid
     * only along the grid (lanes) axis; on the standalone axis `subgrid` behaves as `none`. */
    if (parent_ext.is_grid_lanes && self_is_grid) {
        const bool self_vert = (ext.writing_mode != GRAVITY_WM_HORIZONTAL_TB);
        const bool parent_vert = (parent_ext.writing_mode != GRAVITY_WM_HORIZONTAL_TB);
        const bool axis_swapped = (self_vert != parent_vert);
        const bool gl_lanes_cols = axis_swapped ? parent_ext.grid_cols_masonry : parent_ext.grid_rows_masonry;
        const bool gl_lanes_rows = axis_swapped ? parent_ext.grid_rows_masonry : parent_ext.grid_cols_masonry;
        if (ext.grid_is_subgrid_cols && !gl_lanes_cols) {
            ext.grid_is_subgrid_cols = false;
            style.grid_cols_count = 0U;
    if (out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                auto& gx = out_tree->node_grid_extras[node];
                gx.col_lines = {};
                gx.col_subgrid_spec.clear();
                gx.force_col_none = true;
            }
        }
        if (ext.grid_is_subgrid_rows && !gl_lanes_rows) {
            ext.grid_is_subgrid_rows = false;
            style.grid_rows_count = 0U;
    if (out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
                auto& gx = out_tree->node_grid_extras[node];
                gx.row_lines = {};
                gx.row_subgrid_spec.clear();
                gx.force_row_none = true;
            }
        }
        if (ext.grid_is_subgrid_cols && gl_lanes_cols &&
            out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
            out_tree->node_grid_extras[node].expand_bare_subgrid_col = true;
        }
        if (ext.grid_is_subgrid_rows && gl_lanes_rows &&
            out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
            out_tree->node_grid_extras[node].expand_bare_subgrid_row = true;
        }
    }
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
        static constexpr std::array<const char*, 45> kExtraInhProps = {{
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
            "unicode-bidi", "quotes", "line-break", "overflow-wrap", "word-break",
            "cursor", "fill-opacity", "math-depth",
            "stroke-dasharray", "stroke-dashoffset", "stroke-width"
        }};
        for (const char* ep : kExtraInhProps) {
            auto it = prop_map.find(ep);
            if (it == prop_map.end()) continue;
            const CandidateDecl* w = select_winning_candidate(it->second);
            const int mode = eval_keyword(ep, true, w);
            if (mode == 1) continue;
            if (mode == 2) { extra_vals.extra_inh_props.erase(ep); continue; }
            const std::string eps(ep);
            const GravityCssCalcContext& ctx_use =
                eps.starts_with("font-") ? font_prop_ctx : elem_ctx;
            if (eps == "fill-opacity") {
                double dv = 1.0;
                bool is_pct = false;
                if (w->tokens.size() == 1U && w->tokens[0].kind == TokenKind::Percentage) {
                    dv = std::clamp(w->tokens[0].number_value / 100.0, 0.0, 1.0);
                } else if (evaluate_scalar_or_pct_calc_ex(w->tokens, 0U, w->tokens.size(),
                                                          ctx_use, true, true, is_pct, dv)) {
                    if (is_pct) dv /= 100.0;
                    dv = std::isnan(dv) ? 0.0 : std::clamp(dv, 0.0, 1.0);
                } else if (w->tokens.size() == 1U && w->tokens[0].kind == TokenKind::Number) {
                    dv = std::clamp(w->tokens[0].number_value, 0.0, 1.0);
                } else {
                    continue;
                }
                char buf[48];
                std::snprintf(buf, sizeof(buf), "%.6g", dv);
                extra_vals.extra_inh_props[eps] = std::string(buf);
            } else if (eps == "math-depth") {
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
            } else if (eps == "font-palette") {
                std::string pm_canon;
                if (canonicalize_palette_mix_tokens(w->tokens, &ctx_use, pm_canon)) {
                    extra_vals.extra_inh_props[eps] = std::move(pm_canon);
                } else {
                    const std::string fv = fmt_extra_val(w->tokens, ctx_use);
                    if (!fv.empty()) extra_vals.extra_inh_props[eps] = fv;
                }
            } else if (eps == "font-stretch" || eps == "font-width") {
                const auto tr = trim_ws_token_edges(w->tokens);
                if (tr.size() == 1U && tr[0].kind == TokenKind::Ident) {
                    const std::string lw = ascii_lower(tr[0].text);
                    if (lw == "normal") { extra_vals.extra_inh_props[eps] = "100%"; continue; }
                    if (lw == "ultra-condensed") { extra_vals.extra_inh_props[eps] = "50%"; continue; }
                    if (lw == "extra-condensed") { extra_vals.extra_inh_props[eps] = "62.5%"; continue; }
                    if (lw == "condensed") { extra_vals.extra_inh_props[eps] = "75%"; continue; }
                    if (lw == "semi-condensed") { extra_vals.extra_inh_props[eps] = "87.5%"; continue; }
                    if (lw == "semi-expanded") { extra_vals.extra_inh_props[eps] = "112.5%"; continue; }
                    if (lw == "expanded") { extra_vals.extra_inh_props[eps] = "125%"; continue; }
                    if (lw == "extra-expanded") { extra_vals.extra_inh_props[eps] = "150%"; continue; }
                    if (lw == "ultra-expanded") { extra_vals.extra_inh_props[eps] = "200%"; continue; }
                }
                const std::string fv = fmt_extra_val(w->tokens, ctx_use);
                if (!fv.empty()) extra_vals.extra_inh_props[eps] = fv;
            } else {
                const std::string fv = fmt_extra_val(w->tokens, ctx_use);
                if (!fv.empty()) extra_vals.extra_inh_props[eps] = fv;
            }
        }
        static constexpr std::array<const char*, 83> kExtraSerProps = {{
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
            "background-origin", "background-repeat", "border-image-repeat"
        }};
        for (const char* ep : kExtraSerProps) {
            auto it = prop_map.find(ep);
            if (it == prop_map.end()) continue;
            const CandidateDecl* w = select_winning_candidate(it->second);
            const int mode = eval_keyword(ep, false, w);
            if (mode == 1) {
                auto pit = parent_extra_vals.extra_ser_props.find(ep);
                if (pit != parent_extra_vals.extra_ser_props.end()) {
                    extra_vals.extra_ser_props[ep] = pit->second;
                }
                continue;
            }
            if (mode == 2) continue;
            const std::string fv = fmt_extra_val(w->tokens, elem_ctx);
            if (!fv.empty()) {
                if (std::string_view(ep) == "filter" && w->tokens.size() >= 3U &&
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
                        extra_vals.extra_ser_props[ep] = std::move(ds);
                        continue;
                    }
                }
                if (std::string_view(ep) == "clip-path") {
                    constexpr std::string_view kDefaultClipBox = " border-box";
                    if (fv.size() > kDefaultClipBox.size() &&
                        fv.find('(') != std::string::npos &&
                        ascii_lower(fv.substr(fv.size() - kDefaultClipBox.size())) == kDefaultClipBox) {
                        extra_vals.extra_ser_props[ep] = fv.substr(0U, fv.size() - kDefaultClipBox.size());
                        continue;
                    }
                }
                extra_vals.extra_ser_props[ep] = fv;
            }
        }
        static constexpr std::array<const char*, 7> kRandomFixedOverrideProps = {{
            "translate", "text-indent", "flex-basis",
            "border-top-left-radius", "border-top-right-radius",
            "border-bottom-left-radius", "border-bottom-right-radius"
        }};
        for (const char* rp : kRandomFixedOverrideProps) {
            auto it = prop_map.find(rp);
            if (it == prop_map.end()) continue;
            const CandidateDecl* w = select_winning_candidate(it->second);
            if (w != nullptr && tokens_have_random_fn(w->tokens)) {
                const std::string fv = fmt_extra_val(w->tokens, elem_ctx);
                if (!fv.empty()) extra_vals.extra_ser_props[rp] = fv;
            }
        }
    }
    if (auto it_pa = prop_map.find("position-area"); it_pa != prop_map.end()) {
        const CandidateDecl* w = select_winning_candidate(it_pa->second);
        const int mode = eval_keyword("position-area", false, w);
        if (mode == 1) {
            auto pit = parent_extra_vals.extra_ser_props.find("position-area");
            if (pit != parent_extra_vals.extra_ser_props.end()) {
                extra_vals.extra_ser_props["position-area"] = pit->second;
            }
        } else if (mode == 2) {
            extra_vals.extra_ser_props["position-area"] = "none";
        } else if (w != nullptr) {
            const auto pa_parts = split_tokens_by_space(w->tokens);
            auto short_block_inline = [](const std::string& kw) -> std::string {
                auto strip = [&](std::string_view pfx) -> std::string {
                    const size_t pos = kw.find(pfx);
                    if (pos == std::string::npos) return {};
                    return kw.substr(0U, pos) + kw.substr(pos + pfx.size());
                };
                if (std::string s = strip("block-"); !s.empty()) return s;
                if (std::string s = strip("inline-"); !s.empty()) return s;
                return kw;
            };
            auto ambig_to_axis = [](const std::string& kw, const char* axis) -> std::string {
                const bool is_span = (kw.rfind("span-", 0U) == 0U);
                const std::string rest = is_span ? kw.substr(5U) : kw;
                const bool is_self = (rest.rfind("self-", 0U) == 0U);
                const std::string tail = is_self ? rest.substr(5U) : rest;
                return std::string(is_span ? "span-" : "") + (is_self ? "self-" : "") + axis + "-" + tail;
            };
            auto pa_grp = [](std::string_view kw) -> int {
                if (kw == "none") return 0;
                if (kw == "span-all") return 1;
                if (kw == "center") return 2;
                if (kw == "left" || kw == "right" || kw == "span-left" || kw == "span-right" ||
                    kw == "x-start" || kw == "x-end" || kw == "span-x-start" || kw == "span-x-end" ||
                    kw == "self-x-start" || kw == "self-x-end" || kw == "span-self-x-start" || kw == "span-self-x-end") return 3;
                if (kw == "top" || kw == "bottom" || kw == "span-top" || kw == "span-bottom" ||
                    kw == "y-start" || kw == "y-end" || kw == "span-y-start" || kw == "span-y-end" ||
                    kw == "self-y-start" || kw == "self-y-end" || kw == "span-self-y-start" || kw == "span-self-y-end") return 4;
                if (kw.find("self-block-") != std::string_view::npos) return 7;
                if (kw.find("self-inline-") != std::string_view::npos) return 8;
                if (kw.find("block-") != std::string_view::npos) return 5;
                if (kw.find("inline-") != std::string_view::npos) return 6;
                if (kw.find("self-start") != std::string_view::npos || kw.find("self-end") != std::string_view::npos) return 10;
                if (kw == "start" || kw == "end" || kw == "span-start" || kw == "span-end") return 9;
                return -1;
            };
            if (pa_parts.size() == 1U && pa_parts[0].size() == 1U && pa_parts[0][0].kind == TokenKind::Ident) {
                const std::string k0 = ascii_lower(pa_parts[0][0].text);
                if (pa_grp(k0) >= 0) extra_vals.extra_ser_props["position-area"] = k0;
            } else if (pa_parts.size() == 2U && pa_parts[0].size() == 1U && pa_parts[1].size() == 1U &&
                       pa_parts[0][0].kind == TokenKind::Ident && pa_parts[1][0].kind == TokenKind::Ident) {
                const std::string k0 = ascii_lower(pa_parts[0][0].text);
                const std::string k1 = ascii_lower(pa_parts[1][0].text);
                const int g0 = pa_grp(k0), g1 = pa_grp(k1);
                if (g0 > 0 && g1 > 0) {
                    std::string out_pa;
                    if (g0 == 1 && g1 == 1) out_pa = "span-all";
                    else if (g0 == 2 && g1 == 2) out_pa = "center";
                    else if ((g0 == 1 && g1 == 2) || (g0 == 2 && g1 == 1)) out_pa = k0 + " " + k1;
                    else if (g0 == 1 && (g1 == 3 || g1 == 4 || g1 == 5 || g1 == 6 || g1 == 7 || g1 == 8)) out_pa = k1;
                    else if (g1 == 1 && (g0 == 3 || g0 == 4 || g0 == 5 || g0 == 6 || g0 == 7 || g0 == 8)) out_pa = k0;
                    else if (g0 == 1 && (g1 == 9 || g1 == 10)) out_pa = ambig_to_axis(k1, "inline");
                    else if (g1 == 1 && (g0 == 9 || g0 == 10)) out_pa = ambig_to_axis(k0, "block");
                    else if (g0 == 3 && g1 == 4) out_pa = k0 + " " + k1;
                    else if (g0 == 4 && g1 == 3) out_pa = k1 + " " + k0;
                    else if ((g0 == 5 && g1 == 6) || (g0 == 7 && g1 == 8)) {
                        const std::string s0 = short_block_inline(k0), s1 = short_block_inline(k1);
                        out_pa = (s0 == s1) ? s0 : (s0 + " " + s1);
                    } else if ((g0 == 6 && g1 == 5) || (g0 == 8 && g1 == 7)) {
                        const std::string s0 = short_block_inline(k1), s1 = short_block_inline(k0);
                        out_pa = (s0 == s1) ? s0 : (s0 + " " + s1);
                    } else if ((g0 == 9 && g1 == 9) || (g0 == 10 && g1 == 10)) {
                        out_pa = (k0 == k1) ? k0 : (k0 + " " + k1);
                    } else if (g0 == 3 && g1 == 2) out_pa = k0 + " center";
                    else if (g0 == 2 && g1 == 3) out_pa = k1 + " center";
                    else if (g0 == 2 && g1 == 4) out_pa = "center " + k1;
                    else if (g0 == 4 && g1 == 2) out_pa = "center " + k0;
                    else if ((g0 == 5 || g0 == 7) && g1 == 2) out_pa = short_block_inline(k0) + " center";
                    else if (g0 == 2 && (g1 == 5 || g1 == 7)) out_pa = short_block_inline(k1) + " center";
                    else if ((g0 == 6 || g0 == 8) && g1 == 2) out_pa = "center " + short_block_inline(k0);
                    else if (g0 == 2 && (g1 == 6 || g1 == 8)) out_pa = "center " + short_block_inline(k1);
                    else if ((g0 == 9 || g0 == 10) && g1 == 2) out_pa = k0 + " center";
                    else if (g0 == 2 && (g1 == 9 || g1 == 10)) out_pa = "center " + k1;
                    if (!out_pa.empty()) extra_vals.extra_ser_props["position-area"] = std::move(out_pa);
                }
            }
        }
    }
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
            out_tree->extra_css_values[node] = extra_vals;
        } else {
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
                if (auto cvit = tree->custom_vars.find(anc); cvit != tree->custom_vars.end()) {
                    for (const auto& [vk, vv] : cvit->second) {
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
    const PropertyRuleMap* prop_rules = nullptr) {
    out_spec = GravityCssSpecificity{};
    out_visited = false;
    out_scope_prox = UINT32_MAX;
    if (out_from_part != nullptr) *out_from_part = false;
    if (out_part_host != nullptr) *out_part_host = GRAVITY_NODE_INVALID;
    if (!rule.media_query.empty() && !eval_media_query(rule.media_query, opts)) {
        return false;
    }
    if (!eval_container_queries_for_node(rule, doc, node, tree, container_sizes, opts, prop_rules)) {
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

struct CombinedSheetRuleIndex {
    std::unordered_map<std::string, std::vector<uint64_t>> by_id;
    std::unordered_map<std::string, std::vector<uint64_t>> by_class;
    std::unordered_map<std::string, std::vector<uint64_t>> by_tag;
    std::vector<uint64_t> universal;
    std::array<std::vector<uint64_t>, kMaxPseudoKindBuckets> pseudo_by_kind{};
    bool built = false;

    static constexpr uint64_t pack(size_t si, size_t ri) noexcept {
        return (static_cast<uint64_t>(si) << 32U) | static_cast<uint64_t>(ri);
    }

    void build(const std::vector<const GravityCssStylesheet*>& sheets) {
        size_t total_rules = 0U;
        for (const GravityCssStylesheet* sh : sheets) {
            if (sh != nullptr) total_rules += sh->rules.size();
        }
        if (total_rules <= kCssRuleIndexMinRules) return;
        auto push_asc = [](std::vector<uint64_t>& vec, uint64_t key) {
            if (vec.empty() || vec.back() != key) vec.push_back(key);
        };
        for (size_t si = 0U; si < sheets.size(); ++si) {
            const GravityCssStylesheet* sheet = sheets[si];
            if (sheet == nullptr) continue;
            for (size_t ri = 0U; ri < sheet->rules.size(); ++ri) {
                const uint64_t packed = pack(si, ri);
                const StyleRule& rule = sheet->rules[ri];
                for (const ComplexSelector& sel : rule.selectors) {
                    if (sel.pseudo_element != PseudoElementKind::None &&
                        sel.pseudo_element != PseudoElementKind::Slotted &&
                        sel.pseudo_element != PseudoElementKind::Part) {
                        const size_t pk = static_cast<size_t>(sel.pseudo_element);
                        if (pk < kMaxPseudoKindBuckets) push_asc(pseudo_by_kind[pk], packed);
                        continue;
                    }
                    if (sel.parts.empty() || sel.has_shadow_scoping_pseudo ||
                        sel.pseudo_element == PseudoElementKind::Slotted ||
                        sel.pseudo_element == PseudoElementKind::Part) {
                        push_asc(universal, packed);
                        continue;
                    }
                    const CompoundSelector& subj = sel.parts[0].compound;
                    if (!subj.ids.empty()) {
                        push_asc(by_id[ascii_lower(subj.ids[0])], packed);
                    } else if (!subj.classes.empty()) {
                        push_asc(by_class[ascii_lower(subj.classes[0])], packed);
                    } else if (!subj.type_lower.empty()) {
                        push_asc(by_tag[subj.type_lower], packed);
                    } else {
                        push_asc(universal, packed);
                    }
                }
            }
        }
        built = true;
    }

    void collect(const GravityDocument* doc,
                 GravityNodeId node,
                 std::vector<uint64_t>& out_refs,
                 std::string& key_buf) const {
        out_refs.clear();
        out_refs.insert(out_refs.end(), universal.begin(), universal.end());
        if (doc != nullptr && node != GRAVITY_NODE_INVALID &&
            gravity_dom_node_kind(doc, node) == GRAVITY_NODE_ELEMENT) {
            if (!by_id.empty()) {
                GravityStrSpan id_sp{};
                if (gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_ID, &id_sp) &&
                    id_sp.data != nullptr && id_sp.length > 0U) {
                    key_buf = ascii_lower(std::string_view(id_sp.data, id_sp.length));
                    if (const auto it = by_id.find(key_buf); it != by_id.end()) {
                        out_refs.insert(out_refs.end(), it->second.begin(), it->second.end());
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
                        key_buf = ascii_lower(cls_sv.substr(start, p - start));
                        if (const auto it = by_class.find(key_buf); it != by_class.end()) {
                            out_refs.insert(out_refs.end(), it->second.begin(), it->second.end());
                        }
                    }
                }
            }
            if (!by_tag.empty()) {
                const GravityStrSpan tag_sp = gravity_dom_node_tag_name(doc, node);
                if (tag_sp.data != nullptr && tag_sp.length > 0U) {
                    key_buf = ascii_lower(std::string_view(tag_sp.data, tag_sp.length));
                    if (const auto it = by_tag.find(key_buf); it != by_tag.end()) {
                        out_refs.insert(out_refs.end(), it->second.begin(), it->second.end());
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
                                     GravityStyleTree::ExtraCssValues* out_pseudo_extra = nullptr) {
    out_has_pseudo = false;
    out_pseudo_text.clear();
    out_pseudo_url.clear();

    const bool skip_pseudo_all =
        (out_tree != nullptr && target_pseudo != PseudoElementKind::None &&
         target_pseudo != PseudoElementKind::Backdrop &&
         static_cast<size_t>(target_pseudo) < 32U &&
         (out_tree->active_pseudo_mask & (1U << static_cast<size_t>(target_pseudo))) == 0U);
    if (skip_pseudo_all) return;

    PropMap prop_map;
    size_t total_expansions = 0U;
    bool any_rule_matched = false;
    const VarMap empty_vars;
    VarMap pseudo_vars;
    if (target_pseudo == PseudoElementKind::Backdrop) pseudo_vars = parent_vars;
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
    const auto run_pseudo_rule = [&](size_t si, size_t ri, const GravityCssStylesheet* sheet) {
            const GravityNodeId sh_scope = (si < sheet_scopes.size()) ? sheet_scopes[si] : GRAVITY_NODE_INVALID;
            const StyleRule& rule = sheet->rules[ri];
            if (rule.is_starting_style) return;
            GravityCssSpecificity best_spec{};
            bool unused_visited = false;
            uint32_t scope_prox = UINT32_MAX;
            if (!match_style_rule_on_node(
                    rule, doc, node, parent_bloom, target_pseudo, opts, target_frag, out_tree,
                    container_sizes, best_spec, unused_visited, scope_prox, sh_scope, has_cache)) {
                return;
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
                                             visiting, expanded, &parent_vars, nullptr, &opts)) {
                    collect_expanded_declaration(prop_map, d.name_lower, expanded, k);
                } else {
                    collect_expanded_declaration(
                        prop_map, d.name_lower,
                        {Token{TokenKind::Ident, "unset", {}, 0.0, false, false, '\0'}}, k);
                }
            }
    };
    if (out_tree != nullptr && target_pseudo != PseudoElementKind::None) {
        const size_t pk = static_cast<size_t>(target_pseudo);
        if (pk < 32U && (out_tree->active_pseudo_mask & (1U << pk)) == 0U &&
            target_pseudo != PseudoElementKind::Backdrop) {
            return;
        }
    }
    if (combined_idx != nullptr && combined_idx->built &&
        static_cast<size_t>(target_pseudo) < kMaxPseudoKindBuckets) {
        const auto& bucket = combined_idx->pseudo_by_kind[static_cast<size_t>(target_pseudo)];
        for (const uint64_t packed : bucket) {
            const size_t si = static_cast<size_t>(packed >> 32U);
            const size_t ri = static_cast<size_t>(packed & 0xFFFFFFFFULL);
            if (si >= sheets.size()) continue;
            const GravityCssStylesheet* sheet = sheets[si];
            if (sheet == nullptr || ri >= sheet->rules.size()) continue;
            run_pseudo_rule(si, ri, sheet);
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
                run_pseudo_rule(si, ri, sheet);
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
        if (content_blocks_box && (!any_rule_matched || out_pseudo_ext == nullptr)) return;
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
    GravityComputedStyleExt pseudo_ext = parent_ext;
    apply_resolved_properties(prop_map, node, parent_style, parent_ext,
                              initial_style, initial_ext, opts, parent_grid_areas, sheets,
                              nullptr, nullptr, out_pseudo_style, pseudo_ext,
                              opts.root_font_px > 0.0F ? opts.root_font_px
                                                       : static_cast<float>(GRAVITY_CSS_DEFAULT_ROOT_FONT_PX),
                              false, false, doc, false, false, 0.0F, &layer_reg,
                              nullptr, 0U, 0U, out_pseudo_extra);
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
                                uint32_t pre_sib_cnt = 0U,
                                const std::string* pre_doc_base_url = nullptr,
                                const CombinedSheetRuleIndex* combined_idx = nullptr,
                                std::vector<uint64_t>* scratch_refs = nullptr,
                                std::string* scratch_key = nullptr) {
    if (node == GRAVITY_NODE_INVALID) return;
    if (out_tree != nullptr && node < out_tree->styles.size()) {
        out_tree->visited_nodes.push_back(node);
    }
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
            std::string url_base;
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
            raw_decls.push_back(
                {pres_decls[pi].name_lower, RawCand{pk, nullptr, pres_decls[pi], false, {}}});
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
        std::vector<std::pair<std::string, RawCand>> starting_raw_decls;
        bool has_starting_match = false;
        auto match_candidate_rule = [&](size_t si, size_t ri, const GravityCssStylesheet* sheet,
                                        const std::string& sheet_base_u, GravityNodeId sh_scope) {
                const StyleRule& rule = sheet->rules[ri];
                GravityCssSpecificity best_spec{};
                bool best_visited = false;
                bool best_from_part = false;
                GravityNodeId best_part_host = GRAVITY_NODE_INVALID;
                uint32_t scope_prox = UINT32_MAX;
                if (!match_style_rule_on_node(
                        rule, doc, node, parent_bloom, PseudoElementKind::None, opts, target_frag,
                        out_tree, container_sizes, best_spec, best_visited, scope_prox, sh_scope,
                        has_cache, &best_from_part, &best_part_host, &prop_rules)) {
                    return;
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
                    k.attr_origin_elem = best_part_host;
                    const bool is_custom_decl = d.name_lower.starts_with("--");
                    const bool tag_custom = !is_custom_decl || prop_rules.contains(d.name_lower);
                    bool has_rel_url_tok = false;
                    if (!sheet_base_u.empty() && tag_custom) {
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
                        tag_decl_url_tokens(d_copy, sheet_base_u);
                        dst_vec.push_back(
                            {d.name_lower, RawCand{k, nullptr, std::move(d_copy), is_custom_decl, sheet_base_u}});
                    } else {
                        dst_vec.push_back(
                            {d.name_lower, RawCand{k, &d, {}, is_custom_decl, sheet_base_u}});
                    }
                }
        };
        if (combined_idx != nullptr && combined_idx->built &&
            scratch_refs != nullptr && scratch_key != nullptr) {
            combined_idx->collect(doc, node, *scratch_refs, *scratch_key);
            for (const uint64_t packed : *scratch_refs) {
                const size_t si = static_cast<size_t>(packed >> 32U);
                const size_t ri = static_cast<size_t>(packed & 0xFFFFFFFFULL);
                if (si >= sheets.size()) continue;
                const GravityCssStylesheet* sheet = sheets[si];
                if (sheet == nullptr || ri >= sheet->rules.size()) continue;
                const std::string& sheet_base_u =
                    !sheet->base_url.empty() ? sheet->base_url : doc_base_url;
                const GravityNodeId sh_scope = (si < sheet_scopes.size()) ? sheet_scopes[si] : GRAVITY_NODE_INVALID;
                match_candidate_rule(si, ri, sheet, sheet_base_u, sh_scope);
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
                    match_candidate_rule(si, ri, sheet, sheet_base_u, sh_scope);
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
                const std::string nm = inline_decls[di].name_lower;
                const bool is_custom_decl = nm.starts_with("--");
                if (!is_custom_decl || prop_rules.contains(nm)) {
                    tag_decl_url_tokens(inline_decls[di], doc_base_url);
                }
                CascadeKey k;
                k.tier = compute_tier(GRAVITY_CSS_ORIGIN_AUTHOR, inline_decls[di].important, true);
                k.important = inline_decls[di].important;
                k.sheet_index = UINT32_MAX;
                k.decl_index = di;
                k.rule_uid = UINT64_MAX;
                raw_decls.push_back(
                    {nm, RawCand{k, nullptr, inline_decls[di], is_custom_decl, doc_base_url}});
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
        std::unordered_set<std::string> inherited_flag_vars;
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
        {
            std::vector<CandidateDecl> fs_cands;
            for (const auto& entry : raw_decls) {
                if (entry.first == "font-size") {
                    const Declaration& d = entry.second.decl != nullptr ? *entry.second.decl
                                                                        : entry.second.inline_storage;
                    fs_cands.push_back(CandidateDecl{entry.second.key, d.value_tokens});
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
        std::unordered_set<std::string> registered_font_rel_vars;
        std::unordered_set<std::string> registered_vp_rel_vars;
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
            for (const auto& entry : raw_decls) {
                if (entry.first == "animation" || entry.first == "animation-name" ||
                    entry.first == "animation-duration" || entry.first == "animation-delay" ||
                    entry.first == "animation-iteration-count" ||
                    entry.first == "animation-composition") {
                    const Declaration& d = entry.second.decl != nullptr ? *entry.second.decl
                                                                        : entry.second.inline_storage;
                    collect_expanded_declaration(anim_probe, entry.first, d.value_tokens,
                                                 entry.second.key);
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
            for (const auto& entry : raw_decls) {
                if (entry.first == "transition" || entry.first == "transition-duration" ||
                    entry.first == "transition-delay" || entry.first == "transition-property" ||
                    entry.first == "transition-timing-function" ||
                    entry.first == "transition-behavior") {
                    const Declaration& d = entry.second.decl != nullptr ? *entry.second.decl
                                                                        : entry.second.inline_storage;
                    collect_expanded_declaration(tr_probe, entry.first, d.value_tokens,
                                                 entry.second.key);
                }
            }
            float tr_dur = 0.0F;
            if (auto tdit = tr_probe.find("transition-duration"); tdit != tr_probe.end()) {
                if (const CandidateDecl* dw = select_winning_candidate(tdit->second)) {
                    parse_duration_sec(dw->tokens, tr_dur);
                }
            }
            if (tr_dur > 0.0F) {
                for (const auto& sentry : starting_raw_decls) {
                    if (!sentry.second.is_custom) continue;
                    const std::string& vname = sentry.first;
                    auto end_it = node_vars.find(vname);
                    if (end_it == node_vars.end()) continue;
                    const Declaration& sd = sentry.second.decl != nullptr ? *sentry.second.decl
                                                                        : sentry.second.inline_storage;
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
    if (out_tree != nullptr && node != GRAVITY_NODE_INVALID) {
            if (node_vars.empty()) {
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

        /* Pass B: expand var() tokens (record IACVT as unset!) and flatten shorthands into PropMap */
        PropMap prop_map;
        size_t total_expansions = 0U;
        for (const auto& entry : raw_decls) {
            if (entry.second.is_custom) continue;
            const Declaration& d = entry.second.decl != nullptr ? *entry.second.decl
                                                                : entry.second.inline_storage;
            std::vector<Token> expanded;
            std::unordered_set<std::string> visiting;
            std::unordered_set<std::string> used_vars;
            const GravityNodeId attr_el =
                (entry.second.key.attr_origin_elem != GRAVITY_NODE_INVALID)
                    ? entry.second.key.attr_origin_elem
                    : node;
            GravityCssCalcContext decl_ctx = pass_a_ctx;
            if (entry.first == "font-palette" || entry.first == "font-feature-settings" ||
                entry.first == "font-variation-settings" || entry.first == "font-variant-alternates" ||
                entry.first == "font-size-adjust" || entry.first == "font-weight" ||
                entry.first == "font-width" || entry.first == "font-style") {
                decl_ctx.font_px = parent_style.font_size_px > 0.0F
                                       ? parent_style.font_size_px
                                       : decl_ctx.root_font_px;
            }
            CascadeKey exp_key = entry.second.key;
            if (has_subst_fn(d.value_tokens)) exp_key.from_arbitrary_subst = true;
            const bool track_fs_cycle = (entry.first == "font-size" && exp_key.from_arbitrary_subst);
            uint32_t d_call_seq = 0U;
            RandomEvalContext d_rctx{};
            d_rctx.property_name = &entry.first;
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
                    prop_map, entry.first,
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
                        prop_map, entry.first,
                        {Token{TokenKind::Ident, "unset", {}, 0.0, false, false, '\0'}},
                        exp_key);
                    continue;
                }
            }
            /* CSS Values 5 / csswg-drafts#13189: break viewport-unit scrollbar cycles on root overflow. */
            if (exp_key.from_arbitrary_subst && !registered_vp_rel_vars.empty() &&
                gravity_dom_node_parent(doc, node) == gravity_document_root(doc) &&
                (entry.first == "overflow" || entry.first == "overflow-x" || entry.first == "overflow-y")) {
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
                        prop_map, entry.first,
                        {Token{TokenKind::Ident, "unset", {}, 0.0, false, false, '\0'}},
                        exp_key);
                    continue;
                }
            }
            if (!entry.second.url_base.empty()) {
                for (Token& tk : expanded) {
                    if (tk.url_base.empty() &&
                        (tk.kind == TokenKind::Url ||
                         (tk.kind == TokenKind::Function && ascii_lower(tk.text) == "url"))) {
                        tk.url_base = entry.second.url_base;
                    }
                }
            }
            collect_expanded_declaration(prop_map, entry.first, expanded, exp_key);
        }

        const bool is_root_elem =
            (gravity_dom_node_parent(doc, node) == gravity_document_root(doc));
        const bool is_th_elem =
            gravity_str_eq_ascii_ci(gravity_dom_node_tag_name(doc, node), GravityStrSpan{"th", 2U});
        const GravityCssCalcContext cnt_ctx{
            opts.viewport_width_px, opts.viewport_height_px, resolved_root_font_px,
            style.font_size_px, 0.0F, 0U, 0U, cnt_sib_idx, cnt_sib_cnt, 0.0F, 0.0F, 0.0F};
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
                    const GravityNodeId sattr_el =
                        (sentry.second.key.attr_origin_elem != GRAVITY_NODE_INVALID)
                            ? sentry.second.key.attr_origin_elem
                            : node;
                    if (substitute_vars_and_attr(sd.value_tokens, node_vars, doc, sattr_el,
                                                 opts.prefers_dark_color_scheme, 0U,
                                                 opts.max_var_expansions, st_exp, visiting, expanded,
                                                 &parent_vars, &inherited_flag_vars, &opts)) {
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
                    GravityComputedStyle bst = out_tree->fallback_style;
                    std::string btxt;
                    std::string burl;
                    GravityComputedStyleExt bext{};
                    resolve_pseudo_element_for_node(
                        doc, node, parent_bloom, PseudoElementKind::Before, style, ext, node_vars,
                        initial_style, initial_ext, opts, parent_grid_areas, layer_reg, counters,
                        child_created_counters, sheets, sheet_scopes, container_sizes, out_tree, true, hb,
                        bst, btxt, burl, has_cache, &bext, nullptr, combined_idx);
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
                    if (hb || bext.bg_layers[0].size_kind != GRAVITY_BG_SIZE_AUTO ||
                        bext.font_family[0] != '\0') {
                        out_tree->before_ext_styles[node] = bext;
                    }
                }
                if (has_pm(PseudoElementKind::After)) {
                    bool ha = false;
                    GravityComputedStyle ast = out_tree->fallback_style;
                    std::string atxt;
                    std::string aurl;
                    GravityComputedStyleExt aext{};
                    resolve_pseudo_element_for_node(
                        doc, node, parent_bloom, PseudoElementKind::After, style, ext, node_vars,
                        initial_style, initial_ext, opts, parent_grid_areas, layer_reg, counters,
                        child_created_counters, sheets, sheet_scopes, container_sizes, out_tree, true, ha,
                        ast, atxt, aurl, has_cache, &aext, nullptr, combined_idx);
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
                    if (ha || aext.bg_layers[0].size_kind != GRAVITY_BG_SIZE_AUTO ||
                        aext.font_family[0] != '\0') {
                        out_tree->after_ext_styles[node] = aext;
                    }
                }
                if (has_pm(PseudoElementKind::Marker)) {
                    bool hm = false;
                    GravityComputedStyle mstyle{};
                    GravityComputedStyleExt mext{};
                    GravityStyleTree::ExtraCssValues mxtra{};
                    std::string mtext;
                    std::string murl;
                    resolve_pseudo_element_for_node(
                        doc, node, parent_bloom, PseudoElementKind::Marker, style, ext, node_vars,
                        initial_style, initial_ext, opts, parent_grid_areas, layer_reg, counters,
                        child_created_counters, sheets, sheet_scopes, container_sizes, out_tree, false, hm, mstyle, mtext, murl, has_cache, &mext, nullptr, combined_idx, &mxtra);
                    if (hm) {
                        out_tree->marker_styles[node] = mstyle;
                        out_tree->marker_ext_styles[node] = mext;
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
                        false, hbm, bmstyle, bmtext, bmurl, has_cache, nullptr, nullptr, combined_idx);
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
                        false, ham, amstyle, amtext, amurl, has_cache, nullptr, nullptr, combined_idx);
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
                        child_created_counters, sheets, sheet_scopes, container_sizes, out_tree, false, hp, pstyle, ptext, purl, has_cache, nullptr, nullptr, combined_idx);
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
                        child_created_counters, sheets, sheet_scopes, container_sizes, out_tree, false, hfsb, fsbstyle, fsbtext, fsburl, has_cache, nullptr, nullptr, combined_idx);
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
                        child_created_counters, sheets, sheet_scopes, container_sizes, out_tree, false, hdc, dcstyle, dctext, dcurl, has_cache, nullptr, nullptr, combined_idx);
                    if (hdc) out_tree->details_content_styles[node] = dcstyle;
                }
                if (has_pm(PseudoElementKind::FirstLine)) {
                    bool hfl = false;
                    GravityComputedStyle flstyle{};
                    GravityComputedStyleExt flext{};
                    GravityStyleTree::ExtraCssValues flxtra{};
                    std::string fltext;
                    std::string flurl;
                    resolve_pseudo_element_for_node(
                        doc, node, parent_bloom, PseudoElementKind::FirstLine, style, ext, node_vars,
                        initial_style, initial_ext, opts, parent_grid_areas, layer_reg, counters,
                        child_created_counters, sheets, sheet_scopes, container_sizes, out_tree, false, hfl, flstyle, fltext, flurl, has_cache, &flext, nullptr, combined_idx, &flxtra);
                    if (hfl) {
                        out_tree->first_line_styles[node] = flstyle;
                        out_tree->first_line_ext_styles[node] = flext;
                        out_tree->first_line_extra_values[node] = std::move(flxtra);
                    }
                }
                const bool fl_ignored_cont =
                    (style.display == GRAVITY_DISPLAY_FLEX || style.display == GRAVITY_DISPLAY_INLINE_FLEX ||
                     style.display == GRAVITY_DISPLAY_GRID || style.display == GRAVITY_DISPLAY_INLINE_GRID);
                if (has_pm(PseudoElementKind::FirstLetter) && !fl_ignored_cont) {
                    bool hflet = false;
                    GravityComputedStyle fletstyle{};
                    GravityComputedStyleExt fletext{};
                    GravityStyleTree::ExtraCssValues fletxtra{};
                    std::string flettext;
                    std::string fleturl;
                    resolve_pseudo_element_for_node(
                        doc, node, parent_bloom, PseudoElementKind::FirstLetter, style, ext, node_vars,
                        initial_style, initial_ext, opts, parent_grid_areas, layer_reg, counters,
                        child_created_counters, sheets, sheet_scopes, container_sizes, out_tree, false, hflet, fletstyle, flettext, fleturl, has_cache, &fletext, nullptr, combined_idx, &fletxtra);
                    if (hflet) {
                        out_tree->first_letter_styles[node] = fletstyle;
                        out_tree->first_letter_ext_styles[node] = fletext;
                        out_tree->first_letter_extra_values[node] = std::move(fletxtra);
                    }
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
                        hbd, bdstyle, bdtext, bdurl, has_cache, &bdext, &bdvars, combined_idx);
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
        ext.loaded_font_ch_ratio = parent_ext.loaded_font_ch_ratio;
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
    CombinedSheetRuleIndex combined_idx;
    combined_idx.build(sheets);
    std::vector<uint64_t> scratch_refs;
    std::string scratch_key;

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
            f.sibling_index, f.sibling_count,
            &doc_base_url, combined_idx.built ? &combined_idx : nullptr,
            &scratch_refs, &scratch_key);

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
    GravityStyleTree** out_styles,
    GravityStyleTree* reuse_tree = nullptr) {
    if (doc == nullptr || out_styles == nullptr || (sheets == nullptr && sheet_count > 0U) ||
        (container_sizes == nullptr && container_size_count > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    *out_styles = nullptr;

    const GravityCssResolveOptions opts =
        options != nullptr ? *options : gravity_css_default_resolve_options();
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
        /* O(N_live) reset: only touch previously visited live nodes instead of
         * zero-filling detached slots in the monotonic DOM arena. */
        for (const GravityNodeId vn : tree->visited_nodes) {
            if (vn < tree->styles.size()) {
                tree->styles[vn] = tree->fallback_style;
                tree->ext_styles[vn] = tree->fallback_ext;
            }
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
        tree->visited_nodes.clear();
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

    GlobalLayerRegistry layer_reg;
    layer_reg.build(merged_sheets);

    PropertyRuleMap prop_rules;
    std::unordered_map<std::string, uint32_t> prop_rule_ranks;
    std::unordered_map<std::string, uint32_t> fn_rule_ranks;
    std::unordered_map<std::string, std::pair<uint32_t, GravityCssFontFaceRule>> ff_winners;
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
            const size_t in = std::min(ff.integrity.size(),
                                       static_cast<size_t>(GRAVITY_CSS_FONT_FAMILY_MAX - 1));
            std::memcpy(out_ff.integrity, ff.integrity.data(), in);
            out_ff.integrity[in] = '\0';
            out_ff.font_weight = ff.font_weight;
            out_ff.credentials_mode = ff.credentials_mode;
            out_ff.italic = ff.italic;
            out_ff.has_src = ff.has_src;
            uint32_t ff_rank = UINT32_MAX;
            if (!ff.layer.empty() && si < layer_reg.sheet_layer_ranks.size()) {
                auto rit = layer_reg.sheet_layer_ranks[si].find(ff.layer);
                ff_rank = (rit != layer_reg.sheet_layer_ranks[si].end()) ? rit->second : 0U;
            }
            const std::string ff_key = ascii_lower(ff.font_family) + "|" +
                                       std::to_string(ff.font_weight) + "|" +
                                       (ff.italic ? "i" : "n");
            auto fit = ff_winners.find(ff_key);
            if (fit == ff_winners.end()) {
                ff_order.push_back(ff_key);
                ff_winners.emplace(ff_key, std::make_pair(ff_rank, out_ff));
            } else if (ff_rank >= fit->second.first) {
                fit->second = std::make_pair(ff_rank, out_ff);
            }
        }
    }
    for (const std::string& fk : ff_order) {
        tree->font_faces.push_back(ff_winners[fk].second);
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
                            bool has_custom_props) {
    if (tree == nullptr) return;
    (void)merged_sheets;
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
    tree->cached_layer_reg.reset();
    tree->cached_combined_idx.reset();
    tree->cached_valid = (opts.interaction_state_count == 0U && opts.loaded_font_count == 0U &&
                          tree->cssom_unvisited_tree == nullptr && !tree->has_container_queries);
}

bool style_tree_cache_matches(const GravityStyleTree* tree,
                              const GravityDocument* doc,
                              const GravityCssStylesheet* const* sheets,
                              const GravityNodeId* sheet_scopes,
                              size_t sheet_count,
                              uint64_t sheet_cache_epoch,
                              const GravityCssResolveOptions& opts) noexcept {
    if (tree == nullptr || !tree->cached_valid || !tree->cached_can_incremental_leaf) return false;
    if (tree->cached_doc != doc || tree->cached_sheet_cache_epoch != sheet_cache_epoch) return false;
    if (opts.interaction_state_count != 0U || opts.loaded_font_count != 0U) return false;
    if (tree->cached_apply_ua != opts.apply_ua_stylesheet ||
        tree->cached_has_measure_ch != (opts.measure_ch_px != nullptr) ||
        tree->cached_prefers_dark != opts.prefers_dark_color_scheme ||
        tree->cached_viewport_w != opts.viewport_width_px ||
        tree->cached_viewport_h != opts.viewport_height_px ||
        tree->cached_root_font_px != opts.root_font_px ||
        tree->cached_animation_time_sec != opts.animation_time_sec) {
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
    const GravityCssResolveOptions opts =
        options != nullptr ? *options : gravity_css_default_resolve_options();
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();

    GravityStyleTree* existing = *inout_styles;
    const uint64_t cur_epoch = gravity_dom_style_epoch(doc);
    size_t dirty_leaf_count = 0U;
    const bool dirty_all = gravity_dom_style_dirty_all(doc);
    const GravityNodeId* dirty_leaves = gravity_dom_style_dirty_leaves(doc, &dirty_leaf_count);

    if (existing != nullptr && !dirty_all &&
        gravity::css_internal::style_tree_cache_matches(
            existing, doc, sheets, sheet_scopes, sheet_count, sheet_cache_epoch, opts)) {
        if (dirty_leaf_count == 0U && existing->cached_doc_style_epoch == cur_epoch) {
            return GRAVITY_OK;
        }
        if (dirty_leaf_count > 0U && dirty_leaves != nullptr && !existing->cached_has_any_custom_props) {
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
                if (!existing->cached_combined_idx) {
                    auto ci = std::make_shared<gravity::css_internal::CombinedSheetRuleIndex>();
                    ci->build(merged_sheets);
                    existing->cached_combined_idx = std::move(ci);
                }
                const auto& layer_reg = *static_cast<const gravity::css_internal::GlobalLayerRegistry*>(
                    existing->cached_layer_reg.get());
                const auto& combined_idx = *static_cast<const gravity::css_internal::CombinedSheetRuleIndex*>(
                    existing->cached_combined_idx.get());
                gravity::css_internal::PropertyRuleMap prop_rules;
                gravity::css_internal::CounterTable counters;
                std::vector<std::string> parent_created;
                std::unordered_map<GravityNodeId, gravity::css_internal::VarMap> slot_var_map;
                gravity::css_internal::HasEvalCache has_cache;
                gravity::css_internal::VarMap empty_vars;
                gravity::css_internal::GridAreaMap empty_areas;
                std::vector<uint64_t> scratch_refs;
                std::string scratch_key;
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
                    gravity::css_internal::VarMap out_vars;
                    uint64_t out_bloom = 0ULL;
                    gravity::css_internal::GridAreaMap out_areas;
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
                        empty_vars, parent_bloom, empty_areas, layer_reg, prop_rules, counters,
                        parent_created, merged_sheets, merged_scopes, nullptr, opts,
                        existing->fallback_style, existing->fallback_ext, existing, slot_var_map,
                        false, root_font_px, no_rules, -1.0F, in_display_none, in_fg_fc,
                        out_vars, out_bloom, out_areas, child_created, dummy_bt, dummy_rf,
                        dummy_tr, dummy_cp, dummy_dn, dummy_fg, &has_cache, sib_idx, sib_cnt,
                        &existing->cached_doc_base_url,
                        combined_idx.built ? &combined_idx : nullptr,
                        &scratch_refs, &scratch_key);
                }
                existing->cached_doc_style_epoch = cur_epoch;
                gravity_dom_clear_style_dirty(doc);
                return GRAVITY_OK;
            }
        }
    }

    GravityStyleTree* reuse_ptr = *inout_styles;
    GravityStyleTree* fresh = nullptr;
    const GravityStatus st = gravity::css_internal::resolve_styles_core(
        doc, sheets, sheet_scopes, sheet_count, &opts, nullptr, 0U, alloc, &fresh, reuse_ptr);
    if (st != GRAVITY_OK) return st;

    std::vector<const GravityCssStylesheet*> merged_sheets;
    if (opts.apply_ua_stylesheet) {
        if (const GravityCssStylesheet* ua = gravity::css_internal::get_cached_ua_stylesheet()) {
            merged_sheets.push_back(ua);
        }
    }
    for (size_t i = 0U; i < sheet_count; ++i) {
        if (sheets[i] != nullptr) merged_sheets.push_back(sheets[i]);
    }
    bool can_leaf = false;
    bool has_index_pseudo = false;
    bool has_custom_props = false;
    gravity::css_internal::analyze_sheets_for_incremental(
        merged_sheets, can_leaf, has_index_pseudo, has_custom_props);
    gravity::css_internal::stamp_style_tree_cache(
        fresh, doc, sheets, sheet_scopes, sheet_count, sheet_cache_epoch, opts,
        merged_sheets, can_leaf, has_index_pseudo, has_custom_props);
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

uint8_t gravity_css_grid_lanes_direction(const GravityStyleTree* tree,
                                         GravityNodeId node) {
    if (tree == nullptr || node == GRAVITY_NODE_INVALID) {
        return static_cast<uint8_t>(GRAVITY_GRID_LANES_DIR_NORMAL);
    }
    const auto it = tree->node_grid_extras.find(node);
    if (it == tree->node_grid_extras.end()) {
        return static_cast<uint8_t>(GRAVITY_GRID_LANES_DIR_NORMAL);
    }
    return it->second.grid_lanes_dir;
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
    if (style == nullptr || out_buf == nullptr || out_cap == 0U) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    static constexpr double kSerRoundScale = 100000.0;
    static constexpr double kSerIntEps = 1e-5;
    static constexpr double kSerPreciseZeroEps = 1e-12;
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
    auto append_precise_num = [](std::string& dst, double v) {
        if (std::isnan(v)) { dst.push_back('0'); return; }
        if (std::isinf(v)) {
            dst.append((v > 0.0) ? "10000000" : "-10000000");
            return;
        }
        if (std::abs(v) < kSerPreciseZeroEps) { dst.push_back('0'); return; }
        char buf[kNumFmtBufCap];
        const int n = std::snprintf(buf, sizeof(buf), "%.12g", v);
        if (n > 0) dst.append(buf, static_cast<size_t>(n));
    };
    auto format_color_str = [&](GravityCssColor c) -> std::string {
        return gravity::css_internal::format_css_color_srgb(c);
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
    };
    auto append_len = [&](std::string& dst, const char* name, GravityCssLength l, const char* none_str) {
        dst.append(name);
        dst.append(": ");
        dst.append(format_len_str(l, none_str));
        dst.append("; ");
    };
    const GravityStyleTree::ExtraCssValues* xtra = override_xtra;
    if (xtra == nullptr && tree != nullptr && node != GRAVITY_NODE_INVALID) {
        if (const auto xit = tree->extra_css_values.find(node); xit != tree->extra_css_values.end()) {
            xtra = &xit->second;
        }
    }
    auto format_prop_len_str = [&](const char* prop_name, GravityCssLength l, const char* none_str) -> std::string {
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
                else res.append("flow-start");
                break;
            case GRAVITY_ALIGN_FLEX_END:
                if ((flags & GRAVITY_ALIGN_FLAG_SELF_DIR) != 0U) res.append("self-end");
                else if ((flags & GRAVITY_ALIGN_FLAG_PHYSICAL_LR) != 0U) res.append("right");
                else if ((flags & GRAVITY_ALIGN_FLAG_LOGICAL_START_END) != 0U) res.append("end");
                else res.append("flow-end");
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
    if (xtra != nullptr && xtra->extra_ser_props.contains("display") &&
        style->position != GRAVITY_POSITION_ABSOLUTE &&
        style->position != GRAVITY_POSITION_FIXED &&
        style->float_mode == GRAVITY_FLOAT_NONE) {
        const std::string& dsp_ov = xtra->extra_ser_props.at("display");
        static constexpr std::string_view kExtraDisplayKeywords[] = {
            "run-in", "ruby", "ruby-base", "ruby-text",
            "ruby-base-container", "ruby-text-container",
            "flow-root list-item", "inline flow-root list-item",
            "run-in flow-root list-item", "run-in list-item",
            "block ruby", "inline ruby",
            "inline list-item", "list-item", "flow-root",
        };
        bool use_ov = (dsp_ov.rfind("run-in ", 0U) == 0U);
        if (!use_ov) {
            for (const std::string_view kw : kExtraDisplayKeywords) {
                if (dsp_ov == kw) { use_ov = true; break; }
            }
        }
        append_kv(ser, "display", use_ov ? dsp_ov.c_str() : disp_str(style->display));
    } else {
        append_kv(ser, "display", disp_str(style->display));
    }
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
        if (auto pait = xtra->extra_ser_props.find("position-area");
            pait != xtra->extra_ser_props.end() && !pait->second.empty()) {
            append_kv(ser, "position-area", pait->second);
        } else {
            append_kv(ser, "position-area", "none");
        }
    } else {
        append_color(ser, "color", style->color);
        append_color(ser, "background-color", style->background_color);
        append_kv(ser, "position-area", "none");
    }
    append_kv(ser, "background-image",
              (xtra != nullptr && xtra->has_bg_image && !xtra->bg_image_str.empty())
                  ? xtra->bg_image_str
                  : std::string("none"));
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
    if (xtra != nullptr && xtra->extra_ser_props.contains("aspect-ratio")) {
        append_kv(ser, "aspect-ratio", xtra->extra_ser_props.at("aspect-ratio"));
    } else if (ext != nullptr && ext->has_aspect_ratio && ext->aspect_ratio > 0.0F) {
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
    if (xtra != nullptr) {
        if (auto rit = xtra->extra_ser_props.find("flex-basis"); rit != xtra->extra_ser_props.end()) {
            fb_s = rit->second;
        }
    }
    if (!fb_s.empty()) {
        /* use random(fixed ...) override */
    } else if (ext != nullptr && ext->flex_basis_content) {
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

    std::string ser_w = has_used_width
                            ? format_len_str(GravityCssLength{GRAVITY_LEN_PX, std::max(0.0F, used_width_px), 0.0F}, "auto")
                            : format_prop_len_str("width", style->width, "auto");
    std::string ser_h = has_used_height
                            ? format_len_str(GravityCssLength{GRAVITY_LEN_PX, std::max(0.0F, used_height_px), 0.0F}, "auto")
                            : format_prop_len_str("height", style->height, "auto");
    std::string ser_minw = format_prop_len_str("min-width", style->min_width, "auto");
    std::string ser_maxw = format_prop_len_str("max-width", style->max_width, "none");
    std::string ser_minh = format_prop_len_str("min-height", style->min_height, "auto");
    std::string ser_maxh = format_prop_len_str("max-height", style->max_height, "none");
    append_kv(ser, "width", ser_w);
    append_kv(ser, "height", ser_h);
    append_kv(ser, "min-width", ser_minw);
    append_kv(ser, "max-width", ser_maxw);
    append_kv(ser, "min-height", ser_minh);
    append_kv(ser, "max-height", ser_maxh);
    const bool is_vert_sz = (ext != nullptr && ext->writing_mode != GRAVITY_WM_HORIZONTAL_TB);
    append_kv(ser, "inline-size", is_vert_sz ? ser_h : ser_w);
    append_kv(ser, "block-size", is_vert_sz ? ser_w : ser_h);
    append_kv(ser, "min-inline-size", is_vert_sz ? ser_minh : ser_minw);
    append_kv(ser, "max-inline-size", is_vert_sz ? ser_maxh : ser_maxw);
    append_kv(ser, "min-block-size", is_vert_sz ? ser_minw : ser_minh);
    append_kv(ser, "max-block-size", is_vert_sz ? ser_maxw : ser_maxh);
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
    {
        std::string sst = "none";
        if (ext != nullptr && ext->scroll_snap_axis != GRAVITY_SCROLL_SNAP_AXIS_NONE) {
            if (ext->scroll_snap_axis == (GRAVITY_SCROLL_SNAP_AXIS_X | GRAVITY_SCROLL_SNAP_AXIS_Y)) {
                sst = "both";
            } else if (ext->scroll_snap_axis == GRAVITY_SCROLL_SNAP_AXIS_X) {
                sst = "x";
            } else if (ext->scroll_snap_axis == GRAVITY_SCROLL_SNAP_AXIS_Y) {
                sst = "y";
            }
            if (ext->scroll_snap_strictness == GRAVITY_SCROLL_SNAP_STRICT_MANDATORY) {
                sst.append(" mandatory");
            } else if (ext->scroll_snap_strictness == GRAVITY_SCROLL_SNAP_STRICT_PROXIMITY) {
                sst.append(" proximity");
            }
        }
        append_kv(ser, "scroll-snap-type", sst);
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
        if (es == "auto" && !is_bare_ident_side(is_col, false, ss)) return ss;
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
    {
        const uint8_t gl_pack = (node_gx != nullptr) ? node_gx->grid_lanes_pack : 0U;
        append_kv(ser, "grid-lanes-pack",
                  (gl_pack == GravityStyleTree::NodeGridExtras::kGridLanesPackDense) ? "dense" : "normal");
        const uint8_t gl_dir = (node_gx != nullptr) ? node_gx->grid_lanes_dir : 0U;
        const uint8_t gl_axis = static_cast<uint8_t>(
            gl_dir & GravityStyleTree::NodeGridExtras::kGridLanesDirAxisMask);
        std::string gl_dir_s = "normal";
        if (gl_axis == GravityStyleTree::NodeGridExtras::kGridLanesDirRow) gl_dir_s = "row";
        else if (gl_axis == GravityStyleTree::NodeGridExtras::kGridLanesDirColumn) gl_dir_s = "column";
        if (gl_axis != GravityStyleTree::NodeGridExtras::kGridLanesDirNormal) {
            if ((gl_dir & GravityStyleTree::NodeGridExtras::kGridLanesDirFillReverse) != 0U) {
                gl_dir_s.append(" fill-reverse");
            }
            if ((gl_dir & GravityStyleTree::NodeGridExtras::kGridLanesDirTrackReverse) != 0U) {
                gl_dir_s.append(" track-reverse");
            }
        }
        append_kv(ser, "grid-lanes-direction", gl_dir_s);
        if (node_gx != nullptr && node_gx->has_grid_lanes_shorthand) {
            std::string gl_sh;
            if (!node_gx->grid_lanes_areas_raw.empty()) {
                gl_sh.push_back('"');
                gl_sh.append(node_gx->grid_lanes_areas_raw);
                gl_sh.push_back('"');
            }
            if (!node_gx->grid_lanes_tracks_raw.empty()) {
                if (!gl_sh.empty()) gl_sh.push_back(' ');
                gl_sh.append(node_gx->grid_lanes_tracks_raw);
            }
            if (!gl_sh.empty()) gl_sh.push_back(' ');
            gl_sh.append(gl_dir_s);
            append_kv(ser, "grid-lanes", gl_sh);
        }
    }
    auto append_line_names_at = [](const GravityStyleTree::NodeGridAxisNamedLines* lns,
                                   size_t line_idx0,
                                   size_t total_tracks,
                                   std::string& dst,
                                   bool prefix_space,
                                   size_t explicit_offset = 0U,
                                   size_t explicit_count = 0U) {
        if (lns == nullptr) return;
        if (line_idx0 < explicit_offset) return;
        const size_t exp_line_idx0 = line_idx0 - explicit_offset;
        const size_t avail_after = (total_tracks > explicit_offset) ? (total_tracks - explicit_offset) : 0U;
        const size_t exp_tracks = (explicit_count > 0U) ? explicit_count : avail_after;
        if (explicit_count > 0U && exp_line_idx0 > explicit_count) return;
        const size_t limit = std::min(lns->area_lines_begin, lns->abi_lines.size());
        const size_t exp_before = lns->explicit_before_repeat;
        const size_t pat_len = lns->repeat_pattern_len;
        const size_t exp_after = lns->explicit_after_repeat;
        size_t reps = 0U;
        if (pat_len > 0U && exp_tracks >= exp_before + exp_after) {
            reps = (exp_tracks - exp_before - exp_after) / pat_len;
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
                nl.line_index == static_cast<int32_t>(exp_line_idx0)) {
                push_name(nl);
            }
        }
        if (pat_len > 0U && reps > 0U && exp_line_idx0 >= exp_before && exp_line_idx0 <= rep_end) {
            for (size_t r = 0U; r < reps; ++r) {
                const size_t rep_base = exp_before + r * pat_len;
                for (size_t i = 0U; i < limit; ++i) {
                    const auto& nl = lns->abi_lines[i];
                    if (nl.is_in_repeat && nl.line_index >= 0 &&
                        rep_base + static_cast<size_t>(nl.line_index) == exp_line_idx0) {
                        push_name(nl);
                    }
                }
            }
        }
        for (size_t i = 0U; i < limit; ++i) {
            const auto& nl = lns->abi_lines[i];
            if (nl.is_after_repeat && nl.line_index >= 0 &&
                rep_end + static_cast<size_t>(nl.line_index) == exp_line_idx0) {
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
    auto expand_subgrid_line_names = [](std::string_view raw, size_t target_lines) -> std::string {
        /* CSS Grid L2 §2.1 & §7.2.6: expand subgrid <line-name-list> repeat(N/auto-fill, ...)
         * and clamp/pad to the inherited track line count (span + 1). */
        auto skip_ws = [&](size_t& p) noexcept {
            while (p < raw.size() && (raw[p] == ' ' || raw[p] == '\t' || raw[p] == '\n' ||
                                      raw[p] == '\r' || raw[p] == '\f')) {
                ++p;
            }
        };
        auto parse_bracket_list = [&](size_t& p, std::vector<std::string>& out_slots) {
            while (p < raw.size()) {
                skip_ws(p);
                if (p >= raw.size() || raw[p] != '[') break;
                const size_t close = raw.find(']', p + 1U);
                if (close == std::string_view::npos) break;
                std::string_view inner = raw.substr(p + 1U, close - (p + 1U));
                while (!inner.empty() && inner.front() == ' ') inner.remove_prefix(1U);
                while (!inner.empty() && inner.back() == ' ') inner.remove_suffix(1U);
                std::string slot = "[";
                slot.append(inner);
                slot.push_back(']');
                out_slots.push_back(std::move(slot));
                p = close + 1U;
            }
        };
        constexpr std::string_view kSubgridKw = "subgrid";
        constexpr std::string_view kRepeatFn = "repeat(";
        constexpr size_t kMaxSubgridRepeatCap = 64U;
        size_t p = 0U;
        skip_ws(p);
        if (raw.substr(p).starts_with(kSubgridKw)) {
            p += kSubgridKw.size();
        }
        std::vector<std::string> slots;
        size_t auto_pos = std::string::npos;
        std::vector<std::string> auto_pat;
        while (p < raw.size()) {
            skip_ws(p);
            if (p >= raw.size()) break;
            if (raw[p] == '[') {
                parse_bracket_list(p, slots);
                continue;
            }
            if (raw.substr(p).starts_with(kRepeatFn)) {
                p += kRepeatFn.size();
                skip_ws(p);
                const size_t comma = raw.find(',', p);
                if (comma == std::string_view::npos) break;
                std::string_view rep_tok = raw.substr(p, comma - p);
                while (!rep_tok.empty() && rep_tok.back() == ' ') rep_tok.remove_suffix(1U);
                p = comma + 1U;
                std::vector<std::string> pat;
                parse_bracket_list(p, pat);
                skip_ws(p);
                if (p < raw.size() && raw[p] == ')') ++p;
                if (rep_tok == "auto-fill") {
                    auto_pos = slots.size();
                    auto_pat = std::move(pat);
                } else {
                    size_t rep_n = 0U;
                    bool ok_num = !rep_tok.empty();
                    const size_t slot_cap = target_lines + kMaxSubgridRepeatCap;
                    for (char ch : rep_tok) {
                        if (ch < '0' || ch > '9') { ok_num = false; break; }
                        rep_n = rep_n * 10U + static_cast<size_t>(ch - '0');
                        if (rep_n > slot_cap) { rep_n = slot_cap; break; }
                    }
                    if (ok_num && rep_n > 0U && !pat.empty()) {
                        for (size_t r = 0U; r < rep_n && slots.size() < slot_cap; ++r) {
                            for (const std::string& s : pat) slots.push_back(s);
                        }
                    }
                }
                continue;
            }
            ++p;
        }
        if (auto_pos != std::string::npos && !auto_pat.empty() && target_lines > slots.size()) {
            const size_t reps = (target_lines - slots.size()) / auto_pat.size();
            std::vector<std::string> expanded;
            expanded.reserve(slots.size() + reps * auto_pat.size());
            expanded.insert(expanded.end(), slots.begin(),
                            slots.begin() + static_cast<ptrdiff_t>(auto_pos));
            for (size_t r = 0U; r < reps; ++r) {
                for (const std::string& s : auto_pat) expanded.push_back(s);
            }
            expanded.insert(expanded.end(),
                            slots.begin() + static_cast<ptrdiff_t>(auto_pos), slots.end());
            slots.swap(expanded);
        }
        if (slots.size() > target_lines) {
            slots.resize(target_lines);
        }
        while (slots.size() < target_lines) {
            slots.emplace_back("[]");
        }
        std::string out = "subgrid";
        for (const std::string& s : slots) {
            out.push_back(' ');
            out.append(s);
        }
        return out;
    };
    auto append_resolved_or_tracks = [&](const char* prop,
                                         const float* res_px,
                                         size_t res_cnt,
                                         const GravityCssGridTrack* trs,
                                         size_t cnt,
                                         bool is_subgrid,
                                         bool is_col_axis,
                                         const GravityStyleTree::NodeGridAxisNamedLines* lns) {
        if (node_gx != nullptr && (is_col_axis ? node_gx->force_col_none : node_gx->force_row_none)) {
            append_kv(ser, prop, "none");
            return;
        }
        if (is_subgrid && is_grid_container && node_gx != nullptr && res_cnt > 0U) {
            const std::string& raw = is_col_axis ? node_gx->col_subgrid_spec
                                                 : node_gx->row_subgrid_spec;
            const bool exp_bare = is_col_axis ? node_gx->expand_bare_subgrid_col
                                              : node_gx->expand_bare_subgrid_row;
            if (exp_bare || (!raw.empty() && raw.find('[') != std::string::npos)) {
                append_kv(ser, prop, expand_subgrid_line_names(raw.empty() ? "subgrid" : raw, res_cnt + 1U));
                return;
            }
        }
        if (is_grid_container && res_px != nullptr && res_cnt > 0U) {
            std::string s;
            const size_t exp_off = is_col_axis ? col_explicit_offset : row_explicit_offset;
            const size_t exp_cnt = is_col_axis ? col_explicit_count : row_explicit_count;
            const float inv_zoom =
                (ext != nullptr && ext->effective_zoom > 0.0F) ? (1.0F / ext->effective_zoom) : 1.0F;
            for (size_t i = 0U; i < res_cnt; ++i) {
                append_line_names_at(lns, i, res_cnt, s, i > 0U, exp_off, exp_cnt);
                if (!s.empty()) s.push_back(' ');
                append_num(s, std::max(0.0F, res_px[i] * inv_zoom));
                s.append("px");
            }
            append_line_names_at(lns, res_cnt, res_cnt, s, true, exp_off, exp_cnt);
            append_kv(ser, prop, s);
            return;
        }
        if (!is_grid_container && !is_subgrid && node_gx != nullptr) {
            const std::string& ng_raw = is_col_axis ? node_gx->col_nogrid_spec
                                                    : node_gx->row_nogrid_spec;
            if (!ng_raw.empty()) {
                /* CSS Grid L1 §7.2.2.2 & CSS Grid Lanes L3: an auto-repeat track list
                 * containing intrinsic (non-<fixed-size>) track sizes cannot be resolved
                 * on non-grid elements. minmax(fixed, track) and minmax(inflex, fixed)
                 * ARE <fixed-size> and must NOT be collapsed to "none". */
                auto has_intrinsic_auto_repeat = [](const std::string& spec) noexcept -> bool {
                    auto trim_sv = [](std::string_view sv) noexcept -> std::string_view {
                        while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) sv.remove_prefix(1U);
                        while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t')) sv.remove_suffix(1U);
                        return sv;
                    };
                    auto is_intrinsic_kw = [&](std::string_view tok) noexcept -> bool {
                        tok = trim_sv(tok);
                        return tok == "auto" || tok == "min-content" || tok == "max-content" ||
                               tok.starts_with("fit-content(");
                    };
                    auto is_fixed_breadth = [&](std::string_view tok) noexcept -> bool {
                        tok = trim_sv(tok);
                        if (tok.empty() || is_intrinsic_kw(tok)) return false;
                        if (tok.ends_with("fr")) return false;
                        return true;
                    };
                    auto body_has_intrinsic = [&](std::string_view body) noexcept -> bool {
                        size_t i = 0U;
                        while (i < body.size()) {
                            while (i < body.size() && (body[i] == ' ' || body[i] == '\t')) ++i;
                            if (i >= body.size()) break;
                            if (body[i] == '[') {
                                const size_t close = body.find(']', i + 1U);
                                i = (close == std::string_view::npos) ? body.size() : (close + 1U);
                                continue;
                            }
                            const size_t start = i;
                            int d = 0;
                            while (i < body.size()) {
                                const char ch = body[i];
                                if (ch == '(') ++d;
                                else if (ch == ')' && d > 0) --d;
                                else if (d == 0 && (ch == ' ' || ch == '\t' || ch == '[')) break;
                                ++i;
                            }
                            const std::string_view item = trim_sv(body.substr(start, i - start));
                            if (is_intrinsic_kw(item)) return true;
                            if (item.starts_with("minmax(") && item.ends_with(')')) {
                                const std::string_view inner = item.substr(7U, item.size() - 8U);
                                int md = 0;
                                size_t mcomma = std::string_view::npos;
                                for (size_t k = 0U; k < inner.size(); ++k) {
                                    if (inner[k] == '(') ++md;
                                    else if (inner[k] == ')' && md > 0) --md;
                                    else if (inner[k] == ',' && md == 0) { mcomma = k; break; }
                                }
                                if (mcomma != std::string_view::npos) {
                                    const std::string_view a0 = inner.substr(0U, mcomma);
                                    const std::string_view a1 = inner.substr(mcomma + 1U);
                                    if (!is_fixed_breadth(a0) && !is_fixed_breadth(a1)) return true;
                                }
                            }
                        }
                        return false;
                    };
                    size_t pos = 0U;
                    while ((pos = spec.find("repeat(", pos)) != std::string::npos) {
                        const size_t arg_start = pos + 7U;
                        const size_t comma = spec.find(',', arg_start);
                        if (comma == std::string::npos) break;
                        const std::string_view rep_kw =
                            trim_sv(std::string_view(spec.data() + arg_start, comma - arg_start));
                        int depth = 1;
                        size_t end = comma + 1U;
                        while (end < spec.size() && depth > 0) {
                            if (spec[end] == '(') ++depth;
                            else if (spec[end] == ')') --depth;
                            ++end;
                        }
                        if (rep_kw == "auto-fill" || rep_kw == "auto-fit") {
                            const std::string_view body(spec.data() + comma + 1U,
                                                        (end > comma + 1U) ? (end - comma - 2U) : 0U);
                            if (body_has_intrinsic(body)) return true;
                        }
                        pos = end;
                    }
                    return false;
                };
                append_kv(ser, prop, has_intrinsic_auto_repeat(ng_raw) ? "none" : ng_raw);
                return;
            }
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
        if (node_gx == nullptr || !node_gx->has_grid_lanes_shorthand) {
            const uint8_t gl_dir = (node_gx != nullptr) ? node_gx->grid_lanes_dir : 0U;
            const uint8_t gl_axis = static_cast<uint8_t>(
                gl_dir & GravityStyleTree::NodeGridExtras::kGridLanesDirAxisMask);
            std::string gl_dir_s = "normal";
            if (gl_axis == GravityStyleTree::NodeGridExtras::kGridLanesDirRow) gl_dir_s = "row";
            else if (gl_axis == GravityStyleTree::NodeGridExtras::kGridLanesDirColumn) gl_dir_s = "column";
            if (gl_axis != GravityStyleTree::NodeGridExtras::kGridLanesDirNormal) {
                if ((gl_dir & GravityStyleTree::NodeGridExtras::kGridLanesDirFillReverse) != 0U) {
                    gl_dir_s.append(" fill-reverse");
                }
                if ((gl_dir & GravityStyleTree::NodeGridExtras::kGridLanesDirTrackReverse) != 0U) {
                    gl_dir_s.append(" track-reverse");
                }
            }
            const bool gl_is_row = (gl_axis == GravityStyleTree::NodeGridExtras::kGridLanesDirRow);
            auto extract_last_kv = [](const std::string& s, std::string_view key) -> std::string {
                std::string needle;
                needle.reserve(key.size() + 2U);
                needle.append(key);
                needle.push_back(':');
                size_t pos = 0U;
                std::string found;
                while ((pos = s.find(needle, pos)) != std::string::npos) {
                    if (pos == 0U || s[pos - 1U] == ';' || s[pos - 1U] == ' ') {
                        const size_t vs = pos + needle.size();
                        const size_t ve = s.find(';', vs);
                        found = (ve == std::string::npos) ? s.substr(vs) : s.substr(vs, ve - vs);
                        while (!found.empty() && found.front() == ' ') found.erase(found.begin());
                    }
                    pos += needle.size();
                }
                return found;
            };
            const std::string gl_tr =
                extract_last_kv(ser, gl_is_row ? "grid-template-rows" : "grid-template-columns");
            std::string gl_sh;
            if (areas_v != "none") {
                if (gl_is_row) {
                    std::string joined;
                    size_t ap = 0U;
                    while (ap < areas_v.size()) {
                        const size_t q0 = areas_v.find('"', ap);
                        if (q0 == std::string::npos) break;
                        const size_t q1 = areas_v.find('"', q0 + 1U);
                        if (q1 == std::string::npos) break;
                        if (!joined.empty()) joined.push_back(' ');
                        joined.append(areas_v, q0 + 1U, q1 - q0 - 1U);
                        ap = q1 + 1U;
                    }
                    if (!joined.empty()) {
                        gl_sh.push_back('"');
                        gl_sh.append(joined);
                        gl_sh.push_back('"');
                    }
                } else {
                    const size_t q0 = areas_v.find('"');
                    const size_t q1 = (q0 != std::string::npos) ? areas_v.find('"', q0 + 1U) : std::string::npos;
                    if (q0 != std::string::npos && q1 != std::string::npos) {
                        gl_sh.append(areas_v, q0, q1 - q0 + 1U);
                    }
                }
            }
            if (!gl_tr.empty() && gl_tr != "none") {
                if (!gl_sh.empty()) gl_sh.push_back(' ');
                gl_sh.append(gl_tr);
            }
            if (!gl_sh.empty()) gl_sh.push_back(' ');
            gl_sh.append(gl_dir_s);
            append_kv(ser, "grid-lanes", gl_sh);
        }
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
                                     std::string& out_s,
                                     size_t exp_off,
                                     size_t exp_cnt) {
            for (size_t i = 0U; i < rcnt; ++i) {
                append_line_names_at(lns, i, rcnt, out_s, true, exp_off, exp_cnt);
                if (!out_s.empty()) out_s.push_back(' ');
                append_num(out_s, std::max(0.0F, rpx[i]));
                out_s.append("px");
            }
            append_line_names_at(lns, rcnt, rcnt, out_s, true, exp_off, exp_cnt);
        };
        if (areas_v != "none" || gc_cnt > 0U || gr_cnt > 0U ||
            (is_grid_container && resolved_cols_px != nullptr && resolved_col_count > 0U &&
             resolved_rows_px != nullptr && resolved_row_count > 0U)) {
            std::string gt;
            if (areas_v != "none") {
                gt = areas_v;
                bool has_non_auto_or_named_rows = (gx_rows != nullptr && gx_rows->area_lines_begin > 0U);
                for (size_t i = 0U; i < gr_cnt && !has_non_auto_or_named_rows; ++i) {
                    if (gr_trs[i].is_minmax || gr_trs[i].min_size.unit != GRAVITY_LEN_AUTO) {
                        has_non_auto_or_named_rows = true;
                    }
                }
                if (gr_cnt > 0U && has_non_auto_or_named_rows) {
                    fmt_track_spec(gr_trs, gr_cnt, gx_rows, gt);
                }
            } else if (gr_cnt > 0U) {
                fmt_track_spec(gr_trs, gr_cnt, gx_rows, gt);
            } else if (is_grid_container && resolved_rows_px != nullptr && resolved_row_count > 0U) {
                fmt_resolved_spec(resolved_rows_px, resolved_row_count, gx_rows, gt,
                                  row_explicit_offset, row_explicit_count);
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
                fmt_resolved_spec(resolved_cols_px, resolved_col_count, gx_cols, col_part,
                                  col_explicit_offset, col_explicit_count);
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
    if (ext != nullptr && ext->transform_3d.has_3d) {
        std::string xf3 = "matrix3d(";
        for (size_t c = 0U; c < 4U; ++c) {
            for (size_t r = 0U; r < 4U; ++r) {
                if (c > 0U || r > 0U) xf3.append(", ");
                append_precise_num(xf3, ext->transform_3d.m[r * 4U + c]);
            }
        }
        xf3.push_back(')');
        append_kv(ser, "transform", xf3);
    } else if (style->transform.has_transform) {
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
    append_kv(ser, "column-count",
              (ext != nullptr && ext->column_count > 0U) ? std::to_string(ext->column_count)
                                                         : std::string("auto"));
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
    if (ext != nullptr) {
        append_kv(ser, "column-rule-style", border_style_str(ext->column_rule_style));
        std::string crw;
        append_num(crw, ext->column_rule_width_px);
        crw.append("px");
        append_kv(ser, "column-rule-width", crw);
        append_color(ser, "column-rule-color", ext->column_rule_color);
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
    static constexpr std::array<std::pair<const char*, const char*>, 4> kExtraInhDefaults = {{
        {"math-depth", "0"},
        {"stroke-dasharray", "none"},
        {"stroke-dashoffset", "0px"},
        {"stroke-width", "1px"}
    }};
    for (const auto& [dk, dv] : kExtraInhDefaults) {
        if (xtra == nullptr || xtra->extra_inh_props.find(dk) == xtra->extra_inh_props.end()) {
            append_kv(ser, dk, dv);
        }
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
                                         nullptr, nullptr, used_margin_trbl_px, used_padding_trbl_px,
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

bool gravity_css_fit_content_limit(const GravityStyleTree* tree,
                                   GravityNodeId node,
                                   uint8_t slot,
                                   GravityCssLength* out_limit) {
    if (out_limit != nullptr) *out_limit = GravityCssLength{};
    if (tree == nullptr || node == GRAVITY_NODE_INVALID || slot >= GRAVITY_CALCSIZE_SLOT_COUNT) {
        return false;
    }
    const auto it = tree->calc_size_extras.find(node);
    if (it == tree->calc_size_extras.end()) return false;
    const auto& sd = it->second.slots[slot];
    if (!sd.active || !sd.is_fit_content) return false;
    if (out_limit != nullptr) *out_limit = sd.basis;
    return true;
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
        auto beit = tree->before_ext_styles.find(node);
        if (beit != tree->before_ext_styles.end()) pext = &beit->second;
        if (node < tree->has_before.size() && tree->has_before[node] && node < tree->before_styles.size()) {
            pst = &tree->before_styles[node];
            if (node < tree->before_texts.size() && !tree->before_texts[node].empty()) {
                set_quoted_content(tree->before_texts[node]);
            }
        }
    } else if (p == "after") {
        auto aeit = tree->after_ext_styles.find(node);
        if (aeit != tree->after_ext_styles.end()) pext = &aeit->second;
        if (node < tree->has_after.size() && tree->has_after[node] && node < tree->after_styles.size()) {
            pst = &tree->after_styles[node];
            if (node < tree->after_texts.size() && !tree->after_texts[node].empty()) {
                set_quoted_content(tree->after_texts[node]);
            }
        }
    } else if (p == "before::marker") {
        auto bmit = tree->before_marker_styles.find(node);
        if (bmit != tree->before_marker_styles.end()) pst = &bmit->second;
    } else if (p == "after::marker") {
        auto amit = tree->after_marker_styles.find(node);
        if (amit != tree->after_marker_styles.end()) pst = &amit->second;
    } else if (p == "marker") {
        auto mit = tree->marker_styles.find(node);
        if (mit != tree->marker_styles.end()) pst = &mit->second;
        auto meit = tree->marker_ext_styles.find(node);
        if (meit != tree->marker_ext_styles.end()) pext = &meit->second;
        auto mxit = tree->marker_extra_values.find(node);
        if (mxit != tree->marker_extra_values.end()) pxtra = &mxit->second;
        auto mtit = tree->marker_texts.find(node);
        if (mtit != tree->marker_texts.end() && !mtit->second.empty()) {
            set_quoted_content(mtit->second);
        }
    } else if (p == "placeholder") {
        auto pit = tree->placeholder_styles.find(node);
        if (pit != tree->placeholder_styles.end()) pst = &pit->second;
    } else if (p == "file-selector-button") {
        auto fsbit = tree->file_selector_button_styles.find(node);
        if (fsbit != tree->file_selector_button_styles.end()) pst = &fsbit->second;
    } else if (p == "details-content") {
        auto dcit = tree->details_content_styles.find(node);
        if (dcit != tree->details_content_styles.end()) pst = &dcit->second;
    } else if (p == "first-line") {
        auto flit = tree->first_line_styles.find(node);
        if (flit != tree->first_line_styles.end()) pst = &flit->second;
        auto fleit = tree->first_line_ext_styles.find(node);
        if (fleit != tree->first_line_ext_styles.end()) pext = &fleit->second;
        auto flxit = tree->first_line_extra_values.find(node);
        if (flxit != tree->first_line_extra_values.end()) pxtra = &flxit->second;
    } else if (p == "first-letter") {
        auto flet = tree->first_letter_styles.find(node);
        if (flet != tree->first_letter_styles.end()) pst = &flet->second;
        auto fleteit = tree->first_letter_ext_styles.find(node);
        if (fleteit != tree->first_letter_ext_styles.end()) pext = &fleteit->second;
        auto fletxit = tree->first_letter_extra_values.find(node);
        if (fletxit != tree->first_letter_extra_values.end()) pxtra = &fletxit->second;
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
        if (p == "before::marker" && node < tree->has_before.size() && tree->has_before[node] &&
            node < tree->before_styles.size()) {
            inh_st = &tree->before_styles[node];
        } else if (p == "after::marker" && node < tree->has_after.size() && tree->has_after[node] &&
                   node < tree->after_styles.size()) {
            inh_st = &tree->after_styles[node];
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
    if (pst == nullptr) pst = &tree->fallback_style;
    if (pext == nullptr) pext = (orig_ext != nullptr) ? orig_ext : &tree->fallback_ext;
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
