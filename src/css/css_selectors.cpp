#include "css_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <cstdlib>
#include <new>

namespace gravity::css_internal {
namespace {

constexpr uint64_t kFnvOffset = 14695981039346656037ULL;
constexpr uint64_t kFnvPrime = 1099511628211ULL;
constexpr uint64_t kBloomBits = 64ULL;
constexpr uint64_t kBloomShift2 = 31U;
constexpr uint64_t kSpecShiftA = 32U;
constexpr uint64_t kSpecShiftB = 16U;

GravityStrSpan to_span(std::string_view sv) noexcept {
    return GravityStrSpan{sv.data(), sv.size()};
}

std::string_view from_span(GravityStrSpan s) noexcept {
    return s.data != nullptr ? std::string_view{s.data, s.length} : std::string_view{};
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

bool match_string_attr(std::string_view attr_val, const AttrMatcher& m) {
    std::string a = m.case_insensitive ? ascii_lower(attr_val) : std::string(attr_val);
    std::string b = m.case_insensitive ? ascii_lower(m.value) : m.value;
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
    const size_t n_pos = expr.find('n');
    if (n_pos == std::string::npos) {
        char* endptr = nullptr;
        const long b = std::strtol(expr.c_str(), &endptr, GRAVITY_RADIX_DECIMAL);
        if (endptr == expr.c_str() || *endptr != '\0') return false;
        out_a = 0;
        out_b = static_cast<int32_t>(b);
        return true;
    }
    const std::string a_part = trim_ascii_ws(std::string_view(expr).substr(0U, n_pos));
    if (a_part.empty() || a_part == "+") {
        out_a = 1;
    } else if (a_part == "-") {
        out_a = -1;
    } else {
        char* endptr = nullptr;
        const long a = std::strtol(a_part.c_str(), &endptr, GRAVITY_RADIX_DECIMAL);
        if (endptr == a_part.c_str() || *endptr != '\0') return false;
        out_a = static_cast<int32_t>(a);
    }

    const std::string rest = trim_ascii_ws(std::string_view(expr).substr(n_pos + 1U));
    if (rest.empty()) {
        out_b = 0;
        return true;
    }
    std::string compact;
    for (const char ch : rest) {
        if (ch != ' ' && ch != '\t') compact.push_back(ch);
    }
    char* endptr = nullptr;
    const long b = std::strtol(compact.c_str(), &endptr, GRAVITY_RADIX_DECIMAL);
    if (endptr == compact.c_str() || *endptr != '\0') return false;
    out_b = static_cast<int32_t>(b);
    return true;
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
    spec.b = static_cast<uint16_t>(c.classes.size() + c.attrs.size());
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
        if (p.kind == PseudoKind::Is || p.kind == PseudoKind::Not || p.kind == PseudoKind::Has) {
            GravityCssSpecificity best{};
            for (const ComplexSelector& sub : p.sub_selectors) {
                best = max_spec(best, sub.specificity);
            }
            spec.a = static_cast<uint16_t>(spec.a + best.a);
            spec.b = static_cast<uint16_t>(spec.b + best.b);
            spec.c = static_cast<uint16_t>(spec.c + best.c);
        } else {
            spec.b = static_cast<uint16_t>(spec.b + 1U);
        }
    }
    return spec;
}

void finalize_complex_selector(ComplexSelector& sel) {
    /* Stored left-to-right during parse; reverse to right-to-left for matching */
    std::reverse(sel.parts.begin(), sel.parts.end());
    for (size_t i = 0U; i + 1U < sel.parts.size(); ++i) {
        sel.parts[i].combinator = sel.parts[i + 1U].combinator;
    }
    if (!sel.parts.empty()) {
        sel.parts.back().combinator = Combinator::None;
        sel.pseudo_element = sel.parts[0].compound.pseudo_element;
    }

    GravityCssSpecificity total{};
    uint64_t bloom = 0ULL;
    bool in_ancestor_chain = false;
    for (size_t i = 0U; i < sel.parts.size(); ++i) {
        const GravityCssSpecificity cs = compute_compound_specificity(sel.parts[i].compound);
        total.a = static_cast<uint16_t>(total.a + cs.a);
        total.b = static_cast<uint16_t>(total.b + cs.b);
        total.c = static_cast<uint16_t>(total.c + cs.c);

        if (in_ancestor_chain) {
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
        if (sel.parts[i].combinator == Combinator::Descendant ||
            sel.parts[i].combinator == Combinator::Child) {
            in_ancestor_chain = true;
        }
    }
    sel.specificity = total;
    sel.required_ancestor_bloom_mask = bloom;
}

bool parse_complex_list(const std::vector<Token>& tokens,
                        size_t& pos,
                        size_t end,
                        size_t depth,
                        size_t max_depth,
                        std::vector<ComplexSelector>& out);

bool parse_compound(const std::vector<Token>& tokens,
                    size_t& pos,
                    size_t end,
                    size_t depth,
                    size_t max_depth,
                    CompoundSelector& out,
                    bool& matched_any) {
    matched_any = false;
    if (pos >= end) return true;

    /* Optional type or '*' selector at start */
    if (tokens[pos].kind == TokenKind::Ident) {
        out.type_lower = ascii_lower(tokens[pos].text);
        ++pos;
        matched_any = true;
    } else if (tokens[pos].kind == TokenKind::Delim && tokens[pos].delim == '*') {
        out.has_universal = true;
        ++pos;
        matched_any = true;
    }

    while (pos < end) {
        const Token& t = tokens[pos];
        if (t.kind == TokenKind::Hash) {
            out.ids.push_back(t.text);
            ++pos;
            matched_any = true;
        } else if (t.kind == TokenKind::Delim && t.delim == '.') {
            if (pos + 1U >= end || tokens[pos + 1U].kind != TokenKind::Ident) {
                return false;
            }
            out.classes.push_back(tokens[pos + 1U].text);
            pos += 2U;
            matched_any = true;
        } else if (t.kind == TokenKind::LeftSquare) {
            ++pos;
            while (pos < end && tokens[pos].kind == TokenKind::Whitespace) ++pos;
            if (pos >= end || tokens[pos].kind != TokenKind::Ident) return false;
            AttrMatcher attr;
            attr.name_lower = ascii_lower(tokens[pos].text);
            ++pos;
            while (pos < end && tokens[pos].kind == TokenKind::Whitespace) ++pos;
            if (pos < end && tokens[pos].kind != TokenKind::RightSquare) {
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
                    if (flag == "i") attr.case_insensitive = true;
                    ++pos;
                    while (pos < end && tokens[pos].kind == TokenKind::Whitespace) ++pos;
                }
            }
            if (pos >= end || tokens[pos].kind != TokenKind::RightSquare) return false;
            ++pos;
            out.attrs.push_back(std::move(attr));
            matched_any = true;
        } else if (t.kind == TokenKind::Colon) {
            ++pos;
            if (pos < end && tokens[pos].kind == TokenKind::Colon) {
                /* Pseudo-element (::before / ::after) */
                ++pos;
                if (pos < end && tokens[pos].kind == TokenKind::Ident) {
                    const std::string pe = ascii_lower(tokens[pos].text);
                    ++pos;
                    if (pe == "before") {
                        out.pseudo_element = PseudoElementKind::Before;
                    } else if (pe == "after") {
                        out.pseudo_element = PseudoElementKind::After;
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
                else {
                    /* Unknown dynamic pseudo stays non-matching safely */
                    return false;
                }
                out.pseudos.push_back(std::move(pm));
                matched_any = true;
            } else if (pos < end && tokens[pos].kind == TokenKind::Function) {
                const std::string fn = ascii_lower(tokens[pos].text);
                ++pos;
                size_t p_depth = 1U;
                const size_t arg_start = pos;
                while (pos < end && p_depth > 0U) {
                    if (tokens[pos].kind == TokenKind::Function ||
                        tokens[pos].kind == TokenKind::LeftParen) {
                        ++p_depth;
                    } else if (tokens[pos].kind == TokenKind::RightParen) {
                        --p_depth;
                        if (p_depth == 0U) break;
                    }
                    ++pos;
                }
                if (p_depth != 0U) return false;
                const size_t arg_end = pos;
                ++pos; /* consume ')' */

                PseudoMatcher pm;
                if (fn == "nth-child" || fn == "nth-last-child") {
                    pm.kind = (fn == "nth-child") ? PseudoKind::NthChild : PseudoKind::NthLastChild;
                    std::string expr;
                    for (size_t k = arg_start; k < arg_end; ++k) {
                        expr.append(tokens[k].text);
                        if (tokens[k].kind == TokenKind::Dimension ||
                            tokens[k].kind == TokenKind::Percentage) {
                            expr.append(tokens[k].unit);
                        }
                    }
                    if (!parse_an_plus_b(expr, pm.nth_a, pm.nth_b)) return false;
                } else if (fn == "not" || fn == "is" || fn == "where" || fn == "has") {
                    if (depth + 1U > max_depth) return false;
                    if (fn == "not") pm.kind = PseudoKind::Not;
                    else if (fn == "is") pm.kind = PseudoKind::Is;
                    else if (fn == "where") pm.kind = PseudoKind::Where;
                    else pm.kind = PseudoKind::Has;

                    size_t sub_pos = arg_start;
                    if (!parse_complex_list(tokens, sub_pos, arg_end, depth + 1U, max_depth,
                                            pm.sub_selectors) ||
                        pm.sub_selectors.empty()) {
                        return false;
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
    return true;
}

bool parse_complex_list(const std::vector<Token>& tokens,
                        size_t& pos,
                        size_t end,
                        size_t depth,
                        size_t max_depth,
                        std::vector<ComplexSelector>& out) {
    while (pos < end && tokens[pos].kind != TokenKind::Eof) {
        while (pos < end && tokens[pos].kind == TokenKind::Whitespace) ++pos;
        if (pos >= end || tokens[pos].kind == TokenKind::Eof) break;

        ComplexSelector sel;
        Combinator pending_comb = Combinator::None;
        if (tokens[pos].kind == TokenKind::Delim) {
            const char d = tokens[pos].delim;
            if (d == '>' || d == '+' || d == '~') {
                /* Relative selector syntax inside :has() */
                pending_comb = (d == '>') ? Combinator::Child
                                          : (d == '+' ? Combinator::NextSibling
                                                      : Combinator::SubsequentSibling);
                ++pos;
                while (pos < end && tokens[pos].kind == TokenKind::Whitespace) ++pos;
            }
        }

        while (pos < end && tokens[pos].kind != TokenKind::Comma &&
               tokens[pos].kind != TokenKind::Eof) {
            CompoundSelector comp;
            bool matched = false;
            if (!parse_compound(tokens, pos, end, depth, max_depth, comp, matched) || !matched) {
                return false;
            }
            ComplexPart part;
            part.combinator = pending_comb;
            part.compound = std::move(comp);
            sel.parts.push_back(std::move(part));

            bool saw_ws = false;
            while (pos < end && tokens[pos].kind == TokenKind::Whitespace) {
                saw_ws = true;
                ++pos;
            }
            if (pos >= end || tokens[pos].kind == TokenKind::Comma ||
                tokens[pos].kind == TokenKind::Eof) {
                break;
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

        if (sel.parts.empty()) return false;
        finalize_complex_selector(sel);
        out.push_back(std::move(sel));
        if (pos < end && tokens[pos].kind == TokenKind::Comma) {
            ++pos;
        }
    }
    return true;
}

int32_t element_child_index(const GravityDocument* doc, GravityNodeId elem, bool from_end, bool same_type) {
    const GravityNodeId parent = gravity_dom_node_parent(doc, elem);
    if (parent == GRAVITY_NODE_INVALID) return 0;
    const GravityAtom target_tag = gravity_dom_node_local_name(doc, elem);
    int32_t count = 0;
    if (!from_end) {
        for (GravityNodeId cur = gravity_dom_node_first_child(doc, parent);
             cur != GRAVITY_NODE_INVALID;
             cur = gravity_dom_node_next_sibling(doc, cur)) {
            if (gravity_dom_node_kind(doc, cur) != GRAVITY_NODE_ELEMENT) continue;
            if (!same_type || gravity_dom_node_local_name(doc, cur) == target_tag) {
                ++count;
                if (cur == elem) return count;
            }
        }
    } else {
        for (GravityNodeId cur = gravity_dom_node_last_child(doc, parent);
             cur != GRAVITY_NODE_INVALID;
             cur = gravity_dom_node_prev_sibling(doc, cur)) {
            if (gravity_dom_node_kind(doc, cur) != GRAVITY_NODE_ELEMENT) continue;
            if (!same_type || gravity_dom_node_local_name(doc, cur) == target_tag) {
                ++count;
                if (cur == elem) return count;
            }
        }
    }
    return 0;
}

bool has_sibling_element(const GravityDocument* doc, GravityNodeId elem, bool forward, bool same_type) {
    const GravityAtom tag = gravity_dom_node_local_name(doc, elem);
    for (GravityNodeId cur = forward ? gravity_dom_node_next_sibling(doc, elem)
                                     : gravity_dom_node_prev_sibling(doc, elem);
         cur != GRAVITY_NODE_INVALID;
         cur = forward ? gravity_dom_node_next_sibling(doc, cur)
                       : gravity_dom_node_prev_sibling(doc, cur)) {
        if (gravity_dom_node_kind(doc, cur) != GRAVITY_NODE_ELEMENT) continue;
        if (!same_type || gravity_dom_node_local_name(doc, cur) == tag) return true;
    }
    return false;
}

bool has_relative_match(const ComplexSelector& rel, const GravityDocument* doc, GravityNodeId anchor) {
    /* Walk descendants of anchor to see if any matches rel and reaches anchor */
    std::vector<GravityNodeId> stack;
    for (GravityNodeId ch = gravity_dom_node_first_child(doc, anchor);
         ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_next_sibling(doc, ch)) {
        stack.push_back(ch);
    }
    while (!stack.empty()) {
        const GravityNodeId cur = stack.back();
        stack.pop_back();
        if (gravity_dom_node_kind(doc, cur) == GRAVITY_NODE_ELEMENT) {
            if (complex_selector_matches_raw(rel, doc, cur)) {
                return true;
            }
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

bool match_complex_at_state(const ComplexSelector& sel,
                            size_t part_idx,
                            const GravityDocument* doc,
                            GravityNodeId elem,
                            const GravityNodeInteractionState* states,
                            size_t state_count);

bool match_compound_state(const CompoundSelector& comp,
                          const GravityDocument* doc,
                          GravityNodeId element,
                          const GravityNodeInteractionState* states,
                          size_t state_count) {
    if (element == GRAVITY_NODE_INVALID ||
        gravity_dom_node_kind(doc, element) != GRAVITY_NODE_ELEMENT) {
        return false;
    }
    if (!comp.type_lower.empty()) {
        const std::string_view tag = from_span(gravity_dom_node_tag_name(doc, element));
        if (!gravity_str_eq_ascii_ci(to_span(tag), to_span(comp.type_lower))) {
            return false;
        }
    }
    if (!comp.ids.empty()) {
        GravityStrSpan id_span{};
        if (!gravity_dom_element_get_attr(doc, element, GRAVITY_ATOM_ATTR_ID, &id_span)) {
            return false;
        }
        const std::string_view id_val = from_span(id_span);
        for (const auto& req_id : comp.ids) {
            if (id_val != req_id) return false;
        }
    }
    if (!comp.classes.empty()) {
        GravityStrSpan cls_span{};
        if (!gravity_dom_element_get_attr(doc, element, GRAVITY_ATOM_ATTR_CLASS, &cls_span)) {
            return false;
        }
        const auto tokens = split_ws_tokens(from_span(cls_span));
        for (const auto& req_cls : comp.classes) {
            bool found = false;
            for (const std::string_view tok : tokens) {
                if (tok == req_cls) {
                    found = true;
                    break;
                }
            }
            if (!found) return false;
        }
    }
    for (const AttrMatcher& am : comp.attrs) {
        const size_t n_attrs = gravity_dom_element_attr_count(doc, element);
        bool attr_found = false;
        for (size_t i = 0U; i < n_attrs; ++i) {
            GravityAttrView av{};
            if (gravity_dom_element_attr_at(doc, element, i, &av) &&
                gravity_str_eq_ascii_ci(av.name_str, to_span(am.name_lower))) {
                attr_found = match_string_attr(from_span(av.value), am);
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
                if (!match_nth(element_child_index(doc, element, false, false), pm.nth_a, pm.nth_b)) {
                    return false;
                }
                break;
            case PseudoKind::NthLastChild:
                if (!match_nth(element_child_index(doc, element, true, false), pm.nth_a, pm.nth_b)) {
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
                if ((lookup_interaction_bits(element, states, state_count) &
                     GRAVITY_STATE_FOCUS) == 0U) {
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
                     GRAVITY_STATE_FOCUS_VISIBLE) == 0U) {
                    return false;
                }
                break;
            case PseudoKind::Checked: {
                const bool runtime_checked =
                    (lookup_interaction_bits(element, states, state_count) &
                     GRAVITY_STATE_CHECKED) != 0U;
                bool attr_checked = false;
                if (!runtime_checked) {
                    const size_t n_attrs = gravity_dom_element_attr_count(doc, element);
                    for (size_t ai = 0U; ai < n_attrs; ++ai) {
                        GravityAttrView av{};
                        if (gravity_dom_element_attr_at(doc, element, ai, &av) &&
                            gravity_str_eq_ascii_ci(av.name_str, to_span("checked"))) {
                            attr_checked = true;
                            break;
                        }
                    }
                }
                if (!runtime_checked && !attr_checked) return false;
                break;
            }
            case PseudoKind::Not:
                for (const ComplexSelector& sub : pm.sub_selectors) {
                    if (!sub.parts.empty() &&
                        match_complex_at_state(sub, 0U, doc, element, states, state_count)) {
                        return false;
                    }
                }
                break;
            case PseudoKind::Is:
            case PseudoKind::Where: {
                bool any = false;
                for (const ComplexSelector& sub : pm.sub_selectors) {
                    if (!sub.parts.empty() &&
                        match_complex_at_state(sub, 0U, doc, element, states, state_count)) {
                        any = true;
                        break;
                    }
                }
                if (!any) return false;
                break;
            }
            case PseudoKind::Has: {
                bool any = false;
                for (const ComplexSelector& sub : pm.sub_selectors) {
                    if (has_relative_match(sub, doc, element)) {
                        any = true;
                        break;
                    }
                }
                if (!any) return false;
                break;
            }
        }
    }
    return true;
}

bool match_complex_at_state(const ComplexSelector& sel,
                            size_t part_idx,
                            const GravityDocument* doc,
                            GravityNodeId elem,
                            const GravityNodeInteractionState* states,
                            size_t state_count) {
    if (!match_compound_state(sel.parts[part_idx].compound, doc, elem, states, state_count)) {
        return false;
    }
    if (part_idx + 1U >= sel.parts.size()) {
        return true;
    }
    const Combinator comb = sel.parts[part_idx].combinator;
    switch (comb) {
        case Combinator::None:
            return true;
        case Combinator::Child: {
            const GravityNodeId p = gravity_dom_node_parent(doc, elem);
            return p != GRAVITY_NODE_INVALID &&
                   match_complex_at_state(sel, part_idx + 1U, doc, p, states, state_count);
        }
        case Combinator::Descendant: {
            for (GravityNodeId p = gravity_dom_node_parent(doc, elem);
                 p != GRAVITY_NODE_INVALID;
                 p = gravity_dom_node_parent(doc, p)) {
                if (match_complex_at_state(sel, part_idx + 1U, doc, p, states, state_count)) {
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
                    return match_complex_at_state(sel, part_idx + 1U, doc, s, states, state_count);
                }
            }
            return false;
        }
        case Combinator::SubsequentSibling: {
            for (GravityNodeId s = gravity_dom_node_prev_sibling(doc, elem);
                 s != GRAVITY_NODE_INVALID;
                 s = gravity_dom_node_prev_sibling(doc, s)) {
                if (gravity_dom_node_kind(doc, s) == GRAVITY_NODE_ELEMENT &&
                    match_complex_at_state(sel, part_idx + 1U, doc, s, states, state_count)) {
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
    if (gravity_dom_node_kind(doc, cur) == GRAVITY_NODE_ELEMENT &&
        gravity_css_selector_matches(sel, doc, cur)) {
        out.push_back(cur);
        if (stop_first) return;
    }
    for (GravityNodeId ch = gravity_dom_node_first_child(doc, cur);
         ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_next_sibling(doc, ch)) {
        collect_query_all(sel, doc, ch, out, stop_first);
        if (stop_first && !out.empty()) return;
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
                                     std::vector<ComplexSelector>& out_selectors) {
    out_selectors.clear();
    size_t pos = 0U;
    return parse_complex_list(tokens, pos, tokens.size(), 0U, max_depth, out_selectors);
}

bool complex_selector_matches_raw(const ComplexSelector& sel,
                                  const GravityDocument* doc,
                                  GravityNodeId element) {
    if (sel.parts.empty()) return false;
    return match_complex_at_state(sel, 0U, doc, element, nullptr, 0U);
}

bool selector_matches_element_with_state(const ComplexSelector& sel,
                                         const GravityDocument* doc,
                                         GravityNodeId element,
                                         uint64_t ancestor_bloom,
                                         PseudoElementKind target_pseudo,
                                         const GravityNodeInteractionState* states,
                                         size_t state_count) {
    if (sel.pseudo_element != target_pseudo) return false;
    if ((ancestor_bloom & sel.required_ancestor_bloom_mask) != sel.required_ancestor_bloom_mask) {
        return false;
    }
    if (sel.parts.empty()) return false;
    return match_complex_at_state(sel, 0U, doc, element, states, state_count);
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

void gravity_css_selector_destroy(GravityCssSelectorList* selector) {
    if (selector == nullptr) return;
    const GravityAllocator* alloc = selector->allocator;
    selector->~GravityCssSelectorList();
    gravity_free_aligned(alloc, selector, sizeof(GravityCssSelectorList), alignof(GravityCssSelectorList));
}

GravityCssSpecificity gravity_css_selector_specificity(const GravityCssSelectorList* selector) {
    return selector != nullptr ? selector->max_specificity : GravityCssSpecificity{};
}

bool gravity_css_selector_matches(const GravityCssSelectorList* selector,
                                  const GravityDocument* doc,
                                  GravityNodeId element) {
    if (selector == nullptr || doc == nullptr || element == GRAVITY_NODE_INVALID) {
        return false;
    }
    const uint64_t bloom = gravity::css_internal::compute_ancestor_bloom(doc, element);
    for (const auto& s : selector->selectors) {
        if (gravity::css_internal::selector_matches_element(s, doc, element, bloom)) {
            return true;
        }
    }
    return false;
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

} /* extern "C" */
