#include "tree_state.hpp"

#include <vector>

namespace gravity::html_internal {

namespace {

GravityNodeId find_nearest_select_ancestor(const TreeBuilder* tb) noexcept {
    for (size_t i = tb->open_elements.size(); i > 0U; --i) {
        const GravityNodeId n = tb->open_elements[i - 1U];
        if (gravity_dom_node_namespace(tb->doc, n) == GRAVITY_NS_HTML &&
            gravity_dom_node_local_name(tb->doc, n) == GRAVITY_ATOM_SELECT) {
            return n;
        }
    }
    return GRAVITY_NODE_INVALID;
}

GravityNodeId find_first_descendant_by_name(const GravityDocument* doc,
                                            GravityNodeId root,
                                            GravityAtom name_atom) {
    std::vector<GravityNodeId> stack;
    for (GravityNodeId c = gravity_dom_node_last_child(doc, root);
         c != GRAVITY_NODE_INVALID;
         c = gravity_dom_node_prev_sibling(doc, c)) {
        stack.push_back(c);
    }
    while (!stack.empty()) {
        const GravityNodeId cur = stack.back();
        stack.pop_back();
        if (gravity_dom_node_kind(doc, cur) == GRAVITY_NODE_ELEMENT &&
            gravity_dom_node_namespace(doc, cur) == GRAVITY_NS_HTML &&
            gravity_dom_node_local_name(doc, cur) == name_atom) {
            return cur;
        }
        for (GravityNodeId c = gravity_dom_node_last_child(doc, cur);
             c != GRAVITY_NODE_INVALID;
             c = gravity_dom_node_prev_sibling(doc, c)) {
            stack.push_back(c);
        }
    }
    return GRAVITY_NODE_INVALID;
}

GravityNodeId clone_subtree_iterative(GravityDocument* doc, GravityNodeId src) {
    struct CloneJob {
        GravityNodeId src_node;
        GravityNodeId dst_parent;
    };
    const GravityNodeKind k = gravity_dom_node_kind(doc, src);
    GravityNodeId root_copy = GRAVITY_NODE_INVALID;
    if (k == GRAVITY_NODE_TEXT) {
        const GravityStrSpan t = gravity_dom_node_text(doc, src);
        return gravity_dom_create_text(doc, t.data, t.length);
    }
    if (k == GRAVITY_NODE_ELEMENT) {
        root_copy = gravity_dom_create_element(
            doc, gravity_dom_node_namespace(doc, src), gravity_dom_node_local_name(doc, src));
        const size_t ac = gravity_dom_element_attr_count(doc, src);
        for (size_t i = 0U; i < ac; ++i) {
            GravityAttrView av{};
            if (gravity_dom_element_attr_at(doc, src, i, &av)) {
                gravity_dom_element_set_attr(
                    doc, root_copy, av.ns, av.prefix, av.name, av.value.data, av.value.length);
            }
        }
    } else if (k == GRAVITY_NODE_COMMENT) {
        const GravityStrSpan t = gravity_dom_node_text(doc, src);
        return gravity_dom_create_comment(doc, t.data, t.length);
    }
    if (root_copy == GRAVITY_NODE_INVALID) {
        return GRAVITY_NODE_INVALID;
    }

    std::vector<CloneJob> stack;
    for (GravityNodeId c = gravity_dom_node_last_child(doc, src);
         c != GRAVITY_NODE_INVALID;
         c = gravity_dom_node_prev_sibling(doc, c)) {
        stack.push_back(CloneJob{c, root_copy});
    }
    while (!stack.empty()) {
        const CloneJob job = stack.back();
        stack.pop_back();
        const GravityNodeKind ck = gravity_dom_node_kind(doc, job.src_node);
        GravityNodeId child_copy = GRAVITY_NODE_INVALID;
        if (ck == GRAVITY_NODE_TEXT) {
            const GravityStrSpan t = gravity_dom_node_text(doc, job.src_node);
            child_copy = gravity_dom_create_text(doc, t.data, t.length);
        } else if (ck == GRAVITY_NODE_ELEMENT) {
            child_copy = gravity_dom_create_element(doc,
                                                    gravity_dom_node_namespace(doc, job.src_node),
                                                    gravity_dom_node_local_name(doc, job.src_node));
            const size_t ac = gravity_dom_element_attr_count(doc, job.src_node);
            for (size_t i = 0U; i < ac; ++i) {
                GravityAttrView av{};
                if (gravity_dom_element_attr_at(doc, job.src_node, i, &av)) {
                    gravity_dom_element_set_attr(
                        doc, child_copy, av.ns, av.prefix, av.name, av.value.data, av.value.length);
                }
            }
        } else if (ck == GRAVITY_NODE_COMMENT) {
            const GravityStrSpan t = gravity_dom_node_text(doc, job.src_node);
            child_copy = gravity_dom_create_comment(doc, t.data, t.length);
        }
        if (child_copy != GRAVITY_NODE_INVALID) {
            gravity_dom_append_child(doc, job.dst_parent, child_copy);
            if (ck == GRAVITY_NODE_ELEMENT) {
                for (GravityNodeId gc = gravity_dom_node_last_child(doc, job.src_node);
                     gc != GRAVITY_NODE_INVALID;
                     gc = gravity_dom_node_prev_sibling(doc, gc)) {
                    stack.push_back(CloneJob{gc, child_copy});
                }
            }
        }
    }
    return root_copy;
}

void maybe_sync_selectedcontent_on_option_close(TreeBuilder* tb, GravityNodeId option_node) {
    if (option_node == GRAVITY_NODE_INVALID) {
        return;
    }
    const GravityNodeId select_node = find_nearest_select_ancestor(tb);
    if (select_node == GRAVITY_NODE_INVALID) {
        return;
    }
    const GravityAtom sc_atom = gravity_atom_intern(tb->atoms, "selectedcontent", 15U);
    const GravityNodeId sc_node = find_first_descendant_by_name(tb->doc, select_node, sc_atom);
    if (sc_node == GRAVITY_NODE_INVALID) {
        return;
    }
    const GravityAtom sel_attr = gravity_atom_intern(tb->atoms, "selected", 8U);
    GravityStrSpan dummy{};
    const bool has_selected_attr = gravity_dom_element_get_attr(tb->doc, option_node, sel_attr, &dummy);
    const bool sc_is_empty = (gravity_dom_node_first_child(tb->doc, sc_node) == GRAVITY_NODE_INVALID);
    if (!has_selected_attr && !sc_is_empty) {
        return;
    }
    while (true) {
        const GravityNodeId c = gravity_dom_node_first_child(tb->doc, sc_node);
        if (c == GRAVITY_NODE_INVALID) {
            break;
        }
        gravity_dom_remove_child(tb->doc, c);
    }
    for (GravityNodeId c = gravity_dom_node_first_child(tb->doc, option_node);
         c != GRAVITY_NODE_INVALID;
         c = gravity_dom_node_next_sibling(tb->doc, c)) {
        const GravityNodeId cloned = clone_subtree_iterative(tb->doc, c);
        if (cloned != GRAVITY_NODE_INVALID) {
            gravity_dom_append_child(tb->doc, sc_node, cloned);
        }
    }
}

void pop_option_if_current(TreeBuilder* tb) {
    if (!tb->open_elements.empty() &&
        gravity_dom_node_namespace(tb->doc, tb->current_node()) == GRAVITY_NS_HTML &&
        gravity_dom_node_local_name(tb->doc, tb->current_node()) == GRAVITY_ATOM_OPTION) {
        const GravityNodeId opt = tb->current_node();
        tb->open_elements.pop_back();
        maybe_sync_selectedcontent_on_option_close(tb, opt);
    }
}

void sync_open_options_on_select_exit(TreeBuilder* tb) {
    for (size_t i = tb->open_elements.size(); i > 0U; --i) {
        const GravityNodeId n = tb->open_elements[i - 1U];
        if (gravity_dom_node_namespace(tb->doc, n) == GRAVITY_NS_HTML &&
            gravity_dom_node_local_name(tb->doc, n) == GRAVITY_ATOM_OPTION) {
            maybe_sync_selectedcontent_on_option_close(tb, n);
        }
        if (gravity_dom_node_namespace(tb->doc, n) == GRAVITY_NS_HTML &&
            gravity_dom_node_local_name(tb->doc, n) == GRAVITY_ATOM_SELECT) {
            break;
        }
    }
}

bool has_open_select_above_template(const TreeBuilder* tb) noexcept {
    for (size_t i = tb->open_elements.size(); i > 0U; --i) {
        const GravityNodeId n = tb->open_elements[i - 1U];
        if (gravity_dom_node_namespace(tb->doc, n) == GRAVITY_NS_HTML) {
            const GravityAtom a = gravity_dom_node_local_name(tb->doc, n);
            if (a == GRAVITY_ATOM_SELECT) {
                return true;
            }
            if (a == GRAVITY_ATOM_TEMPLATE || a == GRAVITY_ATOM_HTML || a == GRAVITY_ATOM_TABLE) {
                return false;
            }
        }
    }
    return false;
}

bool handle_in_select(TreeBuilder* tb, const GravityHtmlToken* tok) {
    if (tok->kind == GRAVITY_HTML_TOK_EOF) {
        sync_open_options_on_select_exit(tb);
        return process_in_body(tb, tok);
    }
    if (tok->kind == GRAVITY_HTML_TOK_START_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a == GRAVITY_ATOM_OPTION) {
            pop_option_if_current(tb);
            reconstruct_active_formatting(tb);
            insert_html_element(tb, tok);
            return true;
        }
        if (a == GRAVITY_ATOM_OPTGROUP) {
            pop_option_if_current(tb);
            if (!tb->open_elements.empty() &&
                gravity_dom_node_local_name(tb->doc, tb->current_node()) == GRAVITY_ATOM_OPTGROUP) {
                tb->open_elements.pop_back();
            }
            reconstruct_active_formatting(tb);
            insert_html_element(tb, tok);
            return true;
        }
        if (a == GRAVITY_ATOM_HR) {
            pop_option_if_current(tb);
            if (!tb->open_elements.empty() &&
                gravity_dom_node_local_name(tb->doc, tb->current_node()) == GRAVITY_ATOM_OPTGROUP) {
                tb->open_elements.pop_back();
            }
            insert_html_element(tb, tok);
            if (!tb->open_elements.empty()) {
                tb->open_elements.pop_back();
            }
            tb->frameset_ok = false;
            return true;
        }
        if (a == GRAVITY_ATOM_SELECT) {
            record_tree_error(tb);
            if (!has_open_select_above_template(tb)) {
                return true;
            }
            pop_until(tb, GRAVITY_NS_HTML, GRAVITY_ATOM_SELECT);
            reset_insertion_mode_appropriately(tb);
            return true;
        }
        if (a == GRAVITY_ATOM_INPUT) {
            record_tree_error(tb);
            if (!has_open_select_above_template(tb)) {
                return true;
            }
            pop_until(tb, GRAVITY_NS_HTML, GRAVITY_ATOM_SELECT);
            reset_insertion_mode_appropriately(tb);
            return process_in_html(tb, tok);
        }
        return process_in_body(tb, tok);
    }
    if (tok->kind == GRAVITY_HTML_TOK_END_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a == GRAVITY_ATOM_OPTGROUP) {
            if (tb->open_elements.size() >= 2U &&
                gravity_dom_node_local_name(tb->doc, tb->current_node()) == GRAVITY_ATOM_OPTION &&
                gravity_dom_node_local_name(tb->doc, tb->open_elements[tb->open_elements.size() - 2U]) ==
                    GRAVITY_ATOM_OPTGROUP) {
                pop_option_if_current(tb);
            }
            if (!tb->open_elements.empty() &&
                gravity_dom_node_local_name(tb->doc, tb->current_node()) == GRAVITY_ATOM_OPTGROUP) {
                tb->open_elements.pop_back();
            } else {
                record_tree_error(tb);
            }
            return true;
        }
        if (a == GRAVITY_ATOM_OPTION) {
            if (!tb->open_elements.empty() &&
                gravity_dom_node_local_name(tb->doc, tb->current_node()) == GRAVITY_ATOM_OPTION) {
                pop_option_if_current(tb);
            } else {
                record_tree_error(tb);
            }
            return true;
        }
        if (a == GRAVITY_ATOM_SELECT) {
            if (!has_open_select_above_template(tb)) {
                record_tree_error(tb);
                return true;
            }
            sync_open_options_on_select_exit(tb);
            pop_until(tb, GRAVITY_NS_HTML, GRAVITY_ATOM_SELECT);
            reset_insertion_mode_appropriately(tb);
            return true;
        }
        return process_in_body(tb, tok);
    }
    return process_in_body(tb, tok);
}

bool handle_in_select_in_table(TreeBuilder* tb, const GravityHtmlToken* tok) {
    if (tok->kind == GRAVITY_HTML_TOK_START_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a == GRAVITY_ATOM_CAPTION || a == GRAVITY_ATOM_TABLE || a == GRAVITY_ATOM_TBODY ||
            a == GRAVITY_ATOM_TFOOT || a == GRAVITY_ATOM_THEAD || a == GRAVITY_ATOM_TR ||
            a == GRAVITY_ATOM_TD || a == GRAVITY_ATOM_TH) {
            record_tree_error(tb);
            pop_until(tb, GRAVITY_NS_HTML, GRAVITY_ATOM_SELECT);
            reset_insertion_mode_appropriately(tb);
            return process_in_html(tb, tok);
        }
    }
    if (tok->kind == GRAVITY_HTML_TOK_END_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a == GRAVITY_ATOM_CAPTION || a == GRAVITY_ATOM_TABLE || a == GRAVITY_ATOM_TBODY ||
            a == GRAVITY_ATOM_TFOOT || a == GRAVITY_ATOM_THEAD || a == GRAVITY_ATOM_TR ||
            a == GRAVITY_ATOM_TD || a == GRAVITY_ATOM_TH) {
            record_tree_error(tb);
            if (!is_in_scope(tb, a, ScopeKind::Table)) {
                return true;
            }
            pop_until(tb, GRAVITY_NS_HTML, GRAVITY_ATOM_SELECT);
            reset_insertion_mode_appropriately(tb);
            return process_in_html(tb, tok);
        }
    }
    return handle_in_select(tb, tok);
}

bool handle_in_template(TreeBuilder* tb, const GravityHtmlToken* tok) {
    if (tok->kind == GRAVITY_HTML_TOK_CHARACTER || tok->kind == GRAVITY_HTML_TOK_COMMENT ||
        tok->kind == GRAVITY_HTML_TOK_PROCESSING_INSTRUCTION || tok->kind == GRAVITY_HTML_TOK_DOCTYPE) {
        return process_in_body(tb, tok);
    }
    if (tok->kind == GRAVITY_HTML_TOK_START_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a == GRAVITY_ATOM_BASE || a == GRAVITY_ATOM_BASEFONT || a == GRAVITY_ATOM_BGSOUND ||
            a == GRAVITY_ATOM_LINK || a == GRAVITY_ATOM_META || a == GRAVITY_ATOM_NOFRAMES ||
            a == GRAVITY_ATOM_SCRIPT || a == GRAVITY_ATOM_STYLE || a == GRAVITY_ATOM_TEMPLATE ||
            a == GRAVITY_ATOM_TITLE) {
            return handle_in_head_rules(tb, tok);
        }
        InsertionMode next_mode = InsertionMode::InBody;
        if (a == GRAVITY_ATOM_CAPTION || a == GRAVITY_ATOM_COLGROUP || a == GRAVITY_ATOM_TBODY ||
            a == GRAVITY_ATOM_TFOOT || a == GRAVITY_ATOM_THEAD) {
            next_mode = InsertionMode::InTable;
        } else if (a == GRAVITY_ATOM_COL) {
            next_mode = InsertionMode::InColumnGroup;
        } else if (a == GRAVITY_ATOM_TR) {
            next_mode = InsertionMode::InTableBody;
        } else if (a == GRAVITY_ATOM_TD || a == GRAVITY_ATOM_TH) {
            next_mode = InsertionMode::InRow;
        }
        if (!tb->template_modes.empty()) {
            tb->template_modes.pop_back();
        }
        tb->template_modes.push_back(next_mode);
        tb->mode = next_mode;
        return process_in_html(tb, tok);
    }
    if (tok->kind == GRAVITY_HTML_TOK_END_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a == GRAVITY_ATOM_TEMPLATE) {
            return handle_in_head_rules(tb, tok);
        }
        record_tree_error(tb);
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_EOF) {
        bool has_tpl = false;
        for (GravityNodeId n : tb->open_elements) {
            if (gravity_dom_node_namespace(tb->doc, n) == GRAVITY_NS_HTML &&
                gravity_dom_node_local_name(tb->doc, n) == GRAVITY_ATOM_TEMPLATE) {
                has_tpl = true;
                break;
            }
        }
        if (!has_tpl) {
            tb->stop_parsing = true;
            return true;
        }
        record_tree_error(tb);
        pop_until(tb, GRAVITY_NS_HTML, GRAVITY_ATOM_TEMPLATE);
        clear_active_formatting_to_marker(tb);
        if (!tb->template_modes.empty()) {
            tb->template_modes.pop_back();
        }
        reset_insertion_mode_appropriately(tb);
        return process_in_html(tb, tok);
    }
    return true;
}

} /* namespace */

bool handle_in_template_rules(TreeBuilder* tb, const GravityHtmlToken* tok) {
    return handle_in_template(tb, tok);
}

bool process_select_and_template_modes(TreeBuilder* tb, const GravityHtmlToken* tok) {
    switch (tb->mode) {
        case InsertionMode::InSelect: return handle_in_select(tb, tok);
        case InsertionMode::InSelectInTable: return handle_in_select_in_table(tb, tok);
        case InsertionMode::InTemplate: return handle_in_template(tb, tok);
        default: return true;
    }
}

} /* namespace gravity::html_internal */
