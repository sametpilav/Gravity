#include "tree_state.hpp"

#include <cstring>

namespace gravity::html_internal {

namespace {

bool is_heading_atom(GravityAtom a) noexcept {
    return a == GRAVITY_ATOM_H1 || a == GRAVITY_ATOM_H2 || a == GRAVITY_ATOM_H3 ||
           a == GRAVITY_ATOM_H4 || a == GRAVITY_ATOM_H5 || a == GRAVITY_ATOM_H6;
}

void merge_attrs_onto_element(TreeBuilder* tb, GravityNodeId target, const GravityHtmlToken* tok) {
    if (target == GRAVITY_NODE_INVALID) {
        return;
    }
    for (size_t i = 0U; i < tok->attr_count; ++i) {
        const GravityAtom natom = gravity_atom_intern(
            tb->atoms, tok->attrs[i].name.data, tok->attrs[i].name.length);
        gravity_dom_element_add_attr_if_missing(
            tb->doc,
            target,
            GRAVITY_NS_NONE,
            GRAVITY_ATOM_INVALID,
            natom,
            tok->attrs[i].value.data,
            tok->attrs[i].value.length);
    }
}

bool any_open_unclosed_requires_eof_error(const TreeBuilder* tb) noexcept {
    for (GravityNodeId n : tb->open_elements) {
        if (gravity_dom_node_namespace(tb->doc, n) != GRAVITY_NS_HTML) {
            return true;
        }
        const GravityAtom a = gravity_dom_node_local_name(tb->doc, n);
        if (a != GRAVITY_ATOM_DD && a != GRAVITY_ATOM_DT && a != GRAVITY_ATOM_LI &&
            a != GRAVITY_ATOM_OPTGROUP && a != GRAVITY_ATOM_OPTION && a != GRAVITY_ATOM_P &&
            a != GRAVITY_ATOM_RB && a != GRAVITY_ATOM_RP && a != GRAVITY_ATOM_RT &&
            a != GRAVITY_ATOM_RTC && a != GRAVITY_ATOM_TBODY && a != GRAVITY_ATOM_TD &&
            a != GRAVITY_ATOM_TFOOT && a != GRAVITY_ATOM_TH && a != GRAVITY_ATOM_THEAD &&
            a != GRAVITY_ATOM_TR && a != GRAVITY_ATOM_BODY && a != GRAVITY_ATOM_HTML) {
            return true;
        }
    }
    return false;
}

bool stack_has_atom(const TreeBuilder* tb, GravityAtom target) noexcept {
    for (GravityNodeId n : tb->open_elements) {
        if (gravity_dom_node_namespace(tb->doc, n) == GRAVITY_NS_HTML &&
            gravity_dom_node_local_name(tb->doc, n) == target) {
            return true;
        }
    }
    return false;
}

bool in_template_context(const TreeBuilder* tb) noexcept {
    if (stack_has_atom(tb, GRAVITY_ATOM_TEMPLATE)) {
        return true;
    }
    return tb->is_fragment && tb->context_element != GRAVITY_NODE_INVALID &&
           gravity_dom_node_namespace(tb->doc, tb->context_element) == GRAVITY_NS_HTML &&
           gravity_dom_node_local_name(tb->doc, tb->context_element) == GRAVITY_ATOM_TEMPLATE;
}

void close_active_p_if_in_button_scope(TreeBuilder* tb) {
    if (is_in_scope(tb, GRAVITY_ATOM_P, ScopeKind::Button)) {
        close_p_element(tb);
    }
}

void handle_in_body_characters(TreeBuilder* tb, const GravityHtmlToken* tok) {
    std::string cleaned;
    cleaned.reserve(tok->data.length);
    for (size_t i = 0U; i < tok->data.length; ++i) {
        const char ch = tok->data.data[i];
        if (ch == '\0') {
            record_tree_error(tb);
            continue;
        }
        cleaned.push_back(ch);
    }
    if (cleaned.empty()) {
        return;
    }
    reconstruct_active_formatting(tb);
    for (char ch : cleaned) {
        if (ch != '\t' && ch != '\n' && ch != '\f' && ch != '\r' && ch != ' ') {
            tb->frameset_ok = false;
            break;
        }
    }
    insert_character_span(tb, cleaned.data(), cleaned.size());
}

bool handle_in_body_start_tag(TreeBuilder* tb, const GravityHtmlToken* tok, GravityAtom a) {
    if (a == GRAVITY_ATOM_HTML) {
        record_tree_error(tb);
        if (!stack_has_atom(tb, GRAVITY_ATOM_TEMPLATE) && !tb->open_elements.empty()) {
            merge_attrs_onto_element(tb, tb->open_elements[0], tok);
        }
        return true;
    }
    if (a == GRAVITY_ATOM_BASE || a == GRAVITY_ATOM_BASEFONT || a == GRAVITY_ATOM_BGSOUND ||
        a == GRAVITY_ATOM_LINK || a == GRAVITY_ATOM_META || a == GRAVITY_ATOM_NOFRAMES ||
        a == GRAVITY_ATOM_SCRIPT || a == GRAVITY_ATOM_STYLE || a == GRAVITY_ATOM_TEMPLATE ||
        a == GRAVITY_ATOM_TITLE) {
        return handle_in_head_rules(tb, tok);
    }
    if (a == GRAVITY_ATOM_BODY) {
        record_tree_error(tb);
        if (tb->open_elements.size() <= 1U ||
            gravity_dom_node_local_name(tb->doc, tb->open_elements[1]) != GRAVITY_ATOM_BODY ||
            stack_has_atom(tb, GRAVITY_ATOM_TEMPLATE)) {
            return true;
        }
        tb->frameset_ok = false;
        merge_attrs_onto_element(tb, tb->open_elements[1], tok);
        return true;
    }
    if (a == GRAVITY_ATOM_FRAMESET) {
        record_tree_error(tb);
        if (tb->open_elements.size() <= 1U ||
            gravity_dom_node_local_name(tb->doc, tb->open_elements[1]) != GRAVITY_ATOM_BODY ||
            !tb->frameset_ok) {
            return true;
        }
        const GravityNodeId body = tb->open_elements[1];
        if (gravity_dom_node_parent(tb->doc, body) != GRAVITY_NODE_INVALID) {
            gravity_dom_remove_child(tb->doc, body);
        }
        while (tb->open_elements.size() > 1U) {
            tb->open_elements.pop_back();
        }
        insert_html_element(tb, tok);
        tb->mode = InsertionMode::InFrameset;
        return true;
    }
    if (a == GRAVITY_ATOM_ADDRESS || a == GRAVITY_ATOM_ARTICLE || a == GRAVITY_ATOM_ASIDE ||
        a == GRAVITY_ATOM_BLOCKQUOTE || a == GRAVITY_ATOM_CENTER || a == GRAVITY_ATOM_DETAILS ||
        a == GRAVITY_ATOM_DIALOG || a == GRAVITY_ATOM_DIR || a == GRAVITY_ATOM_DIV ||
        a == GRAVITY_ATOM_DL || a == GRAVITY_ATOM_FIELDSET || a == GRAVITY_ATOM_FIGCAPTION ||
        a == GRAVITY_ATOM_FIGURE || a == GRAVITY_ATOM_FOOTER || a == GRAVITY_ATOM_HEADER ||
        a == GRAVITY_ATOM_HGROUP || a == GRAVITY_ATOM_MAIN || a == GRAVITY_ATOM_MENU ||
        a == GRAVITY_ATOM_NAV || a == GRAVITY_ATOM_OL || a == GRAVITY_ATOM_P ||
        a == GRAVITY_ATOM_SEARCH || a == GRAVITY_ATOM_SECTION || a == GRAVITY_ATOM_SUMMARY ||
        a == GRAVITY_ATOM_UL) {
        close_active_p_if_in_button_scope(tb);
        insert_html_element(tb, tok);
        return true;
    }
    if (is_heading_atom(a)) {
        close_active_p_if_in_button_scope(tb);
        const GravityNodeId cur = tb->current_node();
        if (gravity_dom_node_namespace(tb->doc, cur) == GRAVITY_NS_HTML &&
            is_heading_atom(gravity_dom_node_local_name(tb->doc, cur))) {
            record_tree_error(tb);
            tb->open_elements.pop_back();
        }
        insert_html_element(tb, tok);
        return true;
    }
    if (a == GRAVITY_ATOM_PRE || a == GRAVITY_ATOM_LISTING) {
        close_active_p_if_in_button_scope(tb);
        insert_html_element(tb, tok);
        tb->ignore_next_lf = true;
        tb->frameset_ok = false;
        return true;
    }
    if (a == GRAVITY_ATOM_FORM) {
        const bool has_tpl = in_template_context(tb);
        if (tb->form_pointer != GRAVITY_NODE_INVALID && !has_tpl) {
            record_tree_error(tb);
            return true;
        }
        close_active_p_if_in_button_scope(tb);
        const GravityNodeId f = insert_html_element(tb, tok);
        if (!has_tpl) {
            tb->form_pointer = f;
        }
        return true;
    }
    if (a == GRAVITY_ATOM_LI) {
        tb->frameset_ok = false;
        for (size_t i = tb->open_elements.size(); i > 0U; --i) {
            const GravityNodeId node = tb->open_elements[i - 1U];
            const GravityNamespace ns = gravity_dom_node_namespace(tb->doc, node);
            const GravityAtom na = gravity_dom_node_local_name(tb->doc, node);
            if (ns == GRAVITY_NS_HTML && na == GRAVITY_ATOM_LI) {
                generate_implied_end_tags(tb, GRAVITY_ATOM_LI);
                if (gravity_dom_node_local_name(tb->doc, tb->current_node()) != GRAVITY_ATOM_LI) {
                    record_tree_error(tb);
                }
                pop_until(tb, GRAVITY_NS_HTML, GRAVITY_ATOM_LI);
                break;
            }
            if (is_special_element(ns, na) &&
                !(ns == GRAVITY_NS_HTML &&
                  (na == GRAVITY_ATOM_ADDRESS || na == GRAVITY_ATOM_DIV || na == GRAVITY_ATOM_P))) {
                break;
            }
        }
        close_active_p_if_in_button_scope(tb);
        insert_html_element(tb, tok);
        return true;
    }
    if (a == GRAVITY_ATOM_DD || a == GRAVITY_ATOM_DT) {
        tb->frameset_ok = false;
        for (size_t i = tb->open_elements.size(); i > 0U; --i) {
            const GravityNodeId node = tb->open_elements[i - 1U];
            const GravityNamespace ns = gravity_dom_node_namespace(tb->doc, node);
            const GravityAtom na = gravity_dom_node_local_name(tb->doc, node);
            if (ns == GRAVITY_NS_HTML && (na == GRAVITY_ATOM_DD || na == GRAVITY_ATOM_DT)) {
                generate_implied_end_tags(tb, na);
                if (gravity_dom_node_local_name(tb->doc, tb->current_node()) != na) {
                    record_tree_error(tb);
                }
                const GravityAtom targets[2] = {GRAVITY_ATOM_DD, GRAVITY_ATOM_DT};
                pop_until_any(tb, targets, 2U);
                break;
            }
            if (is_special_element(ns, na) &&
                !(ns == GRAVITY_NS_HTML &&
                  (na == GRAVITY_ATOM_ADDRESS || na == GRAVITY_ATOM_DIV || na == GRAVITY_ATOM_P))) {
                break;
            }
        }
        close_active_p_if_in_button_scope(tb);
        insert_html_element(tb, tok);
        return true;
    }
    if (a == GRAVITY_ATOM_PLAINTEXT) {
        close_active_p_if_in_button_scope(tb);
        insert_html_element(tb, tok);
        gravity_html_tokenizer_set_state(tb->tokenizer, GRAVITY_TOK_PLAINTEXT);
        return true;
    }
    if (a == GRAVITY_ATOM_BUTTON) {
        if (is_in_scope(tb, GRAVITY_ATOM_BUTTON, ScopeKind::Default)) {
            record_tree_error(tb);
            generate_implied_end_tags(tb);
            pop_until(tb, GRAVITY_NS_HTML, GRAVITY_ATOM_BUTTON);
        }
        reconstruct_active_formatting(tb);
        insert_html_element(tb, tok);
        tb->frameset_ok = false;
        return true;
    }
    if (a == GRAVITY_ATOM_A) {
        for (size_t i = tb->active_formatting.size(); i > 0U; --i) {
            const auto& e = tb->active_formatting[i - 1U];
            if (e.is_marker) {
                break;
            }
            if (e.ns == GRAVITY_NS_HTML && e.atom == GRAVITY_ATOM_A) {
                record_tree_error(tb);
                const GravityNodeId existing = e.node;
                run_adoption_agency(tb, GRAVITY_ATOM_A, tok);
                for (size_t j = 0U; j < tb->active_formatting.size(); ++j) {
                    if (!tb->active_formatting[j].is_marker && tb->active_formatting[j].node == existing) {
                        tb->active_formatting.erase(
                            tb->active_formatting.begin() + static_cast<std::ptrdiff_t>(j));
                        break;
                    }
                }
                for (size_t j = 0U; j < tb->open_elements.size(); ++j) {
                    if (tb->open_elements[j] == existing) {
                        tb->open_elements.erase(
                            tb->open_elements.begin() + static_cast<std::ptrdiff_t>(j));
                        break;
                    }
                }
                break;
            }
        }
        reconstruct_active_formatting(tb);
        const GravityNodeId elem = insert_html_element(tb, tok);
        if (elem != GRAVITY_NODE_INVALID) {
            push_active_formatting(tb, elem, tok);
        }
        return true;
    }
    if (a == GRAVITY_ATOM_NOBR) {
        reconstruct_active_formatting(tb);
        if (is_in_scope(tb, GRAVITY_ATOM_NOBR, ScopeKind::Default)) {
            record_tree_error(tb);
            run_adoption_agency(tb, GRAVITY_ATOM_NOBR, tok);
            reconstruct_active_formatting(tb);
        }
        const GravityNodeId elem = insert_html_element(tb, tok);
        if (elem != GRAVITY_NODE_INVALID) {
            push_active_formatting(tb, elem, tok);
        }
        return true;
    }
    if (a == GRAVITY_ATOM_NOBR) {
        reconstruct_active_formatting(tb);
        if (is_in_scope(tb, GRAVITY_ATOM_NOBR, ScopeKind::Default)) {
            record_tree_error(tb);
            run_adoption_agency(tb, GRAVITY_ATOM_NOBR, tok);
            reconstruct_active_formatting(tb);
        }
        const GravityNodeId elem = insert_html_element(tb, tok);
        if (elem != GRAVITY_NODE_INVALID) {
            push_active_formatting(tb, elem, tok);
        }
        return true;
    }
    if (is_formatting_element(GRAVITY_NS_HTML, a)) {
        reconstruct_active_formatting(tb);
        const GravityNodeId elem = insert_html_element(tb, tok);
        if (elem != GRAVITY_NODE_INVALID) {
            push_active_formatting(tb, elem, tok);
        }
        return true;
    }
    if (a == GRAVITY_ATOM_APPLET || a == GRAVITY_ATOM_MARQUEE || a == GRAVITY_ATOM_OBJECT) {
        reconstruct_active_formatting(tb);
        insert_html_element(tb, tok);
        push_active_formatting_marker(tb);
        tb->frameset_ok = false;
        return true;
    }
    if (a == GRAVITY_ATOM_TABLE) {
        if (gravity_document_quirks_mode(tb->doc) != GRAVITY_QUIRKS_YES) {
            close_active_p_if_in_button_scope(tb);
        }
        insert_html_element(tb, tok);
        tb->frameset_ok = false;
        tb->mode = InsertionMode::InTable;
        return true;
    }
    if (a == GRAVITY_ATOM_AREA || a == GRAVITY_ATOM_BR || a == GRAVITY_ATOM_EMBED ||
        a == GRAVITY_ATOM_IMG || a == GRAVITY_ATOM_KEYGEN || a == GRAVITY_ATOM_WBR) {
        reconstruct_active_formatting(tb);
        insert_html_element(tb, tok);
        if (!tb->open_elements.empty()) {
            tb->open_elements.pop_back();
        }
        tb->frameset_ok = false;
        return true;
    }
    if (a == GRAVITY_ATOM_INPUT) {
        reconstruct_active_formatting(tb);
        insert_html_element(tb, tok);
        if (!tb->open_elements.empty()) {
            tb->open_elements.pop_back();
        }
        bool is_hidden = false;
        for (size_t i = 0U; i < tok->attr_count; ++i) {
            if (std::string_view(tok->attrs[i].name.data, tok->attrs[i].name.length) == "type" &&
                gravity_str_eq_ascii_ci(tok->attrs[i].value, gravity_str_from_cstr("hidden"))) {
                is_hidden = true;
                break;
            }
        }
        if (!is_hidden) {
            tb->frameset_ok = false;
        }
        return true;
    }
    if (a == GRAVITY_ATOM_PARAM || a == GRAVITY_ATOM_SOURCE || a == GRAVITY_ATOM_TRACK) {
        insert_html_element(tb, tok);
        if (!tb->open_elements.empty()) {
            tb->open_elements.pop_back();
        }
        return true;
    }
    if (a == GRAVITY_ATOM_HR) {
        close_active_p_if_in_button_scope(tb);
        insert_html_element(tb, tok);
        if (!tb->open_elements.empty()) {
            tb->open_elements.pop_back();
        }
        tb->frameset_ok = false;
        return true;
    }
    if (a == GRAVITY_ATOM_IMAGE) {
        record_tree_error(tb);
        GravityHtmlToken img_tok = *tok;
        img_tok.tag_name = gravity_str_from_cstr("img");
        return handle_in_body_start_tag(tb, &img_tok, GRAVITY_ATOM_IMG);
    }
    if (a == GRAVITY_ATOM_TEXTAREA) {
        insert_html_element(tb, tok);
        tb->ignore_next_lf = true;
        gravity_html_tokenizer_set_state(tb->tokenizer, GRAVITY_TOK_RCDATA);
        tb->original_mode = tb->mode;
        tb->frameset_ok = false;
        tb->mode = InsertionMode::Text;
        return true;
    }
    if (a == GRAVITY_ATOM_XMP) {
        close_active_p_if_in_button_scope(tb);
        reconstruct_active_formatting(tb);
        tb->frameset_ok = false;
        parse_generic_rcdata_or_rawtext(tb, tok, true);
        return true;
    }
    if (a == GRAVITY_ATOM_IFRAME) {
        tb->frameset_ok = false;
        parse_generic_rcdata_or_rawtext(tb, tok, true);
        return true;
    }
    if (a == GRAVITY_ATOM_NOEMBED || (a == GRAVITY_ATOM_NOSCRIPT && tb->scripting_enabled)) {
        parse_generic_rcdata_or_rawtext(tb, tok, true);
        return true;
    }
    if (a == GRAVITY_ATOM_SELECT) {
        reconstruct_active_formatting(tb);
        insert_html_element(tb, tok);
        tb->frameset_ok = false;
        if (tb->mode == InsertionMode::InTable || tb->mode == InsertionMode::InCaption ||
            tb->mode == InsertionMode::InTableBody || tb->mode == InsertionMode::InRow ||
            tb->mode == InsertionMode::InCell) {
            tb->mode = InsertionMode::InSelectInTable;
        } else {
            tb->mode = InsertionMode::InSelect;
        }
        return true;
    }
    if (a == GRAVITY_ATOM_OPTGROUP || a == GRAVITY_ATOM_OPTION) {
        if (!tb->open_elements.empty() &&
            gravity_dom_node_namespace(tb->doc, tb->current_node()) == GRAVITY_NS_HTML &&
            gravity_dom_node_local_name(tb->doc, tb->current_node()) == GRAVITY_ATOM_OPTION) {
            tb->open_elements.pop_back();
        }
        reconstruct_active_formatting(tb);
        insert_html_element(tb, tok);
        return true;
    }
    if (a == GRAVITY_ATOM_RB || a == GRAVITY_ATOM_RTC) {
        if (is_in_scope(tb, GRAVITY_ATOM_RUBY, ScopeKind::Default)) {
            generate_implied_end_tags(tb);
            if (gravity_dom_node_local_name(tb->doc, tb->current_node()) != GRAVITY_ATOM_RUBY) {
                record_tree_error(tb);
            }
        }
        insert_html_element(tb, tok);
        return true;
    }
    if (a == GRAVITY_ATOM_RP || a == GRAVITY_ATOM_RT) {
        if (is_in_scope(tb, GRAVITY_ATOM_RUBY, ScopeKind::Default)) {
            generate_implied_end_tags(tb, GRAVITY_ATOM_RTC);
            const GravityAtom cur_a = gravity_dom_node_local_name(tb->doc, tb->current_node());
            if (cur_a != GRAVITY_ATOM_RTC && cur_a != GRAVITY_ATOM_RUBY) {
                record_tree_error(tb);
            }
        }
        insert_html_element(tb, tok);
        return true;
    }
    if (a == GRAVITY_ATOM_MATH) {
        reconstruct_active_formatting(tb);
        const GravityNodeId elem = insert_foreign_element(tb, tok, GRAVITY_NS_MATHML, false);
        if (elem != GRAVITY_NODE_INVALID && tok->self_closing) {
            tb->open_elements.pop_back();
        }
        return true;
    }
    if (a == GRAVITY_ATOM_SVG) {
        reconstruct_active_formatting(tb);
        const GravityNodeId elem = insert_foreign_element(tb, tok, GRAVITY_NS_SVG, false);
        if (elem != GRAVITY_NODE_INVALID && tok->self_closing) {
            tb->open_elements.pop_back();
        }
        return true;
    }
    if (a == GRAVITY_ATOM_CAPTION || a == GRAVITY_ATOM_COL || a == GRAVITY_ATOM_COLGROUP ||
        a == GRAVITY_ATOM_FRAME || a == GRAVITY_ATOM_HEAD || a == GRAVITY_ATOM_TBODY ||
        a == GRAVITY_ATOM_TD || a == GRAVITY_ATOM_TFOOT || a == GRAVITY_ATOM_TH ||
        a == GRAVITY_ATOM_THEAD || a == GRAVITY_ATOM_TR) {
        record_tree_error(tb);
        return true;
    }
    reconstruct_active_formatting(tb);
    insert_html_element(tb, tok);
    return true;
}

bool handle_in_body_end_tag(TreeBuilder* tb, const GravityHtmlToken* tok, GravityAtom a) {
    if (a == GRAVITY_ATOM_TEMPLATE) {
        return handle_in_head_rules(tb, tok);
    }
    if (a == GRAVITY_ATOM_BODY) {
        if (!is_in_scope(tb, GRAVITY_ATOM_BODY, ScopeKind::Default)) {
            record_tree_error(tb);
            return true;
        }
        if (any_open_unclosed_requires_eof_error(tb)) {
            record_tree_error(tb);
        }
        tb->mode = InsertionMode::AfterBody;
        return true;
    }
    if (a == GRAVITY_ATOM_HTML) {
        if (!is_in_scope(tb, GRAVITY_ATOM_BODY, ScopeKind::Default)) {
            record_tree_error(tb);
            return true;
        }
        if (any_open_unclosed_requires_eof_error(tb)) {
            record_tree_error(tb);
        }
        tb->mode = InsertionMode::AfterBody;
        return process_in_html(tb, tok);
    }
    if (a == GRAVITY_ATOM_ADDRESS || a == GRAVITY_ATOM_ARTICLE || a == GRAVITY_ATOM_ASIDE ||
        a == GRAVITY_ATOM_BLOCKQUOTE || a == GRAVITY_ATOM_BUTTON || a == GRAVITY_ATOM_CENTER ||
        a == GRAVITY_ATOM_DETAILS || a == GRAVITY_ATOM_DIALOG || a == GRAVITY_ATOM_DIR ||
        a == GRAVITY_ATOM_DIV || a == GRAVITY_ATOM_DL || a == GRAVITY_ATOM_FIELDSET ||
        a == GRAVITY_ATOM_FIGCAPTION || a == GRAVITY_ATOM_FIGURE || a == GRAVITY_ATOM_FOOTER ||
        a == GRAVITY_ATOM_HEADER || a == GRAVITY_ATOM_HGROUP || a == GRAVITY_ATOM_LISTING ||
        a == GRAVITY_ATOM_MAIN || a == GRAVITY_ATOM_MENU || a == GRAVITY_ATOM_NAV ||
        a == GRAVITY_ATOM_OL || a == GRAVITY_ATOM_PRE || a == GRAVITY_ATOM_SEARCH ||
        a == GRAVITY_ATOM_SECTION || a == GRAVITY_ATOM_SUMMARY || a == GRAVITY_ATOM_UL) {
        if (!is_in_scope(tb, a, ScopeKind::Default)) {
            record_tree_error(tb);
            return true;
        }
        generate_implied_end_tags(tb);
        if (gravity_dom_node_namespace(tb->doc, tb->current_node()) != GRAVITY_NS_HTML ||
            gravity_dom_node_local_name(tb->doc, tb->current_node()) != a) {
            record_tree_error(tb);
        }
        pop_until(tb, GRAVITY_NS_HTML, a);
        return true;
    }
    if (a == GRAVITY_ATOM_FORM) {
        if (!in_template_context(tb)) {
            const GravityNodeId node = tb->form_pointer;
            tb->form_pointer = GRAVITY_NODE_INVALID;
            if (node == GRAVITY_NODE_INVALID || !is_in_scope(tb, GRAVITY_ATOM_FORM, ScopeKind::Default)) {
                record_tree_error(tb);
                return true;
            }
            generate_implied_end_tags(tb);
            if (tb->current_node() != node) {
                record_tree_error(tb);
            }
            for (size_t i = tb->open_elements.size(); i > 0U; --i) {
                if (tb->open_elements[i - 1U] == node) {
                    tb->open_elements.erase(
                        tb->open_elements.begin() + static_cast<std::ptrdiff_t>(i - 1U));
                    break;
                }
            }
        } else {
            if (!is_in_scope(tb, GRAVITY_ATOM_FORM, ScopeKind::Default)) {
                record_tree_error(tb);
                return true;
            }
            generate_implied_end_tags(tb);
            if (gravity_dom_node_local_name(tb->doc, tb->current_node()) != GRAVITY_ATOM_FORM) {
                record_tree_error(tb);
            }
            pop_until(tb, GRAVITY_NS_HTML, GRAVITY_ATOM_FORM);
        }
        return true;
    }
    if (a == GRAVITY_ATOM_P) {
        if (!is_in_scope(tb, GRAVITY_ATOM_P, ScopeKind::Button)) {
            record_tree_error(tb);
            GravityHtmlToken p_tok{};
            p_tok.kind = GRAVITY_HTML_TOK_START_TAG;
            p_tok.tag_name = gravity_str_from_cstr("p");
            insert_html_element(tb, &p_tok);
        }
        close_p_element(tb);
        return true;
    }
    if (a == GRAVITY_ATOM_LI) {
        if (!is_in_scope(tb, GRAVITY_ATOM_LI, ScopeKind::ListItem)) {
            record_tree_error(tb);
            return true;
        }
        generate_implied_end_tags(tb, GRAVITY_ATOM_LI);
        if (gravity_dom_node_local_name(tb->doc, tb->current_node()) != GRAVITY_ATOM_LI) {
            record_tree_error(tb);
        }
        pop_until(tb, GRAVITY_NS_HTML, GRAVITY_ATOM_LI);
        return true;
    }
    if (a == GRAVITY_ATOM_DD || a == GRAVITY_ATOM_DT) {
        if (!is_in_scope(tb, a, ScopeKind::Default)) {
            record_tree_error(tb);
            return true;
        }
        generate_implied_end_tags(tb, a);
        if (gravity_dom_node_local_name(tb->doc, tb->current_node()) != a) {
            record_tree_error(tb);
        }
        pop_until(tb, GRAVITY_NS_HTML, a);
        return true;
    }
    if (is_heading_atom(a)) {
        bool has_heading = false;
        const GravityAtom headings[6] = {
            GRAVITY_ATOM_H1, GRAVITY_ATOM_H2, GRAVITY_ATOM_H3,
            GRAVITY_ATOM_H4, GRAVITY_ATOM_H5, GRAVITY_ATOM_H6};
        for (GravityAtom h : headings) {
            if (is_in_scope(tb, h, ScopeKind::Default)) {
                has_heading = true;
                break;
            }
        }
        if (!has_heading) {
            record_tree_error(tb);
            return true;
        }
        generate_implied_end_tags(tb);
        if (gravity_dom_node_local_name(tb->doc, tb->current_node()) != a) {
            record_tree_error(tb);
        }
        pop_until_any(tb, headings, 6U);
        return true;
    }
    if (is_formatting_element(GRAVITY_NS_HTML, a)) {
        run_adoption_agency(tb, a, tok);
        return true;
    }
    if (a == GRAVITY_ATOM_APPLET || a == GRAVITY_ATOM_MARQUEE || a == GRAVITY_ATOM_OBJECT) {
        if (!is_in_scope(tb, a, ScopeKind::Default)) {
            record_tree_error(tb);
            return true;
        }
        generate_implied_end_tags(tb);
        if (gravity_dom_node_local_name(tb->doc, tb->current_node()) != a) {
            record_tree_error(tb);
        }
        pop_until(tb, GRAVITY_NS_HTML, a);
        clear_active_formatting_to_marker(tb);
        return true;
    }
    if (a == GRAVITY_ATOM_BR) {
        record_tree_error(tb);
        GravityHtmlToken br_tok{};
        br_tok.kind = GRAVITY_HTML_TOK_START_TAG;
        br_tok.tag_name = gravity_str_from_cstr("br");
        reconstruct_active_formatting(tb);
        insert_html_element(tb, &br_tok);
        if (!tb->open_elements.empty()) {
            tb->open_elements.pop_back();
        }
        tb->frameset_ok = false;
        return true;
    }

    for (size_t i = tb->open_elements.size(); i > 0U; --i) {
        const GravityNodeId node = tb->open_elements[i - 1U];
        const GravityNamespace nns = gravity_dom_node_namespace(tb->doc, node);
        const GravityAtom na = gravity_dom_node_local_name(tb->doc, node);
        if (nns == GRAVITY_NS_HTML && na == a) {
            generate_implied_end_tags(tb, a);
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
            return true;
        }
        if (is_special_element(nns, na)) {
            record_tree_error(tb);
            return true;
        }
    }
    return true;
}

} /* namespace */

bool process_in_body(TreeBuilder* tb, const GravityHtmlToken* tok) {
    if (tok->kind == GRAVITY_HTML_TOK_CHARACTER) {
        handle_in_body_characters(tb, tok);
        return true;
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
        if (!tb->template_modes.empty()) {
            return handle_in_template_rules(tb, tok);
        }
        if (any_open_unclosed_requires_eof_error(tb)) {
            record_tree_error(tb);
        }
        tb->stop_parsing = true;
        return true;
    }
    const GravityAtom a = gravity_atom_intern(tb->atoms, tok->tag_name.data, tok->tag_name.length);
    if (tok->kind == GRAVITY_HTML_TOK_START_TAG) {
        return handle_in_body_start_tag(tb, tok, a);
    }
    if (tok->kind == GRAVITY_HTML_TOK_END_TAG) {
        return handle_in_body_end_tag(tb, tok, a);
    }
    return true;
}

} /* namespace gravity::html_internal */
