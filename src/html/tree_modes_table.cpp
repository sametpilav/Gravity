#include "tree_state.hpp"

namespace gravity::html_internal {

namespace {

void clear_stack_back_to_table_context(TreeBuilder* tb) noexcept {
    while (!tb->open_elements.empty()) {
        const GravityNodeId cur = tb->current_node();
        if (gravity_dom_node_namespace(tb->doc, cur) == GRAVITY_NS_HTML) {
            const GravityAtom a = gravity_dom_node_local_name(tb->doc, cur);
            if (a == GRAVITY_ATOM_TABLE || a == GRAVITY_ATOM_TEMPLATE || a == GRAVITY_ATOM_HTML) {
                break;
            }
        }
        tb->open_elements.pop_back();
    }
}

void clear_stack_back_to_table_body_context(TreeBuilder* tb) noexcept {
    while (!tb->open_elements.empty()) {
        const GravityNodeId cur = tb->current_node();
        if (gravity_dom_node_namespace(tb->doc, cur) == GRAVITY_NS_HTML) {
            const GravityAtom a = gravity_dom_node_local_name(tb->doc, cur);
            if (a == GRAVITY_ATOM_TBODY || a == GRAVITY_ATOM_TFOOT ||
                a == GRAVITY_ATOM_THEAD || a == GRAVITY_ATOM_TEMPLATE || a == GRAVITY_ATOM_HTML) {
                break;
            }
        }
        tb->open_elements.pop_back();
    }
}

void clear_stack_back_to_table_row_context(TreeBuilder* tb) noexcept {
    while (!tb->open_elements.empty()) {
        const GravityNodeId cur = tb->current_node();
        if (gravity_dom_node_namespace(tb->doc, cur) == GRAVITY_NS_HTML) {
            const GravityAtom a = gravity_dom_node_local_name(tb->doc, cur);
            if (a == GRAVITY_ATOM_TR || a == GRAVITY_ATOM_TEMPLATE || a == GRAVITY_ATOM_HTML) {
                break;
            }
        }
        tb->open_elements.pop_back();
    }
}

void close_cell(TreeBuilder* tb) {
    generate_implied_end_tags(tb);
    const GravityAtom cur_a = gravity_dom_node_local_name(tb->doc, tb->current_node());
    if (cur_a != GRAVITY_ATOM_TD && cur_a != GRAVITY_ATOM_TH) {
        record_tree_error(tb);
    }
    const GravityAtom cell_atoms[2] = {GRAVITY_ATOM_TD, GRAVITY_ATOM_TH};
    pop_until_any(tb, cell_atoms, 2U);
    clear_active_formatting_to_marker(tb);
    tb->mode = InsertionMode::InRow;
}

bool is_foster_table_top(const TreeBuilder* tb) noexcept {
    if (tb->open_elements.empty()) {
        return false;
    }
    const GravityNodeId cur = tb->current_node();
    if (gravity_dom_node_namespace(tb->doc, cur) != GRAVITY_NS_HTML) {
        return false;
    }
    const GravityAtom a = gravity_dom_node_local_name(tb->doc, cur);
    return a == GRAVITY_ATOM_TABLE || a == GRAVITY_ATOM_TBODY ||
           a == GRAVITY_ATOM_TFOOT || a == GRAVITY_ATOM_THEAD || a == GRAVITY_ATOM_TR;
}

bool table_anything_else(TreeBuilder* tb, const GravityHtmlToken* tok) {
    record_tree_error(tb);
    tb->foster_parenting = true;
    const bool ok = process_in_body(tb, tok);
    tb->foster_parenting = false;
    return ok;
}

bool handle_in_table(TreeBuilder* tb, const GravityHtmlToken* tok) {
    if (tok->kind == GRAVITY_HTML_TOK_CHARACTER && is_foster_table_top(tb)) {
        tb->pending_table_text.clear();
        tb->original_mode = tb->mode;
        tb->mode = InsertionMode::InTableText;
        return process_in_html(tb, tok);
    }
    if (tok->kind == GRAVITY_HTML_TOK_COMMENT) {
        insert_comment_node(tb, tok);
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_PROCESSING_INSTRUCTION) {
        insert_pi_node(tb, tok);
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_DOCTYPE) {
        record_tree_error(tb);
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_EOF) {
        return process_in_body(tb, tok);
    }
    if (tok->kind == GRAVITY_HTML_TOK_START_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a == GRAVITY_ATOM_CAPTION) {
            clear_stack_back_to_table_context(tb);
            push_active_formatting_marker(tb);
            insert_html_element(tb, tok);
            tb->mode = InsertionMode::InCaption;
            return true;
        }
        if (a == GRAVITY_ATOM_COLGROUP) {
            clear_stack_back_to_table_context(tb);
            insert_html_element(tb, tok);
            tb->mode = InsertionMode::InColumnGroup;
            return true;
        }
        if (a == GRAVITY_ATOM_COL) {
            clear_stack_back_to_table_context(tb);
            GravityHtmlToken cg{};
            cg.kind = GRAVITY_HTML_TOK_START_TAG;
            cg.tag_name = gravity_str_from_cstr("colgroup");
            insert_html_element(tb, &cg);
            tb->mode = InsertionMode::InColumnGroup;
            return process_in_html(tb, tok);
        }
        if (a == GRAVITY_ATOM_TBODY || a == GRAVITY_ATOM_TFOOT || a == GRAVITY_ATOM_THEAD) {
            clear_stack_back_to_table_context(tb);
            insert_html_element(tb, tok);
            tb->mode = InsertionMode::InTableBody;
            return true;
        }
        if (a == GRAVITY_ATOM_TD || a == GRAVITY_ATOM_TH || a == GRAVITY_ATOM_TR) {
            clear_stack_back_to_table_context(tb);
            GravityHtmlToken tbody{};
            tbody.kind = GRAVITY_HTML_TOK_START_TAG;
            tbody.tag_name = gravity_str_from_cstr("tbody");
            insert_html_element(tb, &tbody);
            tb->mode = InsertionMode::InTableBody;
            return process_in_html(tb, tok);
        }
        if (a == GRAVITY_ATOM_TABLE) {
            record_tree_error(tb);
            if (!is_in_scope(tb, GRAVITY_ATOM_TABLE, ScopeKind::Table)) {
                return true;
            }
            pop_until(tb, GRAVITY_NS_HTML, GRAVITY_ATOM_TABLE);
            reset_insertion_mode_appropriately(tb);
            return process_in_html(tb, tok);
        }
        if (a == GRAVITY_ATOM_STYLE || a == GRAVITY_ATOM_SCRIPT || a == GRAVITY_ATOM_TEMPLATE) {
            return handle_in_head_rules(tb, tok);
        }
        if (a == GRAVITY_ATOM_INPUT) {
            bool is_hidden = false;
            for (size_t i = 0U; i < tok->attr_count; ++i) {
                if (std::string_view(tok->attrs[i].name.data, tok->attrs[i].name.length) == "type" &&
                    gravity_str_eq_ascii_ci(tok->attrs[i].value, gravity_str_from_cstr("hidden"))) {
                    is_hidden = true;
                    break;
                }
            }
            if (!is_hidden) {
                return table_anything_else(tb, tok);
            }
            record_tree_error(tb);
            insert_html_element(tb, tok);
            if (!tb->open_elements.empty()) {
                tb->open_elements.pop_back();
            }
            return true;
        }
        if (a == GRAVITY_ATOM_FORM) {
            record_tree_error(tb);
            bool has_tpl = tb->is_fragment && tb->context_element != GRAVITY_NODE_INVALID &&
                           gravity_dom_node_local_name(tb->doc, tb->context_element) == GRAVITY_ATOM_TEMPLATE;
            for (GravityNodeId n : tb->open_elements) {
                if (gravity_dom_node_namespace(tb->doc, n) == GRAVITY_NS_HTML &&
                    gravity_dom_node_local_name(tb->doc, n) == GRAVITY_ATOM_TEMPLATE) {
                    has_tpl = true;
                    break;
                }
            }
            if (tb->form_pointer != GRAVITY_NODE_INVALID && !has_tpl) {
                return true;
            }
            const GravityNodeId form_node = insert_html_element(tb, tok);
            if (!has_tpl) {
                tb->form_pointer = form_node;
            }
            if (!tb->open_elements.empty()) {
                tb->open_elements.pop_back();
            }
            return true;
        }
        return table_anything_else(tb, tok);
    }
    if (tok->kind == GRAVITY_HTML_TOK_END_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a == GRAVITY_ATOM_TABLE) {
            if (!is_in_scope(tb, GRAVITY_ATOM_TABLE, ScopeKind::Table)) {
                record_tree_error(tb);
                return true;
            }
            pop_until(tb, GRAVITY_NS_HTML, GRAVITY_ATOM_TABLE);
            reset_insertion_mode_appropriately(tb);
            return true;
        }
        if (a == GRAVITY_ATOM_BODY || a == GRAVITY_ATOM_CAPTION || a == GRAVITY_ATOM_COL ||
            a == GRAVITY_ATOM_COLGROUP || a == GRAVITY_ATOM_HTML || a == GRAVITY_ATOM_TBODY ||
            a == GRAVITY_ATOM_TD || a == GRAVITY_ATOM_TFOOT || a == GRAVITY_ATOM_TH ||
            a == GRAVITY_ATOM_THEAD || a == GRAVITY_ATOM_TR) {
            record_tree_error(tb);
            return true;
        }
        if (a == GRAVITY_ATOM_TEMPLATE) {
            return handle_in_head_rules(tb, tok);
        }
        return table_anything_else(tb, tok);
    }
    return table_anything_else(tb, tok);
}

bool handle_in_table_text(TreeBuilder* tb, const GravityHtmlToken* tok) {
    if (tok->kind == GRAVITY_HTML_TOK_CHARACTER) {
        for (size_t i = 0U; i < tok->data.length; ++i) {
            const char ch = tok->data.data[i];
            if (ch == '\0') {
                record_tree_error(tb);
            } else {
                tb->pending_table_text.push_back(ch);
            }
        }
        return true;
    }
    bool has_non_ws = false;
    for (char ch : tb->pending_table_text) {
        if (ch != '\t' && ch != '\n' && ch != '\f' && ch != '\r' && ch != ' ') {
            has_non_ws = true;
            break;
        }
    }
    if (has_non_ws) {
        record_tree_error(tb);
        GravityHtmlToken pending_tok{};
        pending_tok.kind = GRAVITY_HTML_TOK_CHARACTER;
        pending_tok.data = GravityStrSpan{tb->pending_table_text.data(), tb->pending_table_text.size()};
        tb->foster_parenting = true;
        process_in_body(tb, &pending_tok);
        tb->foster_parenting = false;
    } else if (!tb->pending_table_text.empty()) {
        insert_character_span(tb, tb->pending_table_text.data(), tb->pending_table_text.size());
    }
    tb->pending_table_text.clear();
    tb->mode = tb->original_mode;
    return process_in_html(tb, tok);
}

bool handle_in_caption(TreeBuilder* tb, const GravityHtmlToken* tok) {
    if (tok->kind == GRAVITY_HTML_TOK_END_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a == GRAVITY_ATOM_CAPTION) {
            if (!is_in_scope(tb, GRAVITY_ATOM_CAPTION, ScopeKind::Table)) {
                record_tree_error(tb);
                return true;
            }
            generate_implied_end_tags(tb);
            if (gravity_dom_node_local_name(tb->doc, tb->current_node()) != GRAVITY_ATOM_CAPTION) {
                record_tree_error(tb);
            }
            pop_until(tb, GRAVITY_NS_HTML, GRAVITY_ATOM_CAPTION);
            clear_active_formatting_to_marker(tb);
            tb->mode = InsertionMode::InTable;
            return true;
        }
        if (a == GRAVITY_ATOM_TABLE) {
            if (!is_in_scope(tb, GRAVITY_ATOM_CAPTION, ScopeKind::Table)) {
                record_tree_error(tb);
                return true;
            }
            generate_implied_end_tags(tb);
            pop_until(tb, GRAVITY_NS_HTML, GRAVITY_ATOM_CAPTION);
            clear_active_formatting_to_marker(tb);
            tb->mode = InsertionMode::InTable;
            return process_in_html(tb, tok);
        }
        if (a == GRAVITY_ATOM_BODY || a == GRAVITY_ATOM_COL || a == GRAVITY_ATOM_COLGROUP ||
            a == GRAVITY_ATOM_HTML || a == GRAVITY_ATOM_TBODY || a == GRAVITY_ATOM_TD ||
            a == GRAVITY_ATOM_TFOOT || a == GRAVITY_ATOM_TH || a == GRAVITY_ATOM_THEAD ||
            a == GRAVITY_ATOM_TR) {
            record_tree_error(tb);
            return true;
        }
    }
    if (tok->kind == GRAVITY_HTML_TOK_START_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a == GRAVITY_ATOM_CAPTION || a == GRAVITY_ATOM_COL || a == GRAVITY_ATOM_COLGROUP ||
            a == GRAVITY_ATOM_TBODY || a == GRAVITY_ATOM_TD || a == GRAVITY_ATOM_TFOOT ||
            a == GRAVITY_ATOM_TH || a == GRAVITY_ATOM_THEAD || a == GRAVITY_ATOM_TR) {
            if (!is_in_scope(tb, GRAVITY_ATOM_CAPTION, ScopeKind::Table)) {
                record_tree_error(tb);
                return true;
            }
            generate_implied_end_tags(tb);
            pop_until(tb, GRAVITY_NS_HTML, GRAVITY_ATOM_CAPTION);
            clear_active_formatting_to_marker(tb);
            tb->mode = InsertionMode::InTable;
            return process_in_html(tb, tok);
        }
    }
    return process_in_body(tb, tok);
}

bool handle_in_colgroup(TreeBuilder* tb, const GravityHtmlToken* tok) {
    if (tok->kind == GRAVITY_HTML_TOK_CHARACTER) {
        size_t ws = 0U;
        while (ws < tok->data.length) {
            const char ch = tok->data.data[ws];
            if (ch != '\t' && ch != '\n' && ch != '\f' && ch != '\r' && ch != ' ') {
                break;
            }
            ++ws;
        }
        if (ws > 0U) {
            insert_character_span(tb, tok->data.data, ws);
        }
        if (ws == tok->data.length) {
            return true;
        }
        GravityHtmlToken rest = *tok;
        rest.data = GravityStrSpan{tok->data.data + ws, tok->data.length - ws};
        if (gravity_dom_node_local_name(tb->doc, tb->current_node()) != GRAVITY_ATOM_COLGROUP) {
            record_tree_error(tb);
            return true;
        }
        tb->open_elements.pop_back();
        tb->mode = InsertionMode::InTable;
        return process_in_html(tb, &rest);
    }
    if (tok->kind == GRAVITY_HTML_TOK_COMMENT) {
        insert_comment_node(tb, tok);
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_PROCESSING_INSTRUCTION) {
        insert_pi_node(tb, tok);
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_DOCTYPE) {
        record_tree_error(tb);
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_EOF) {
        return process_in_body(tb, tok);
    }
    if (tok->kind == GRAVITY_HTML_TOK_START_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a == GRAVITY_ATOM_HTML) {
            return process_in_body(tb, tok);
        }
        if (a == GRAVITY_ATOM_COL) {
            insert_html_element(tb, tok);
            if (!tb->open_elements.empty()) {
                tb->open_elements.pop_back();
            }
            return true;
        }
        if (a == GRAVITY_ATOM_TEMPLATE) {
            return handle_in_head_rules(tb, tok);
        }
    }
    if (tok->kind == GRAVITY_HTML_TOK_END_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a == GRAVITY_ATOM_COLGROUP) {
            if (gravity_dom_node_local_name(tb->doc, tb->current_node()) != GRAVITY_ATOM_COLGROUP) {
                record_tree_error(tb);
                return true;
            }
            tb->open_elements.pop_back();
            tb->mode = InsertionMode::InTable;
            return true;
        }
        if (a == GRAVITY_ATOM_COL) {
            record_tree_error(tb);
            return true;
        }
        if (a == GRAVITY_ATOM_TEMPLATE) {
            return handle_in_head_rules(tb, tok);
        }
    }
    if (gravity_dom_node_local_name(tb->doc, tb->current_node()) != GRAVITY_ATOM_COLGROUP) {
        record_tree_error(tb);
        return true;
    }
    tb->open_elements.pop_back();
    tb->mode = InsertionMode::InTable;
    return process_in_html(tb, tok);
}

bool handle_in_table_body(TreeBuilder* tb, const GravityHtmlToken* tok) {
    if (tok->kind == GRAVITY_HTML_TOK_START_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a == GRAVITY_ATOM_TR) {
            clear_stack_back_to_table_body_context(tb);
            insert_html_element(tb, tok);
            tb->mode = InsertionMode::InRow;
            return true;
        }
        if (a == GRAVITY_ATOM_TH || a == GRAVITY_ATOM_TD) {
            record_tree_error(tb);
            clear_stack_back_to_table_body_context(tb);
            GravityHtmlToken tr_tok{};
            tr_tok.kind = GRAVITY_HTML_TOK_START_TAG;
            tr_tok.tag_name = gravity_str_from_cstr("tr");
            insert_html_element(tb, &tr_tok);
            tb->mode = InsertionMode::InRow;
            return process_in_html(tb, tok);
        }
        if (a == GRAVITY_ATOM_CAPTION || a == GRAVITY_ATOM_COL || a == GRAVITY_ATOM_COLGROUP ||
            a == GRAVITY_ATOM_TBODY || a == GRAVITY_ATOM_TFOOT || a == GRAVITY_ATOM_THEAD) {
            if (!is_in_scope(tb, GRAVITY_ATOM_TBODY, ScopeKind::Table) &&
                !is_in_scope(tb, GRAVITY_ATOM_THEAD, ScopeKind::Table) &&
                !is_in_scope(tb, GRAVITY_ATOM_TFOOT, ScopeKind::Table)) {
                record_tree_error(tb);
                return true;
            }
            clear_stack_back_to_table_body_context(tb);
            if (!tb->open_elements.empty()) {
                tb->open_elements.pop_back();
            }
            tb->mode = InsertionMode::InTable;
            return process_in_html(tb, tok);
        }
    }
    if (tok->kind == GRAVITY_HTML_TOK_END_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a == GRAVITY_ATOM_TBODY || a == GRAVITY_ATOM_TFOOT || a == GRAVITY_ATOM_THEAD) {
            if (!is_in_scope(tb, a, ScopeKind::Table)) {
                record_tree_error(tb);
                return true;
            }
            clear_stack_back_to_table_body_context(tb);
            if (!tb->open_elements.empty()) {
                tb->open_elements.pop_back();
            }
            tb->mode = InsertionMode::InTable;
            return true;
        }
        if (a == GRAVITY_ATOM_TABLE) {
            if (!is_in_scope(tb, GRAVITY_ATOM_TBODY, ScopeKind::Table) &&
                !is_in_scope(tb, GRAVITY_ATOM_THEAD, ScopeKind::Table) &&
                !is_in_scope(tb, GRAVITY_ATOM_TFOOT, ScopeKind::Table)) {
                record_tree_error(tb);
                return true;
            }
            clear_stack_back_to_table_body_context(tb);
            if (!tb->open_elements.empty()) {
                tb->open_elements.pop_back();
            }
            tb->mode = InsertionMode::InTable;
            return process_in_html(tb, tok);
        }
        if (a == GRAVITY_ATOM_BODY || a == GRAVITY_ATOM_CAPTION || a == GRAVITY_ATOM_COL ||
            a == GRAVITY_ATOM_COLGROUP || a == GRAVITY_ATOM_HTML || a == GRAVITY_ATOM_TD ||
            a == GRAVITY_ATOM_TH || a == GRAVITY_ATOM_TR) {
            record_tree_error(tb);
            return true;
        }
    }
    return handle_in_table(tb, tok);
}

bool handle_in_row(TreeBuilder* tb, const GravityHtmlToken* tok) {
    if (tok->kind == GRAVITY_HTML_TOK_START_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a == GRAVITY_ATOM_TH || a == GRAVITY_ATOM_TD) {
            clear_stack_back_to_table_row_context(tb);
            insert_html_element(tb, tok);
            tb->mode = InsertionMode::InCell;
            push_active_formatting_marker(tb);
            return true;
        }
        if (a == GRAVITY_ATOM_CAPTION || a == GRAVITY_ATOM_COL || a == GRAVITY_ATOM_COLGROUP ||
            a == GRAVITY_ATOM_TBODY || a == GRAVITY_ATOM_TFOOT || a == GRAVITY_ATOM_THEAD ||
            a == GRAVITY_ATOM_TR) {
            if (!is_in_scope(tb, GRAVITY_ATOM_TR, ScopeKind::Table)) {
                record_tree_error(tb);
                return true;
            }
            clear_stack_back_to_table_row_context(tb);
            if (!tb->open_elements.empty()) {
                tb->open_elements.pop_back();
            }
            tb->mode = InsertionMode::InTableBody;
            return process_in_html(tb, tok);
        }
    }
    if (tok->kind == GRAVITY_HTML_TOK_END_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a == GRAVITY_ATOM_TR) {
            if (!is_in_scope(tb, GRAVITY_ATOM_TR, ScopeKind::Table)) {
                record_tree_error(tb);
                return true;
            }
            clear_stack_back_to_table_row_context(tb);
            if (!tb->open_elements.empty()) {
                tb->open_elements.pop_back();
            }
            tb->mode = InsertionMode::InTableBody;
            return true;
        }
        if (a == GRAVITY_ATOM_TABLE) {
            if (!is_in_scope(tb, GRAVITY_ATOM_TR, ScopeKind::Table)) {
                record_tree_error(tb);
                return true;
            }
            clear_stack_back_to_table_row_context(tb);
            if (!tb->open_elements.empty()) {
                tb->open_elements.pop_back();
            }
            tb->mode = InsertionMode::InTableBody;
            return process_in_html(tb, tok);
        }
        if (a == GRAVITY_ATOM_TBODY || a == GRAVITY_ATOM_TFOOT || a == GRAVITY_ATOM_THEAD) {
            if (!is_in_scope(tb, a, ScopeKind::Table) ||
                !is_in_scope(tb, GRAVITY_ATOM_TR, ScopeKind::Table)) {
                record_tree_error(tb);
                return true;
            }
            clear_stack_back_to_table_row_context(tb);
            if (!tb->open_elements.empty()) {
                tb->open_elements.pop_back();
            }
            tb->mode = InsertionMode::InTableBody;
            return process_in_html(tb, tok);
        }
        if (a == GRAVITY_ATOM_BODY || a == GRAVITY_ATOM_CAPTION || a == GRAVITY_ATOM_COL ||
            a == GRAVITY_ATOM_COLGROUP || a == GRAVITY_ATOM_HTML || a == GRAVITY_ATOM_TD ||
            a == GRAVITY_ATOM_TH) {
            record_tree_error(tb);
            return true;
        }
    }
    return handle_in_table(tb, tok);
}

bool handle_in_cell(TreeBuilder* tb, const GravityHtmlToken* tok) {
    if (tok->kind == GRAVITY_HTML_TOK_END_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a == GRAVITY_ATOM_TD || a == GRAVITY_ATOM_TH) {
            if (!is_in_scope(tb, a, ScopeKind::Table)) {
                record_tree_error(tb);
                return true;
            }
            generate_implied_end_tags(tb);
            if (gravity_dom_node_local_name(tb->doc, tb->current_node()) != a) {
                record_tree_error(tb);
            }
            pop_until(tb, GRAVITY_NS_HTML, a);
            clear_active_formatting_to_marker(tb);
            tb->mode = InsertionMode::InRow;
            return true;
        }
        if (a == GRAVITY_ATOM_BODY || a == GRAVITY_ATOM_CAPTION || a == GRAVITY_ATOM_COL ||
            a == GRAVITY_ATOM_COLGROUP || a == GRAVITY_ATOM_HTML) {
            record_tree_error(tb);
            return true;
        }
        if (a == GRAVITY_ATOM_TABLE || a == GRAVITY_ATOM_TBODY || a == GRAVITY_ATOM_TFOOT ||
            a == GRAVITY_ATOM_THEAD || a == GRAVITY_ATOM_TR) {
            if (!is_in_scope(tb, a, ScopeKind::Table)) {
                record_tree_error(tb);
                return true;
            }
            close_cell(tb);
            return process_in_html(tb, tok);
        }
    }
    if (tok->kind == GRAVITY_HTML_TOK_START_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a == GRAVITY_ATOM_CAPTION || a == GRAVITY_ATOM_COL || a == GRAVITY_ATOM_COLGROUP ||
            a == GRAVITY_ATOM_TBODY || a == GRAVITY_ATOM_TD || a == GRAVITY_ATOM_TFOOT ||
            a == GRAVITY_ATOM_TH || a == GRAVITY_ATOM_THEAD || a == GRAVITY_ATOM_TR) {
            if (!is_in_scope(tb, GRAVITY_ATOM_TD, ScopeKind::Table) &&
                !is_in_scope(tb, GRAVITY_ATOM_TH, ScopeKind::Table)) {
                record_tree_error(tb);
                return true;
            }
            close_cell(tb);
            return process_in_html(tb, tok);
        }
    }
    return process_in_body(tb, tok);
}

} /* namespace */

bool process_table_modes(TreeBuilder* tb, const GravityHtmlToken* tok) {
    switch (tb->mode) {
        case InsertionMode::InTable: return handle_in_table(tb, tok);
        case InsertionMode::InTableText: return handle_in_table_text(tb, tok);
        case InsertionMode::InCaption: return handle_in_caption(tb, tok);
        case InsertionMode::InColumnGroup: return handle_in_colgroup(tb, tok);
        case InsertionMode::InTableBody: return handle_in_table_body(tb, tok);
        case InsertionMode::InRow: return handle_in_row(tb, tok);
        case InsertionMode::InCell: return handle_in_cell(tb, tok);
        default: return true;
    }
}

} /* namespace gravity::html_internal */
