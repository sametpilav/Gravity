#include "tree_state.hpp"

#include <algorithm>
#include <cstring>

namespace gravity::html_internal {

namespace {

bool is_scope_boundary(GravityNamespace ns, GravityAtom atom, ScopeKind kind) noexcept {
    if (kind == ScopeKind::Table) {
        return ns == GRAVITY_NS_HTML &&
               (atom == GRAVITY_ATOM_HTML || atom == GRAVITY_ATOM_TABLE || atom == GRAVITY_ATOM_TEMPLATE);
    }
    if (kind == ScopeKind::Select) {
        return !(ns == GRAVITY_NS_HTML &&
                 (atom == GRAVITY_ATOM_OPTGROUP || atom == GRAVITY_ATOM_OPTION));
    }
    if (ns == GRAVITY_NS_HTML) {
        switch (atom) {
            case GRAVITY_ATOM_APPLET:
            case GRAVITY_ATOM_CAPTION:
            case GRAVITY_ATOM_HTML:
            case GRAVITY_ATOM_TABLE:
            case GRAVITY_ATOM_TD:
            case GRAVITY_ATOM_TH:
            case GRAVITY_ATOM_MARQUEE:
            case GRAVITY_ATOM_OBJECT:
            case GRAVITY_ATOM_SELECT:
            case GRAVITY_ATOM_TEMPLATE:
                return true;
            default:
                break;
        }
        if (kind == ScopeKind::ListItem && (atom == GRAVITY_ATOM_OL || atom == GRAVITY_ATOM_UL)) {
            return true;
        }
        if (kind == ScopeKind::Button && atom == GRAVITY_ATOM_BUTTON) {
            return true;
        }
    } else if (ns == GRAVITY_NS_MATHML) {
        return atom == GRAVITY_ATOM_MI || atom == GRAVITY_ATOM_MO ||
               atom == GRAVITY_ATOM_MN || atom == GRAVITY_ATOM_MS ||
               atom == GRAVITY_ATOM_MTEXT || atom == GRAVITY_ATOM_ANNOTATION_XML;
    } else if (ns == GRAVITY_NS_SVG) {
        return atom == GRAVITY_ATOM_FOREIGN_OBJECT || atom == GRAVITY_ATOM_DESC ||
               atom == GRAVITY_ATOM_TITLE;
    }
    return false;
}

bool is_foster_table_container(const GravityDocument* doc, GravityNodeId node) noexcept {
    if (gravity_dom_node_namespace(doc, node) != GRAVITY_NS_HTML) {
        return false;
    }
    const GravityAtom a = gravity_dom_node_local_name(doc, node);
    return a == GRAVITY_ATOM_TABLE || a == GRAVITY_ATOM_TBODY ||
           a == GRAVITY_ATOM_TFOOT || a == GRAVITY_ATOM_THEAD || a == GRAVITY_ATOM_TR;
}

struct InsertionTarget {
    GravityNodeId parent = GRAVITY_NODE_INVALID;
    GravityNodeId before_child = GRAVITY_NODE_INVALID;
};

InsertionTarget appropriate_place_for_inserting(const TreeBuilder* tb,
                                                GravityNodeId override_target = GRAVITY_NODE_INVALID) noexcept {
    const GravityNodeId target =
        override_target != GRAVITY_NODE_INVALID ? override_target : tb->current_node();
    if (target == GRAVITY_NODE_INVALID) {
        return InsertionTarget{gravity_document_root(tb->doc), GRAVITY_NODE_INVALID};
    }

    if (tb->foster_parenting && is_foster_table_container(tb->doc, target)) {
        size_t last_template_idx = SIZE_MAX;
        size_t last_table_idx = SIZE_MAX;
        for (size_t i = tb->open_elements.size(); i > 0U; --i) {
            const size_t idx = i - 1U;
            const GravityNodeId n = tb->open_elements[idx];
            if (gravity_dom_node_namespace(tb->doc, n) == GRAVITY_NS_HTML) {
                const GravityAtom a = gravity_dom_node_local_name(tb->doc, n);
                if (last_template_idx == SIZE_MAX && a == GRAVITY_ATOM_TEMPLATE) {
                    last_template_idx = idx;
                }
                if (last_table_idx == SIZE_MAX && a == GRAVITY_ATOM_TABLE) {
                    last_table_idx = idx;
                }
            }
        }
        if (last_template_idx != SIZE_MAX &&
            (last_table_idx == SIZE_MAX || last_template_idx > last_table_idx)) {
            const GravityNodeId tpl = tb->open_elements[last_template_idx];
            const GravityNodeId frag = gravity_dom_template_content(tb->doc, tpl);
            return InsertionTarget{frag != GRAVITY_NODE_INVALID ? frag : tpl, GRAVITY_NODE_INVALID};
        }
        if (last_table_idx == SIZE_MAX) {
            return InsertionTarget{tb->open_elements.front(), GRAVITY_NODE_INVALID};
        }
        const GravityNodeId table_node = tb->open_elements[last_table_idx];
        const GravityNodeId table_parent = gravity_dom_node_parent(tb->doc, table_node);
        if (table_parent != GRAVITY_NODE_INVALID) {
            return InsertionTarget{table_parent, table_node};
        }
        if (last_table_idx > 0U) {
            return InsertionTarget{tb->open_elements[last_table_idx - 1U], GRAVITY_NODE_INVALID};
        }
    }

    if (gravity_dom_node_namespace(tb->doc, target) == GRAVITY_NS_HTML &&
        gravity_dom_node_local_name(tb->doc, target) == GRAVITY_ATOM_TEMPLATE) {
        const GravityNodeId frag = gravity_dom_template_content(tb->doc, target);
        if (frag != GRAVITY_NODE_INVALID) {
            return InsertionTarget{frag, GRAVITY_NODE_INVALID};
        }
    }
    return InsertionTarget{target, GRAVITY_NODE_INVALID};
}

void insert_node_at_location(TreeBuilder* tb, const InsertionTarget& loc, GravityNodeId node) noexcept {
    if (loc.before_child != GRAVITY_NODE_INVALID) {
        gravity_dom_insert_before(tb->doc, loc.parent, node, loc.before_child);
    } else {
        gravity_dom_append_child(tb->doc, loc.parent, node);
    }
}

bool attrs_equal_for_noahs_ark(const ActiveFormattingEntry& entry, const GravityHtmlToken* tok) noexcept {
    if (entry.attrs.size() != tok->attr_count) {
        return false;
    }
    for (size_t i = 0U; i < tok->attr_count; ++i) {
        const std::string_view aname(tok->attrs[i].name.data, tok->attrs[i].name.length);
        const std::string_view aval(tok->attrs[i].value.data, tok->attrs[i].value.length);
        bool found = false;
        for (const auto& [ek, ev] : entry.attrs) {
            if (ek == aname && ev == aval) {
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
    }
    return true;
}

GravityNodeId create_element_from_token(TreeBuilder* tb,
                                        const GravityHtmlToken* tok,
                                        GravityNamespace ns) {
    std::string adjusted_tag(tok->tag_name.data, tok->tag_name.length);
    if (ns == GRAVITY_NS_SVG) {
        adjusted_tag = adjust_svg_tag_name(adjusted_tag);
    }
    const GravityAtom local_atom =
        gravity_atom_intern(tb->atoms, adjusted_tag.data(), adjusted_tag.size());
    const GravityNodeId elem = gravity_dom_create_element(tb->doc, ns, local_atom);
    if (elem == GRAVITY_NODE_INVALID) {
        return GRAVITY_NODE_INVALID;
    }
    if (ns == GRAVITY_NS_HTML && local_atom == GRAVITY_ATOM_TEMPLATE) {
        const GravityNodeId frag = gravity_dom_create_fragment(tb->doc);
        if (frag != GRAVITY_NODE_INVALID) {
            gravity_dom_set_template_content(tb->doc, elem, frag);
        }
    }

    for (size_t i = 0U; i < tok->attr_count; ++i) {
        std::string_view raw_name(tok->attrs[i].name.data, tok->attrs[i].name.length);
        std::string_view raw_val(tok->attrs[i].value.data, tok->attrs[i].value.length);

        GravityNamespace attr_ns = GRAVITY_NS_NONE;
        std::string attr_prefix;
        std::string attr_local(raw_name);

        if (ns == GRAVITY_NS_SVG) {
            attr_local = adjust_svg_attr_name(raw_name);
        } else if (ns == GRAVITY_NS_MATHML) {
            attr_local = adjust_mathml_attr_name(raw_name);
        }
        if (ns != GRAVITY_NS_HTML) {
            adjust_foreign_attr(attr_local, &attr_ns, &attr_prefix, &attr_local);
        }

        const GravityAtom pfx_atom =
            attr_prefix.empty()
                ? GRAVITY_ATOM_INVALID
                : gravity_atom_intern(tb->atoms, attr_prefix.data(), attr_prefix.size());
        const GravityAtom name_atom =
            gravity_atom_intern(tb->atoms, attr_local.data(), attr_local.size());
        gravity_dom_element_add_attr_if_missing(
            tb->doc, elem, attr_ns, pfx_atom, name_atom, raw_val.data(), raw_val.size());
    }

    if (ns == GRAVITY_NS_HTML && tb->form_pointer != GRAVITY_NODE_INVALID) {
        const bool is_form_assoc =
            local_atom == GRAVITY_ATOM_BUTTON || local_atom == GRAVITY_ATOM_FIELDSET ||
            local_atom == GRAVITY_ATOM_INPUT || local_atom == GRAVITY_ATOM_KEYGEN ||
            local_atom == GRAVITY_ATOM_OBJECT || local_atom == GRAVITY_ATOM_OUTPUT ||
            local_atom == GRAVITY_ATOM_SELECT || local_atom == GRAVITY_ATOM_TEXTAREA ||
            local_atom == GRAVITY_ATOM_IMG;
        if (is_form_assoc) {
            bool has_template = false;
            for (GravityNodeId n : tb->open_elements) {
                if (gravity_dom_node_namespace(tb->doc, n) == GRAVITY_NS_HTML &&
                    gravity_dom_node_local_name(tb->doc, n) == GRAVITY_ATOM_TEMPLATE) {
                    has_template = true;
                    break;
                }
            }
            if (!has_template) {
                gravity_dom_set_form_owner(tb->doc, elem, tb->form_pointer);
            }
        }
    }
    return elem;
}

} /* namespace */

void record_tree_error(TreeBuilder* tb) {
    tb->error_count += 1U;
}

bool is_in_scope(const TreeBuilder* tb, GravityAtom atom, ScopeKind kind) noexcept {
    for (size_t i = tb->open_elements.size(); i > 0U; --i) {
        const GravityNodeId n = tb->open_elements[i - 1U];
        const GravityNamespace ns = gravity_dom_node_namespace(tb->doc, n);
        const GravityAtom a = gravity_dom_node_local_name(tb->doc, n);
        if (ns == GRAVITY_NS_HTML && a == atom) {
            return true;
        }
        if (is_scope_boundary(ns, a, kind)) {
            return false;
        }
    }
    return false;
}

bool is_node_in_open_elements(const TreeBuilder* tb, GravityNodeId node) noexcept {
    for (GravityNodeId n : tb->open_elements) {
        if (n == node) {
            return true;
        }
    }
    return false;
}

void pop_until(TreeBuilder* tb, GravityNamespace ns, GravityAtom atom) noexcept {
    while (!tb->open_elements.empty()) {
        const GravityNodeId top = tb->open_elements.back();
        tb->open_elements.pop_back();
        if (gravity_dom_node_namespace(tb->doc, top) == ns &&
            gravity_dom_node_local_name(tb->doc, top) == atom) {
            break;
        }
    }
}

void pop_until_any(TreeBuilder* tb, const GravityAtom* atoms_list, size_t count) noexcept {
    while (!tb->open_elements.empty()) {
        const GravityNodeId top = tb->open_elements.back();
        tb->open_elements.pop_back();
        if (gravity_dom_node_namespace(tb->doc, top) == GRAVITY_NS_HTML) {
            const GravityAtom a = gravity_dom_node_local_name(tb->doc, top);
            for (size_t i = 0U; i < count; ++i) {
                if (a == atoms_list[i]) {
                    return;
                }
            }
        }
    }
}

void generate_implied_end_tags(TreeBuilder* tb, GravityAtom except_atom) noexcept {
    while (!tb->open_elements.empty()) {
        const GravityNodeId top = tb->open_elements.back();
        if (gravity_dom_node_namespace(tb->doc, top) != GRAVITY_NS_HTML) {
            break;
        }
        const GravityAtom a = gravity_dom_node_local_name(tb->doc, top);
        if (a == except_atom) {
            break;
        }
        if (a == GRAVITY_ATOM_DD || a == GRAVITY_ATOM_DT || a == GRAVITY_ATOM_LI ||
            a == GRAVITY_ATOM_OPTGROUP || a == GRAVITY_ATOM_OPTION || a == GRAVITY_ATOM_P ||
            a == GRAVITY_ATOM_RB || a == GRAVITY_ATOM_RP || a == GRAVITY_ATOM_RT ||
            a == GRAVITY_ATOM_RTC) {
            tb->open_elements.pop_back();
        } else {
            break;
        }
    }
}

void generate_implied_end_tags_thoroughly(TreeBuilder* tb) noexcept {
    while (!tb->open_elements.empty()) {
        const GravityNodeId top = tb->open_elements.back();
        if (gravity_dom_node_namespace(tb->doc, top) != GRAVITY_NS_HTML) {
            break;
        }
        const GravityAtom a = gravity_dom_node_local_name(tb->doc, top);
        if (a == GRAVITY_ATOM_CAPTION || a == GRAVITY_ATOM_COLGROUP || a == GRAVITY_ATOM_DD ||
            a == GRAVITY_ATOM_DT || a == GRAVITY_ATOM_LI || a == GRAVITY_ATOM_OPTGROUP ||
            a == GRAVITY_ATOM_OPTION || a == GRAVITY_ATOM_P || a == GRAVITY_ATOM_RB ||
            a == GRAVITY_ATOM_RP || a == GRAVITY_ATOM_RT || a == GRAVITY_ATOM_RTC ||
            a == GRAVITY_ATOM_TBODY || a == GRAVITY_ATOM_TD || a == GRAVITY_ATOM_TFOOT ||
            a == GRAVITY_ATOM_TH || a == GRAVITY_ATOM_THEAD || a == GRAVITY_ATOM_TR) {
            tb->open_elements.pop_back();
        } else {
            break;
        }
    }
}

void reset_insertion_mode_appropriately(TreeBuilder* tb) noexcept {
    for (size_t i = tb->open_elements.size(); i > 0U; --i) {
        const size_t idx = i - 1U;
        bool last = (idx == 0U);
        GravityNodeId node = tb->open_elements[idx];
        if (last && tb->is_fragment && tb->context_element != GRAVITY_NODE_INVALID) {
            node = tb->context_element;
        }
        if (gravity_dom_node_namespace(tb->doc, node) != GRAVITY_NS_HTML) {
            if (last) {
                tb->mode = InsertionMode::InBody;
                return;
            }
            continue;
        }
        const GravityAtom a = gravity_dom_node_local_name(tb->doc, node);
        if (a == GRAVITY_ATOM_SELECT) {
            if (!last) {
                size_t anc = idx;
                while (anc > 0U) {
                    anc -= 1U;
                    const GravityNodeId an = tb->open_elements[anc];
                    if (gravity_dom_node_namespace(tb->doc, an) == GRAVITY_NS_HTML) {
                        const GravityAtom aa = gravity_dom_node_local_name(tb->doc, an);
                        if (aa == GRAVITY_ATOM_TEMPLATE) {
                            break;
                        }
                        if (aa == GRAVITY_ATOM_TABLE) {
                            tb->mode = InsertionMode::InSelectInTable;
                            return;
                        }
                    }
                }
            }
            tb->mode = InsertionMode::InSelect;
            return;
        }
        if ((a == GRAVITY_ATOM_TD || a == GRAVITY_ATOM_TH) && !last) {
            tb->mode = InsertionMode::InCell;
            return;
        }
        if (a == GRAVITY_ATOM_TR) { tb->mode = InsertionMode::InRow; return; }
        if (a == GRAVITY_ATOM_TBODY || a == GRAVITY_ATOM_THEAD || a == GRAVITY_ATOM_TFOOT) {
            tb->mode = InsertionMode::InTableBody;
            return;
        }
        if (a == GRAVITY_ATOM_CAPTION) { tb->mode = InsertionMode::InCaption; return; }
        if (a == GRAVITY_ATOM_COLGROUP) { tb->mode = InsertionMode::InColumnGroup; return; }
        if (a == GRAVITY_ATOM_TABLE) { tb->mode = InsertionMode::InTable; return; }
        if (a == GRAVITY_ATOM_TEMPLATE) {
            tb->mode = tb->template_modes.empty() ? InsertionMode::InBody : tb->template_modes.back();
            return;
        }
        if (a == GRAVITY_ATOM_HEAD && !last) { tb->mode = InsertionMode::InHead; return; }
        if (a == GRAVITY_ATOM_BODY) { tb->mode = InsertionMode::InBody; return; }
        if (a == GRAVITY_ATOM_FRAMESET) { tb->mode = InsertionMode::InFrameset; return; }
        if (a == GRAVITY_ATOM_HTML) {
            tb->mode = (tb->head_pointer == GRAVITY_NODE_INVALID) ? InsertionMode::BeforeHead : InsertionMode::AfterHead;
            return;
        }
        if (last) {
            tb->mode = InsertionMode::InBody;
            return;
        }
    }
    tb->mode = InsertionMode::InBody;
}

GravityNodeId insert_foreign_element(TreeBuilder* tb,
                                     const GravityHtmlToken* tok,
                                     GravityNamespace ns,
                                     bool only_add_to_element_stack) {
    if (tb->opts.limits.max_open_elements_depth > 0U &&
        tb->open_elements.size() >= tb->opts.limits.max_open_elements_depth) {
        tb->hit_depth_limit = true;
        return GRAVITY_NODE_INVALID;
    }
    const InsertionTarget loc = appropriate_place_for_inserting(tb);
    const GravityNodeId elem = create_element_from_token(tb, tok, ns);
    if (elem == GRAVITY_NODE_INVALID) {
        return GRAVITY_NODE_INVALID;
    }
    if (!only_add_to_element_stack) {
        insert_node_at_location(tb, loc, elem);
    }
    tb->open_elements.push_back(elem);
    return elem;
}

GravityNodeId insert_html_element(TreeBuilder* tb, const GravityHtmlToken* tok) {
    return insert_foreign_element(tb, tok, GRAVITY_NS_HTML, false);
}

void insert_character_span(TreeBuilder* tb, const char* data, size_t len) {
    if (len == 0U) {
        return;
    }
    const InsertionTarget loc = appropriate_place_for_inserting(tb);
    if (gravity_dom_node_kind(tb->doc, loc.parent) == GRAVITY_NODE_DOCUMENT) {
        return;
    }
    if (loc.before_child == GRAVITY_NODE_INVALID) {
        gravity_dom_append_text_to_node(tb->doc, loc.parent, data, len);
        return;
    }
    const GravityNodeId prev = gravity_dom_node_prev_sibling(tb->doc, loc.before_child);
    if (prev != GRAVITY_NODE_INVALID && gravity_dom_node_kind(tb->doc, prev) == GRAVITY_NODE_TEXT) {
        /* Coalesce into adjacent text node immediately before ref_child */
        const GravityStrSpan old_txt = gravity_dom_node_text(tb->doc, prev);
        std::string combined;
        combined.reserve(old_txt.length + len);
        combined.append(old_txt.data, old_txt.length);
        combined.append(data, len);
        const GravityNodeId fresh = gravity_dom_create_text(tb->doc, combined.data(), combined.size());
        if (fresh != GRAVITY_NODE_INVALID) {
            gravity_dom_insert_before(tb->doc, loc.parent, fresh, loc.before_child);
            gravity_dom_remove_child(tb->doc, prev);
        }
        return;
    }
    const GravityNodeId txt = gravity_dom_create_text(tb->doc, data, len);
    if (txt != GRAVITY_NODE_INVALID) {
        gravity_dom_insert_before(tb->doc, loc.parent, txt, loc.before_child);
    }
}

void insert_comment_node(TreeBuilder* tb, const GravityHtmlToken* tok, GravityNodeId override_parent) {
    const InsertionTarget loc =
        override_parent != GRAVITY_NODE_INVALID
            ? InsertionTarget{override_parent, GRAVITY_NODE_INVALID}
            : appropriate_place_for_inserting(tb);
    const GravityNodeId c = gravity_dom_create_comment(tb->doc, tok->data.data, tok->data.length);
    if (c != GRAVITY_NODE_INVALID) {
        insert_node_at_location(tb, loc, c);
    }
}

void insert_pi_node(TreeBuilder* tb, const GravityHtmlToken* tok, GravityNodeId override_parent) {
    const InsertionTarget loc =
        override_parent != GRAVITY_NODE_INVALID
            ? InsertionTarget{override_parent, GRAVITY_NODE_INVALID}
            : appropriate_place_for_inserting(tb);
    const GravityNodeId pi = gravity_dom_create_pi(
        tb->doc, tok->pi_target.data, tok->pi_target.length, tok->data.data, tok->data.length);
    if (pi != GRAVITY_NODE_INVALID) {
        insert_node_at_location(tb, loc, pi);
    }
}

void push_active_formatting(TreeBuilder* tb, GravityNodeId node, const GravityHtmlToken* tok) {
    const GravityAtom atom = gravity_dom_node_local_name(tb->doc, node);
    const GravityNamespace ns = gravity_dom_node_namespace(tb->doc, node);
    size_t match_count = 0U;
    size_t first_match_idx = SIZE_MAX;

    for (size_t i = tb->active_formatting.size(); i > 0U; --i) {
        const size_t idx = i - 1U;
        const ActiveFormattingEntry& e = tb->active_formatting[idx];
        if (e.is_marker) {
            break;
        }
        if (e.ns == ns && e.atom == atom && e.tag_name == std::string_view(tok->tag_name.data, tok->tag_name.length) &&
            attrs_equal_for_noahs_ark(e, tok)) {
            match_count += 1U;
            first_match_idx = idx;
        }
    }
    if (match_count >= static_cast<size_t>(GRAVITY_HTML_NOAHS_ARK_MAX_MATCHES) &&
        first_match_idx != SIZE_MAX) {
        tb->active_formatting.erase(
            tb->active_formatting.begin() + static_cast<std::ptrdiff_t>(first_match_idx));
    }

    ActiveFormattingEntry entry{};
    entry.node = node;
    entry.ns = ns;
    entry.atom = atom;
    entry.tag_name.assign(tok->tag_name.data, tok->tag_name.length);
    entry.attrs.reserve(tok->attr_count);
    for (size_t i = 0U; i < tok->attr_count; ++i) {
        entry.attrs.emplace_back(
            std::string(tok->attrs[i].name.data, tok->attrs[i].name.length),
            std::string(tok->attrs[i].value.data, tok->attrs[i].value.length));
    }
    tb->active_formatting.push_back(std::move(entry));
}

void push_active_formatting_marker(TreeBuilder* tb) {
    ActiveFormattingEntry m{};
    m.is_marker = true;
    tb->active_formatting.push_back(std::move(m));
}

void clear_active_formatting_to_marker(TreeBuilder* tb) {
    while (!tb->active_formatting.empty()) {
        const bool was_marker = tb->active_formatting.back().is_marker;
        tb->active_formatting.pop_back();
        if (was_marker) {
            break;
        }
    }
}

static GravityHtmlToken make_synthetic_token_from_afe(const ActiveFormattingEntry& entry,
                                                        std::vector<GravityHtmlTokenAttr>& attr_buf) {
    attr_buf.clear();
    attr_buf.reserve(entry.attrs.size());
    for (const auto& [k, v] : entry.attrs) {
        attr_buf.push_back(GravityHtmlTokenAttr{
            GravityStrSpan{k.data(), k.size()},
            GravityStrSpan{v.data(), v.size()},
            false,
        });
    }
    GravityHtmlToken tok{};
    tok.kind = GRAVITY_HTML_TOK_START_TAG;
    tok.tag_name = GravityStrSpan{entry.tag_name.data(), entry.tag_name.size()};
    tok.attrs = attr_buf.data();
    tok.attr_count = attr_buf.size();
    return tok;
}

void reconstruct_active_formatting(TreeBuilder* tb) {
    if (tb->active_formatting.empty()) {
        return;
    }
    const ActiveFormattingEntry& last = tb->active_formatting.back();
    if (last.is_marker || is_node_in_open_elements(tb, last.node)) {
        return;
    }
    size_t idx = tb->active_formatting.size() - 1U;
    while (idx > 0U) {
        idx -= 1U;
        const ActiveFormattingEntry& e = tb->active_formatting[idx];
        if (e.is_marker || is_node_in_open_elements(tb, e.node)) {
            idx += 1U;
            break;
        }
    }

    std::vector<GravityHtmlTokenAttr> attr_buf;
    for (; idx < tb->active_formatting.size(); ++idx) {
        const GravityHtmlToken syn = make_synthetic_token_from_afe(tb->active_formatting[idx], attr_buf);
        const GravityNodeId new_elem = insert_html_element(tb, &syn);
        if (new_elem == GRAVITY_NODE_INVALID) {
            return;
        }
        tb->active_formatting[idx].node = new_elem;
    }
}

void run_adoption_agency(TreeBuilder* tb, GravityAtom subject, const GravityHtmlToken* tok) {
    if (!tb->open_elements.empty()) {
        const GravityNodeId cur = tb->current_node();
        if (gravity_dom_node_namespace(tb->doc, cur) == GRAVITY_NS_HTML &&
            gravity_dom_node_local_name(tb->doc, cur) == subject) {
            bool in_afe = false;
            for (const auto& e : tb->active_formatting) {
                if (!e.is_marker && e.node == cur) {
                    in_afe = true;
                    break;
                }
            }
            if (!in_afe) {
                tb->open_elements.pop_back();
                return;
            }
        }
    }

    std::vector<GravityHtmlTokenAttr> attr_buf;
    for (int outer = 0; outer < GRAVITY_HTML_AAA_OUTER_LOOP_LIMIT; ++outer) {
        size_t afe_idx = SIZE_MAX;
        for (size_t i = tb->active_formatting.size(); i > 0U; --i) {
            const size_t idx = i - 1U;
            const auto& e = tb->active_formatting[idx];
            if (e.is_marker) {
                break;
            }
            if (e.ns == GRAVITY_NS_HTML && e.atom == subject) {
                afe_idx = idx;
                break;
            }
        }
        if (afe_idx == SIZE_MAX) {
            /* "Any other end tag" in body */
            for (size_t i = tb->open_elements.size(); i > 0U; --i) {
                const GravityNodeId node = tb->open_elements[i - 1U];
                const GravityNamespace nns = gravity_dom_node_namespace(tb->doc, node);
                const GravityAtom na = gravity_dom_node_local_name(tb->doc, node);
                if (nns == GRAVITY_NS_HTML && na == subject) {
                    generate_implied_end_tags(tb, subject);
                    if (tb->current_node() != node) {
                        record_tree_error(tb);
                    }
                    while (!tb->open_elements.empty()) {
                        const GravityNodeId popped = tb->open_elements.back();
                        tb->open_elements.pop_back();
                        if (popped == node) {
                            break;
                        }
                    }
                    break;
                }
                if (is_special_element(nns, na)) {
                    record_tree_error(tb);
                    return;
                }
            }
            return;
        }

        const GravityNodeId fmt_elem = tb->active_formatting[afe_idx].node;
        size_t fmt_stack_idx = SIZE_MAX;
        for (size_t i = 0U; i < tb->open_elements.size(); ++i) {
            if (tb->open_elements[i] == fmt_elem) {
                fmt_stack_idx = i;
                break;
            }
        }
        if (fmt_stack_idx == SIZE_MAX) {
            record_tree_error(tb);
            tb->active_formatting.erase(
                tb->active_formatting.begin() + static_cast<std::ptrdiff_t>(afe_idx));
            return;
        }
        bool fmt_in_scope = true;
        for (size_t i = tb->open_elements.size(); i > fmt_stack_idx + 1U; --i) {
            const GravityNodeId between = tb->open_elements[i - 1U];
            if (is_scope_boundary(gravity_dom_node_namespace(tb->doc, between),
                                  gravity_dom_node_local_name(tb->doc, between),
                                  ScopeKind::Default)) {
                fmt_in_scope = false;
                break;
            }
        }
        if (!fmt_in_scope) {
            record_tree_error(tb);
            return;
        }
        if (fmt_elem != tb->current_node()) {
            record_tree_error(tb);
        }

        size_t fb_stack_idx = SIZE_MAX;
        for (size_t i = fmt_stack_idx + 1U; i < tb->open_elements.size(); ++i) {
            const GravityNodeId n = tb->open_elements[i];
            if (is_special_element(gravity_dom_node_namespace(tb->doc, n),
                                   gravity_dom_node_local_name(tb->doc, n))) {
                fb_stack_idx = i;
                break;
            }
        }
        if (fb_stack_idx == SIZE_MAX) {
            while (tb->open_elements.size() > fmt_stack_idx) {
                tb->open_elements.pop_back();
            }
            tb->active_formatting.erase(
                tb->active_formatting.begin() + static_cast<std::ptrdiff_t>(afe_idx));
            return;
        }

        const GravityNodeId furthest_block = tb->open_elements[fb_stack_idx];
        if (fmt_stack_idx == 0U) {
            return;
        }
        const GravityNodeId common_ancestor = tb->open_elements[fmt_stack_idx - 1U];
        size_t bookmark = afe_idx;

        GravityNodeId node = furthest_block;
        GravityNodeId last_node = furthest_block;
        size_t node_stack_idx = fb_stack_idx;

        for (int inner = 1; ; ++inner) {
            if (node_stack_idx == 0U) {
                break;
            }
            node_stack_idx -= 1U;
            node = tb->open_elements[node_stack_idx];
            if (node == fmt_elem) {
                break;
            }

            size_t node_afe_idx = SIZE_MAX;
            for (size_t i = 0U; i < tb->active_formatting.size(); ++i) {
                if (!tb->active_formatting[i].is_marker && tb->active_formatting[i].node == node) {
                    node_afe_idx = i;
                    break;
                }
            }
            if (inner > GRAVITY_HTML_AAA_INNER_LOOP_LIMIT && node_afe_idx != SIZE_MAX) {
                tb->active_formatting.erase(
                    tb->active_formatting.begin() + static_cast<std::ptrdiff_t>(node_afe_idx));
                if (node_afe_idx < bookmark) {
                    bookmark -= 1U;
                }
                if (node_afe_idx < afe_idx) {
                    afe_idx -= 1U;
                }
                node_afe_idx = SIZE_MAX;
            }
            if (node_afe_idx == SIZE_MAX) {
                tb->open_elements.erase(
                    tb->open_elements.begin() + static_cast<std::ptrdiff_t>(node_stack_idx));
                fb_stack_idx -= 1U;
                continue;
            }

            const GravityHtmlToken syn =
                make_synthetic_token_from_afe(tb->active_formatting[node_afe_idx], attr_buf);
            const GravityNodeId cloned = create_element_from_token(tb, &syn, GRAVITY_NS_HTML);
            if (cloned == GRAVITY_NODE_INVALID) {
                return;
            }
            tb->active_formatting[node_afe_idx].node = cloned;
            tb->open_elements[node_stack_idx] = cloned;
            node = cloned;

            if (last_node == furthest_block) {
                bookmark = node_afe_idx + 1U;
            }
            gravity_dom_remove_child(tb->doc, last_node);
            gravity_dom_append_child(tb->doc, node, last_node);
            last_node = node;
        }

        const InsertionTarget ca_loc = appropriate_place_for_inserting(tb, common_ancestor);
        gravity_dom_remove_child(tb->doc, last_node);
        insert_node_at_location(tb, ca_loc, last_node);

        const GravityHtmlToken fmt_syn =
            make_synthetic_token_from_afe(tb->active_formatting[afe_idx], attr_buf);
        const GravityNodeId new_fmt = create_element_from_token(tb, &fmt_syn, GRAVITY_NS_HTML);
        if (new_fmt == GRAVITY_NODE_INVALID) {
            return;
        }
        while (true) {
            const GravityNodeId child = gravity_dom_node_first_child(tb->doc, furthest_block);
            if (child == GRAVITY_NODE_INVALID) {
                break;
            }
            gravity_dom_remove_child(tb->doc, child);
            gravity_dom_append_child(tb->doc, new_fmt, child);
        }
        gravity_dom_append_child(tb->doc, furthest_block, new_fmt);

        ActiveFormattingEntry updated_entry = tb->active_formatting[afe_idx];
        updated_entry.node = new_fmt;
        if (bookmark > afe_idx) {
            tb->active_formatting.insert(
                tb->active_formatting.begin() + static_cast<std::ptrdiff_t>(bookmark), updated_entry);
            tb->active_formatting.erase(
                tb->active_formatting.begin() + static_cast<std::ptrdiff_t>(afe_idx));
        } else {
            tb->active_formatting.erase(
                tb->active_formatting.begin() + static_cast<std::ptrdiff_t>(afe_idx));
            tb->active_formatting.insert(
                tb->active_formatting.begin() + static_cast<std::ptrdiff_t>(bookmark), updated_entry);
        }

        tb->open_elements.erase(
            tb->open_elements.begin() + static_cast<std::ptrdiff_t>(fmt_stack_idx));
        size_t new_fb_idx = SIZE_MAX;
        for (size_t i = 0U; i < tb->open_elements.size(); ++i) {
            if (tb->open_elements[i] == furthest_block) {
                new_fb_idx = i;
                break;
            }
        }
        if (new_fb_idx != SIZE_MAX) {
            tb->open_elements.insert(
                tb->open_elements.begin() + static_cast<std::ptrdiff_t>(new_fb_idx + 1U), new_fmt);
        }
    }
    (void)tok;
}

void close_p_element(TreeBuilder* tb) {
    generate_implied_end_tags(tb, GRAVITY_ATOM_P);
    const GravityNodeId cur = tb->current_node();
    if (!(gravity_dom_node_namespace(tb->doc, cur) == GRAVITY_NS_HTML &&
          gravity_dom_node_local_name(tb->doc, cur) == GRAVITY_ATOM_P)) {
        record_tree_error(tb);
    }
    pop_until(tb, GRAVITY_NS_HTML, GRAVITY_ATOM_P);
}

void parse_generic_rcdata_or_rawtext(TreeBuilder* tb, const GravityHtmlToken* tok, bool is_rawtext) {
    insert_html_element(tb, tok);
    gravity_html_tokenizer_set_state(
        tb->tokenizer, is_rawtext ? GRAVITY_TOK_RAWTEXT : GRAVITY_TOK_RCDATA);
    tb->original_mode = tb->mode;
    tb->mode = InsertionMode::Text;
}

} /* namespace gravity::html_internal */
