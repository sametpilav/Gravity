#include "css_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <unordered_map>

namespace gravity::css_internal {
namespace {

constexpr uint64_t kFnvOffset = 14695981039346656037ULL;
constexpr uint64_t kFnvPrime = 1099511628211ULL;
constexpr uint64_t kBloomBits = 64ULL;
constexpr uint64_t kBloomShift2 = 31U;
constexpr uint64_t kSpecShiftA = 32U;
constexpr uint64_t kSpecShiftB = 16U;
constexpr size_t kMaxLiveControlValueEntries = 4096U;

struct LiveControlValueKey {
    const GravityDocument* doc = nullptr;
    GravityNodeId node = GRAVITY_NODE_INVALID;
    bool operator==(const LiveControlValueKey& o) const noexcept {
        return doc == o.doc && node == o.node;
    }
};

struct LiveControlValueKeyHash {
    size_t operator()(const LiveControlValueKey& k) const noexcept {
        const uint64_t h1 = reinterpret_cast<uintptr_t>(k.doc);
        const uint64_t h2 = static_cast<uint64_t>(k.node);
        return static_cast<size_t>((h1 ^ (h2 * kFnvPrime)) * kFnvPrime);
    }
};

std::mutex& live_control_value_mutex() {
    static std::mutex m;
    return m;
}

std::unordered_map<LiveControlValueKey, std::string, LiveControlValueKeyHash>& live_control_values() {
    static std::unordered_map<LiveControlValueKey, std::string, LiveControlValueKeyHash> tbl;
    return tbl;
}

bool get_elem_attr_ci(const GravityDocument* doc, GravityNodeId elem,
                      std::string_view attr_lower, std::string_view& out_val);

bool get_effective_control_value(const GravityDocument* doc,
                                 GravityNodeId node,
                                 bool is_textarea,
                                 std::string& out_val) {
    {
        std::lock_guard<std::mutex> lk(live_control_value_mutex());
        const auto& tbl = live_control_values();
        const auto it = tbl.find(LiveControlValueKey{doc, node});
        if (it != tbl.end()) {
            out_val = it->second;
            return true;
        }
    }
    if (is_textarea) {
        out_val.clear();
        for (GravityNodeId ch = gravity_dom_node_first_child(doc, node);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_next_sibling(doc, ch)) {
            if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_TEXT) {
                const GravityStrSpan tv = gravity_dom_node_text(doc, ch);
                if (tv.data != nullptr && tv.length > 0U) out_val.append(tv.data, tv.length);
            }
        }
        return true;
    }
    std::string_view av;
    if (get_elem_attr_ci(doc, node, "value", av)) {
        out_val.assign(av.data(), av.size());
        return true;
    }
    out_val.clear();
    return false;
}

GravityStrSpan to_span(std::string_view sv) noexcept {
    return GravityStrSpan{sv.data(), sv.size()};
}

std::string_view from_span(GravityStrSpan s) noexcept {
    return s.data != nullptr ? std::string_view{s.data, s.length} : std::string_view{};
}

bool is_html_ci_attr_name(std::string_view name_lower) noexcept {
    /* HTML §4.15.1 list of ASCII case-insensitive attribute values for CSS matching */
    return name_lower == "accept" || name_lower == "accept-charset" ||
           name_lower == "align" || name_lower == "alink" || name_lower == "axis" ||
           name_lower == "bgcolor" || name_lower == "charset" || name_lower == "checked" ||
           name_lower == "clear" || name_lower == "codetype" || name_lower == "color" ||
           name_lower == "compact" || name_lower == "declare" || name_lower == "defer" ||
           name_lower == "dir" || name_lower == "direction" || name_lower == "disabled" ||
           name_lower == "enctype" || name_lower == "face" || name_lower == "frame" ||
           name_lower == "hreflang" || name_lower == "http-equiv" || name_lower == "lang" ||
           name_lower == "language" || name_lower == "link" || name_lower == "media" ||
           name_lower == "method" || name_lower == "multiple" || name_lower == "nohref" ||
           name_lower == "noresize" || name_lower == "noshade" || name_lower == "nowrap" ||
           name_lower == "readonly" || name_lower == "rel" || name_lower == "rev" ||
           name_lower == "rules" || name_lower == "scope" || name_lower == "scrolling" ||
           name_lower == "selected" || name_lower == "shape" || name_lower == "target" ||
           name_lower == "text" || name_lower == "type" || name_lower == "valign" ||
           name_lower == "valuetype" || name_lower == "vlink";
}

inline bool is_css_selector_ws(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

/* Zero-allocation whitespace-separated token membership check for class/attr selectors. */
bool has_ws_token(std::string_view hay, std::string_view needle, bool ascii_ci) noexcept {
    const size_t nlen = needle.size();
    if (nlen == 0U || hay.size() < nlen) return false;
    size_t i = 0U;
    while (i < hay.size()) {
        while (i < hay.size() && is_css_selector_ws(hay[i])) ++i;
        const size_t start = i;
        while (i < hay.size() && !is_css_selector_ws(hay[i])) ++i;
        const size_t tlen = i - start;
        if (tlen == nlen) {
            if (!ascii_ci) {
                if (hay.substr(start, tlen) == needle) return true;
            } else {
                if (gravity_str_eq_ascii_ci(GravityStrSpan{hay.data() + start, tlen},
                                            GravityStrSpan{needle.data(), nlen})) {
                    return true;
                }
            }
        }
    }
    return false;
}

bool has_ws_token_class_prefix(std::string_view hay, std::string_view pfx, bool quirks_lower_hay) noexcept {
    const size_t plen = pfx.size();
    if (plen == 0U || hay.size() <= plen) return false;
    size_t i = 0U;
    while (i < hay.size()) {
        while (i < hay.size() && is_css_selector_ws(hay[i])) ++i;
        const size_t start = i;
        while (i < hay.size() && !is_css_selector_ws(hay[i])) ++i;
        const size_t tlen = i - start;
        if (tlen > plen && hay[start + plen] != '-') {
            if (!quirks_lower_hay) {
                if (hay.substr(start, plen) == pfx) return true;
            } else {
                /* Selectors-5 quirks mode: class attribute value is ASCII-lowercased,
                   but class-prefix selector itself is never case-folded. */
                bool eq = true;
                for (size_t k = 0U; k < plen; ++k) {
                    const unsigned char ch = static_cast<unsigned char>(hay[start + k]);
                    const char lc = (ch >= static_cast<unsigned char>('A') && ch <= static_cast<unsigned char>('Z'))
                        ? static_cast<char>(ch + (static_cast<unsigned char>('a') - static_cast<unsigned char>('A')))
                        : static_cast<char>(ch);
                    if (lc != pfx[k]) {
                        eq = false;
                        break;
                    }
                }
                if (eq) return true;
            }
        }
    }
    return false;
}

std::vector<std::string_view> split_ws_tokens(std::string_view s) {
    std::vector<std::string_view> out;
    size_t i = 0U;
    while (i < s.size()) {
        while (i < s.size() &&
               (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r' || s[i] == '\f')) {
            ++i;
        }
        const size_t start = i;
        while (i < s.size() &&
               !(s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r' || s[i] == '\f')) {
            ++i;
        }
        if (i > start) {
            out.push_back(s.substr(start, i - start));
        }
    }
    return out;
}

bool match_string_attr(std::string_view attr_val,
                       const AttrMatcher& m,
                       bool is_html_ci_eligible) {
    const bool ci = (m.case_mode == AttrCaseMode::AsciiInsensitive) ||
                    (m.case_mode == AttrCaseMode::Default && is_html_ci_eligible &&
                     is_html_ci_attr_name(m.name_lower));
    std::string a = ci ? ascii_lower(attr_val) : std::string(attr_val);
    std::string b = ci ? ascii_lower(m.value) : m.value;
    switch (m.op) {
        case AttrOp::Exists:
            return true;
        case AttrOp::Equals:
            return a == b;
        case AttrOp::Includes: {
            if (b.empty()) return false;
            for (const char ch : b) {
                if (ch == ' ' || ch == '\t') return false;
            }
            for (std::string_view tok : split_ws_tokens(a)) {
                if (tok == b) return true;
            }
            return false;
        }
        case AttrOp::DashMatch:
            return a == b || (a.size() > b.size() && a.starts_with(b) && a[b.size()] == '-');
        case AttrOp::Prefix:
            return !b.empty() && a.starts_with(b);
        case AttrOp::Suffix:
            return !b.empty() && a.ends_with(b);
        case AttrOp::Substring:
            return !b.empty() && a.find(b) != std::string::npos;
    }
    return false;
}

bool is_css_ws_char(char ch) noexcept {
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f';
}

bool parse_an_plus_b(std::string_view expr_in, int32_t& out_a, int32_t& out_b) {
    const std::string expr = ascii_lower(trim_ascii_ws(expr_in));
    if (expr.empty()) return false;
    if (expr == "odd") {
        out_a = 2;
        out_b = 1;
        return true;
    }
    if (expr == "even") {
        out_a = 2;
        out_b = 0;
        return true;
    }
    auto parse_contiguous_int = [](std::string_view sv, bool require_sign, int32_t& out) noexcept -> bool {
        if (sv.empty()) return false;
        size_t i = 0U;
        if (sv[i] == '+' || sv[i] == '-') {
            ++i;
        } else if (require_sign) {
            return false;
        }
        if (i >= sv.size()) return false;
        for (size_t k = i; k < sv.size(); ++k) {
            if (sv[k] < '0' || sv[k] > '9') return false;
        }
        char* endptr = nullptr;
        const std::string tmp(sv);
        const long v = std::strtol(tmp.c_str(), &endptr, GRAVITY_RADIX_DECIMAL);
        if (endptr == tmp.c_str() || *endptr != '\0') return false;
        out = static_cast<int32_t>(v);
        return true;
    };
    const size_t n_pos = expr.find('n');
    if (n_pos == std::string::npos) {
        out_a = 0;
        return parse_contiguous_int(expr, false, out_b);
    }
    const std::string_view a_part = std::string_view(expr).substr(0U, n_pos);
    if (a_part.empty() || a_part == "+") {
        out_a = 1;
    } else if (a_part == "-") {
        out_a = -1;
    } else {
        if (!parse_contiguous_int(a_part, false, out_a)) return false;
    }

    size_t rp = n_pos + 1U;
    while (rp < expr.size() && is_css_ws_char(expr[rp])) ++rp;
    if (rp >= expr.size()) {
        out_b = 0;
        return true;
    }
    const char b_sign = expr[rp];
    if (b_sign != '+' && b_sign != '-') return false;
    ++rp;
    while (rp < expr.size() && is_css_ws_char(expr[rp])) ++rp;
    const std::string_view digits = std::string_view(expr).substr(rp);
    int32_t mag = 0;
    if (digits.empty() || digits[0] == '+' || digits[0] == '-' ||
        !parse_contiguous_int(digits, false, mag)) {
        return false;
    }
    out_b = (b_sign == '-') ? -mag : mag;
    return true;
}

std::string extract_an_plus_b_expr(const std::vector<Token>& tokens,
                                   size_t start,
                                   size_t end) {
    std::string expr;
    for (size_t k = start; k < end; ++k) {
        if (tokens[k].kind == TokenKind::Delim) {
            expr.push_back(tokens[k].delim);
        } else if (tokens[k].kind == TokenKind::Whitespace) {
            expr.push_back(' ');
        } else {
            expr.append(tokens[k].text);
            if (tokens[k].kind == TokenKind::Dimension ||
                tokens[k].kind == TokenKind::Percentage) {
                expr.append(tokens[k].unit);
            }
        }
    }
    return expr;
}

bool match_nth(int32_t idx_1_based, int32_t a, int32_t b) noexcept {
    if (idx_1_based < 1) return false;
    if (a == 0) return idx_1_based == b;
    if (a > 0) return idx_1_based >= b && ((idx_1_based - b) % a) == 0;
    return idx_1_based <= b && ((b - idx_1_based) % (-a)) == 0;
}

GravityCssSpecificity max_spec(GravityCssSpecificity x, GravityCssSpecificity y) noexcept {
    return gravity_css_specificity_pack(x) >= gravity_css_specificity_pack(y) ? x : y;
}

GravityCssSpecificity compute_compound_specificity(const CompoundSelector& c) noexcept {
    GravityCssSpecificity spec{};
    spec.a = static_cast<uint16_t>(c.ids.size());
    spec.b = static_cast<uint16_t>(c.classes.size() + c.class_prefixes.size() + c.attrs.size());
    if (!c.type_lower.empty()) {
        spec.c = static_cast<uint16_t>(spec.c + 1U);
    }
    if (c.pseudo_element != PseudoElementKind::None) {
        spec.c = static_cast<uint16_t>(spec.c + 1U);
    }
    for (const PseudoMatcher& p : c.pseudos) {
        if (p.kind == PseudoKind::Where) {
            continue;
        }
        if (p.kind == PseudoKind::Is || p.kind == PseudoKind::Not || p.kind == PseudoKind::Has ||
            p.kind == PseudoKind::SlottedArg || p.kind == PseudoKind::HasSlotted) {
            GravityCssSpecificity best{};
            for (const ComplexSelector& sub : p.sub_selectors) {
                best = max_spec(best, sub.specificity);
            }
            spec.a = static_cast<uint16_t>(spec.a + best.a);
            spec.b = static_cast<uint16_t>(spec.b + best.b);
            spec.c = static_cast<uint16_t>(spec.c + best.c);
        } else if (p.kind == PseudoKind::HostFn || p.kind == PseudoKind::HostContext) {
            GravityCssSpecificity best{};
            for (const ComplexSelector& sub : p.sub_selectors) {
                best = max_spec(best, sub.specificity);
            }
            spec.a = static_cast<uint16_t>(spec.a + best.a);
            spec.b = static_cast<uint16_t>(spec.b + 1U + best.b);
            spec.c = static_cast<uint16_t>(spec.c + best.c);
        } else if ((p.kind == PseudoKind::NthChild || p.kind == PseudoKind::NthLastChild) &&
                   !p.of_selectors.empty()) {
            GravityCssSpecificity best{};
            for (const ComplexSelector& sub : p.of_selectors) {
                best = max_spec(best, sub.specificity);
            }
            spec.a = static_cast<uint16_t>(spec.a + best.a);
            spec.b = static_cast<uint16_t>(spec.b + 1U + best.b);
            spec.c = static_cast<uint16_t>(spec.c + best.c);
        } else {
            spec.b = static_cast<uint16_t>(spec.b + 1U);
        }
    }
    return spec;
}

bool compound_has_shadow_scoping(const CompoundSelector& comp) noexcept;

void finalize_complex_selector(ComplexSelector& sel) {
    /* Stored left-to-right during parse; reverse to right-to-left for matching.
       Note: parse_complex_selector stores on parts[k].combinator the combinator linking
       parts[k] to parts[k-1] on its left, so std::reverse puts each part's real
       right-to-left combinator directly in place with zero shifting! */
    std::reverse(sel.parts.begin(), sel.parts.end());
    if (!sel.parts.empty()) {
        sel.parts.back().combinator = Combinator::None;
        sel.pseudo_element = sel.parts[0].compound.pseudo_element;
    }

    GravityCssSpecificity total{};
    uint64_t bloom = 0ULL;
    bool has_shadow_sc = compound_has_shadow_scoping(sel.parts[0].compound);
    if (!has_shadow_sc) {
        has_shadow_sc = (sel.pseudo_element == PseudoElementKind::Slotted ||
                         sel.pseudo_element == PseudoElementKind::Part);
    }
    for (size_t i = 0U; i < sel.parts.size(); ++i) {
        const GravityCssSpecificity cs = compute_compound_specificity(sel.parts[i].compound);
        total.a = static_cast<uint16_t>(total.a + cs.a);
        total.b = static_cast<uint16_t>(total.b + cs.b);
        total.c = static_cast<uint16_t>(total.c + cs.c);
        if (compound_has_shadow_scoping(sel.parts[i].compound)) {
            has_shadow_sc = true;
        }

        if (sel.pseudo_element != PseudoElementKind::Part && i > 0U &&
            (sel.parts[i - 1U].combinator == Combinator::Descendant ||
             sel.parts[i - 1U].combinator == Combinator::Child)) {
            if (!sel.parts[i].compound.type_lower.empty()) {
                bloom_add_string(bloom, sel.parts[i].compound.type_lower);
            }
            for (const auto& id : sel.parts[i].compound.ids) {
                bloom_add_string(bloom, std::string("#") + id);
            }
            for (const auto& cls : sel.parts[i].compound.classes) {
                bloom_add_string(bloom, std::string(".") + cls);
            }
        }
    }
    sel.specificity = total;
    sel.has_shadow_scoping_pseudo = has_shadow_sc;
    sel.required_ancestor_bloom_mask = has_shadow_sc ? 0ULL : bloom;
}

bool parse_complex_list_ex(const std::vector<Token>& tokens,
                           size_t& pos,
                           size_t end,
                           size_t depth,
                           size_t max_depth,
                           bool allow_relative,
                           bool in_has,
                           bool allow_forgiving,
                           std::vector<ComplexSelector>& out,
                           const CssNamespaceTable* namespaces = nullptr,
                           bool unforgiving_nested = false,
                           bool* out_dropped = nullptr,
                           bool in_host_fn = false);

bool parse_single_complex(const std::vector<Token>& tokens,
                          size_t& pos,
                          size_t end,
                          size_t depth,
                          size_t max_depth,
                          bool allow_relative,
                          bool in_has,
                          ComplexSelector& out_sel,
                          const CssNamespaceTable* namespaces = nullptr,
                          bool unforgiving_nested = false,
                          bool* out_dropped = nullptr,
                          bool in_host_fn = false);

std::string_view namespace_enum_uri(GravityNamespace ns) noexcept {
    switch (ns) {
        case GRAVITY_NS_HTML: return "http://www.w3.org/1999/xhtml";
        case GRAVITY_NS_SVG: return "http://www.w3.org/2000/svg";
        case GRAVITY_NS_MATHML: return "http://www.w3.org/1998/Math/MathML";
        case GRAVITY_NS_XLINK: return "http://www.w3.org/1999/xlink";
        case GRAVITY_NS_XML: return "http://www.w3.org/XML/1998/namespace";
        case GRAVITY_NS_XMLNS: return "http://www.w3.org/2000/xmlns/";
        default: return "";
    }
}

bool compound_has_shadow_scoping(const CompoundSelector& comp) noexcept;

bool complex_has_shadow_scoping(const ComplexSelector& sel) noexcept {
    for (const ComplexPart& part : sel.parts) {
        if (compound_has_shadow_scoping(part.compound)) return true;
    }
    return false;
}

bool compound_has_shadow_scoping(const CompoundSelector& comp) noexcept {
    if (comp.pseudo_element == PseudoElementKind::Slotted ||
        comp.pseudo_element == PseudoElementKind::Part) {
        return true;
    }
    for (const PseudoMatcher& pm : comp.pseudos) {
        if (pm.kind == PseudoKind::Host || pm.kind == PseudoKind::HostFn ||
            pm.kind == PseudoKind::HostContext || pm.kind == PseudoKind::SlottedArg) {
            return true;
        }
        if (pm.kind == PseudoKind::Is || pm.kind == PseudoKind::Where ||
            pm.kind == PseudoKind::Not) {
            for (const ComplexSelector& sub : pm.sub_selectors) {
                if (complex_has_shadow_scoping(sub)) return true;
            }
        }
    }
    return false;
}

bool compound_valid_on_featureless_host(const CompoundSelector& comp,
                                        bool scope_is_host = false) noexcept {
    if (comp.has_universal || !comp.type_lower.empty() || comp.require_no_ns ||
        comp.has_type_ns_filter || !comp.ids.empty() || !comp.classes.empty() ||
        !comp.class_prefixes.empty() || !comp.attrs.empty()) {
        return false;
    }
    bool saw_host_branch = false;
    for (const PseudoMatcher& pm : comp.pseudos) {
        if (pm.kind == PseudoKind::Host || pm.kind == PseudoKind::HostFn ||
            pm.kind == PseudoKind::HostContext) {
            saw_host_branch = true;
        } else if ((pm.kind == PseudoKind::Scope || pm.kind == PseudoKind::Nesting) &&
                   scope_is_host) {
            saw_host_branch = true;
        } else if (pm.kind == PseudoKind::Has) {
            /* :has(...) may combine with :host on the same compound */
        } else if (pm.kind == PseudoKind::Is || pm.kind == PseudoKind::Where ||
                   pm.kind == PseudoKind::Not) {
            bool sub_ok = false;
            for (const ComplexSelector& sub : pm.sub_selectors) {
                if (sub.parts.size() == 1U &&
                    compound_valid_on_featureless_host(sub.parts[0].compound, scope_is_host)) {
                    sub_ok = true;
                }
            }
            if (!sub_ok) return false;
            saw_host_branch = true;
        } else {
            return false;
        }
    }
    return saw_host_branch;
}

bool complex_contains_combinator(const ComplexSelector& cs, bool recurse_forgiving) noexcept {
    if (cs.parts.size() != 1U) return true;
    for (const PseudoMatcher& pm : cs.parts[0].compound.pseudos) {
        if (!recurse_forgiving && (pm.kind == PseudoKind::Is || pm.kind == PseudoKind::Where)) {
            continue;
        }
        for (const ComplexSelector& sub : pm.sub_selectors) {
            if (complex_contains_combinator(sub, recurse_forgiving)) return true;
        }
    }
    return false;
}

bool valid_on_part_sub_compound(const CompoundSelector& sc) noexcept {
    return sc.type_lower.empty() && !sc.has_universal && !sc.require_no_ns &&
           !sc.has_type_ns_filter && sc.ids.empty() && sc.classes.empty() && sc.attrs.empty();
}

bool parse_compound(const std::vector<Token>& tokens,
                    size_t& pos,
                    size_t end,
                    size_t depth,
                    size_t max_depth,
                    bool in_has,
                    CompoundSelector& out,
                    bool& matched_any,
                    const CssNamespaceTable* namespaces = nullptr,
                    bool unforgiving_nested = false,
                    bool* out_dropped = nullptr,
                    bool in_host_fn = false) {
    matched_any = false;
    if (pos >= end) return true;

    /* Optional type or '*' selector at start (with `*|` / `|` / `prefix|` namespace prefix) */
    if (pos + 1U < end && tokens[pos].kind == TokenKind::Delim && tokens[pos].delim == '*' &&
        tokens[pos + 1U].kind == TokenKind::Delim && tokens[pos + 1U].delim == '|') {
        pos += 2U;
        if (pos >= end) return false;
        if (tokens[pos].kind == TokenKind::Ident) {
            out.type_lower = ascii_lower(tokens[pos].text);
            if (tokens[pos].text != out.type_lower) {
                out.required_type_ns = tokens[pos].text;
            }
            ++pos;
            matched_any = true;
        } else if (tokens[pos].kind == TokenKind::Delim && tokens[pos].delim == '*') {
            out.has_universal = true;
            ++pos;
            matched_any = true;
        } else {
            return false;
        }
    } else if (tokens[pos].kind == TokenKind::Delim && tokens[pos].delim == '|') {
        ++pos;
        if (pos >= end) return false;
        out.require_no_ns = true;
        if (tokens[pos].kind == TokenKind::Ident) {
            out.type_lower = ascii_lower(tokens[pos].text);
            if (tokens[pos].text != out.type_lower) {
                out.required_type_ns = tokens[pos].text;
            }
            ++pos;
            matched_any = true;
        } else if (tokens[pos].kind == TokenKind::Delim && tokens[pos].delim == '*') {
            out.has_universal = true;
            ++pos;
            matched_any = true;
        } else {
            return false;
        }
    } else if (pos + 1U < end && tokens[pos].kind == TokenKind::Ident &&
               tokens[pos + 1U].kind == TokenKind::Delim && tokens[pos + 1U].delim == '|') {
        const std::string prefix = tokens[pos].text;
        if (namespaces != nullptr) {
            const auto pit = namespaces->prefixes.find(prefix);
            if (pit == namespaces->prefixes.end()) return false;
            out.has_type_ns_filter = true;
            out.required_type_ns = pit->second;
        } else {
            return false;
        }
        pos += 2U;
        if (pos >= end) return false;
        if (tokens[pos].kind == TokenKind::Ident) {
            out.type_lower = ascii_lower(tokens[pos].text);
            ++pos;
            matched_any = true;
        } else if (tokens[pos].kind == TokenKind::Delim && tokens[pos].delim == '*') {
            out.has_universal = true;
            ++pos;
            matched_any = true;
        } else {
            return false;
        }
    } else if (tokens[pos].kind == TokenKind::Ident) {
        out.type_lower = ascii_lower(tokens[pos].text);
        if (namespaces != nullptr && namespaces->has_default) {
            out.has_type_ns_filter = true;
            out.required_type_ns = namespaces->default_uri;
        } else if (tokens[pos].text != out.type_lower) {
            out.required_type_ns = tokens[pos].text;
        }
        ++pos;
        matched_any = true;
    } else if (tokens[pos].kind == TokenKind::Delim && tokens[pos].delim == '*') {
        out.has_universal = true;
        if (namespaces != nullptr && namespaces->has_default) {
            out.has_type_ns_filter = true;
            out.required_type_ns = namespaces->default_uri;
        }
        ++pos;
        matched_any = true;
    }

    while (pos < end) {
        const Token& t = tokens[pos];
        if (t.kind == TokenKind::Delim && t.delim == '&') {
            if (out.pseudo_element != PseudoElementKind::None) return false;
            PseudoMatcher pm{};
            pm.kind = PseudoKind::Nesting;
            out.pseudos.push_back(std::move(pm));
            ++pos;
            matched_any = true;
            continue;
        }
        if (t.kind == TokenKind::Hash) {
            if (out.pseudo_element != PseudoElementKind::None) return false;
            if (!t.hash_is_id || t.text.empty()) {
                return false;
            }
            out.ids.push_back(t.text);
            ++pos;
            matched_any = true;
        } else if (t.kind == TokenKind::Delim && t.delim == '.') {
            if (out.pseudo_element != PseudoElementKind::None) return false;
            if (pos + 1U >= end || tokens[pos + 1U].kind != TokenKind::Ident) {
                return false;
            }
            if (pos + 2U < end && tokens[pos + 2U].kind == TokenKind::Delim &&
                tokens[pos + 2U].delim == '*') {
                const std::string& pfx = tokens[pos + 1U].text;
                if (pfx.size() <= 1U || pfx.back() != '-') return false;
                out.class_prefixes.push_back(pfx);
                pos += 3U;
                matched_any = true;
            } else {
                out.classes.push_back(tokens[pos + 1U].text);
                pos += 2U;
                matched_any = true;
            }
        } else if (t.kind == TokenKind::LeftSquare) {
            if (out.pseudo_element != PseudoElementKind::None) return false;
            ++pos;
            while (pos < end && tokens[pos].kind == TokenKind::Whitespace) ++pos;
            /* CSS Selectors L4 §6: optional namespace prefix `*|` or `|` or `prefix|` */
            bool attr_any_ns = false;
            bool attr_has_ns = false;
            std::string attr_req_ns;
            if (pos + 1U < end && tokens[pos].kind == TokenKind::Delim && tokens[pos].delim == '*' &&
                tokens[pos + 1U].kind == TokenKind::Delim && tokens[pos + 1U].delim == '|') {
                attr_any_ns = true;
                pos += 2U;
            } else if (pos < end && tokens[pos].kind == TokenKind::Delim && tokens[pos].delim == '|') {
                attr_has_ns = true;
                pos += 1U;
            } else if (pos + 2U < end && tokens[pos].kind == TokenKind::Ident &&
                       tokens[pos + 1U].kind == TokenKind::Delim && tokens[pos + 1U].delim == '|' &&
                       (tokens[pos + 2U].kind == TokenKind::Ident ||
                        (tokens[pos + 2U].kind == TokenKind::Delim && tokens[pos + 2U].delim == '*'))) {
                const std::string pfx = tokens[pos].text;
                if (namespaces != nullptr) {
                    const auto pit = namespaces->prefixes.find(pfx);
                    if (pit == namespaces->prefixes.end()) return false;
                    attr_has_ns = true;
                    attr_req_ns = pit->second;
                } else {
                    return false;
                }
                pos += 2U;
            }
            if (pos >= end || tokens[pos].kind != TokenKind::Ident) return false;
            AttrMatcher attr;
            attr.name_raw = tokens[pos].text;
            attr.name_lower = ascii_lower(tokens[pos].text);
            attr.allow_any_ns = attr_any_ns;
            attr.has_ns_filter = attr_has_ns;
            attr.required_ns = std::move(attr_req_ns);
            ++pos;
            while (pos < end && tokens[pos].kind == TokenKind::Whitespace) ++pos;
            if (pos < end && tokens[pos].kind != TokenKind::RightSquare &&
                tokens[pos].kind != TokenKind::Eof) {
                if (tokens[pos].kind == TokenKind::Delim) {
                    const char ch = tokens[pos].delim;
                    if (ch == '=') {
                        attr.op = AttrOp::Equals;
                        ++pos;
                    } else if (pos + 1U < end && tokens[pos + 1U].kind == TokenKind::Delim &&
                               tokens[pos + 1U].delim == '=') {
                        if (ch == '~') attr.op = AttrOp::Includes;
                        else if (ch == '|') attr.op = AttrOp::DashMatch;
                        else if (ch == '^') attr.op = AttrOp::Prefix;
                        else if (ch == '$') attr.op = AttrOp::Suffix;
                        else if (ch == '*') attr.op = AttrOp::Substring;
                        else return false;
                        pos += 2U;
                    } else {
                        return false;
                    }
                } else {
                    return false;
                }
                while (pos < end && tokens[pos].kind == TokenKind::Whitespace) ++pos;
                if (pos >= end || (tokens[pos].kind != TokenKind::String &&
                                    tokens[pos].kind != TokenKind::Ident)) {
                    return false;
                }
                attr.value = tokens[pos].text;
                ++pos;
                while (pos < end && tokens[pos].kind == TokenKind::Whitespace) ++pos;
                if (pos < end && tokens[pos].kind == TokenKind::Ident) {
                    const std::string flag = ascii_lower(tokens[pos].text);
                    if (flag == "i") attr.case_mode = AttrCaseMode::AsciiInsensitive;
                    else if (flag == "s") attr.case_mode = AttrCaseMode::CaseSensitive;
                    else return false;
                    ++pos;
                    while (pos < end && tokens[pos].kind == TokenKind::Whitespace) ++pos;
                }
            }
            if (pos < end) {
                if (tokens[pos].kind == TokenKind::Eof) {
                    /* CSS Syntax §5.4.8: unclosed '[' auto-closes at EOF */
                } else if (tokens[pos].kind == TokenKind::RightSquare) {
                    ++pos;
                } else {
                    return false;
                }
            } else if (end < tokens.size() && tokens[end].kind != TokenKind::Eof &&
                       tokens[end].kind != TokenKind::RightParen) {
                return false;
            }
            out.attrs.push_back(std::move(attr));
            matched_any = true;
        } else if (t.kind == TokenKind::Colon) {
            ++pos;
            if (pos < end && tokens[pos].kind == TokenKind::Colon) {
                /* Pseudo-element (::before / ::after / ::first-line / ::first-letter / ::placeholder / ::marker / ::selection / ::slotted(...)) */
                ++pos;
                if (pos < end && tokens[pos].kind == TokenKind::Function &&
                    ascii_lower(tokens[pos].text) == "slotted") {
                    if (out.pseudo_element != PseudoElementKind::None) return false;
                    ++pos;
                    size_t pd = 1U;
                    const size_t s_start = pos;
                    while (pos < end && pd > 0U) {
                        if (tokens[pos].kind == TokenKind::Function ||
                            tokens[pos].kind == TokenKind::LeftParen) {
                            ++pd;
                        } else if (tokens[pos].kind == TokenKind::RightParen) {
                            --pd;
                            if (pd == 0U) break;
                        }
                        ++pos;
                    }
                    if (pd != 0U || depth + 1U > max_depth) return false;
                    const size_t s_end = pos;
                    ++pos;
                    PseudoMatcher pm;
                    pm.kind = PseudoKind::SlottedArg;
                    size_t sub_p = s_start;
                    if (!parse_complex_list_ex(tokens, sub_p, s_end, depth + 1U, max_depth,
                                               false, in_has, false, pm.sub_selectors) ||
                        pm.sub_selectors.size() != 1U || pm.sub_selectors[0].parts.size() != 1U) {
                        return false;
                    }
                    out.pseudo_element = PseudoElementKind::Slotted;
                    out.pseudos.push_back(std::move(pm));
                    matched_any = true;
                    continue;
                }
                if (pos < end && tokens[pos].kind == TokenKind::Function &&
                    ascii_lower(tokens[pos].text) == "part") {
                    if (out.pseudo_element != PseudoElementKind::None) return false;
                    ++pos;
                    size_t pd = 1U;
                    const size_t p_start = pos;
                    while (pos < end && pd > 0U) {
                        if (tokens[pos].kind == TokenKind::Function ||
                            tokens[pos].kind == TokenKind::LeftParen) {
                            ++pd;
                        } else if (tokens[pos].kind == TokenKind::RightParen) {
                            --pd;
                            if (pd == 0U) break;
                        }
                        ++pos;
                    }
                    if (pd != 0U) return false;
                    const size_t p_end = pos;
                    ++pos;
                    std::vector<std::string> pnames;
                    for (size_t k = p_start; k < p_end; ++k) {
                        if (tokens[k].kind == TokenKind::Whitespace) continue;
                        if (tokens[k].kind != TokenKind::Ident || tokens[k].text.empty()) {
                            return false;
                        }
                        pnames.push_back(tokens[k].text);
                    }
                    if (pnames.empty()) return false;
                    out.pseudo_element = PseudoElementKind::Part;
                    out.part_names = std::move(pnames);
                    out.part_pseudo_split = out.pseudos.size();
                    matched_any = true;
                    continue;
                }
                if (pos < end && tokens[pos].kind == TokenKind::Function &&
                    ascii_lower(tokens[pos].text) == "scroll-button") {
                    if (out.pseudo_element != PseudoElementKind::None) return false;
                    ++pos;
                    const size_t sb_start = pos;
                    size_t pd = 1U;
                    while (pos < end && pd > 0U) {
                        if (tokens[pos].kind == TokenKind::Function ||
                            tokens[pos].kind == TokenKind::LeftParen) ++pd;
                        else if (tokens[pos].kind == TokenKind::RightParen) {
                            --pd;
                            if (pd == 0U) break;
                        }
                        ++pos;
                    }
                    if (pd != 0U) return false;
                    const size_t sb_end = pos;
                    ++pos;
                    /* CSS Overflow 5 §4.2: ::scroll-button( * | <scroll-button-direction> ). */
                    std::vector<Token> arg_toks;
                    for (size_t k = sb_start; k < sb_end; ++k) {
                        if (tokens[k].kind != TokenKind::Whitespace) arg_toks.push_back(tokens[k]);
                    }
                    if (arg_toks.size() != 1U) return false;
                    bool ok_sb = false;
                    std::string sb_arg;
                    if (arg_toks[0].kind == TokenKind::Delim && arg_toks[0].delim == '*') {
                        ok_sb = true;
                        sb_arg = "*";
                    } else if (arg_toks[0].kind == TokenKind::Ident) {
                        const std::string dir_kw = ascii_lower(arg_toks[0].text);
                        ok_sb = (dir_kw == "up" || dir_kw == "down" ||
                                 dir_kw == "left" || dir_kw == "right" ||
                                 dir_kw == "block-start" || dir_kw == "block-end" ||
                                 dir_kw == "inline-start" || dir_kw == "inline-end");
                        sb_arg = dir_kw;
                    }
                    if (!ok_sb) return false;
                    out.pseudo_element = PseudoElementKind::ScrollButton;
                    out.webkit_pseudo_raw = std::move(sb_arg);
                    out.part_pseudo_split = out.pseudos.size();
                    matched_any = true;
                    continue;
                }
                if (pos < end && tokens[pos].kind == TokenKind::Function &&
                    ascii_lower(tokens[pos].text) == "picker") {
                    if (out.pseudo_element != PseudoElementKind::None) return false;
                    ++pos;
                    const size_t pk_start = pos;
                    size_t pd = 1U;
                    while (pos < end && pd > 0U) {
                        if (tokens[pos].kind == TokenKind::Function ||
                            tokens[pos].kind == TokenKind::LeftParen) ++pd;
                        else if (tokens[pos].kind == TokenKind::RightParen) {
                            --pd;
                            if (pd == 0U) break;
                        }
                        ++pos;
                    }
                    if (pd != 0U) return false;
                    const size_t pk_end = pos;
                    ++pos;
                    std::vector<Token> arg_toks;
                    for (size_t k = pk_start; k < pk_end; ++k) {
                        if (tokens[k].kind != TokenKind::Whitespace) arg_toks.push_back(tokens[k]);
                    }
                    if (arg_toks.size() != 1U || arg_toks[0].kind != TokenKind::Ident ||
                        ascii_lower(arg_toks[0].text) != "select") {
                        return false;
                    }
                    out.pseudo_element = PseudoElementKind::WebkitUnknown;
                    out.webkit_pseudo_raw = "picker(select)";
                    out.part_pseudo_split = out.pseudos.size();
                    matched_any = true;
                    continue;
                }
                if (pos < end && tokens[pos].kind == TokenKind::Ident) {
                    const std::string pe = ascii_lower(tokens[pos].text);
                    ++pos;
                    auto parse_std_pe = [&](std::string_view pnm, PseudoElementKind& dst_pe) noexcept -> bool {
                        if (pnm == "before") { dst_pe = PseudoElementKind::Before; return true; }
                        if (pnm == "after") { dst_pe = PseudoElementKind::After; return true; }
                        if (pnm == "first-line") { dst_pe = PseudoElementKind::FirstLine; return true; }
                        if (pnm == "first-letter") { dst_pe = PseudoElementKind::FirstLetter; return true; }
                        if (pnm == "placeholder") { dst_pe = PseudoElementKind::Placeholder; return true; }
                        if (pnm == "marker") { dst_pe = PseudoElementKind::Marker; return true; }
                        if (pnm == "selection") { dst_pe = PseudoElementKind::Selection; return true; }
                        if (pnm == "backdrop") { dst_pe = PseudoElementKind::Backdrop; return true; }
                        if (pnm == "file-selector-button") { dst_pe = PseudoElementKind::FileSelectorButton; return true; }
                        if (pnm == "details-content") { dst_pe = PseudoElementKind::DetailsContent; return true; }
                        return false;
                    };
                    auto is_highlight_pe = [](std::string_view pnm) noexcept -> bool {
                        return pnm == "target-text" || pnm == "spelling-error" ||
                               pnm == "grammar-error" || pnm == "search-text";
                    };
                    if (out.pseudo_element == PseudoElementKind::Part &&
                        out.part_sub_pseudo == PseudoElementKind::None &&
                        pe != "backdrop") {
                        if (is_highlight_pe(pe)) {
                            out.part_sub_pseudo = PseudoElementKind::WebkitUnknown;
                            out.webkit_pseudo_raw = pe;
                            matched_any = true;
                            continue;
                        }
                        if (!parse_std_pe(pe, out.part_sub_pseudo)) return false;
                        matched_any = true;
                        continue;
                    }
                    if (out.pseudo_element == PseudoElementKind::Slotted && pe == "backdrop") {
                        out.pseudo_element = PseudoElementKind::Backdrop;
                        matched_any = true;
                        continue;
                    }
                    if ((out.pseudo_element == PseudoElementKind::Before ||
                         out.pseudo_element == PseudoElementKind::After) &&
                        pe == "marker") {
                        out.pseudo_element = (out.pseudo_element == PseudoElementKind::Before)
                                                 ? PseudoElementKind::BeforeMarker
                                                 : PseudoElementKind::AfterMarker;
                        matched_any = true;
                        continue;
                    }
                    if ((out.pseudo_element == PseudoElementKind::Before ||
                         out.pseudo_element == PseudoElementKind::After) &&
                        (pe == "column" || pe == "scroll-marker")) {
                        const std::string base =
                            (out.pseudo_element == PseudoElementKind::Before) ? "before" : "after";
                        out.pseudo_element = PseudoElementKind::WebkitUnknown;
                        out.webkit_pseudo_raw = base + "::" + pe;
                        out.part_pseudo_split = out.pseudos.size();
                        matched_any = true;
                        continue;
                    }
                    if (out.pseudo_element == PseudoElementKind::WebkitUnknown &&
                        pe == "scroll-marker" &&
                        (out.webkit_pseudo_raw == "column" ||
                         out.webkit_pseudo_raw == "before::column" ||
                         out.webkit_pseudo_raw == "after::column")) {
                        out.webkit_pseudo_raw.append("::scroll-marker");
                        matched_any = true;
                        continue;
                    }
                    if (out.pseudo_element != PseudoElementKind::None) return false;
                    if (!parse_std_pe(pe, out.pseudo_element)) {
                        if (pe.starts_with("-webkit-") || is_highlight_pe(pe) ||
                            pe == "column" || pe == "scroll-marker" ||
                            pe == "scroll-marker-group" || pe == "picker-icon" ||
                            pe == "checkmark") {
                            out.pseudo_element = PseudoElementKind::WebkitUnknown;
                            out.webkit_pseudo_raw = pe;
                            out.part_pseudo_split = out.pseudos.size();
                        } else {
                            return false;
                        }
                    } else if (out.pseudo_element == PseudoElementKind::FileSelectorButton) {
                        out.part_pseudo_split = out.pseudos.size();
                    }
                    matched_any = true;
                    continue;
                }
                return false;
            }
            if (pos < end && tokens[pos].kind == TokenKind::Ident) {
                const std::string name = ascii_lower(tokens[pos].text);
                ++pos;
                if (name == "before") {
                    out.pseudo_element = PseudoElementKind::Before;
                    matched_any = true;
                    continue;
                }
                if (name == "after") {
                    out.pseudo_element = PseudoElementKind::After;
                    matched_any = true;
                    continue;
                }
                if (name == "first-line") {
                    out.pseudo_element = PseudoElementKind::FirstLine;
                    matched_any = true;
                    continue;
                }
                if (name == "first-letter") {
                    out.pseudo_element = PseudoElementKind::FirstLetter;
                    matched_any = true;
                    continue;
                }
                /* CSS Pseudo 4 (search-text): ::search-text:current (standalone or after ::part()). */
                if (name == "current" &&
                    ((out.pseudo_element == PseudoElementKind::WebkitUnknown &&
                      out.part_sub_pseudo == PseudoElementKind::None) ||
                     (out.pseudo_element == PseudoElementKind::Part &&
                      out.part_sub_pseudo == PseudoElementKind::WebkitUnknown)) &&
                    out.webkit_pseudo_raw == "search-text") {
                    out.webkit_pseudo_raw.append(":current");
                    matched_any = true;
                    continue;
                }
                const bool is_user_action =
                    (name == "hover" || name == "active" || name == "focus" ||
                     name == "focus-visible" || name == "focus-within");
                const bool is_scroll_btn_state =
                    (is_user_action || name == "disabled" || name == "enabled");
                const bool is_webkit_ua_pe =
                    (out.pseudo_element == PseudoElementKind::WebkitUnknown &&
                     out.webkit_pseudo_raw.starts_with("-webkit-"));
                if (out.part_sub_pseudo != PseudoElementKind::None) return false;
                if (out.pseudo_element != PseudoElementKind::None &&
                    out.pseudo_element != PseudoElementKind::Part &&
                    !(out.pseudo_element == PseudoElementKind::FileSelectorButton && is_user_action) &&
                    !(out.pseudo_element == PseudoElementKind::ScrollButton && is_scroll_btn_state) &&
                    !(is_webkit_ua_pe && is_user_action)) {
                    return false;
                }
                PseudoMatcher pm;
                if (name == "root") pm.kind = PseudoKind::Root;
                else if (name == "empty") pm.kind = PseudoKind::Empty;
                else if (name == "first-child") pm.kind = PseudoKind::FirstChild;
                else if (name == "last-child") pm.kind = PseudoKind::LastChild;
                else if (name == "only-child") pm.kind = PseudoKind::OnlyChild;
                else if (name == "first-of-type") pm.kind = PseudoKind::FirstOfType;
                else if (name == "last-of-type") pm.kind = PseudoKind::LastOfType;
                else if (name == "only-of-type") pm.kind = PseudoKind::OnlyOfType;
                else if (name == "hover") pm.kind = PseudoKind::Hover;
                else if (name == "focus") pm.kind = PseudoKind::Focus;
                else if (name == "active") pm.kind = PseudoKind::Active;
                else if (name == "focus-visible") pm.kind = PseudoKind::FocusVisible;
                else if (name == "checked") pm.kind = PseudoKind::Checked;
                else if (name == "link") pm.kind = PseudoKind::Link;
                else if (name == "visited") pm.kind = PseudoKind::Visited;
                else if (name == "any-link") pm.kind = PseudoKind::AnyLink;
                else if (name == "enabled") pm.kind = PseudoKind::Enabled;
                else if (name == "disabled") pm.kind = PseudoKind::Disabled;
                else if (name == "read-only") pm.kind = PseudoKind::ReadOnly;
                else if (name == "read-write") pm.kind = PseudoKind::ReadWrite;
                else if (name == "required") pm.kind = PseudoKind::Required;
                else if (name == "optional") pm.kind = PseudoKind::Optional;
                else if (name == "valid") pm.kind = PseudoKind::Valid;
                else if (name == "invalid") pm.kind = PseudoKind::Invalid;
                else if (name == "user-valid") pm.kind = PseudoKind::UserValid;
                else if (name == "user-invalid") pm.kind = PseudoKind::UserInvalid;
                else if (name == "in-range") pm.kind = PseudoKind::InRange;
                else if (name == "out-of-range") pm.kind = PseudoKind::OutOfRange;
                else if (name == "indeterminate") pm.kind = PseudoKind::Indeterminate;
                else if (name == "default") pm.kind = PseudoKind::Default;
                else if (name == "focus-within") pm.kind = PseudoKind::FocusWithin;
                else if (name == "target") pm.kind = PseudoKind::Target;
                else if (name == "open") pm.kind = PseudoKind::Open;
                else if (name == "modal") pm.kind = PseudoKind::Modal;
                else if (name == "fullscreen") pm.kind = PseudoKind::Fullscreen;
                else if (name == "popover-open") pm.kind = PseudoKind::PopoverOpen;
                else if (name == "scope") pm.kind = PseudoKind::Scope;
                else if (name == "host") pm.kind = PseudoKind::Host;
                else if (name == "placeholder-shown") pm.kind = PseudoKind::PlaceholderShown;
                else if (name == "defined") pm.kind = PseudoKind::Defined;
                else if (name == "has-slotted") pm.kind = PseudoKind::HasSlotted;
                else if (name == "playing") pm.kind = PseudoKind::MediaPlaying;
                else if (name == "paused") pm.kind = PseudoKind::MediaPaused;
                else if (name == "seeking") pm.kind = PseudoKind::MediaSeeking;
                else if (name == "buffering") pm.kind = PseudoKind::MediaBuffering;
                else if (name == "stalled") pm.kind = PseudoKind::MediaStalled;
                else if (name == "muted") pm.kind = PseudoKind::MediaMuted;
                else if (name == "volume-locked") pm.kind = PseudoKind::MediaVolumeLocked;
                else if (name == "heading") {
                    constexpr uint16_t kAllHeadingLevelsMask = 0x7EU; /* bits 1..6 */
                    pm.kind = PseudoKind::Heading;
                    pm.heading_levels_mask = kAllHeadingLevelsMask;
                }
                else {
                    /* Unknown dynamic pseudo invalidates selector safely */
                    return false;
                }
                out.pseudos.push_back(std::move(pm));
                matched_any = true;
            } else if (pos < end && tokens[pos].kind == TokenKind::Function) {
                const std::string fn = ascii_lower(tokens[pos].text);
                const bool is_search_text_not =
                    (fn == "not" &&
                     ((out.pseudo_element == PseudoElementKind::WebkitUnknown &&
                       out.part_sub_pseudo == PseudoElementKind::None) ||
                      (out.pseudo_element == PseudoElementKind::Part &&
                       out.part_sub_pseudo == PseudoElementKind::WebkitUnknown)) &&
                     out.webkit_pseudo_raw == "search-text");
                const bool is_fsb_logical =
                    (out.pseudo_element == PseudoElementKind::FileSelectorButton &&
                     out.part_sub_pseudo == PseudoElementKind::None &&
                     (fn == "is" || fn == "where" || fn == "not"));
                if (!is_search_text_not) {
                    if (out.part_sub_pseudo != PseudoElementKind::None) return false;
                    if (out.pseudo_element != PseudoElementKind::None &&
                        !is_fsb_logical &&
                        (out.pseudo_element != PseudoElementKind::Part || fn == "has")) {
                        return false;
                    }
                }
                ++pos;
                size_t p_depth = 1U;
                size_t sq_depth = 0U;
                size_t brace_depth = 0U;
                bool bad_any_value = false;
                const size_t arg_start = pos;
                while (pos < end && p_depth > 0U && tokens[pos].kind != TokenKind::Eof) {
                    const TokenKind tk = tokens[pos].kind;
                    if (tk == TokenKind::Function || tk == TokenKind::LeftParen) {
                        ++p_depth;
                    } else if (tk == TokenKind::RightParen) {
                        --p_depth;
                        if (p_depth == 0U) break;
                    } else if (tk == TokenKind::LeftSquare) {
                        ++sq_depth;
                    } else if (tk == TokenKind::RightSquare) {
                        if (sq_depth == 0U) bad_any_value = true;
                        else --sq_depth;
                    } else if (tk == TokenKind::LeftCurly) {
                        ++brace_depth;
                    } else if (tk == TokenKind::RightCurly) {
                        if (brace_depth == 0U) bad_any_value = true;
                        else --brace_depth;
                    } else if (tk == TokenKind::BadString || tk == TokenKind::BadUrl) {
                        bad_any_value = true;
                    }
                    ++pos;
                }
                const bool closed_at_eof =
                    (p_depth > 0U) &&
                    ((pos < end && tokens[pos].kind == TokenKind::Eof) ||
                     (pos >= end && (end >= tokens.size() || tokens[end].kind == TokenKind::Eof)));
                if (p_depth != 0U && !closed_at_eof) return false;
                if (!closed_at_eof && (sq_depth != 0U || brace_depth != 0U)) {
                    bad_any_value = true;
                }
                const size_t arg_end = pos;
                if (pos < end && tokens[pos].kind == TokenKind::RightParen) ++pos; /* consume ')' */
                if (is_search_text_not) {
                    size_t ts = arg_start;
                    size_t te = arg_end;
                    while (ts < te && tokens[ts].kind == TokenKind::Whitespace) ++ts;
                    while (te > ts && tokens[te - 1U].kind == TokenKind::Whitespace) --te;
                    if (te - ts == 2U && tokens[ts].kind == TokenKind::Colon &&
                        tokens[ts + 1U].kind == TokenKind::Ident &&
                        ascii_lower(tokens[ts + 1U].text) == "current") {
                        out.webkit_pseudo_raw.append(":not(:current)");
                        matched_any = true;
                        continue;
                    }
                    return false;
                }
                if (bad_any_value &&
                    (fn == "not" || fn == "is" || fn == "where" || fn == "has" ||
                     fn == "host" || fn == "host-context")) {
                    return false;
                }

                PseudoMatcher pm;
                if (fn == "nth-child" || fn == "nth-last-child") {
                    pm.kind = (fn == "nth-child") ? PseudoKind::NthChild : PseudoKind::NthLastChild;
                    size_t of_idx = arg_end;
                    size_t inner_depth = 0U;
                    for (size_t k = arg_start; k < arg_end; ++k) {
                        if (tokens[k].kind == TokenKind::Function ||
                            tokens[k].kind == TokenKind::LeftParen) {
                            ++inner_depth;
                        } else if (tokens[k].kind == TokenKind::RightParen && inner_depth > 0U) {
                            --inner_depth;
                        } else if (inner_depth == 0U && tokens[k].kind == TokenKind::Ident &&
                                   ascii_lower(tokens[k].text) == "of") {
                            of_idx = k;
                            break;
                        }
                    }
                    const std::string expr = extract_an_plus_b_expr(tokens, arg_start, of_idx);
                    if (!parse_an_plus_b(expr, pm.nth_a, pm.nth_b)) return false;
                    if (of_idx < arg_end) {
                        if (depth + 1U > max_depth) return false;
                        size_t sub_pos = of_idx + 1U;
                        if (!parse_complex_list_ex(tokens, sub_pos, arg_end, depth + 1U, max_depth,
                                                   false, in_has, false, pm.of_selectors) ||
                            pm.of_selectors.empty()) {
                            return false;
                        }
                    }
                } else if (fn == "nth-of-type" || fn == "nth-last-of-type") {
                    pm.kind = (fn == "nth-of-type") ? PseudoKind::NthOfType
                                                    : PseudoKind::NthLastOfType;
                    const std::string expr = extract_an_plus_b_expr(tokens, arg_start, arg_end);
                    if (!parse_an_plus_b(expr, pm.nth_a, pm.nth_b)) return false;
                } else if (fn == "heading") {
                    constexpr int32_t kMinHeadingLevel = 1;
                    constexpr int32_t kMaxHeadingLevel = 6;
                    pm.kind = PseudoKind::Heading;
                    bool expect_num = true;
                    bool any_num = false;
                    for (size_t k = arg_start; k < arg_end; ++k) {
                        const Token& tk = tokens[k];
                        if (tk.kind == TokenKind::Whitespace) continue;
                        if (tk.kind == TokenKind::Comma) {
                            if (expect_num) return false;
                            expect_num = true;
                            continue;
                        }
                        if (expect_num && tk.kind == TokenKind::Number && tk.number_is_int) {
                            const int64_t lvl64 = std::llround(tk.number_value);
                            const int32_t lvl = static_cast<int32_t>(std::clamp<int64_t>(lvl64, INT32_MIN, INT32_MAX));
                            pm.heading_levels.push_back(lvl);
                            if (lvl >= kMinHeadingLevel && lvl <= kMaxHeadingLevel) {
                                pm.heading_levels_mask =
                                    static_cast<uint16_t>(pm.heading_levels_mask | (1U << static_cast<uint32_t>(lvl)));
                            }
                            any_num = true;
                            expect_num = false;
                        } else {
                            return false;
                        }
                    }
                    if (!any_num || expect_num) return false;
                } else if (fn == "lang") {
                    pm.kind = PseudoKind::Lang;
                    bool expect_range = true;
                    bool has_any = false;
                    for (size_t k = arg_start; k < arg_end; ++k) {
                        const Token& tk = tokens[k];
                        if (tk.kind == TokenKind::Whitespace) continue;
                        if (tk.kind == TokenKind::Comma) {
                            if (expect_range) return false;
                            pm.arg_text.push_back(',');
                            expect_range = true;
                            continue;
                        }
                        if (expect_range &&
                            (tk.kind == TokenKind::Ident || tk.kind == TokenKind::String) &&
                            !tk.text.empty()) {
                            pm.arg_text.append(ascii_lower(tk.text));
                            has_any = true;
                            expect_range = false;
                        } else {
                            return false;
                        }
                    }
                    if (!has_any || expect_range) return false;
                } else if (fn == "dir") {
                    pm.kind = PseudoKind::Dir;
                    size_t ident_count = 0U;
                    for (size_t k = arg_start; k < arg_end; ++k) {
                        if (tokens[k].kind == TokenKind::Whitespace) continue;
                        if (tokens[k].kind != TokenKind::Ident || ident_count > 0U) return false;
                        pm.arg_text = ascii_lower(tokens[k].text);
                        ++ident_count;
                    }
                    if (ident_count != 1U) return false;
                } else if (fn == "state") {
                    pm.kind = PseudoKind::CustomState;
                    size_t ident_count = 0U;
                    for (size_t k = arg_start; k < arg_end; ++k) {
                        if (tokens[k].kind == TokenKind::Whitespace) continue;
                        if (tokens[k].kind != TokenKind::Ident || ident_count > 0U) return false;
                        pm.arg_text = tokens[k].text;
                        ++ident_count;
                    }
                    if (ident_count != 1U) return false;
                } else if (fn == "not" || fn == "is" || fn == "where" || fn == "has") {
                    if (depth + 1U > max_depth) return false;
                    if (fn == "has" && in_has) return false; /* CSS Selectors L4 §4.4: no nested :has() */
                    if (fn == "not") pm.kind = PseudoKind::Not;
                    else if (fn == "is") pm.kind = PseudoKind::Is;
                    else if (fn == "where") pm.kind = PseudoKind::Where;
                    else pm.kind = PseudoKind::Has;

                    const bool is_forgiving = (fn == "is" || fn == "where");
                    const bool is_rel = (fn == "has");
                    size_t sub_pos = arg_start;
                    bool sub_dropped = false;
                    if (!parse_complex_list_ex(tokens, sub_pos, arg_end, depth + 1U, max_depth,
                                               is_rel, in_has || is_rel,
                                               is_forgiving && !unforgiving_nested,
                                               pm.sub_selectors, namespaces, unforgiving_nested,
                                               &sub_dropped, in_host_fn)) {
                        return false;
                    }
                    if (sub_dropped && out_dropped != nullptr) {
                        *out_dropped = true;
                    }
                    auto has_pe = [](const ComplexSelector& sub) noexcept -> bool {
                        for (const ComplexPart& sp : sub.parts) {
                            if (sp.compound.pseudo_element != PseudoElementKind::None) return true;
                        }
                        return false;
                    };
                    bool dropped_for_host_or_part = false;
                    if (is_forgiving && !unforgiving_nested) {
                        {
                            const size_t before_n = pm.sub_selectors.size();
                            std::erase_if(pm.sub_selectors, has_pe);
                            if (pm.sub_selectors.size() != before_n) {
                                dropped_for_host_or_part = true;
                            }
                        }
                        if (in_host_fn) {
                            const size_t before_n = pm.sub_selectors.size();
                            std::erase_if(pm.sub_selectors, [](const ComplexSelector& sub) {
                                return complex_contains_combinator(sub, true);
                            });
                            if (pm.sub_selectors.size() != before_n) {
                                dropped_for_host_or_part = true;
                            }
                        }
                        if (out.pseudo_element == PseudoElementKind::Part) {
                            const size_t before_n = pm.sub_selectors.size();
                            std::erase_if(pm.sub_selectors, [](const ComplexSelector& sub) {
                                return sub.parts.size() != 1U ||
                                       !valid_on_part_sub_compound(sub.parts[0].compound);
                            });
                            if (pm.sub_selectors.size() != before_n) {
                                dropped_for_host_or_part = true;
                            }
                        }
                        bool any_dropped = sub_dropped || dropped_for_host_or_part;
                        std::string raw_built;
                        size_t cur_t = arg_start;
                        size_t seg_count = 0U;
                        while (true) {
                            size_t seg_e = cur_t;
                            size_t pd2 = 0U, sq2 = 0U;
                            while (seg_e < arg_end && tokens[seg_e].kind != TokenKind::Eof) {
                                const TokenKind k2 = tokens[seg_e].kind;
                                if (k2 == TokenKind::Function || k2 == TokenKind::LeftParen) ++pd2;
                                else if (k2 == TokenKind::RightParen && pd2 > 0U) --pd2;
                                else if (k2 == TokenKind::LeftSquare) ++sq2;
                                else if (k2 == TokenKind::RightSquare && sq2 > 0U) --sq2;
                                else if (pd2 == 0U && sq2 == 0U && k2 == TokenKind::Comma) break;
                                ++seg_e;
                            }
                            if (seg_count > 0U) raw_built.append(", ");
                            ++seg_count;
                            size_t sp2 = cur_t;
                            ComplexSelector probe_s;
                            bool parsed_ok = parse_single_complex(
                                tokens, sp2, seg_e, depth + 1U, max_depth, is_rel,
                                in_has || is_rel, probe_s, namespaces, false, nullptr, in_host_fn);
                            while (sp2 < seg_e && tokens[sp2].kind == TokenKind::Whitespace) ++sp2;
                            if (sp2 < seg_e && tokens[sp2].kind != TokenKind::Eof) parsed_ok = false;
                            if (parsed_ok && has_pe(probe_s)) parsed_ok = false;
                            if (parsed_ok && in_host_fn && complex_contains_combinator(probe_s, true)) {
                                parsed_ok = false;
                            }
                            if (parsed_ok && out.pseudo_element == PseudoElementKind::Part &&
                                (probe_s.parts.size() != 1U ||
                                 !valid_on_part_sub_compound(probe_s.parts[0].compound))) {
                                parsed_ok = false;
                            }
                            if (!parsed_ok) any_dropped = true;
                            size_t ts = cur_t, te = seg_e;
                            while (ts < te && tokens[ts].kind == TokenKind::Whitespace) ++ts;
                            while (te > ts && tokens[te - 1U].kind == TokenKind::Whitespace) --te;
                            std::string raw_seg = serialize_token_slice(tokens, ts, te);
                            /* Preserve original string quote characters (' vs ") for forgiving <any-value> */
                            for (size_t k = ts, str_ord = 0U; k < te; ++k) {
                                if (tokens[k].kind == TokenKind::String && tokens[k].delim == '\'') {
                                    size_t q_ord = 0U;
                                    for (size_t ri = 0U; ri < raw_seg.size(); ++ri) {
                                        if (raw_seg[ri] == '"') {
                                            size_t rj = ri + 1U;
                                            while (rj < raw_seg.size() && raw_seg[rj] != '"') {
                                                if (raw_seg[rj] == '\\' && rj + 1U < raw_seg.size()) ++rj;
                                                ++rj;
                                            }
                                            if (q_ord == str_ord && rj < raw_seg.size()) {
                                                raw_seg[ri] = '\'';
                                                raw_seg[rj] = '\'';
                                                break;
                                            }
                                            ++q_ord;
                                            ri = rj;
                                        }
                                    }
                                }
                                if (tokens[k].kind == TokenKind::String) ++str_ord;
                            }
                            raw_built.append(raw_seg);
                            if (seg_e < arg_end && tokens[seg_e].kind == TokenKind::Comma) {
                                cur_t = seg_e + 1U;
                                continue;
                            }
                            break;
                        }
                        if (any_dropped || (in_has && !raw_built.empty())) {
                            pm.raw_forgiving_arg = std::move(raw_built);
                        }
                        if (any_dropped && out_dropped != nullptr) {
                            *out_dropped = true;
                        }
                    }
                    if (!is_forgiving && out.pseudo_element == PseudoElementKind::Part &&
                        pm.kind == PseudoKind::Not) {
                        for (const ComplexSelector& sub : pm.sub_selectors) {
                            if (sub.parts.size() != 1U ||
                                !valid_on_part_sub_compound(sub.parts[0].compound)) {
                                return false;
                            }
                        }
                    }
                    if (!is_forgiving && pm.sub_selectors.empty()) {
                        return false;
                    }
                    if (fn == "not" || fn == "has" || unforgiving_nested) {
                        for (const ComplexSelector& sub : pm.sub_selectors) {
                            if (has_pe(sub)) return false;
                        }
                    }
                } else if (fn == "host" || fn == "host-context") {
                    if (depth + 1U > max_depth) return false;
                    pm.kind = (fn == "host") ? PseudoKind::HostFn : PseudoKind::HostContext;
                    size_t sub_pos = arg_start;
                    bool host_dropped = false;
                    if (!parse_complex_list_ex(tokens, sub_pos, arg_end, depth + 1U, max_depth,
                                               false, in_has, false, pm.sub_selectors,
                                               namespaces, unforgiving_nested, &host_dropped,
                                               true) ||
                        pm.sub_selectors.size() != 1U ||
                        complex_contains_combinator(pm.sub_selectors[0], false)) {
                        return false;
                    }
                    if (host_dropped && out_dropped != nullptr) {
                        *out_dropped = true;
                    }
                } else if (fn == "has-slotted") {
                    if (depth + 1U > max_depth || arg_start >= arg_end) return false;
                    pm.kind = PseudoKind::HasSlotted;
                    size_t sub_pos = arg_start;
                    if (!parse_complex_list_ex(tokens, sub_pos, arg_end, depth + 1U, max_depth,
                                               false, false, false, pm.sub_selectors,
                                               namespaces, unforgiving_nested, nullptr, false) ||
                        pm.sub_selectors.empty()) {
                        return false;
                    }
                    for (const ComplexSelector& sub : pm.sub_selectors) {
                        /* Finalized parts are reversed right-to-left: parts[0..N-2] carry combinators;
                           parts[N-1] always has Combinator::None. */
                        for (size_t pi = 0U; pi + 1U < sub.parts.size(); ++pi) {
                            const Combinator cb = sub.parts[pi].combinator;
                            if (cb != Combinator::NextSibling &&
                                cb != Combinator::SubsequentSibling) {
                                return false;
                            }
                        }
                        for (const ComplexPart& sp : sub.parts) {
                            if (sp.compound.pseudo_element != PseudoElementKind::None) return false;
                        }
                    }
                } else {
                    return false;
                }
                out.pseudos.push_back(std::move(pm));
                matched_any = true;
            } else {
                return false;
            }
        } else {
            break;
        }
    }
    if (namespaces != nullptr && namespaces->has_default && !out.has_type_ns_filter &&
        !out.require_no_ns && out.type_lower.empty() && !out.has_universal) {
        const bool is_only_host =
            out.ids.empty() && out.classes.empty() && out.class_prefixes.empty() && out.attrs.empty() &&
            out.pseudo_element == PseudoElementKind::None && !out.pseudos.empty() &&
            std::all_of(out.pseudos.begin(), out.pseudos.end(), [](const PseudoMatcher& pm) noexcept {
                return pm.kind == PseudoKind::Host || pm.kind == PseudoKind::HostFn ||
                       pm.kind == PseudoKind::HostContext;
            });
        if (!is_only_host) {
            out.has_type_ns_filter = true;
            out.required_type_ns = namespaces->default_uri;
        }
    }
    return true;
}

bool parse_single_complex(const std::vector<Token>& tokens,
                          size_t& pos,
                          size_t end,
                          size_t depth,
                          size_t max_depth,
                          bool allow_relative,
                          bool in_has,
                          ComplexSelector& out_sel,
                          const CssNamespaceTable* namespaces,
                          bool unforgiving_nested,
                          bool* out_dropped,
                          bool in_host_fn) {
    out_sel = ComplexSelector{};
    while (pos < end && tokens[pos].kind == TokenKind::Whitespace) ++pos;
    if (pos >= end || tokens[pos].kind == TokenKind::Eof || tokens[pos].kind == TokenKind::Comma) {
        return false;
    }

    Combinator pending_comb = Combinator::None;
    if (tokens[pos].kind == TokenKind::Delim) {
        const char d = tokens[pos].delim;
        if (d == '>' || d == '+' || d == '~') {
            if (!allow_relative) return false;
            out_sel.has_leading_combinator = true;
            out_sel.leading_combinator =
                (d == '>') ? Combinator::Child
                           : (d == '+' ? Combinator::NextSibling : Combinator::SubsequentSibling);
            ++pos;
            while (pos < end && tokens[pos].kind == TokenKind::Whitespace) ++pos;
        }
    }

    while (pos < end && tokens[pos].kind != TokenKind::Comma && tokens[pos].kind != TokenKind::Eof) {
        CompoundSelector comp;
        bool matched = false;
        if (!parse_compound(tokens, pos, end, depth, max_depth, in_has, comp, matched,
                            namespaces, unforgiving_nested, out_dropped, in_host_fn) || !matched) {
            return false;
        }
        ComplexPart part;
        part.combinator = pending_comb;
        part.compound = std::move(comp);
        out_sel.parts.push_back(std::move(part));

        bool saw_ws = false;
        while (pos < end && tokens[pos].kind == TokenKind::Whitespace) {
            saw_ws = true;
            ++pos;
        }
        if (pos >= end || tokens[pos].kind == TokenKind::Comma || tokens[pos].kind == TokenKind::Eof) {
            break;
        }
        /* CSS Selectors L4 §3.2: no combinator or following selector may follow a pseudo-element */
        if (out_sel.parts.back().compound.pseudo_element != PseudoElementKind::None) {
            return false;
        }
        if (tokens[pos].kind == TokenKind::Delim) {
            const char d = tokens[pos].delim;
            if (d == '>') {
                pending_comb = Combinator::Child;
                ++pos;
            } else if (d == '+') {
                pending_comb = Combinator::NextSibling;
                ++pos;
            } else if (d == '~') {
                pending_comb = Combinator::SubsequentSibling;
                ++pos;
            } else if (saw_ws) {
                pending_comb = Combinator::Descendant;
                continue;
            } else {
                return false;
            }
            while (pos < end && tokens[pos].kind == TokenKind::Whitespace) ++pos;
        } else if (saw_ws) {
            pending_comb = Combinator::Descendant;
        } else {
            return false;
        }
    }
    if (out_sel.parts.empty()) return false;
    finalize_complex_selector(out_sel);
    return true;
}

bool parse_complex_list_ex(const std::vector<Token>& tokens,
                           size_t& pos,
                           size_t end,
                           size_t depth,
                           size_t max_depth,
                           bool allow_relative,
                           bool in_has,
                           bool allow_forgiving,
                           std::vector<ComplexSelector>& out,
                           const CssNamespaceTable* namespaces,
                           bool unforgiving_nested,
                           bool* out_dropped,
                           bool in_host_fn) {
    if (allow_forgiving) {
        /* Split [pos..end) by top-level commas; discard invalid items individually */
        size_t cur = pos;
        while (cur < end && tokens[cur].kind != TokenKind::Eof) {
            size_t seg_end = cur;
            size_t p_depth = 0U;
            size_t sq_depth = 0U;
            while (seg_end < end && tokens[seg_end].kind != TokenKind::Eof) {
                const TokenKind k = tokens[seg_end].kind;
                if (k == TokenKind::Function || k == TokenKind::LeftParen) ++p_depth;
                else if (k == TokenKind::RightParen && p_depth > 0U) --p_depth;
                else if (k == TokenKind::LeftSquare) ++sq_depth;
                else if (k == TokenKind::RightSquare && sq_depth > 0U) --sq_depth;
                else if (p_depth == 0U && sq_depth == 0U && k == TokenKind::Comma) break;
                ++seg_end;
            }
            size_t s_pos = cur;
            ComplexSelector item;
            if (parse_single_complex(tokens, s_pos, seg_end, depth, max_depth, allow_relative,
                                     in_has, item, namespaces, unforgiving_nested, nullptr,
                                     in_host_fn)) {
                out.push_back(std::move(item));
            } else if (out_dropped != nullptr) {
                *out_dropped = true;
            }
            cur = (seg_end < end && tokens[seg_end].kind == TokenKind::Comma) ? (seg_end + 1U) : seg_end;
        }
        pos = end;
        return true;
    }

    while (pos < end && tokens[pos].kind != TokenKind::Eof) {
        ComplexSelector sel;
        bool sel_dropped = false;
        if (!parse_single_complex(tokens, pos, end, depth, max_depth, allow_relative, in_has, sel,
                                  namespaces, unforgiving_nested, &sel_dropped, in_host_fn)) {
            return false;
        }
        if (sel_dropped) {
            sel.has_invalid_forgiving = true;
            if (out_dropped != nullptr) *out_dropped = true;
        }
        out.push_back(std::move(sel));
        if (pos < end && tokens[pos].kind == TokenKind::Comma) {
            ++pos;
            while (pos < end && tokens[pos].kind == TokenKind::Whitespace) ++pos;
            if (pos >= end || tokens[pos].kind == TokenKind::Eof ||
                tokens[pos].kind == TokenKind::Comma) {
                return false; /* Trailing or empty item in strict selector list */
            }
        }
    }
    return true;
}

struct SelectorMatchCtx {
    const GravityNodeInteractionState* states = nullptr;
    size_t state_count = 0U;
    std::string_view target_fragment{};
    GravityNodeId has_anchor = GRAVITY_NODE_INVALID;
    Combinator has_leading = Combinator::Descendant;
    bool in_has_eval = false;
    GravityNodeId scope_root = GRAVITY_NODE_INVALID;
    GravityNodeId stylesheet_shadow_root = GRAVITY_NODE_INVALID;
    HasEvalCache* has_cache = nullptr;
    bool host_ordinary = false;
};

bool match_complex_at_ctx(const ComplexSelector& sel,
                          size_t part_idx,
                          const GravityDocument* doc,
                          GravityNodeId elem,
                          const SelectorMatchCtx& mctx);

bool match_compound_ctx(const CompoundSelector& comp,
                        const GravityDocument* doc,
                        GravityNodeId element,
                        const SelectorMatchCtx& mctx);

bool selector_list_matches_raw(const std::vector<ComplexSelector>& list,
                               const GravityDocument* doc,
                               GravityNodeId elem,
                               const SelectorMatchCtx& mctx) {
    SelectorMatchCtx local = mctx;
    local.has_anchor = GRAVITY_NODE_INVALID;
    for (const ComplexSelector& s : list) {
        if (!s.parts.empty() && match_complex_at_ctx(s, 0U, doc, elem, local)) return true;
    }
    return false;
}

int32_t element_child_index(const GravityDocument* doc,
                            GravityNodeId elem,
                            bool from_end,
                            bool same_type,
                            const std::vector<ComplexSelector>& of_sels,
                            const SelectorMatchCtx& mctx) {
    const GravityNodeId parent = gravity_dom_node_parent(doc, elem);
    if (parent == GRAVITY_NODE_INVALID) {
        return (of_sels.empty() || selector_list_matches_raw(of_sels, doc, elem, mctx)) ? 1 : 0;
    }
    if (!of_sels.empty() && !selector_list_matches_raw(of_sels, doc, elem, mctx)) {
        return 0;
    }
    const GravityAtom target_tag = gravity_dom_node_local_name(doc, elem);
    const GravityNamespace target_ns = gravity_dom_node_namespace(doc, elem);
    int32_t count = 0;
    if (!from_end) {
        for (GravityNodeId cur = gravity_dom_node_first_child(doc, parent);
             cur != GRAVITY_NODE_INVALID;
             cur = gravity_dom_node_next_sibling(doc, cur)) {
            if (gravity_dom_node_kind(doc, cur) != GRAVITY_NODE_ELEMENT) continue;
            if (same_type && (gravity_dom_node_local_name(doc, cur) != target_tag ||
                              gravity_dom_node_namespace(doc, cur) != target_ns)) continue;
            if (!of_sels.empty() && !selector_list_matches_raw(of_sels, doc, cur, mctx)) continue;
            ++count;
            if (cur == elem) return count;
        }
    } else {
        for (GravityNodeId cur = gravity_dom_node_last_child(doc, parent);
             cur != GRAVITY_NODE_INVALID;
             cur = gravity_dom_node_prev_sibling(doc, cur)) {
            if (gravity_dom_node_kind(doc, cur) != GRAVITY_NODE_ELEMENT) continue;
            if (same_type && (gravity_dom_node_local_name(doc, cur) != target_tag ||
                              gravity_dom_node_namespace(doc, cur) != target_ns)) continue;
            if (!of_sels.empty() && !selector_list_matches_raw(of_sels, doc, cur, mctx)) continue;
            ++count;
            if (cur == elem) return count;
        }
    }
    return 0;
}

bool has_sibling_element(const GravityDocument* doc, GravityNodeId elem, bool forward, bool same_type) {
    const GravityAtom tag = gravity_dom_node_local_name(doc, elem);
    const GravityNamespace ns = gravity_dom_node_namespace(doc, elem);
    for (GravityNodeId cur = forward ? gravity_dom_node_next_sibling(doc, elem)
                                     : gravity_dom_node_prev_sibling(doc, elem);
         cur != GRAVITY_NODE_INVALID;
         cur = forward ? gravity_dom_node_next_sibling(doc, cur)
                       : gravity_dom_node_prev_sibling(doc, cur)) {
        if (gravity_dom_node_kind(doc, cur) != GRAVITY_NODE_ELEMENT) continue;
        if (!same_type || (gravity_dom_node_local_name(doc, cur) == tag &&
                           gravity_dom_node_namespace(doc, cur) == ns)) return true;
    }
    return false;
}

bool get_elem_attr_ci(const GravityDocument* doc,
                      GravityNodeId elem,
                      std::string_view name_lower,
                      std::string_view& out_val) {
    const size_t n_attrs = gravity_dom_element_attr_count(doc, elem);
    for (size_t ai = 0U; ai < n_attrs; ++ai) {
        GravityAttrView av{};
        if (gravity_dom_element_attr_at(doc, elem, ai, &av) &&
            gravity_str_eq_ascii_ci(av.name_str, to_span(name_lower))) {
            out_val = from_span(av.value);
            return true;
        }
    }
    return false;
}

bool is_rtl_strong_char(uint32_t cp) noexcept {
    return (cp >= 0x0590U && cp <= 0x08FFU) || (cp >= 0xFB1DU && cp <= 0xFEFCU);
}

bool is_ltr_strong_char(uint32_t cp) noexcept {
    return (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') ||
           (cp >= 0x00C0U && cp <= 0x02AFU) || (cp >= 0x0370U && cp <= 0x052FU);
}

bool scan_strong_dir_utf8(std::string_view tv, bool& out_decided) {
    size_t i = 0U;
    while (i < tv.size()) {
        const uint8_t b = static_cast<uint8_t>(tv[i]);
        uint32_t cp = b;
        if (b < 0x80U) {
            ++i;
        } else if ((b & 0xE0U) == 0xC0U && i + 1U < tv.size()) {
            cp = ((b & 0x1FU) << 6) | (static_cast<uint8_t>(tv[i + 1U]) & 0x3FU);
            i += 2U;
        } else if ((b & 0xF0U) == 0xE0U && i + 2U < tv.size()) {
            cp = ((b & 0x0FU) << 12) |
                 ((static_cast<uint8_t>(tv[i + 1U]) & 0x3FU) << 6) |
                 (static_cast<uint8_t>(tv[i + 2U]) & 0x3FU);
            i += 3U;
        } else {
            ++i;
            continue;
        }
        if (is_rtl_strong_char(cp)) { out_decided = true; return true; }
        if (is_ltr_strong_char(cp)) { out_decided = true; return false; }
    }
    return false;
}

bool detect_auto_dir_rtl(const GravityDocument* doc, GravityNodeId node, bool& out_decided) {
    out_decided = false;
    if (gravity_dom_node_kind(doc, node) == GRAVITY_NODE_ELEMENT) {
        const std::string tag = ascii_lower(from_span(gravity_dom_node_tag_name(doc, node)));
        if (tag == "input") {
            std::string_view tpv;
            const std::string tlow = get_elem_attr_ci(doc, node, "type", tpv)
                                         ? ascii_lower(trim_ascii_ws(tpv))
                                         : "text";
            if (tlow == "text" || tlow == "search" || tlow == "tel" ||
                tlow == "url" || tlow == "email" || tlow == "password" ||
                tlow == "submit" || tlow == "reset" || tlow == "button" ||
                tlow == "hidden" || tlow.empty()) {
                std::string val_buf;
                if (get_effective_control_value(doc, node, false, val_buf)) {
                    const bool res = scan_strong_dir_utf8(val_buf, out_decided);
                    if (out_decided) return res;
                }
                return false;
            }
        } else if (tag == "textarea") {
            std::string val_buf;
            if (get_effective_control_value(doc, node, true, val_buf)) {
                const bool res = scan_strong_dir_utf8(val_buf, out_decided);
                if (out_decided) return res;
            }
            return false;
        }
    }
    std::vector<GravityNodeId> stack{node};
    while (!stack.empty()) {
        const GravityNodeId cur = stack.back();
        stack.pop_back();
        const GravityNodeKind k = gravity_dom_node_kind(doc, cur);
        if (k == GRAVITY_NODE_TEXT) {
            const std::string_view tv = from_span(gravity_dom_node_text(doc, cur));
            const bool res = scan_strong_dir_utf8(tv, out_decided);
            if (out_decided) return res;
        } else if (k == GRAVITY_NODE_ELEMENT) {
            if (cur != node) {
                std::string_view dv;
                if (get_elem_attr_ci(doc, cur, "dir", dv)) {
                    const std::string dl = ascii_lower(trim_ascii_ws(dv));
                    if (dl == "rtl" || dl == "ltr" || dl == "auto") continue;
                }
                const std::string tag = ascii_lower(from_span(gravity_dom_node_tag_name(doc, cur)));
                if (tag == "bdi" || tag == "script" || tag == "style") continue;
            }
            std::vector<GravityNodeId> chs;
            for (GravityNodeId c = gravity_dom_node_first_child(doc, cur);
                 c != GRAVITY_NODE_INVALID;
                 c = gravity_dom_node_next_sibling(doc, c)) {
                chs.push_back(c);
            }
            for (auto it = chs.rbegin(); it != chs.rend(); ++it) stack.push_back(*it);
        }
    }
    return false;
}

bool compute_element_is_rtl(const GravityDocument* doc, GravityNodeId element) {
    for (GravityNodeId cur = element; cur != GRAVITY_NODE_INVALID;
         cur = gravity_dom_flat_parent(doc, cur)) {
        if (gravity_dom_node_kind(doc, cur) != GRAVITY_NODE_ELEMENT) continue;
        std::string_view dv;
        const std::string tag = ascii_lower(from_span(gravity_dom_node_tag_name(doc, cur)));
        std::string dl;
        if (get_elem_attr_ci(doc, cur, "dir", dv)) {
            dl = ascii_lower(trim_ascii_ws(dv));
        }
        if (dl == "rtl") return true;
        if (dl == "ltr") return false;
        if (dl == "auto" || tag == "bdi") {
            bool decided = false;
            const bool rtl = detect_auto_dir_rtl(doc, cur, decided);
            return decided ? rtl : false;
        }
        /* HTML §15.4.1: <input type="tel"> defaults to LTR unless explicit valid dir attr */
        if (cur == element && tag == "input") {
            std::string_view tval;
            if (get_elem_attr_ci(doc, cur, "type", tval) &&
                ascii_lower(trim_ascii_ws(tval)) == "tel") {
                return false;
            }
        }
    }
    return false;
}

bool is_form_control_tag(std::string_view tag_lower) noexcept {
    return tag_lower == "button" || tag_lower == "input" || tag_lower == "select" ||
           tag_lower == "textarea" || tag_lower == "optgroup" || tag_lower == "option" ||
           tag_lower == "fieldset" || tag_lower == "rangegroup";
}

uint32_t lookup_interaction_bits(GravityNodeId element,
                                 const GravityNodeInteractionState* states,
                                 size_t state_count) noexcept;

bool is_element_disabled_direct(const GravityDocument* doc,
                                GravityNodeId elem,
                                const SelectorMatchCtx& mctx) {
    const std::string tag = ascii_lower(from_span(gravity_dom_node_tag_name(doc, elem)));
    if (!is_form_control_tag(tag)) return false;
    if ((lookup_interaction_bits(elem, mctx.states, mctx.state_count) & GRAVITY_STATE_DISABLED) != 0U) {
        return true;
    }
    std::string_view unused;
    if (get_elem_attr_ci(doc, elem, "disabled", unused)) return true;
    if (tag == "option" || tag == "optgroup") {
        /* WHATWG HTML #concept-option-disabled: walk ancestors stopping at invalid nesting boundaries. */
        size_t optgroup_depth = (tag == "optgroup") ? 1U : 0U;
        for (GravityNodeId anc = gravity_dom_node_parent(doc, elem);
             anc != GRAVITY_NODE_INVALID;
             anc = gravity_dom_node_parent(doc, anc)) {
            if (gravity_dom_node_kind(doc, anc) != GRAVITY_NODE_ELEMENT) continue;
            const std::string atag = ascii_lower(from_span(gravity_dom_node_tag_name(doc, anc)));
            if (atag == "option" || atag == "hr" || atag == "datalist") break;
            if (atag == "optgroup") {
                ++optgroup_depth;
                if (optgroup_depth > 1U) break;
                if (tag == "option" &&
                    ((lookup_interaction_bits(anc, mctx.states, mctx.state_count) & GRAVITY_STATE_DISABLED) != 0U ||
                     get_elem_attr_ci(doc, anc, "disabled", unused))) {
                    return true;
                }
                continue;
            }
            if (atag == "select") {
                return is_element_disabled_direct(doc, anc, mctx);
            }
        }
    }
    /* HTML §4.10.17 + OpenUI rangegroup: controls inside disabled fieldset/rangegroup (outside first direct legend) */
    if (tag != "option" && tag != "optgroup") {
        GravityNodeId child_under_grp = elem;
        for (GravityNodeId p = gravity_dom_node_parent(doc, elem);
             p != GRAVITY_NODE_INVALID;
             child_under_grp = p, p = gravity_dom_node_parent(doc, p)) {
            if (gravity_dom_node_kind(doc, p) != GRAVITY_NODE_ELEMENT) continue;
            const std::string ptag = ascii_lower(from_span(gravity_dom_node_tag_name(doc, p)));
            if ((ptag == "fieldset" || ptag == "rangegroup") &&
                get_elem_attr_ci(doc, p, "disabled", unused)) {
                GravityNodeId first_legend = GRAVITY_NODE_INVALID;
                for (GravityNodeId fc = gravity_dom_node_first_child(doc, p);
                     fc != GRAVITY_NODE_INVALID;
                     fc = gravity_dom_node_next_sibling(doc, fc)) {
                    if (gravity_dom_node_kind(doc, fc) == GRAVITY_NODE_ELEMENT &&
                        ascii_lower(from_span(gravity_dom_node_tag_name(doc, fc))) == "legend") {
                        first_legend = fc;
                        break;
                    }
                }
                if (child_under_grp != first_legend) return true;
            }
        }
    }
    return false;
}

bool is_element_disabled(const GravityDocument* doc,
                         GravityNodeId elem,
                         const SelectorMatchCtx& mctx) {
    if (is_element_disabled_direct(doc, elem, mctx)) return true;
    const std::string tag = ascii_lower(from_span(gravity_dom_node_tag_name(doc, elem)));
    if (tag == "rangegroup") {
        /* Aggregate disabledness: a <rangegroup> with >=1 participating range input matches :disabled if all are disabled. */
        size_t total_ranges = 0U;
        size_t disabled_ranges = 0U;
        std::vector<GravityNodeId> stk;
        for (GravityNodeId c = gravity_dom_node_first_child(doc, elem);
             c != GRAVITY_NODE_INVALID;
             c = gravity_dom_node_next_sibling(doc, c)) {
            stk.push_back(c);
        }
        while (!stk.empty()) {
            const GravityNodeId cur = stk.back();
            stk.pop_back();
            if (gravity_dom_node_kind(doc, cur) != GRAVITY_NODE_ELEMENT) continue;
            const std::string ctag = ascii_lower(from_span(gravity_dom_node_tag_name(doc, cur)));
            if (ctag == "rangegroup") continue;
            if (ctag == "input") {
                std::string_view tp_v;
                if (get_elem_attr_ci(doc, cur, "type", tp_v) &&
                    ascii_lower(trim_ascii_ws(tp_v)) == "range") {
                    ++total_ranges;
                    if (is_element_disabled_direct(doc, cur, mctx)) ++disabled_ranges;
                }
                continue;
            }
            for (GravityNodeId ch = gravity_dom_node_first_child(doc, cur);
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_next_sibling(doc, ch)) {
                stk.push_back(ch);
            }
        }
        if (total_ranges > 0U && total_ranges == disabled_ranges) return true;
    }
    return false;
}

bool satisfies_has_anchor(const GravityDocument* doc,
                          GravityNodeId anchor,
                          GravityNodeId top_node,
                          Combinator leading,
                          GravityNodeId shadow_root = GRAVITY_NODE_INVALID) noexcept {
    if (anchor == GRAVITY_NODE_INVALID || top_node == GRAVITY_NODE_INVALID) return false;
    auto parent_step = [&](GravityNodeId n) noexcept -> GravityNodeId {
        const GravityNodeId p = gravity_dom_node_parent(doc, n);
        if (p != GRAVITY_NODE_INVALID && shadow_root != GRAVITY_NODE_INVALID && p == shadow_root) {
            return gravity_dom_shadow_host(doc, shadow_root);
        }
        return p;
    };
    switch (leading) {
        case Combinator::None:
        case Combinator::Descendant:
            for (GravityNodeId p = parent_step(top_node);
                 p != GRAVITY_NODE_INVALID;
                 p = parent_step(p)) {
                if (p == anchor) return true;
            }
            return false;
        case Combinator::Child:
            return parent_step(top_node) == anchor;
        case Combinator::NextSibling:
            for (GravityNodeId s = gravity_dom_node_prev_sibling(doc, top_node);
                 s != GRAVITY_NODE_INVALID;
                 s = gravity_dom_node_prev_sibling(doc, s)) {
                if (gravity_dom_node_kind(doc, s) == GRAVITY_NODE_ELEMENT) {
                    return s == anchor;
                }
            }
            return false;
        case Combinator::SubsequentSibling:
            for (GravityNodeId s = gravity_dom_node_prev_sibling(doc, top_node);
                 s != GRAVITY_NODE_INVALID;
                 s = gravity_dom_node_prev_sibling(doc, s)) {
                if (gravity_dom_node_kind(doc, s) == GRAVITY_NODE_ELEMENT && s == anchor) {
                    return true;
                }
            }
            return false;
    }
    return false;
}

bool has_relative_match(const ComplexSelector& rel,
                        const GravityDocument* doc,
                        GravityNodeId anchor,
                        const SelectorMatchCtx& caller_ctx) {
    if (rel.parts.empty()) return false;
    SelectorMatchCtx rctx = caller_ctx;
    rctx.has_anchor = anchor;
    rctx.has_leading = rel.has_leading_combinator ? rel.leading_combinator : Combinator::Descendant;

    std::vector<GravityNodeId> stack;
    if (!rel.has_leading_combinator ||
        rel.leading_combinator == Combinator::Descendant ||
        rel.leading_combinator == Combinator::Child) {
        if (caller_ctx.stylesheet_shadow_root != GRAVITY_NODE_INVALID &&
            gravity_dom_shadow_host(doc, caller_ctx.stylesheet_shadow_root) == anchor) {
            for (GravityNodeId ch = gravity_dom_node_first_child(doc, caller_ctx.stylesheet_shadow_root);
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_next_sibling(doc, ch)) {
                stack.push_back(ch);
            }
        } else {
            for (GravityNodeId ch = gravity_dom_node_first_child(doc, anchor);
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_next_sibling(doc, ch)) {
                stack.push_back(ch);
            }
        }
    } else {
        /* Shadow host in shadow stylesheet context has no siblings within that shadow tree. */
        if (caller_ctx.stylesheet_shadow_root != GRAVITY_NODE_INVALID &&
            gravity_dom_shadow_host(doc, caller_ctx.stylesheet_shadow_root) == anchor) {
            return false;
        }
        /* + or ~: candidates can be later siblings OR descendants of later siblings */
        for (GravityNodeId sib = gravity_dom_node_next_sibling(doc, anchor);
             sib != GRAVITY_NODE_INVALID;
             sib = gravity_dom_node_next_sibling(doc, sib)) {
            if (gravity_dom_node_kind(doc, sib) == GRAVITY_NODE_ELEMENT) {
                stack.push_back(sib);
                if (rel.leading_combinator == Combinator::NextSibling && rel.parts.size() == 1U) {
                    /* Fast path for :has(+ X) single compound */
                    if (match_complex_at_ctx(rel, 0U, doc, sib, rctx)) return true;
                    return false;
                }
            }
        }
    }

    while (!stack.empty()) {
        const GravityNodeId cur = stack.back();
        stack.pop_back();
        if (gravity_dom_node_kind(doc, cur) != GRAVITY_NODE_ELEMENT) continue;
        if (match_complex_at_ctx(rel, 0U, doc, cur, rctx)) return true;
        if (!rel.has_leading_combinator || rel.leading_combinator == Combinator::Descendant ||
            rel.parts.size() > 1U) {
            for (GravityNodeId ch = gravity_dom_node_first_child(doc, cur);
                 ch != GRAVITY_NODE_INVALID;
                 ch = gravity_dom_node_next_sibling(doc, ch)) {
                stack.push_back(ch);
            }
        }
    }
    return false;
}

uint32_t lookup_interaction_bits(GravityNodeId element,
                                 const GravityNodeInteractionState* states,
                                 size_t state_count) noexcept {
    if (states == nullptr || state_count == 0U) return GRAVITY_STATE_NONE;
    for (size_t i = 0U; i < state_count; ++i) {
        if (states[i].node == element) return states[i].state_bits;
    }
    return GRAVITY_STATE_NONE;
}

bool match_compound_ctx(const CompoundSelector& comp,
                        const GravityDocument* doc,
                        GravityNodeId element,
                        const SelectorMatchCtx& mctx) {
    const GravityNodeInteractionState* states = mctx.states;
    const size_t state_count = mctx.state_count;
    if (element == GRAVITY_NODE_INVALID) {
        return false;
    }
    const GravityNodeKind node_kind = gravity_dom_node_kind(doc, element);
    if (node_kind != GRAVITY_NODE_ELEMENT) {
        /* Document / ShadowRoot scoping roots (implicit @scope in constructed sheets) can match
         * non-subject ancestor compounds made solely of :scope / & / :is / :where / :not. */
        if (mctx.scope_root == GRAVITY_NODE_INVALID || element != mctx.scope_root ||
            (node_kind != GRAVITY_NODE_DOCUMENT && node_kind != GRAVITY_NODE_SHADOW_ROOT)) {
            return false;
        }
        if (comp.has_universal || !comp.type_lower.empty() || comp.require_no_ns ||
            comp.has_type_ns_filter || !comp.ids.empty() || !comp.classes.empty() ||
            !comp.attrs.empty() || !comp.part_names.empty() ||
            comp.pseudo_element != PseudoElementKind::None || comp.pseudos.empty()) {
            return false;
        }
        for (const PseudoMatcher& pm : comp.pseudos) {
            switch (pm.kind) {
                case PseudoKind::Scope:
                case PseudoKind::Nesting:
                    break;
                case PseudoKind::Is:
                case PseudoKind::Where: {
                    SelectorMatchCtx inner = mctx;
                    inner.has_anchor = GRAVITY_NODE_INVALID;
                    bool any = false;
                    for (const ComplexSelector& sub : pm.sub_selectors) {
                        if (!sub.parts.empty() &&
                            match_complex_at_ctx(sub, 0U, doc, element, inner)) {
                            any = true;
                            break;
                        }
                    }
                    if (!any) return false;
                    break;
                }
                case PseudoKind::Not: {
                    SelectorMatchCtx inner = mctx;
                    inner.has_anchor = GRAVITY_NODE_INVALID;
                    for (const ComplexSelector& sub : pm.sub_selectors) {
                        if (!sub.parts.empty() &&
                            match_complex_at_ctx(sub, 0U, doc, element, inner)) {
                            return false;
                        }
                    }
                    break;
                }
                default:
                    return false;
            }
        }
        return true;
    }
    const bool is_featureless_host =
        (!mctx.host_ordinary && mctx.stylesheet_shadow_root != GRAVITY_NODE_INVALID &&
         gravity_dom_shadow_host(doc, mctx.stylesheet_shadow_root) == element);
    if (is_featureless_host &&
        !compound_valid_on_featureless_host(comp, mctx.scope_root == element)) {
        return false;
    }
    if (comp.require_no_ns && gravity_dom_node_namespace(doc, element) != GRAVITY_NS_NONE) {
        return false;
    }
    if (comp.has_type_ns_filter) {
        if (is_featureless_host ||
            namespace_enum_uri(gravity_dom_node_namespace(doc, element)) != comp.required_type_ns) {
            return false;
        }
    }
    if (!comp.type_lower.empty()) {
        const std::string_view tag = from_span(gravity_dom_node_tag_name(doc, element));
        if (gravity_dom_node_namespace(doc, element) == GRAVITY_NS_HTML) {
            if (!gravity_str_eq_ascii_ci(to_span(tag), to_span(comp.type_lower))) {
                return false;
            }
        } else {
            const std::string_view expected_tag =
                (!comp.has_type_ns_filter && !comp.required_type_ns.empty())
                    ? std::string_view(comp.required_type_ns)
                    : std::string_view(comp.type_lower);
            if (tag != expected_tag) {
                return false;
            }
        }
    }
    const bool is_quirks = (gravity_document_quirks_mode(doc) == GRAVITY_QUIRKS_YES);
    if (!comp.ids.empty()) {
        GravityStrSpan id_span{};
        if (!gravity_dom_element_get_attr(doc, element, GRAVITY_ATOM_ATTR_ID, &id_span)) {
            return false;
        }
        const std::string_view id_val = from_span(id_span);
        for (const auto& req_id : comp.ids) {
            const bool eq = is_quirks ? gravity_str_eq_ascii_ci(id_span, to_span(req_id))
                                      : (id_val == req_id);
            if (!eq) return false;
        }
    }
    if (!comp.classes.empty() || !comp.class_prefixes.empty()) {
        GravityStrSpan cls_span{};
        if (!gravity_dom_element_get_attr(doc, element, GRAVITY_ATOM_ATTR_CLASS, &cls_span)) {
            return false;
        }
        const std::string_view cls_sv = from_span(cls_span);
        for (const auto& req_cls : comp.classes) {
            if (!has_ws_token(cls_sv, req_cls, is_quirks)) return false;
        }
        for (const auto& req_pfx : comp.class_prefixes) {
            if (!has_ws_token_class_prefix(cls_sv, req_pfx, is_quirks)) return false;
        }
    }
    for (const AttrMatcher& am : comp.attrs) {
        const size_t n_attrs = gravity_dom_element_attr_count(doc, element);
        const bool is_html_el = (gravity_dom_node_namespace(doc, element) == GRAVITY_NS_HTML);
        bool attr_found = false;
        for (size_t i = 0U; i < n_attrs; ++i) {
            GravityAttrView av{};
            if (gravity_dom_element_attr_at(doc, element, i, &av) &&
                (am.allow_any_ns ||
                 (am.has_ns_filter
                      ? (am.required_ns.empty() ? (av.ns == GRAVITY_NS_NONE)
                                                : (namespace_enum_uri(av.ns) == am.required_ns))
                      : (av.ns == GRAVITY_NS_NONE))) &&
                (from_span(av.name_str) == (is_html_el ? am.name_lower : am.name_raw)) &&
                match_string_attr(from_span(av.value), am,
                                  is_html_el && av.ns == GRAVITY_NS_NONE)) {
                attr_found = true;
                break;
            }
        }
        if (!attr_found) return false;
    }
    for (const PseudoMatcher& pm : comp.pseudos) {
        switch (pm.kind) {
            case PseudoKind::Root:
                if (gravity_document_element(doc) != element) return false;
                break;
            case PseudoKind::Scope:
            case PseudoKind::Nesting: {
                const GravityNodeId expected_scope =
                    (mctx.scope_root != GRAVITY_NODE_INVALID) ? mctx.scope_root
                                                              : gravity_document_element(doc);
                if (element != expected_scope) return false;
                break;
            }
            case PseudoKind::Host:
            case PseudoKind::HostFn:
            case PseudoKind::HostContext: {
                if (mctx.stylesheet_shadow_root == GRAVITY_NODE_INVALID ||
                    gravity_dom_shadow_host(doc, mctx.stylesheet_shadow_root) != element) {
                    return false;
                }
                if (pm.kind == PseudoKind::HostFn) {
                    SelectorMatchCtx inner = mctx;
                    inner.has_anchor = GRAVITY_NODE_INVALID;
                    inner.host_ordinary = true;
                    if (pm.sub_selectors.empty() ||
                        !match_complex_at_ctx(pm.sub_selectors[0], 0U, doc, element, inner)) {
                        return false;
                    }
                } else if (pm.kind == PseudoKind::HostContext) {
                    SelectorMatchCtx inner = mctx;
                    inner.has_anchor = GRAVITY_NODE_INVALID;
                    inner.host_ordinary = true;
                    bool matched_anc = false;
                    for (GravityNodeId anc = element; anc != GRAVITY_NODE_INVALID;
                         anc = gravity_dom_flat_parent(doc, anc)) {
                        if (gravity_dom_node_kind(doc, anc) == GRAVITY_NODE_ELEMENT &&
                            !pm.sub_selectors.empty() &&
                            match_complex_at_ctx(pm.sub_selectors[0], 0U, doc, anc, inner)) {
                            matched_anc = true;
                            break;
                        }
                    }
                    if (!matched_anc) return false;
                }
                break;
            }
            case PseudoKind::PlaceholderShown: {
                const std::string tag = ascii_lower(from_span(gravity_dom_node_tag_name(doc, element)));
                if (tag != "input" && tag != "textarea") return false;
                std::string_view ph;
                if (!get_elem_attr_ci(doc, element, "placeholder", ph)) return false;
                if (tag == "input") {
                    std::string_view tp;
                    if (get_elem_attr_ci(doc, element, "type", tp)) {
                        const std::string tpl = ascii_lower(tp);
                        if (tpl == "hidden" || tpl == "checkbox" || tpl == "radio" ||
                            tpl == "range" || tpl == "color" || tpl == "file" ||
                            tpl == "submit" || tpl == "reset" || tpl == "button" || tpl == "image") {
                            return false;
                        }
                    }
                    std::string val_buf;
                    if (get_effective_control_value(doc, element, false, val_buf) && !val_buf.empty()) {
                        return false;
                    }
                } else {
                    std::string val_buf;
                    if (get_effective_control_value(doc, element, true, val_buf) && !val_buf.empty()) {
                        return false;
                    }
                }
                break;
            }
            case PseudoKind::Defined: {
                if (gravity_dom_node_namespace(doc, element) == GRAVITY_NS_HTML) {
                    const std::string_view tag = from_span(gravity_dom_node_tag_name(doc, element));
                    if (tag.find('-') != std::string_view::npos &&
                        !gravity_dom_is_custom_defined(doc, element)) {
                        return false;
                    }
                }
                break;
            }
            case PseudoKind::Heading: {
                if (gravity_dom_node_namespace(doc, element) != GRAVITY_NS_HTML) return false;
                const GravityAtom loc = gravity_dom_node_local_name(doc, element);
                uint32_t lvl = 0U;
                if (loc == GRAVITY_ATOM_H1) lvl = 1U;
                else if (loc == GRAVITY_ATOM_H2) lvl = 2U;
                else if (loc == GRAVITY_ATOM_H3) lvl = 3U;
                else if (loc == GRAVITY_ATOM_H4) lvl = 4U;
                else if (loc == GRAVITY_ATOM_H5) lvl = 5U;
                else if (loc == GRAVITY_ATOM_H6) lvl = 6U;
                else return false;
                uint32_t offset = 0U;
                constexpr uint32_t kMaxHeadingOffsetStep = 8U;
                constexpr uint32_t kMaxComputedHeadingLevel = 9U;
                auto step_heading_anc = [&](GravityNodeId cur) noexcept -> GravityNodeId {
                    const GravityNodeId p = gravity_dom_node_parent(doc, cur);
                    if (p != GRAVITY_NODE_INVALID &&
                        gravity_dom_node_kind(doc, p) == GRAVITY_NODE_SHADOW_ROOT) {
                        return gravity_dom_shadow_host(doc, p);
                    }
                    return p;
                };
                for (GravityNodeId anc = element; anc != GRAVITY_NODE_INVALID;
                     anc = step_heading_anc(anc)) {
                    if (gravity_dom_node_kind(doc, anc) != GRAVITY_NODE_ELEMENT) continue;
                    std::string_view hov;
                    if (get_elem_attr_ci(doc, anc, "headingoffset", hov) && !hov.empty()) {
                        uint32_t parsed = 0U;
                        bool all_dig = true;
                        for (const char ch : hov) {
                            if (ch < '0' || ch > '9') { all_dig = false; break; }
                            parsed = std::min(kMaxHeadingOffsetStep,
                                              parsed * 10U + static_cast<uint32_t>(ch - '0'));
                        }
                        if (all_dig) offset += parsed;
                    }
                    std::string_view unused_hr;
                    if (get_elem_attr_ci(doc, anc, "headingreset", unused_hr)) break;
                }
                const uint32_t eff_lvl = std::min(kMaxComputedHeadingLevel, lvl + offset);
                if ((pm.heading_levels_mask & (1U << eff_lvl)) == 0U) return false;
                break;
            }
            case PseudoKind::SlottedArg: {
                if (mctx.stylesheet_shadow_root == GRAVITY_NODE_INVALID) return false;
                const GravityNodeId slot = gravity_dom_flat_parent(doc, element);
                if (slot == GRAVITY_NODE_INVALID ||
                    gravity_dom_node_local_name(doc, slot) != GRAVITY_ATOM_SLOT ||
                    gravity_dom_tree_root(doc, slot) != mctx.stylesheet_shadow_root) {
                    return false;
                }
                SelectorMatchCtx inner = mctx;
                inner.has_anchor = GRAVITY_NODE_INVALID;
                if (pm.sub_selectors.empty() ||
                    !match_complex_at_ctx(pm.sub_selectors[0], 0U, doc, element, inner)) {
                    return false;
                }
                break;
            }
            case PseudoKind::Empty: {
                for (GravityNodeId ch = gravity_dom_node_first_child(doc, element);
                     ch != GRAVITY_NODE_INVALID;
                     ch = gravity_dom_node_next_sibling(doc, ch)) {
                    const GravityNodeKind k = gravity_dom_node_kind(doc, ch);
                    if (k == GRAVITY_NODE_ELEMENT || k == GRAVITY_NODE_TEXT) return false;
                }
                break;
            }
            case PseudoKind::FirstChild:
                if (has_sibling_element(doc, element, false, false)) return false;
                break;
            case PseudoKind::LastChild:
                if (has_sibling_element(doc, element, true, false)) return false;
                break;
            case PseudoKind::OnlyChild:
                if (has_sibling_element(doc, element, false, false) ||
                    has_sibling_element(doc, element, true, false)) {
                    return false;
                }
                break;
            case PseudoKind::FirstOfType:
                if (has_sibling_element(doc, element, false, true)) return false;
                break;
            case PseudoKind::LastOfType:
                if (has_sibling_element(doc, element, true, true)) return false;
                break;
            case PseudoKind::OnlyOfType:
                if (has_sibling_element(doc, element, false, true) ||
                    has_sibling_element(doc, element, true, true)) {
                    return false;
                }
                break;
            case PseudoKind::NthChild:
                if (!match_nth(element_child_index(doc, element, false, false, pm.of_selectors, mctx),
                               pm.nth_a, pm.nth_b)) {
                    return false;
                }
                break;
            case PseudoKind::NthLastChild:
                if (!match_nth(element_child_index(doc, element, true, false, pm.of_selectors, mctx),
                               pm.nth_a, pm.nth_b)) {
                    return false;
                }
                break;
            case PseudoKind::NthOfType:
                if (!match_nth(element_child_index(doc, element, false, true, {}, mctx),
                               pm.nth_a, pm.nth_b)) {
                    return false;
                }
                break;
            case PseudoKind::NthLastOfType:
                if (!match_nth(element_child_index(doc, element, true, true, {}, mctx),
                               pm.nth_a, pm.nth_b)) {
                    return false;
                }
                break;
            case PseudoKind::Hover:
                if ((lookup_interaction_bits(element, states, state_count) &
                     GRAVITY_STATE_HOVER) == 0U) {
                    return false;
                }
                break;
            case PseudoKind::Focus:
                if (states != nullptr) {
                    if ((lookup_interaction_bits(element, states, state_count) &
                         GRAVITY_STATE_FOCUS) == 0U) {
                        return false;
                    }
                } else if (gravity_dom_focused_node(doc) != element) {
                    return false;
                }
                break;
            case PseudoKind::Active:
                if ((lookup_interaction_bits(element, states, state_count) &
                     GRAVITY_STATE_ACTIVE) == 0U) {
                    return false;
                }
                break;
            case PseudoKind::FocusVisible:
                if ((lookup_interaction_bits(element, states, state_count) &
                     GRAVITY_STATE_FOCUS_VISIBLE) == 0U &&
                    !(mctx.state_count == 0U && gravity_dom_focused_node(doc) == element &&
                      gravity_dom_is_focus_visible(doc))) {
                    return false;
                }
                break;
            case PseudoKind::Checked: {
                const bool runtime_checked =
                    ((lookup_interaction_bits(element, states, state_count) &
                      GRAVITY_STATE_CHECKED) != 0U) ||
                    gravity_dom_effective_checked(doc, element);
                if (!runtime_checked) return false;
                break;
            }
            case PseudoKind::Not: {
                SelectorMatchCtx inner = mctx;
                inner.has_anchor = GRAVITY_NODE_INVALID;
                for (const ComplexSelector& sub : pm.sub_selectors) {
                    if (!sub.parts.empty() &&
                        match_complex_at_ctx(sub, 0U, doc, element, inner)) {
                        return false;
                    }
                }
                break;
            }
            case PseudoKind::Is:
            case PseudoKind::Where: {
                SelectorMatchCtx inner = mctx;
                inner.has_anchor = GRAVITY_NODE_INVALID;
                bool any = false;
                for (const ComplexSelector& sub : pm.sub_selectors) {
                    if (!sub.parts.empty() &&
                        match_complex_at_ctx(sub, 0U, doc, element, inner)) {
                        any = true;
                        break;
                    }
                }
                if (!any) return false;
                break;
            }
            case PseudoKind::Has: {
                const HasEvalCacheKey hkey{&pm, element, mctx.scope_root, mctx.stylesheet_shadow_root};
                if (mctx.has_cache != nullptr) {
                    const auto cit = mctx.has_cache->find(hkey);
                    if (cit != mctx.has_cache->end()) {
                        if (!cit->second) return false;
                        break;
                    }
                }
                SelectorMatchCtx has_ctx = mctx;
                has_ctx.in_has_eval = true;
                bool any = false;
                for (const ComplexSelector& sub : pm.sub_selectors) {
                    if (has_relative_match(sub, doc, element, has_ctx)) {
                        any = true;
                        break;
                    }
                }
                if (mctx.has_cache != nullptr) {
                    (*mctx.has_cache)[hkey] = any;
                }
                if (!any) return false;
                break;
            }
            case PseudoKind::Link:
            case PseudoKind::Visited:
            case PseudoKind::AnyLink: {
                const std::string tag = ascii_lower(from_span(gravity_dom_node_tag_name(doc, element)));
                std::string_view href;
                const uint32_t bits = lookup_interaction_bits(element, states, state_count);
                const bool is_link_el = ((tag == "a" || tag == "area") &&
                                         get_elem_attr_ci(doc, element, "href", href)) ||
                                        ((bits & (GRAVITY_STATE_LINK | GRAVITY_STATE_VISITED)) != 0U);
                const bool is_vis = !mctx.in_has_eval && ((bits & GRAVITY_STATE_VISITED) != 0U);
                if (pm.kind == PseudoKind::AnyLink && !is_link_el) return false;
                if (pm.kind == PseudoKind::Visited && !is_vis) return false;
                if (pm.kind == PseudoKind::Link && (!is_link_el || is_vis)) return false;
                break;
            }
            case PseudoKind::Disabled:
                if (!is_element_disabled(doc, element, mctx)) return false;
                break;
            case PseudoKind::Enabled: {
                const std::string tag = ascii_lower(from_span(gravity_dom_node_tag_name(doc, element)));
                if (!is_form_control_tag(tag) || is_element_disabled(doc, element, mctx)) return false;
                break;
            }
            case PseudoKind::ReadOnly:
            case PseudoKind::ReadWrite: {
                const std::string tag = ascii_lower(from_span(gravity_dom_node_tag_name(doc, element)));
                std::string_view v;
                const uint32_t bits = lookup_interaction_bits(element, states, state_count);
                bool editable = false;
                if ((bits & GRAVITY_STATE_READ_ONLY) == 0U && !is_element_disabled(doc, element, mctx)) {
                    if (tag == "textarea") {
                        editable = !get_elem_attr_ci(doc, element, "readonly", v);
                    } else if (tag == "input") {
                        std::string type_l = get_elem_attr_ci(doc, element, "type", v)
                                                 ? ascii_lower(v)
                                                 : "text";
                        const bool ro_type = (type_l == "hidden" || type_l == "range" ||
                                              type_l == "color" || type_l == "checkbox" ||
                                              type_l == "radio" || type_l == "file" ||
                                              type_l == "submit" || type_l == "reset" ||
                                              type_l == "button" || type_l == "image");
                        editable = !ro_type && !get_elem_attr_ci(doc, element, "readonly", v);
                    } else if (get_elem_attr_ci(doc, element, "contenteditable", v)) {
                        const std::string ce = ascii_lower(v);
                        editable = (ce != "false");
                    }
                }
                if (pm.kind == PseudoKind::ReadWrite && !editable) return false;
                if (pm.kind == PseudoKind::ReadOnly && editable) return false;
                break;
            }
            case PseudoKind::Required:
            case PseudoKind::Optional: {
                const std::string tag = ascii_lower(from_span(gravity_dom_node_tag_name(doc, element)));
                if (tag != "input" && tag != "select" && tag != "textarea") return false;
                std::string_view req;
                const uint32_t bits = lookup_interaction_bits(element, states, state_count);
                const bool is_req = get_elem_attr_ci(doc, element, "required", req) ||
                                    ((bits & GRAVITY_STATE_REQUIRED) != 0U);
                const bool is_opt = (bits & GRAVITY_STATE_OPTIONAL) != 0U;
                if (pm.kind == PseudoKind::Required && (!is_req || is_opt)) return false;
                if (pm.kind == PseudoKind::Optional && (is_req && !is_opt)) return false;
                break;
            }
            case PseudoKind::Valid:
            case PseudoKind::Invalid:
            case PseudoKind::UserValid:
            case PseudoKind::UserInvalid: {
                const bool is_user_pseudo =
                    (pm.kind == PseudoKind::UserValid || pm.kind == PseudoKind::UserInvalid);
                if (is_user_pseudo) {
                    if (gravity_dom_node_kind(doc, element) != GRAVITY_NODE_ELEMENT) return false;
                    const std::string et = ascii_lower(from_span(gravity_dom_node_tag_name(doc, element)));
                    if (et != "input" && et != "select" && et != "textarea") return false;
                    if ((lookup_interaction_bits(element, states, state_count) &
                         GRAVITY_STATE_USER_INTERACTED) == 0U) {
                        return false;
                    }
                }
                auto is_control_invalid = [&](GravityNodeId n, auto& self_ref) -> int {
                    if (n == GRAVITY_NODE_INVALID || gravity_dom_node_kind(doc, n) != GRAVITY_NODE_ELEMENT) return -1;
                    const std::string t = ascii_lower(from_span(gravity_dom_node_tag_name(doc, n)));
                    if (t == "fieldset" || t == "form") {
                        bool any_inv = false;
                        const GravityNodeId scan_root =
                            (t == "form") ? gravity_dom_tree_root(doc, n) : n;
                        std::vector<GravityNodeId> stk;
                        for (GravityNodeId c = gravity_dom_node_first_child(doc, scan_root);
                             c != GRAVITY_NODE_INVALID;
                             c = gravity_dom_node_next_sibling(doc, c)) stk.push_back(c);
                        while (!stk.empty()) {
                            const GravityNodeId cn = stk.back(); stk.pop_back();
                            if (gravity_dom_node_kind(doc, cn) != GRAVITY_NODE_ELEMENT) continue;
                            const std::string ct = ascii_lower(from_span(gravity_dom_node_tag_name(doc, cn)));
                            if (ct == "input" || ct == "select" || ct == "textarea") {
                                if ((t != "form" || gravity_dom_form_owner(doc, cn) == n) &&
                                    self_ref(cn, self_ref) == 1) {
                                    any_inv = true;
                                    break;
                                }
                            } else {
                                for (GravityNodeId c = gravity_dom_node_first_child(doc, cn); c != GRAVITY_NODE_INVALID;
                                     c = gravity_dom_node_next_sibling(doc, c)) stk.push_back(c);
                            }
                        }
                        return any_inv ? 1 : 0;
                    }
                    if (t != "input" && t != "select" && t != "textarea" && t != "form") return -1;
                    const uint32_t bits = lookup_interaction_bits(n, states, state_count);
                    if ((bits & GRAVITY_STATE_INVALID) != 0U) return 1;
                    if (is_element_disabled(doc, n, mctx)) return 0;
                    std::string_view req;
                    const bool is_req = get_elem_attr_ci(doc, n, "required", req);
                    if (t == "select") {
                        if (!is_req) return 0;
                        GravityNodeId sel_opt = GRAVITY_NODE_INVALID;
                        GravityNodeId first_opt = GRAVITY_NODE_INVALID;
                        std::vector<GravityNodeId> stk;
                        for (GravityNodeId c = gravity_dom_node_last_child(doc, n); c != GRAVITY_NODE_INVALID;
                             c = gravity_dom_node_prev_sibling(doc, c)) stk.push_back(c);
                        while (!stk.empty()) {
                            const GravityNodeId cn = stk.back(); stk.pop_back();
                            if (gravity_dom_node_kind(doc, cn) != GRAVITY_NODE_ELEMENT) continue;
                            if (ascii_lower(from_span(gravity_dom_node_tag_name(doc, cn))) == "option") {
                                if (first_opt == GRAVITY_NODE_INVALID) first_opt = cn;
                                std::string_view sv;
                                if (get_elem_attr_ci(doc, cn, "selected", sv)) { sel_opt = cn; break; }
                            } else {
                                for (GravityNodeId c = gravity_dom_node_last_child(doc, cn); c != GRAVITY_NODE_INVALID;
                                     c = gravity_dom_node_prev_sibling(doc, c)) stk.push_back(c);
                            }
                        }
                        const GravityNodeId chosen = (sel_opt != GRAVITY_NODE_INVALID) ? sel_opt : first_opt;
                        if (chosen == GRAVITY_NODE_INVALID) return 1;
                        std::string_view ov;
                        if (get_elem_attr_ci(doc, chosen, "value", ov)) return ov.empty() ? 1 : 0;
                        return gravity_dom_node_first_child(doc, chosen) == GRAVITY_NODE_INVALID ? 1 : 0;
                    }
                    if (t == "input" || t == "textarea") {
                        std::string_view tp;
                        const bool has_tp = (t == "input" && get_elem_attr_ci(doc, n, "type", tp));
                        const std::string tp_low = has_tp ? ascii_lower(tp) : std::string{};
                        if (t == "input" && tp_low == "checkbox") {
                            return (is_req && !gravity_dom_effective_checked(doc, n)) ? 1 : 0;
                        }
                        if (t == "input" && tp_low == "radio") {
                            std::string_view rname;
                            if (!get_elem_attr_ci(doc, n, "name", rname) || rname.empty()) {
                                return (is_req && !gravity_dom_effective_checked(doc, n)) ? 1 : 0;
                            }
                            const GravityNodeId tree_root = gravity_dom_tree_root(doc, n);
                            const GravityNodeId own_form = gravity_dom_form_owner(doc, n);
                            bool grp_req = false;
                            bool grp_chk = false;
                            std::vector<GravityNodeId> rstk{tree_root};
                            while (!rstk.empty()) {
                                const GravityNodeId rn = rstk.back();
                                rstk.pop_back();
                                if (gravity_dom_node_kind(doc, rn) == GRAVITY_NODE_ELEMENT &&
                                    ascii_lower(from_span(gravity_dom_node_tag_name(doc, rn))) == "input") {
                                    std::string_view ctp, cnm;
                                    if (get_elem_attr_ci(doc, rn, "type", ctp) &&
                                        ascii_lower(ctp) == "radio" &&
                                        get_elem_attr_ci(doc, rn, "name", cnm) && cnm == rname &&
                                        gravity_dom_form_owner(doc, rn) == own_form) {
                                        std::string_view creq;
                                        if (get_elem_attr_ci(doc, rn, "required", creq) &&
                                            !is_element_disabled(doc, rn, mctx)) {
                                            grp_req = true;
                                        }
                                        if (gravity_dom_effective_checked(doc, rn)) {
                                            grp_chk = true;
                                        }
                                    }
                                }
                                for (GravityNodeId ch = gravity_dom_node_first_child(doc, rn);
                                     ch != GRAVITY_NODE_INVALID;
                                     ch = gravity_dom_node_next_sibling(doc, ch)) {
                                    rstk.push_back(ch);
                                }
                            }
                            return (grp_req && !grp_chk) ? 1 : 0;
                        }
                        std::string val_buf;
                        (void)get_effective_control_value(doc, n, t == "textarea", val_buf);
                        const std::string_view val(val_buf);
                        if (is_req && val.empty()) return 1;
                        if (t == "input" && tp_low == "email" && !val.empty() &&
                            val.find('@') == std::string_view::npos) {
                            return 1;
                        }
                        if (t == "input" && (tp_low == "number" || tp_low == "range") && !val.empty()) {
                            const std::string vs(val);
                            char* ep = nullptr;
                            const double num = std::strtod(vs.c_str(), &ep);
                            if (ep == vs.c_str() || !std::isfinite(num)) return 1;
                            std::string_view minv, maxv;
                            if (get_elem_attr_ci(doc, n, "min", minv) && !minv.empty()) {
                                char* mep = nullptr;
                                const std::string ms(minv);
                                const double mn = std::strtod(ms.c_str(), &mep);
                                if (mep != ms.c_str() && std::isfinite(mn) && num < mn) return 1;
                            }
                            if (get_elem_attr_ci(doc, n, "max", maxv) && !maxv.empty()) {
                                char* xep = nullptr;
                                const std::string xs(maxv);
                                const double mx = std::strtod(xs.c_str(), &xep);
                                if (xep != xs.c_str() && std::isfinite(mx) && num > mx) return 1;
                            }
                        }
                    }
                    return 0;
                };
                const int inv_res = is_control_invalid(element, is_control_invalid);
                if (inv_res < 0) return false;
                if ((pm.kind == PseudoKind::Invalid || pm.kind == PseudoKind::UserInvalid) &&
                    inv_res == 0) return false;
                if ((pm.kind == PseudoKind::Valid || pm.kind == PseudoKind::UserValid) &&
                    inv_res != 0) return false;
                break;
            }
            case PseudoKind::InRange:
            case PseudoKind::OutOfRange: {
                if (gravity_dom_node_kind(doc, element) != GRAVITY_NODE_ELEMENT) return false;
                const std::string t = ascii_lower(from_span(gravity_dom_node_tag_name(doc, element)));
                if (t != "input") return false;
                std::string_view ro_v;
                if (is_element_disabled(doc, element, mctx) ||
                    get_elem_attr_ci(doc, element, "readonly", ro_v)) {
                    return false;
                }
                std::string_view tp_v, min_v, max_v, val_v;
                const std::string tp_low = get_elem_attr_ci(doc, element, "type", tp_v)
                                               ? ascii_lower(tp_v)
                                               : std::string("text");
                if (tp_low != "number" && tp_low != "range" && tp_low != "date" &&
                    tp_low != "time" && tp_low != "datetime-local" &&
                    tp_low != "month" && tp_low != "week") {
                    return false;
                }
                const bool has_min = get_elem_attr_ci(doc, element, "min", min_v) && !min_v.empty();
                const bool has_max = get_elem_attr_ci(doc, element, "max", max_v) && !max_v.empty();
                if (!has_min && !has_max) return false;
                std::string val_buf;
                if (!get_effective_control_value(doc, element, false, val_buf) || val_buf.empty()) return false;
                val_v = val_buf;
                bool out_of_range = false;
                if (tp_low == "number" || tp_low == "range") {
                    auto parse_f = [](std::string_view sv, double& out_d) -> bool {
                        const std::string s(sv);
                        char* ep = nullptr;
                        const double d = std::strtod(s.c_str(), &ep);
                        if (ep == s.c_str() || !std::isfinite(d)) return false;
                        while (*ep == ' ' || *ep == '\t') ++ep;
                        if (*ep != '\0') return false;
                        out_d = d;
                        return true;
                    };
                    double val_d = 0.0, min_d = 0.0, max_d = 0.0;
                    if (!parse_f(val_v, val_d)) return false;
                    if (has_min && parse_f(min_v, min_d) && val_d < min_d) out_of_range = true;
                    if (has_max && parse_f(max_v, max_d) && val_d > max_d) out_of_range = true;
                } else {
                    if (has_min && val_v < min_v) out_of_range = true;
                    if (has_max && val_v > max_v) out_of_range = true;
                }
                if (pm.kind == PseudoKind::InRange && out_of_range) return false;
                if (pm.kind == PseudoKind::OutOfRange && !out_of_range) return false;
                break;
            }
            case PseudoKind::Indeterminate: {
                const std::string t = ascii_lower(from_span(gravity_dom_node_tag_name(doc, element)));
                const uint32_t bits = lookup_interaction_bits(element, states, state_count);
                bool indet = ((bits & GRAVITY_STATE_INDETERMINATE) != 0U) ||
                             gravity_dom_is_indeterminate(doc, element);
                if (!indet && t == "progress") {
                    std::string_view pv;
                    indet = !get_elem_attr_ci(doc, element, "value", pv);
                } else if (!indet && t == "input") {
                    std::string_view tp_v, rn;
                    if (get_elem_attr_ci(doc, element, "type", tp_v) &&
                        ascii_lower(tp_v) == "radio" &&
                        get_elem_attr_ci(doc, element, "name", rn) && !rn.empty()) {
                        const GravityNodeId tree_root = gravity_dom_tree_root(doc, element);
                        const GravityNodeId own_form = gravity_dom_form_owner(doc, element);
                        bool any_chk = false;
                        std::vector<GravityNodeId> rstk{tree_root};
                        while (!rstk.empty()) {
                            const GravityNodeId rn_id = rstk.back(); rstk.pop_back();
                            if (gravity_dom_node_kind(doc, rn_id) == GRAVITY_NODE_ELEMENT &&
                                ascii_lower(from_span(gravity_dom_node_tag_name(doc, rn_id))) == "input") {
                                std::string_view ctp, cnm;
                                if (get_elem_attr_ci(doc, rn_id, "type", ctp) &&
                                    ascii_lower(ctp) == "radio" &&
                                    get_elem_attr_ci(doc, rn_id, "name", cnm) && cnm == rn &&
                                    gravity_dom_form_owner(doc, rn_id) == own_form &&
                                    gravity_dom_effective_checked(doc, rn_id)) {
                                    any_chk = true;
                                    break;
                                }
                            }
                            for (GravityNodeId ch = gravity_dom_node_first_child(doc, rn_id);
                                 ch != GRAVITY_NODE_INVALID;
                                 ch = gravity_dom_node_next_sibling(doc, ch)) {
                                rstk.push_back(ch);
                            }
                        }
                        indet = !any_chk;
                    }
                }
                if (!indet) return false;
                break;
            }
            case PseudoKind::Default: {
                const std::string t = ascii_lower(from_span(gravity_dom_node_tag_name(doc, element)));
                std::string_view v;
                bool is_def = false;
                if (t == "option") {
                    is_def = get_elem_attr_ci(doc, element, "selected", v);
                } else if (t == "input") {
                    const std::string tp_low = get_elem_attr_ci(doc, element, "type", v)
                                                   ? ascii_lower(v)
                                                   : std::string("text");
                    if (tp_low == "checkbox" || tp_low == "radio") {
                        is_def = get_elem_attr_ci(doc, element, "checked", v);
                    }
                }
                if (!is_def) {
                    const bool is_submit =
                        (t == "button" &&
                         (!get_elem_attr_ci(doc, element, "type", v) || ascii_lower(v) == "submit")) ||
                        (t == "input" && get_elem_attr_ci(doc, element, "type", v) &&
                         (ascii_lower(v) == "submit" || ascii_lower(v) == "image"));
                    if (is_submit) {
                        const GravityNodeId own_form = gravity_dom_form_owner(doc, element);
                        if (own_form != GRAVITY_NODE_INVALID) {
                            const GravityNodeId root = gravity_dom_tree_root(doc, own_form);
                            std::vector<GravityNodeId> stk{root};
                            while (!stk.empty()) {
                                const GravityNodeId cn = stk.back(); stk.pop_back();
                                if (gravity_dom_node_kind(doc, cn) == GRAVITY_NODE_ELEMENT) {
                                    const std::string ct = ascii_lower(from_span(gravity_dom_node_tag_name(doc, cn)));
                                    std::string_view ctp;
                                    const bool c_sub =
                                        (ct == "button" &&
                                         (!get_elem_attr_ci(doc, cn, "type", ctp) || ascii_lower(ctp) == "submit")) ||
                                        (ct == "input" && get_elem_attr_ci(doc, cn, "type", ctp) &&
                                         (ascii_lower(ctp) == "submit" || ascii_lower(ctp) == "image"));
                                    if (c_sub && gravity_dom_form_owner(doc, cn) == own_form) {
                                        is_def = (cn == element);
                                        break;
                                    }
                                }
                                for (GravityNodeId ch = gravity_dom_node_last_child(doc, cn);
                                     ch != GRAVITY_NODE_INVALID;
                                     ch = gravity_dom_node_prev_sibling(doc, ch)) {
                                    stk.push_back(ch);
                                }
                            }
                        }
                    }
                }
                if (!is_def) return false;
                break;
            }
            case PseudoKind::CustomState:
                if (!gravity_dom_element_has_custom_state(doc, element, pm.arg_text.data(),
                                                          pm.arg_text.size())) {
                    return false;
                }
                break;
            case PseudoKind::FocusWithin: {
                bool has_focused = (lookup_interaction_bits(element, states, state_count) &
                                    GRAVITY_STATE_FOCUS) != 0U;
                auto check_ancestors = [&](GravityNodeId focused_n) -> bool {
                    for (GravityNodeId p = focused_n; p != GRAVITY_NODE_INVALID;
                         p = gravity_dom_flat_parent(doc, p)) {
                        if (p == element) return true;
                        if (gravity_dom_is_top_layer(doc, p) ||
                            gravity_dom_is_popover_open(doc, p)) {
                            break;
                        }
                    }
                    return false;
                };
                if (!has_focused && states != nullptr) {
                    for (size_t si = 0U; si < state_count; ++si) {
                        if ((states[si].state_bits & GRAVITY_STATE_FOCUS) == 0U) continue;
                        if (check_ancestors(states[si].node)) {
                            has_focused = true;
                            break;
                        }
                    }
                } else if (!has_focused && states == nullptr) {
                    const GravityNodeId fn = gravity_dom_focused_node(doc);
                    if (fn != GRAVITY_NODE_INVALID) has_focused = check_ancestors(fn);
                }
                if (!has_focused) return false;
                break;
            }
            case PseudoKind::Target: {
                std::string_view frag = mctx.target_fragment;
                if (frag.empty()) {
                    const GravityStrSpan fsp = gravity_dom_target_fragment(doc);
                    if (fsp.data != nullptr && fsp.length > 0U) {
                        frag = std::string_view(fsp.data, fsp.length);
                    }
                }
                if (frag.empty()) return false;
                std::string_view id_v;
                if (!get_elem_attr_ci(doc, element, "id", id_v) || id_v != frag) {
                    return false;
                }
                break;
            }
            case PseudoKind::Dir: {
                const bool is_rtl = compute_element_is_rtl(doc, element);
                if (pm.arg_text == "rtl") {
                    if (!is_rtl) return false;
                } else if (pm.arg_text == "ltr") {
                    if (is_rtl) return false;
                } else {
                    return false;
                }
                break;
            }
            case PseudoKind::Open: {
                const std::string tag = ascii_lower(from_span(gravity_dom_node_tag_name(doc, element)));
                if (tag == "select") {
                    if (!gravity_dom_is_popover_open(doc, element)) return false;
                    break;
                }
                std::string_view open_val;
                if ((tag != "details" && tag != "dialog") ||
                    !get_elem_attr_ci(doc, element, "open", open_val)) {
                    return false;
                }
                break;
            }
            case PseudoKind::Modal: {
                if (!gravity_dom_is_top_layer(doc, element) ||
                    gravity_dom_is_popover_open(doc, element)) {
                    return false;
                }
                break;
            }
            case PseudoKind::Fullscreen: {
                const std::string tag = ascii_lower(from_span(gravity_dom_node_tag_name(doc, element)));
                if (tag == "dialog" || !gravity_dom_is_top_layer(doc, element) ||
                    gravity_dom_is_popover_open(doc, element)) {
                    return false;
                }
                break;
            }
            case PseudoKind::PopoverOpen:
                if (!gravity_dom_is_popover_open(doc, element)) return false;
                break;
            case PseudoKind::Lang: {
                std::string elem_lang;
                bool has_lang_attr = false;
                for (GravityNodeId p = element; p != GRAVITY_NODE_INVALID;
                     p = gravity_dom_flat_parent(doc, p)) {
                    if (gravity_dom_node_kind(doc, p) != GRAVITY_NODE_ELEMENT) continue;
                    const GravityNamespace p_ns = gravity_dom_node_namespace(doc, p);
                    const size_t nattrs = gravity_dom_element_attr_count(doc, p);
                    std::string_view found_lang;
                    bool found_here = false;
                    for (size_t ai = 0U; ai < nattrs; ++ai) {
                        GravityAttrView av{};
                        if (!gravity_dom_element_attr_at(doc, p, ai, &av)) continue;
                        if (gravity_str_eq_ascii_ci(av.name_str, to_span("lang"))) {
                            found_lang = from_span(av.value);
                            found_here = true;
                            if (av.ns == GRAVITY_NS_XML) break;
                        } else if ((av.ns == GRAVITY_NS_XML || p_ns != GRAVITY_NS_HTML) &&
                                   gravity_str_eq_ascii_ci(av.name_str, to_span("xml:lang"))) {
                            found_lang = from_span(av.value);
                            found_here = true;
                            break;
                        }
                    }
                    if (found_here) {
                        elem_lang = ascii_lower(trim_ascii_ws(found_lang));
                        has_lang_attr = true;
                        break;
                    }
                }
                if (!has_lang_attr || elem_lang.empty()) return false;
                auto split_subtags = [](std::string_view tag_sv) {
                    std::vector<std::string_view> out;
                    size_t pos = 0U;
                    while (pos <= tag_sv.size()) {
                        const size_t dash = tag_sv.find('-', pos);
                        const size_t end = (dash == std::string_view::npos) ? tag_sv.size() : dash;
                        if (end > pos) out.push_back(tag_sv.substr(pos, end - pos));
                        if (dash == std::string_view::npos) break;
                        pos = dash + 1U;
                    }
                    return out;
                };
                const auto el_tags = split_subtags(elem_lang);
                if (el_tags.empty()) return false;
                constexpr size_t kMaxBcp47SubtagLen = 8U;
                bool well_formed = true;
                for (std::string_view st : el_tags) {
                    if (st.size() > kMaxBcp47SubtagLen) {
                        well_formed = false;
                        break;
                    }
                }
                if (!well_formed) return false;
                bool matched_lang = false;
                size_t lp = 0U;
                while (lp < pm.arg_text.size()) {
                    size_t comma = pm.arg_text.find(',', lp);
                    if (comma == std::string::npos) comma = pm.arg_text.size();
                    std::string pat = trim_ascii_ws(
                        std::string_view(pm.arg_text).substr(lp, comma - lp));
                    if (pat.size() >= 2U && pat.front() == '"' && pat.back() == '"') {
                        pat = pat.substr(1U, pat.size() - 2U);
                    }
                    const auto pat_tags = split_subtags(pat);
                    if (!pat_tags.empty()) {
                        /* RFC 4647 §3.3.2 Extended Filtering for CSS Selectors L4 :lang() */
                        if (pat_tags[0] == "*" || pat_tags[0] == el_tags[0]) {
                            size_t ei = 1U;
                            size_t pi = 1U;
                            while (pi < pat_tags.size() && ei < el_tags.size()) {
                                if (pat_tags[pi] == "*") {
                                    ++pi;
                                } else if (pat_tags[pi] == el_tags[ei]) {
                                    ++pi;
                                    ++ei;
                                } else if (el_tags[ei].size() == 1U) {
                                    break; /* RFC 4647 step 3D: cannot skip past singleton subtag */
                                } else {
                                    ++ei;
                                }
                            }
                            while (pi < pat_tags.size() && pat_tags[pi] == "*") ++pi;
                            if (pi == pat_tags.size()) {
                                matched_lang = true;
                                break;
                            }
                        }
                    }
                    lp = comma + 1U;
                }
                if (!matched_lang) return false;
                break;
            }
            case PseudoKind::HasSlotted: {
                if (gravity_dom_node_local_name(doc, element) != GRAVITY_ATOM_SLOT) return false;
                const GravityNodeId sroot = gravity_dom_tree_root(doc, element);
                const GravityNodeId host = (sroot != GRAVITY_NODE_INVALID)
                                               ? gravity_dom_shadow_host(doc, sroot)
                                               : GRAVITY_NODE_INVALID;
                if (host == GRAVITY_NODE_INVALID) return false;
                bool matched_slotted = false;
                for (GravityNodeId ch = gravity_dom_node_first_child(doc, host);
                     ch != GRAVITY_NODE_INVALID;
                     ch = gravity_dom_node_next_sibling(doc, ch)) {
                    if (gravity_dom_assigned_slot(doc, ch) != element) continue;
                    const GravityNodeKind ck = gravity_dom_node_kind(doc, ch);
                    if (pm.sub_selectors.empty()) {
                        if (ck == GRAVITY_NODE_ELEMENT || ck == GRAVITY_NODE_TEXT) {
                            matched_slotted = true;
                            break;
                        }
                    } else if (ck == GRAVITY_NODE_ELEMENT) {
                        SelectorMatchCtx inner = mctx;
                        inner.has_anchor = GRAVITY_NODE_INVALID;
                        for (const ComplexSelector& sub : pm.sub_selectors) {
                            if (!sub.parts.empty() && match_complex_at_ctx(sub, 0U, doc, ch, inner)) {
                                matched_slotted = true;
                                break;
                            }
                        }
                        if (matched_slotted) break;
                    }
                }
                if (!matched_slotted) return false;
                break;
            }
            case PseudoKind::MediaPlaying:
            case PseudoKind::MediaPaused:
            case PseudoKind::MediaSeeking:
            case PseudoKind::MediaBuffering:
            case PseudoKind::MediaStalled:
            case PseudoKind::MediaMuted:
            case PseudoKind::MediaVolumeLocked: {
                const std::string tag = ascii_lower(from_span(gravity_dom_node_tag_name(doc, element)));
                if (tag != "audio" && tag != "video") return false;
                const uint8_t mf = gravity_dom_media_state_flags(doc, element);
                if (pm.kind == PseudoKind::MediaPlaying) {
                    if ((mf & GRAVITY_MEDIA_PLAYING) == 0U) return false;
                    break;
                }
                if (pm.kind == PseudoKind::MediaPaused) {
                    if ((mf & GRAVITY_MEDIA_PLAYING) != 0U) return false;
                    break;
                }
                if (pm.kind == PseudoKind::MediaSeeking) {
                    if ((mf & GRAVITY_MEDIA_SEEKING) == 0U) return false;
                    break;
                }
                if (pm.kind == PseudoKind::MediaBuffering) {
                    if ((mf & GRAVITY_MEDIA_BUFFERING) == 0U) return false;
                    break;
                }
                if (pm.kind == PseudoKind::MediaStalled) {
                    if ((mf & GRAVITY_MEDIA_STALLED) == 0U) return false;
                    break;
                }
                if (pm.kind == PseudoKind::MediaVolumeLocked) {
                    if ((mf & GRAVITY_MEDIA_VOLUME_LOCKED) == 0U) return false;
                    break;
                }
                if (pm.kind == PseudoKind::MediaMuted) {
                    if ((mf & GRAVITY_MEDIA_MUTED_OVERRIDE) != 0U) {
                        if ((mf & GRAVITY_MEDIA_MUTED) == 0U) return false;
                    } else {
                        std::string_view mv;
                        if (!get_elem_attr_ci(doc, element, "muted", mv)) return false;
                    }
                    break;
                }
                return false;
            }
        }
    }
    return true;
}

bool match_complex_at_ctx(const ComplexSelector& sel,
                          size_t part_idx,
                          const GravityDocument* doc,
                          GravityNodeId elem,
                          const SelectorMatchCtx& mctx) {
    if (!match_compound_ctx(sel.parts[part_idx].compound, doc, elem, mctx)) {
        return false;
    }
    if (part_idx + 1U >= sel.parts.size()) {
        if (mctx.has_anchor != GRAVITY_NODE_INVALID) {
            return satisfies_has_anchor(doc, mctx.has_anchor, elem, mctx.has_leading,
                                        mctx.stylesheet_shadow_root);
        }
        if (mctx.scope_root != GRAVITY_NODE_INVALID && sel.has_leading_combinator) {
            return satisfies_has_anchor(doc, mctx.scope_root, elem, sel.leading_combinator,
                                        mctx.stylesheet_shadow_root);
        }
        return true;
    }
    const Combinator comb = sel.parts[part_idx].combinator;
    switch (comb) {
        case Combinator::None:
            if (mctx.has_anchor != GRAVITY_NODE_INVALID) {
                return satisfies_has_anchor(doc, mctx.has_anchor, elem, mctx.has_leading,
                                            mctx.stylesheet_shadow_root);
            }
            if (mctx.scope_root != GRAVITY_NODE_INVALID && sel.has_leading_combinator) {
                return satisfies_has_anchor(doc, mctx.scope_root, elem, sel.leading_combinator,
                                            mctx.stylesheet_shadow_root);
            }
            return true;
        case Combinator::Child: {
            GravityNodeId p = gravity_dom_node_parent(doc, elem);
            if (mctx.stylesheet_shadow_root != GRAVITY_NODE_INVALID &&
                p == mctx.stylesheet_shadow_root) {
                p = gravity_dom_shadow_host(doc, p);
            }
            return p != GRAVITY_NODE_INVALID &&
                   match_complex_at_ctx(sel, part_idx + 1U, doc, p, mctx);
        }
        case Combinator::Descendant: {
            for (GravityNodeId p = gravity_dom_node_parent(doc, elem);
                 p != GRAVITY_NODE_INVALID;
                 p = gravity_dom_node_parent(doc, p)) {
                GravityNodeId eval_p = p;
                if (mctx.stylesheet_shadow_root != GRAVITY_NODE_INVALID &&
                    p == mctx.stylesheet_shadow_root) {
                    eval_p = gravity_dom_shadow_host(doc, p);
                    if (match_complex_at_ctx(sel, part_idx + 1U, doc, eval_p, mctx)) {
                        return true;
                    }
                    break;
                }
                if (match_complex_at_ctx(sel, part_idx + 1U, doc, eval_p, mctx)) {
                    return true;
                }
            }
            return false;
        }
        case Combinator::NextSibling: {
            for (GravityNodeId s = gravity_dom_node_prev_sibling(doc, elem);
                 s != GRAVITY_NODE_INVALID;
                 s = gravity_dom_node_prev_sibling(doc, s)) {
                if (gravity_dom_node_kind(doc, s) == GRAVITY_NODE_ELEMENT) {
                    return match_complex_at_ctx(sel, part_idx + 1U, doc, s, mctx);
                }
            }
            return false;
        }
        case Combinator::SubsequentSibling: {
            for (GravityNodeId s = gravity_dom_node_prev_sibling(doc, elem);
                 s != GRAVITY_NODE_INVALID;
                 s = gravity_dom_node_prev_sibling(doc, s)) {
                if (gravity_dom_node_kind(doc, s) == GRAVITY_NODE_ELEMENT &&
                    match_complex_at_ctx(sel, part_idx + 1U, doc, s, mctx)) {
                    return true;
                }
            }
            return false;
        }
    }
    return false;
}

void collect_query_all(const GravityCssSelectorList* sel,
                       const GravityDocument* doc,
                       GravityNodeId cur,
                       std::vector<GravityNodeId>& out,
                       bool stop_first) {
    if (cur == GRAVITY_NODE_INVALID) return;
    const GravityNodeId tr = gravity_dom_tree_root(doc, cur);
    const GravityNodeId sr_scope =
        (tr != GRAVITY_NODE_INVALID && gravity_dom_node_kind(doc, tr) == GRAVITY_NODE_SHADOW_ROOT)
            ? tr
            : GRAVITY_NODE_INVALID;
    const GravityNodeId scope_root =
        (gravity_dom_node_kind(doc, cur) == GRAVITY_NODE_ELEMENT) ? cur : GRAVITY_NODE_INVALID;
    std::vector<GravityNodeId> stk;
    stk.push_back(cur);
    HasEvalCache qsa_has_cache;
    while (!stk.empty()) {
        const GravityNodeId n = stk.back();
        stk.pop_back();
        if (n != cur && gravity_dom_node_kind(doc, n) == GRAVITY_NODE_ELEMENT && sel != nullptr) {
            const uint64_t bloom = compute_ancestor_bloom(doc, n);
            for (const auto& s : sel->selectors) {
                if (gravity::css_internal::selector_matches_element_with_state(
                        s, doc, n, bloom, PseudoElementKind::None, nullptr, 0U, {},
                        scope_root, sr_scope, &qsa_has_cache)) {
                    out.push_back(n);
                    if (stop_first) return;
                    break;
                }
            }
        }
        std::vector<GravityNodeId> kids;
        for (GravityNodeId ch = gravity_dom_node_first_child(doc, n);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_next_sibling(doc, ch)) {
            kids.push_back(ch);
        }
        for (size_t i = kids.size(); i > 0U; --i) stk.push_back(kids[i - 1U]);
    }
}

} /* namespace */

uint64_t bloom_hash_string(std::string_view s) noexcept {
    uint64_t h = kFnvOffset;
    for (const char c : s) {
        h ^= static_cast<uint8_t>(c);
        h *= kFnvPrime;
    }
    const uint64_t bit1 = 1ULL << (h % kBloomBits);
    const uint64_t bit2 = 1ULL << ((h >> kBloomShift2) % kBloomBits);
    return bit1 | bit2;
}

void bloom_add_string(uint64_t& mask, std::string_view s) noexcept {
    mask |= bloom_hash_string(s);
}

uint64_t compute_ancestor_bloom(const GravityDocument* doc, GravityNodeId element) noexcept {
    uint64_t mask = 0ULL;
    for (GravityNodeId p = gravity_dom_node_parent(doc, element);
         p != GRAVITY_NODE_INVALID;
         p = gravity_dom_node_parent(doc, p)) {
        if (gravity_dom_node_kind(doc, p) != GRAVITY_NODE_ELEMENT) continue;
        const std::string tag = ascii_lower(from_span(gravity_dom_node_tag_name(doc, p)));
        bloom_add_string(mask, tag);
        GravityStrSpan id_sp{};
        if (gravity_dom_element_get_attr(doc, p, GRAVITY_ATOM_ATTR_ID, &id_sp)) {
            bloom_add_string(mask, std::string("#").append(from_span(id_sp)));
        }
        GravityStrSpan cls_sp{};
        if (gravity_dom_element_get_attr(doc, p, GRAVITY_ATOM_ATTR_CLASS, &cls_sp)) {
            for (const std::string_view tok : split_ws_tokens(from_span(cls_sp))) {
                bloom_add_string(mask, std::string(".").append(tok));
            }
        }
    }
    return mask;
}

bool parse_selector_list_from_tokens(const std::vector<Token>& tokens,
                                     size_t max_depth,
                                     std::vector<ComplexSelector>& out_selectors,
                                     bool allow_relative,
                                     bool allow_forgiving,
                                     const CssNamespaceTable* namespaces) {
    out_selectors.clear();
    size_t pos = 0U;
    bool dropped = false;
    const bool ok = parse_complex_list_ex(tokens, pos, tokens.size(), 0U, max_depth,
                                          allow_relative, false, false, out_selectors,
                                          namespaces, false, &dropped);
    if (dropped) {
        for (auto& s : out_selectors) s.has_invalid_forgiving = true;
    }
    (void)allow_forgiving;
    return ok;
}

bool complex_selector_matches_raw(const ComplexSelector& sel,
                                  const GravityDocument* doc,
                                  GravityNodeId element) {
    if (sel.parts.empty()) return false;
    SelectorMatchCtx mctx{};
    return match_complex_at_ctx(sel, 0U, doc, element, mctx);
}

bool compound_contains_visited(const CompoundSelector& comp) noexcept;

bool complex_contains_visited(const ComplexSelector& sel) noexcept {
    for (const ComplexPart& part : sel.parts) {
        if (compound_contains_visited(part.compound)) return true;
    }
    return false;
}

bool compound_contains_visited(const CompoundSelector& comp) noexcept {
    for (const PseudoMatcher& pm : comp.pseudos) {
        if (pm.kind == PseudoKind::Visited) return true;
        if (pm.kind == PseudoKind::Is || pm.kind == PseudoKind::Where || pm.kind == PseudoKind::Not) {
            for (const ComplexSelector& sub : pm.sub_selectors) {
                if (complex_contains_visited(sub)) return true;
            }
        }
    }
    return false;
}

bool selector_contains_visited(const ComplexSelector& sel) noexcept {
    return complex_contains_visited(sel);
}

bool selector_targets_shadow_host(const ComplexSelector& sel) noexcept {
    if (sel.parts.empty()) return false;
    return compound_has_shadow_scoping(sel.parts[0].compound);
}

bool selector_matches_element_with_state(const ComplexSelector& sel,
                                         const GravityDocument* doc,
                                         GravityNodeId element,
                                         uint64_t ancestor_bloom,
                                         PseudoElementKind target_pseudo,
                                         const GravityNodeInteractionState* states,
                                         size_t state_count,
                                         std::string_view target_fragment,
                                         GravityNodeId scope_root,
                                         GravityNodeId stylesheet_shadow_root,
                                         HasEvalCache* has_cache,
                                         GravityNodeId* out_part_host) {
    if (out_part_host != nullptr) *out_part_host = GRAVITY_NODE_INVALID;
    const bool has_slotted_arg =
        !sel.parts.empty() &&
        std::any_of(sel.parts[0].compound.pseudos.begin(),
                    sel.parts[0].compound.pseudos.end(),
                    [](const PseudoMatcher& pm) { return pm.kind == PseudoKind::SlottedArg; });
    const bool is_slotted_rule =
        ((target_pseudo == PseudoElementKind::None &&
          sel.pseudo_element == PseudoElementKind::Slotted) ||
         (target_pseudo == PseudoElementKind::Backdrop &&
          sel.pseudo_element == PseudoElementKind::Backdrop && has_slotted_arg));
    const bool is_part_rule =
        (target_pseudo == PseudoElementKind::None &&
         sel.pseudo_element == PseudoElementKind::Part);
    if (is_slotted_rule) {
        if (sel.parts.empty() || stylesheet_shadow_root == GRAVITY_NODE_INVALID) return false;
        if (target_pseudo == PseudoElementKind::Backdrop &&
            sel.parts.size() > 1U) {
            return false;
        }
        const GravityNodeId slot = gravity_dom_flat_parent(doc, element);
        if (slot == GRAVITY_NODE_INVALID ||
            gravity_dom_node_local_name(doc, slot) != GRAVITY_ATOM_SLOT ||
            gravity_dom_tree_root(doc, slot) != stylesheet_shadow_root) {
            return false;
        }
        SelectorMatchCtx elem_ctx{states, state_count, target_fragment, GRAVITY_NODE_INVALID,
                                  Combinator::Descendant, false, scope_root, stylesheet_shadow_root,
                                  has_cache};
        bool matched_slotted_arg = false;
        CompoundSelector slot_comp = sel.parts[0].compound;
        slot_comp.pseudo_element = PseudoElementKind::None;
        std::erase_if(slot_comp.pseudos, [&](const PseudoMatcher& pm) {
            if (pm.kind != PseudoKind::SlottedArg) return false;
            for (const ComplexSelector& sub : pm.sub_selectors) {
                if (match_complex_at_ctx(sub, 0U, doc, element, elem_ctx)) {
                    matched_slotted_arg = true;
                    break;
                }
            }
            return true;
        });
        if (!matched_slotted_arg) return false;
        ComplexSelector slot_sel = sel;
        slot_sel.pseudo_element = PseudoElementKind::None;
        slot_sel.parts[0].compound = std::move(slot_comp);
        SelectorMatchCtx slot_ctx{states, state_count, target_fragment, GRAVITY_NODE_INVALID,
                                  Combinator::Descendant, false, scope_root, stylesheet_shadow_root,
                                  has_cache};
        return match_complex_at_ctx(slot_sel, 0U, doc, slot, slot_ctx);
    }
    if (is_part_rule) {
        if (sel.parts.empty() || sel.parts[0].compound.part_names.empty()) return false;
        const GravityNodeId first_sr = gravity_dom_tree_root(doc, element);
        if (first_sr == GRAVITY_NODE_INVALID ||
            gravity_dom_node_kind(doc, first_sr) != GRAVITY_NODE_SHADOW_ROOT ||
            first_sr == stylesheet_shadow_root) {
            return false;
        }
        std::string_view pv;
        if (!get_elem_attr_ci(doc, element, "part", pv) || pv.empty()) return false;
        const auto init_parts = split_ws_tokens(pv);
        std::vector<std::string> cur_parts;
        cur_parts.reserve(init_parts.size());
        for (std::string_view pt : init_parts) cur_parts.emplace_back(pt);

        auto forward_exportparts = [](std::string_view exp_val,
                                      const std::vector<std::string>& inner_parts) {
            std::vector<std::string> out;
            size_t pos = 0U;
            while (pos < exp_val.size()) {
                const size_t cm = exp_val.find(',', pos);
                std::string_view item = (cm == std::string_view::npos)
                                            ? exp_val.substr(pos)
                                            : exp_val.substr(pos, cm - pos);
                const size_t col = item.find(':');
                std::string_view from_s = (col == std::string_view::npos) ? item : item.substr(0U, col);
                std::string_view to_s = (col == std::string_view::npos) ? item : item.substr(col + 1U);
                auto trim_sv = [](std::string_view sv) noexcept {
                    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\n' ||
                                           sv.front() == '\r')) {
                        sv.remove_prefix(1U);
                    }
                    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\n' ||
                                           sv.back() == '\r')) {
                        sv.remove_suffix(1U);
                    }
                    return sv;
                };
                from_s = trim_sv(from_s);
                to_s = trim_sv(to_s);
                if (!from_s.empty() && !to_s.empty()) {
                    for (const std::string& ip : inner_parts) {
                        if (ip == from_s) {
                            out.emplace_back(to_s);
                            break;
                        }
                    }
                }
                if (cm == std::string_view::npos) break;
                pos = cm + 1U;
            }
            return out;
        };

        GravityNodeId sr = first_sr;
        GravityNodeId host = GRAVITY_NODE_INVALID;
        constexpr size_t kMaxExportPartsHops = 64U;
        for (size_t hop = 0U; hop < kMaxExportPartsHops; ++hop) {
            host = gravity_dom_shadow_host(doc, sr);
            if (host == GRAVITY_NODE_INVALID) return false;
            const GravityNodeId host_root = gravity_dom_tree_root(doc, host);
            const bool in_sheet_scope =
                (stylesheet_shadow_root != GRAVITY_NODE_INVALID)
                    ? (host_root == stylesheet_shadow_root)
                    : (gravity_dom_node_kind(doc, host_root) != GRAVITY_NODE_SHADOW_ROOT);
            if (in_sheet_scope) break;
            if (gravity_dom_node_kind(doc, host_root) != GRAVITY_NODE_SHADOW_ROOT) return false;
            std::string_view exp_pv;
            if (!get_elem_attr_ci(doc, host, "exportparts", exp_pv) || exp_pv.empty()) return false;
            cur_parts = forward_exportparts(exp_pv, cur_parts);
            if (cur_parts.empty()) return false;
            sr = host_root;
        }
        if (host == GRAVITY_NODE_INVALID) return false;
        for (const std::string& req_p : sel.parts[0].compound.part_names) {
            bool has_p = false;
            for (const std::string& pt : cur_parts) {
                if (pt == req_p) { has_p = true; break; }
            }
            if (!has_p) return false;
        }
        SelectorMatchCtx elem_ctx{states, state_count, target_fragment, GRAVITY_NODE_INVALID,
                                  Combinator::Descendant, false, scope_root, first_sr, has_cache};
        CompoundSelector elem_pseudos;
        elem_pseudos.pseudos = sel.parts[0].compound.pseudos;
        if (!match_compound_ctx(elem_pseudos, doc, element, elem_ctx)) return false;

        SelectorMatchCtx host_ctx{states, state_count, target_fragment, GRAVITY_NODE_INVALID,
                                  Combinator::Descendant, false, scope_root,
                                  stylesheet_shadow_root, has_cache};
        ComplexSelector host_sel = sel;
        host_sel.pseudo_element = PseudoElementKind::None;
        host_sel.parts[0].compound.pseudo_element = PseudoElementKind::None;
        host_sel.parts[0].compound.part_names.clear();
        host_sel.parts[0].compound.pseudos.clear();
        if (!match_complex_at_ctx(host_sel, 0U, doc, host, host_ctx)) return false;
        if (out_part_host != nullptr) *out_part_host = host;
        return true;
    }
    if (!is_slotted_rule && sel.pseudo_element != target_pseudo) return false;
    if (sel.parts.empty()) return false;

    if (stylesheet_shadow_root != GRAVITY_NODE_INVALID) {
        const bool in_shadow_tree = (gravity_dom_tree_root(doc, element) == stylesheet_shadow_root);
        const bool host_via_scope =
            (scope_root != GRAVITY_NODE_INVALID && element == scope_root);
        const bool is_this_host =
            (gravity_dom_shadow_host(doc, stylesheet_shadow_root) == element);
        if (!in_shadow_tree &&
            !(is_this_host && (sel.has_shadow_scoping_pseudo || host_via_scope))) {
            return false;
        }
    } else {
        const GravityNodeId tr = gravity_dom_tree_root(doc, element);
        if (tr != GRAVITY_NODE_INVALID &&
            gravity_dom_node_kind(doc, tr) == GRAVITY_NODE_SHADOW_ROOT) {
            return false;
        }
    }
    if ((ancestor_bloom & sel.required_ancestor_bloom_mask) != sel.required_ancestor_bloom_mask) {
        return false;
    }
    SelectorMatchCtx mctx{states, state_count, target_fragment, GRAVITY_NODE_INVALID,
                           Combinator::Descendant, false, scope_root, stylesheet_shadow_root,
                           has_cache};
    return match_complex_at_ctx(sel, 0U, doc, element, mctx);
}

bool selector_matches_element(const ComplexSelector& sel,
                              const GravityDocument* doc,
                              GravityNodeId element,
                              uint64_t ancestor_bloom) {
    return selector_matches_element_with_state(
        sel, doc, element, ancestor_bloom, PseudoElementKind::None, nullptr, 0U);
}

} /* namespace gravity::css_internal */

extern "C" {

uint64_t gravity_css_specificity_pack(GravityCssSpecificity spec) {
    return (static_cast<uint64_t>(spec.a) << gravity::css_internal::kSpecShiftA) |
           (static_cast<uint64_t>(spec.b) << gravity::css_internal::kSpecShiftB) |
           static_cast<uint64_t>(spec.c);
}

GravityStatus gravity_css_parse_selector(const char* selector_text,
                                         size_t len,
                                         const GravityAllocator* allocator,
                                         GravityCssSelectorList** out_selector) {
    if (out_selector == nullptr || (selector_text == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    *out_selector = nullptr;
    std::vector<gravity::css_internal::Token> tokens;
    gravity::css_internal::tokenize_css(std::string_view(selector_text != nullptr ? selector_text : "", len),
                                        tokens);

    std::vector<gravity::css_internal::ComplexSelector> sels;
    if (!gravity::css_internal::parse_selector_list_from_tokens(
            tokens, GRAVITY_DEFAULT_CSS_MAX_SELECTOR_DEPTH, sels) ||
        sels.empty()) {
        return GRAVITY_ERR_SYNTAX;
    }

    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityCssSelectorList), alignof(GravityCssSelectorList));
    if (mem == nullptr) return GRAVITY_ERR_OOM;

    auto* list = new (mem) GravityCssSelectorList();
    list->allocator = alloc;
    list->selectors = std::move(sels);
    for (const auto& s : list->selectors) {
        if (gravity_css_specificity_pack(s.specificity) >
            gravity_css_specificity_pack(list->max_specificity)) {
            list->max_specificity = s.specificity;
        }
    }
    *out_selector = list;
    return GRAVITY_OK;
}

namespace {

void append_escaped_css_ident(std::string& dst, std::string_view raw) {
    static constexpr unsigned char kDigitLo = '0';
    static constexpr unsigned char kDigitHi = '9';
    static constexpr unsigned char kUpperLo = 'A';
    static constexpr unsigned char kUpperHi = 'Z';
    static constexpr unsigned char kLowerLo = 'a';
    static constexpr unsigned char kLowerHi = 'z';
    static constexpr unsigned char kCtrlLo = 0x01U;
    static constexpr unsigned char kCtrlHi = 0x1FU;
    static constexpr unsigned char kDelChar = 0x7FU;
    static constexpr unsigned char kNonAscii = 0x80U;
    for (size_t i = 0U; i < raw.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        if (c == 0U) {
            dst.append("\xEF\xBF\xBD");
        } else if ((c >= kCtrlLo && c <= kCtrlHi) || c == kDelChar ||
                   (i == 0U && c >= kDigitLo && c <= kDigitHi) ||
                   (i == 1U && c >= kDigitLo && c <= kDigitHi && raw[0] == '-')) {
            char buf[8];
            const int n = std::snprintf(buf, sizeof(buf), "\\%x ", static_cast<unsigned int>(c));
            if (n > 0) dst.append(buf, static_cast<size_t>(n));
        } else if (i == 0U && raw.size() == 1U && c == '-') {
            dst.append("\\-");
        } else if (c >= kNonAscii || c == '-' || c == '_' ||
                   (c >= kDigitLo && c <= kDigitHi) ||
                   (c >= kUpperLo && c <= kUpperHi) ||
                   (c >= kLowerLo && c <= kLowerHi)) {
            dst.push_back(static_cast<char>(c));
        } else {
            dst.push_back('\\');
            dst.push_back(static_cast<char>(c));
        }
    }
}

void serialize_complex_selector(const gravity::css_internal::ComplexSelector& sel,
                                std::string& dst);

void serialize_nth_formula(std::string& dst, int32_t a, int32_t b) {
    if (a == 0) {
        dst.append(std::to_string(b));
        return;
    }
    if (a == 1) dst.push_back('n');
    else if (a == -1) dst.append("-n");
    else { dst.append(std::to_string(a)); dst.push_back('n'); }
    if (b > 0) {
        dst.push_back('+');
        dst.append(std::to_string(b));
    } else if (b < 0) {
        dst.append(std::to_string(b));
    }
}

void serialize_compound(const gravity::css_internal::CompoundSelector& comp,
                        std::string& dst) {
    using namespace gravity::css_internal;
    const bool has_other = !comp.ids.empty() || !comp.classes.empty() ||
                           !comp.class_prefixes.empty() ||
                           !comp.attrs.empty() || !comp.pseudos.empty() ||
                           comp.pseudo_element != PseudoElementKind::None;
    if (!comp.type_lower.empty()) {
        if (comp.require_no_ns) dst.push_back('|');
        append_escaped_css_ident(dst, comp.type_lower);
    } else if (comp.has_universal && (!has_other || comp.require_no_ns)) {
        if (comp.require_no_ns) dst.push_back('|');
        dst.push_back('*');
    } else if (comp.has_universal && has_other) {
        /* Explicit universal qualifier followed by id/class/attr/pseudo: omit '*' per CSSOM or emit if standalone */
    }
    for (const std::string& id : comp.ids) {
        dst.push_back('#');
        append_escaped_css_ident(dst, id);
    }
    for (const std::string& cls : comp.classes) {
        dst.push_back('.');
        append_escaped_css_ident(dst, cls);
    }
    for (const std::string& pfx : comp.class_prefixes) {
        dst.push_back('.');
        append_escaped_css_ident(dst, pfx);
        dst.push_back('*');
    }
    for (const AttrMatcher& am : comp.attrs) {
        dst.push_back('[');
        if (am.allow_any_ns) dst.append("*|");
        append_escaped_css_ident(dst, !am.name_raw.empty() ? am.name_raw : am.name_lower);
        if (am.op != AttrOp::Exists) {
            switch (am.op) {
                case AttrOp::Equals: dst.push_back('='); break;
                case AttrOp::Includes: dst.append("~="); break;
                case AttrOp::DashMatch: dst.append("|="); break;
                case AttrOp::Prefix: dst.append("^="); break;
                case AttrOp::Suffix: dst.append("$="); break;
                case AttrOp::Substring: dst.append("*="); break;
                default: break;
            }
            dst.push_back('"');
            for (const char ch : am.value) {
                if (ch == '"' || ch == '\\') dst.push_back('\\');
                dst.push_back(ch);
            }
            dst.push_back('"');
            if (am.case_mode == AttrCaseMode::AsciiInsensitive) dst.append(" i");
            else if (am.case_mode == AttrCaseMode::CaseSensitive) dst.append(" s");
        }
        dst.push_back(']');
    }
    auto serialize_sub_list = [&](const std::vector<ComplexSelector>& subs) {
        for (size_t i = 0U; i < subs.size(); ++i) {
            if (i > 0U) dst.append(", ");
            serialize_complex_selector(subs[i], dst);
        }
    };
    auto emit_pseudo = [&](const PseudoMatcher& pm) {
        switch (pm.kind) {
            case PseudoKind::Root: dst.append(":root"); break;
            case PseudoKind::Empty: dst.append(":empty"); break;
            case PseudoKind::FirstChild: dst.append(":first-child"); break;
            case PseudoKind::LastChild: dst.append(":last-child"); break;
            case PseudoKind::OnlyChild: dst.append(":only-child"); break;
            case PseudoKind::FirstOfType: dst.append(":first-of-type"); break;
            case PseudoKind::LastOfType: dst.append(":last-of-type"); break;
            case PseudoKind::OnlyOfType: dst.append(":only-of-type"); break;
            case PseudoKind::NthChild:
                dst.append(":nth-child(");
                serialize_nth_formula(dst, pm.nth_a, pm.nth_b);
                if (!pm.of_selectors.empty()) {
                    dst.append(" of ");
                    serialize_sub_list(pm.of_selectors);
                }
                dst.push_back(')');
                break;
            case PseudoKind::NthLastChild:
                dst.append(":nth-last-child(");
                serialize_nth_formula(dst, pm.nth_a, pm.nth_b);
                if (!pm.of_selectors.empty()) {
                    dst.append(" of ");
                    serialize_sub_list(pm.of_selectors);
                }
                dst.push_back(')');
                break;
            case PseudoKind::NthOfType:
                dst.append(":nth-of-type(");
                serialize_nth_formula(dst, pm.nth_a, pm.nth_b);
                dst.push_back(')');
                break;
            case PseudoKind::NthLastOfType:
                dst.append(":nth-last-of-type(");
                serialize_nth_formula(dst, pm.nth_a, pm.nth_b);
                dst.push_back(')');
                break;
            case PseudoKind::Hover: dst.append(":hover"); break;
            case PseudoKind::Focus: dst.append(":focus"); break;
            case PseudoKind::Active: dst.append(":active"); break;
            case PseudoKind::FocusVisible: dst.append(":focus-visible"); break;
            case PseudoKind::FocusWithin: dst.append(":focus-within"); break;
            case PseudoKind::Checked: dst.append(":checked"); break;
            case PseudoKind::Link: dst.append(":link"); break;
            case PseudoKind::Visited: dst.append(":visited"); break;
            case PseudoKind::AnyLink: dst.append(":any-link"); break;
            case PseudoKind::Enabled: dst.append(":enabled"); break;
            case PseudoKind::Disabled: dst.append(":disabled"); break;
            case PseudoKind::ReadOnly: dst.append(":read-only"); break;
            case PseudoKind::ReadWrite: dst.append(":read-write"); break;
            case PseudoKind::Required: dst.append(":required"); break;
            case PseudoKind::Optional: dst.append(":optional"); break;
            case PseudoKind::Valid: dst.append(":valid"); break;
            case PseudoKind::Invalid: dst.append(":invalid"); break;
            case PseudoKind::UserValid: dst.append(":user-valid"); break;
            case PseudoKind::UserInvalid: dst.append(":user-invalid"); break;
            case PseudoKind::Target: dst.append(":target"); break;
            case PseudoKind::Open: dst.append(":open"); break;
            case PseudoKind::Modal: dst.append(":modal"); break;
            case PseudoKind::Fullscreen: dst.append(":fullscreen"); break;
            case PseudoKind::PopoverOpen: dst.append(":popover-open"); break;
            case PseudoKind::Scope: dst.append(":scope"); break;
            case PseudoKind::Nesting: dst.push_back('&'); break;
            case PseudoKind::PlaceholderShown: dst.append(":placeholder-shown"); break;
            case PseudoKind::Defined: dst.append(":defined"); break;
            case PseudoKind::MediaPlaying: dst.append(":playing"); break;
            case PseudoKind::MediaPaused: dst.append(":paused"); break;
            case PseudoKind::MediaSeeking: dst.append(":seeking"); break;
            case PseudoKind::MediaBuffering: dst.append(":buffering"); break;
            case PseudoKind::MediaStalled: dst.append(":stalled"); break;
            case PseudoKind::MediaMuted: dst.append(":muted"); break;
            case PseudoKind::MediaVolumeLocked: dst.append(":volume-locked"); break;
            case PseudoKind::Heading: {
                constexpr uint16_t kAllHeadingLevelsMask = 0x7EU;
                if (pm.heading_levels.empty() && pm.heading_levels_mask == kAllHeadingLevelsMask) {
                    dst.append(":heading");
                } else {
                    dst.append(":heading(");
                    for (size_t hi = 0U; hi < pm.heading_levels.size(); ++hi) {
                        if (hi > 0U) dst.append(", ");
                        dst.append(std::to_string(pm.heading_levels[hi]));
                    }
                    dst.push_back(')');
                }
                break;
            }
            case PseudoKind::Lang:
                dst.append(":lang("); dst.append(pm.arg_text); dst.push_back(')'); break;
            case PseudoKind::Dir:
                dst.append(":dir("); dst.append(pm.arg_text); dst.push_back(')'); break;
            case PseudoKind::InRange: dst.append(":in-range"); break;
            case PseudoKind::OutOfRange: dst.append(":out-of-range"); break;
            case PseudoKind::Indeterminate: dst.append(":indeterminate"); break;
            case PseudoKind::Default: dst.append(":default"); break;
            case PseudoKind::CustomState:
                dst.append(":state("); dst.append(pm.arg_text); dst.push_back(')'); break;
            case PseudoKind::Not:
                dst.append(":not("); serialize_sub_list(pm.sub_selectors); dst.push_back(')'); break;
            case PseudoKind::Is:
                dst.append(":is(");
                if (!pm.raw_forgiving_arg.empty()) dst.append(pm.raw_forgiving_arg);
                else serialize_sub_list(pm.sub_selectors);
                dst.push_back(')');
                break;
            case PseudoKind::Where:
                dst.append(":where(");
                if (!pm.raw_forgiving_arg.empty()) dst.append(pm.raw_forgiving_arg);
                else serialize_sub_list(pm.sub_selectors);
                dst.push_back(')');
                break;
            case PseudoKind::Has:
                dst.append(":has("); serialize_sub_list(pm.sub_selectors); dst.push_back(')'); break;
            case PseudoKind::Host: dst.append(":host"); break;
            case PseudoKind::HostFn:
                dst.append(":host("); serialize_sub_list(pm.sub_selectors); dst.push_back(')'); break;
            case PseudoKind::HostContext:
                dst.append(":host-context("); serialize_sub_list(pm.sub_selectors); dst.push_back(')'); break;
            case PseudoKind::SlottedArg:
                dst.append("::slotted("); serialize_sub_list(pm.sub_selectors); dst.push_back(')'); break;
            case PseudoKind::HasSlotted:
                if (pm.sub_selectors.empty()) {
                    dst.append(":has-slotted");
                } else {
                    dst.append(":has-slotted("); serialize_sub_list(pm.sub_selectors); dst.push_back(')');
                }
                break;
        }
    };
    const bool split_part =
        (comp.pseudo_element == PseudoElementKind::Part ||
         comp.pseudo_element == PseudoElementKind::FileSelectorButton ||
         comp.pseudo_element == PseudoElementKind::ScrollButton ||
         comp.pseudo_element == PseudoElementKind::WebkitUnknown);
    const size_t split_idx = split_part ? std::min(comp.part_pseudo_split, comp.pseudos.size())
                                        : comp.pseudos.size();
    for (size_t pi = 0U; pi < split_idx; ++pi) {
        emit_pseudo(comp.pseudos[pi]);
    }
    auto emit_pseudo_el = [&](PseudoElementKind pek) {
        switch (pek) {
            case PseudoElementKind::Before: dst.append("::before"); break;
            case PseudoElementKind::After: dst.append("::after"); break;
            case PseudoElementKind::FirstLine: dst.append("::first-line"); break;
            case PseudoElementKind::FirstLetter: dst.append("::first-letter"); break;
            case PseudoElementKind::Placeholder: dst.append("::placeholder"); break;
            case PseudoElementKind::Marker: dst.append("::marker"); break;
            case PseudoElementKind::BeforeMarker: dst.append("::before::marker"); break;
            case PseudoElementKind::AfterMarker: dst.append("::after::marker"); break;
            case PseudoElementKind::Selection: dst.append("::selection"); break;
            case PseudoElementKind::Backdrop: dst.append("::backdrop"); break;
            case PseudoElementKind::FileSelectorButton: dst.append("::file-selector-button"); break;
            case PseudoElementKind::DetailsContent: dst.append("::details-content"); break;
            case PseudoElementKind::Part:
                dst.append("::part(");
                for (size_t pi = 0U; pi < comp.part_names.size(); ++pi) {
                    if (pi > 0U) dst.push_back(' ');
                    dst.append(comp.part_names[pi]);
                }
                dst.push_back(')');
                break;
            case PseudoElementKind::ScrollButton:
                dst.append("::scroll-button(");
                dst.append(comp.webkit_pseudo_raw.empty() ? "*" : comp.webkit_pseudo_raw);
                dst.push_back(')');
                break;
            case PseudoElementKind::WebkitUnknown:
                dst.append("::");
                if (comp.webkit_pseudo_raw.find(':') != std::string::npos ||
                    comp.webkit_pseudo_raw.find('(') != std::string::npos) {
                    dst.append(comp.webkit_pseudo_raw);
                } else {
                    append_escaped_css_ident(dst, comp.webkit_pseudo_raw);
                }
                break;
            default: break;
        }
    };
    emit_pseudo_el(comp.pseudo_element);
    for (size_t pi = split_idx; pi < comp.pseudos.size(); ++pi) {
        emit_pseudo(comp.pseudos[pi]);
    }
    if (comp.pseudo_element == PseudoElementKind::Part &&
        comp.part_sub_pseudo != PseudoElementKind::None) {
        emit_pseudo_el(comp.part_sub_pseudo);
    }
}

void serialize_complex_selector(const gravity::css_internal::ComplexSelector& sel,
                                std::string& dst) {
    using namespace gravity::css_internal;
    /* parts are stored right-to-left: parts.back() is leftmost */
    if (sel.has_leading_combinator) {
        if (sel.leading_combinator == Combinator::Child) dst.append("> ");
        else if (sel.leading_combinator == Combinator::NextSibling) dst.append("+ ");
        else if (sel.leading_combinator == Combinator::SubsequentSibling) dst.append("~ ");
    }
    for (size_t i = sel.parts.size(); i > 0U; --i) {
        const size_t idx = i - 1U;
        serialize_compound(sel.parts[idx].compound, dst);
        if (idx > 0U) {
            switch (sel.parts[idx - 1U].combinator) {
                case Combinator::Descendant: dst.push_back(' '); break;
                case Combinator::Child: dst.append(" > "); break;
                case Combinator::NextSibling: dst.append(" + "); break;
                case Combinator::SubsequentSibling: dst.append(" ~ "); break;
                default: break;
            }
        }
    }
}

} /* namespace */

GravityStatus gravity_css_canonicalize_selector_ex(const char* selector_text,
                                                   size_t len,
                                                   bool allow_relative,
                                                   char* out_buf,
                                                   size_t out_cap,
                                                   size_t* out_len) {
    if (out_len != nullptr) *out_len = 0U;
    if ((selector_text == nullptr && len > 0U) || out_buf == nullptr || out_cap == 0U) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    std::vector<gravity::css_internal::Token> tokens;
    gravity::css_internal::tokenize_css(
        std::string_view(selector_text != nullptr ? selector_text : "", len), tokens);
    std::vector<gravity::css_internal::ComplexSelector> sels;
    if (!gravity::css_internal::parse_selector_list_from_tokens(
            tokens, GRAVITY_DEFAULT_CSS_MAX_SELECTOR_DEPTH, sels, allow_relative) ||
        sels.empty()) {
        return GRAVITY_ERR_SYNTAX;
    }
    std::string ser;
    for (size_t i = 0U; i < sels.size(); ++i) {
        if (i > 0U) ser.append(", ");
        serialize_complex_selector(sels[i], ser);
    }
    if (out_len != nullptr) *out_len = ser.size();
    const size_t n = std::min(ser.size(), out_cap - 1U);
    std::memcpy(out_buf, ser.data(), n);
    out_buf[n] = '\0';
    return (ser.size() >= out_cap) ? GRAVITY_ERR_OVERFLOW : GRAVITY_OK;
}

GravityStatus gravity_css_canonicalize_selector(const char* selector_text,
                                                size_t len,
                                                char* out_buf,
                                                size_t out_cap,
                                                size_t* out_len) {
    return gravity_css_canonicalize_selector_ex(
        selector_text, len, false, out_buf, out_cap, out_len);
}

void gravity_css_selector_destroy(GravityCssSelectorList* selector) {
    if (selector == nullptr) return;
    const GravityAllocator* alloc = selector->allocator;
    selector->~GravityCssSelectorList();
    gravity_free_aligned(alloc, selector, sizeof(GravityCssSelectorList), alignof(GravityCssSelectorList));
}

GravityCssSpecificity gravity_css_selector_specificity(const GravityCssSelectorList* selector) {
    return selector != nullptr ? selector->max_specificity : GravityCssSpecificity{};
}

bool gravity_css_selector_matches_with_states(const GravityCssSelectorList* selector,
                                              const GravityDocument* doc,
                                              GravityNodeId element,
                                              GravityNodeId scope_root,
                                              const GravityNodeInteractionState* states,
                                              size_t state_count) {
    if (selector == nullptr || doc == nullptr || element == GRAVITY_NODE_INVALID) {
        return false;
    }
    const GravityNodeId tr = gravity_dom_tree_root(doc, element);
    const GravityNodeId shadow_root =
        (tr != GRAVITY_NODE_INVALID && gravity_dom_node_kind(doc, tr) == GRAVITY_NODE_SHADOW_ROOT)
            ? tr
            : GRAVITY_NODE_INVALID;
    const GravityNodeId effective_scope =
        (scope_root != GRAVITY_NODE_INVALID) ? scope_root : shadow_root;
    const uint64_t bloom = gravity::css_internal::compute_ancestor_bloom(doc, element);
    for (const auto& s : selector->selectors) {
        if (gravity::css_internal::selector_matches_element_with_state(
                s, doc, element, bloom, gravity::css_internal::PseudoElementKind::None, states,
                state_count, {}, effective_scope, shadow_root)) {
            return true;
        }
    }
    return false;
}

bool gravity_css_selector_matches_scoped(const GravityCssSelectorList* selector,
                                         const GravityDocument* doc,
                                         GravityNodeId element,
                                         GravityNodeId scope_root) {
    return gravity_css_selector_matches_with_states(
        selector, doc, element, scope_root, nullptr, 0U);
}

bool gravity_css_selector_matches(const GravityCssSelectorList* selector,
                                  const GravityDocument* doc,
                                  GravityNodeId element) {
    return gravity_css_selector_matches_scoped(selector, doc, element, GRAVITY_NODE_INVALID);
}

GravityNodeId gravity_css_query_selector(const GravityCssSelectorList* selector,
                                         const GravityDocument* doc,
                                         GravityNodeId root) {
    if (selector == nullptr || doc == nullptr) return GRAVITY_NODE_INVALID;
    const GravityNodeId start = (root == GRAVITY_NODE_INVALID) ? gravity_document_root(doc) : root;
    std::vector<GravityNodeId> found;
    gravity::css_internal::collect_query_all(selector, doc, start, found, true);
    return found.empty() ? GRAVITY_NODE_INVALID : found.front();
}

GravityStatus gravity_css_query_selector_all(const GravityCssSelectorList* selector,
                                             const GravityDocument* doc,
                                             GravityNodeId root,
                                             const GravityAllocator* allocator,
                                             GravityNodeId** out_nodes,
                                             size_t* out_count) {
    if (selector == nullptr || doc == nullptr || out_nodes == nullptr || out_count == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    *out_nodes = nullptr;
    *out_count = 0U;
    const GravityNodeId start = (root == GRAVITY_NODE_INVALID) ? gravity_document_root(doc) : root;
    std::vector<GravityNodeId> found;
    gravity::css_internal::collect_query_all(selector, doc, start, found, false);
    if (found.empty()) return GRAVITY_OK;

    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, found.size() * sizeof(GravityNodeId), alignof(GravityNodeId));
    if (mem == nullptr) return GRAVITY_ERR_OOM;
    auto* arr = static_cast<GravityNodeId*>(mem);
    for (size_t i = 0U; i < found.size(); ++i) arr[i] = found[i];
    *out_nodes = arr;
    *out_count = found.size();
    return GRAVITY_OK;
}

void gravity_css_node_list_free(const GravityAllocator* allocator, GravityNodeId* nodes) {
    if (nodes == nullptr) return;
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    gravity_free_aligned(alloc, nodes, 0U, alignof(GravityNodeId));
}

void gravity_css_selectors_set_live_control_value(const GravityDocument* doc,
                                                  GravityNodeId node,
                                                  const char* value_utf8,
                                                  size_t value_len) {
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return;
    std::lock_guard<std::mutex> lk(gravity::css_internal::live_control_value_mutex());
    auto& tbl = gravity::css_internal::live_control_values();
    if (tbl.size() >= gravity::css_internal::kMaxLiveControlValueEntries &&
        tbl.find(gravity::css_internal::LiveControlValueKey{doc, node}) == tbl.end()) {
        tbl.clear();
    }
    tbl[gravity::css_internal::LiveControlValueKey{doc, node}] =
        (value_utf8 != nullptr && value_len > 0U) ? std::string(value_utf8, value_len) : std::string{};
}

void gravity_css_selectors_reset_doc_live_values(const GravityDocument* doc) {
    if (doc == nullptr) return;
    std::lock_guard<std::mutex> lk(gravity::css_internal::live_control_value_mutex());
    auto& tbl = gravity::css_internal::live_control_values();
    for (auto it = tbl.begin(); it != tbl.end();) {
        if (it->first.doc == doc) it = tbl.erase(it);
        else ++it;
    }
}

} /* extern "C" */
