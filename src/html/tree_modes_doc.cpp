#include "tree_state.hpp"

#include <cstring>

namespace gravity::html_internal {

namespace {

bool is_whitespace_only_str(const char* s, size_t len) noexcept {
    for (size_t i = 0U; i < len; ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c != '\t' && c != '\n' && c != '\f' && c != '\r' && c != ' ') {
            return false;
        }
    }
    return true;
}

void split_leading_ws_run(const char* s, size_t len, size_t* ws_end) noexcept {
    size_t i = 0U;
    while (i < len) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c != '\t' && c != '\n' && c != '\f' && c != '\r' && c != ' ') {
            break;
        }
        ++i;
    }
    *ws_end = i;
}

void maybe_handle_meta_encoding_switch(TreeBuilder* tb, const GravityHtmlToken* tok) {
    if (tb->encoding_confidence != GRAVITY_CONFIDENCE_TENTATIVE) {
        return;
    }
    std::string_view charset_val;
    std::string_view http_equiv_val;
    std::string_view content_val;
    for (size_t i = 0U; i < tok->attr_count; ++i) {
        const std::string_view n(tok->attrs[i].name.data, tok->attrs[i].name.length);
        const std::string_view v(tok->attrs[i].value.data, tok->attrs[i].value.length);
        if (n == "charset") {
            charset_val = v;
        } else if (n == "http-equiv") {
            http_equiv_val = v;
        } else if (n == "content") {
            content_val = v;
        }
    }
    GravityEncodingId next_enc = GRAVITY_ENC_UNKNOWN;
    if (!charset_val.empty()) {
        next_enc = gravity_encoding_from_label(charset_val.data(), charset_val.size());
    } else if (!http_equiv_val.empty() && !content_val.empty()) {
        GravityStrSpan eq_span{http_equiv_val.data(), http_equiv_val.size()};
        if (gravity_str_eq_ascii_ci(eq_span, gravity_str_from_cstr("content-type"))) {
            next_enc = gravity_encoding_extract_from_content_type(content_val.data(), content_val.size());
        }
    }
    if (next_enc == GRAVITY_ENC_UNKNOWN) {
        return;
    }
    if (next_enc == GRAVITY_ENC_UTF16BE || next_enc == GRAVITY_ENC_UTF16LE) {
        next_enc = GRAVITY_ENC_UTF8;
    }
    if (next_enc == GRAVITY_ENC_X_USER_DEFINED) {
        next_enc = GRAVITY_ENC_WINDOWS_1252;
    }
    if (next_enc != tb->active_encoding) {
        tb->requested_encoding = next_enc;
        tb->encoding_switch_requested = true;
    }
    tb->encoding_confidence = GRAVITY_CONFIDENCE_CERTAIN;
}

bool handle_initial(TreeBuilder* tb, const GravityHtmlToken* tok) {
    if (tok->kind == GRAVITY_HTML_TOK_CHARACTER) {
        size_t ws = 0U;
        split_leading_ws_run(tok->data.data, tok->data.length, &ws);
        if (ws == tok->data.length) {
            return true;
        }
        record_tree_error(tb);
        if (!tb->opts.iframe_srcdoc) {
            gravity_document_set_quirks_mode(tb->doc, GRAVITY_QUIRKS_YES);
        }
        tb->mode = InsertionMode::BeforeHtml;
        GravityHtmlToken rest = *tok;
        rest.data = GravityStrSpan{tok->data.data + ws, tok->data.length - ws};
        return process_in_html(tb, &rest);
    }
    if (tok->kind == GRAVITY_HTML_TOK_COMMENT) {
        insert_comment_node(tb, tok, gravity_document_root(tb->doc));
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_PROCESSING_INSTRUCTION) {
        insert_pi_node(tb, tok, gravity_document_root(tb->doc));
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_DOCTYPE) {
        const GravityNodeId root = gravity_document_root(tb->doc);
        bool has_doctype_or_elem = false;
        for (GravityNodeId ch = gravity_dom_node_first_child(tb->doc, root);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_next_sibling(tb->doc, ch)) {
            const GravityNodeKind ck = gravity_dom_node_kind(tb->doc, ch);
            if (ck == GRAVITY_NODE_DOCUMENT_TYPE || ck == GRAVITY_NODE_ELEMENT) {
                has_doctype_or_elem = true;
                break;
            }
        }
        if (has_doctype_or_elem) {
            record_tree_error(tb);
            tb->mode = InsertionMode::BeforeHtml;
            return true;
        }
        const GravityNodeId dt = gravity_dom_create_doctype(
            tb->doc,
            tok->has_doctype_name ? tok->doctype_name : GravityStrSpan{nullptr, 0U},
            tok->has_public_id ? tok->public_id : GravityStrSpan{nullptr, 0U},
            tok->has_system_id ? tok->system_id : GravityStrSpan{nullptr, 0U},
            tok->force_quirks);
        if (dt != GRAVITY_NODE_INVALID) {
            gravity_dom_append_child(tb->doc, gravity_document_root(tb->doc), dt);
        }
        if (!tb->opts.iframe_srcdoc) {
            const GravityQuirksMode qm = compute_doctype_quirks(
                tok->doctype_name,
                tok->has_public_id,
                tok->public_id,
                tok->has_system_id,
                tok->system_id,
                tok->force_quirks);
            gravity_document_set_quirks_mode(tb->doc, qm);
        }
        tb->mode = InsertionMode::BeforeHtml;
        return true;
    }
    record_tree_error(tb);
    if (!tb->opts.iframe_srcdoc) {
        gravity_document_set_quirks_mode(tb->doc, GRAVITY_QUIRKS_YES);
    }
    tb->mode = InsertionMode::BeforeHtml;
    return process_in_html(tb, tok);
}

bool handle_before_html(TreeBuilder* tb, const GravityHtmlToken* tok) {
    if (tok->kind == GRAVITY_HTML_TOK_DOCTYPE) {
        record_tree_error(tb);
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_COMMENT) {
        insert_comment_node(tb, tok, gravity_document_root(tb->doc));
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_PROCESSING_INSTRUCTION) {
        insert_pi_node(tb, tok, gravity_document_root(tb->doc));
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_CHARACTER) {
        size_t ws = 0U;
        split_leading_ws_run(tok->data.data, tok->data.length, &ws);
        if (ws == tok->data.length) {
            return true;
        }
        GravityHtmlToken rest = *tok;
        rest.data = GravityStrSpan{tok->data.data + ws, tok->data.length - ws};
        const GravityNodeId html = gravity_dom_create_element(tb->doc, GRAVITY_NS_HTML, GRAVITY_ATOM_HTML);
        gravity_dom_append_child(tb->doc, gravity_document_root(tb->doc), html);
        tb->open_elements.push_back(html);
        tb->mode = InsertionMode::BeforeHead;
        return process_in_html(tb, &rest);
    }
    if (tok->kind == GRAVITY_HTML_TOK_START_TAG &&
        gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length) == GRAVITY_ATOM_HTML) {
        const GravityNodeId html = insert_foreign_element(tb, tok, GRAVITY_NS_HTML, true);
        if (html != GRAVITY_NODE_INVALID) {
            gravity_dom_append_child(tb->doc, gravity_document_root(tb->doc), html);
        }
        tb->mode = InsertionMode::BeforeHead;
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_END_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a != GRAVITY_ATOM_HEAD && a != GRAVITY_ATOM_BODY &&
            a != GRAVITY_ATOM_HTML && a != GRAVITY_ATOM_BR) {
            record_tree_error(tb);
            return true;
        }
    }
    const GravityNodeId html = gravity_dom_create_element(tb->doc, GRAVITY_NS_HTML, GRAVITY_ATOM_HTML);
    gravity_dom_append_child(tb->doc, gravity_document_root(tb->doc), html);
    tb->open_elements.push_back(html);
    tb->mode = InsertionMode::BeforeHead;
    return process_in_html(tb, tok);
}

bool handle_before_head(TreeBuilder* tb, const GravityHtmlToken* tok) {
    if (tok->kind == GRAVITY_HTML_TOK_CHARACTER) {
        size_t ws = 0U;
        split_leading_ws_run(tok->data.data, tok->data.length, &ws);
        if (ws == tok->data.length) {
            return true;
        }
        GravityHtmlToken rest = *tok;
        rest.data = GravityStrSpan{tok->data.data + ws, tok->data.length - ws};
        GravityHtmlToken head_tok{};
        head_tok.kind = GRAVITY_HTML_TOK_START_TAG;
        head_tok.tag_name = gravity_str_from_cstr("head");
        tb->head_pointer = insert_html_element(tb, &head_tok);
        tb->mode = InsertionMode::InHead;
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
    if (tok->kind == GRAVITY_HTML_TOK_START_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a == GRAVITY_ATOM_HTML) {
            return process_in_body(tb, tok);
        }
        if (a == GRAVITY_ATOM_HEAD) {
            tb->head_pointer = insert_html_element(tb, tok);
            tb->mode = InsertionMode::InHead;
            return true;
        }
    }
    if (tok->kind == GRAVITY_HTML_TOK_END_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a != GRAVITY_ATOM_HEAD && a != GRAVITY_ATOM_BODY &&
            a != GRAVITY_ATOM_HTML && a != GRAVITY_ATOM_BR) {
            record_tree_error(tb);
            return true;
        }
    }
    GravityHtmlToken head_tok{};
    head_tok.kind = GRAVITY_HTML_TOK_START_TAG;
    head_tok.tag_name = gravity_str_from_cstr("head");
    tb->head_pointer = insert_html_element(tb, &head_tok);
    tb->mode = InsertionMode::InHead;
    return process_in_html(tb, tok);
}

bool handle_in_head(TreeBuilder* tb, const GravityHtmlToken* tok) {
    if (tok->kind == GRAVITY_HTML_TOK_CHARACTER) {
        size_t ws = 0U;
        split_leading_ws_run(tok->data.data, tok->data.length, &ws);
        if (ws > 0U) {
            insert_character_span(tb, tok->data.data, ws);
        }
        if (ws == tok->data.length) {
            return true;
        }
        GravityHtmlToken rest = *tok;
        rest.data = GravityStrSpan{tok->data.data + ws, tok->data.length - ws};
        if (!tb->open_elements.empty()) {
            tb->open_elements.pop_back();
        }
        tb->mode = InsertionMode::AfterHead;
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
    if (tok->kind == GRAVITY_HTML_TOK_START_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a == GRAVITY_ATOM_HTML) {
            return process_in_body(tb, tok);
        }
        if (a == GRAVITY_ATOM_BASE || a == GRAVITY_ATOM_BASEFONT ||
            a == GRAVITY_ATOM_BGSOUND || a == GRAVITY_ATOM_LINK) {
            insert_html_element(tb, tok);
            if (!tb->open_elements.empty()) {
                tb->open_elements.pop_back();
            }
            return true;
        }
        if (a == GRAVITY_ATOM_META) {
            insert_html_element(tb, tok);
            if (!tb->open_elements.empty()) {
                tb->open_elements.pop_back();
            }
            maybe_handle_meta_encoding_switch(tb, tok);
            return true;
        }
        if (a == GRAVITY_ATOM_TITLE) {
            parse_generic_rcdata_or_rawtext(tb, tok, false);
            return true;
        }
        if (a == GRAVITY_ATOM_NOSCRIPT && tb->scripting_enabled) {
            parse_generic_rcdata_or_rawtext(tb, tok, true);
            return true;
        }
        if (a == GRAVITY_ATOM_NOFRAMES || a == GRAVITY_ATOM_STYLE) {
            parse_generic_rcdata_or_rawtext(tb, tok, true);
            return true;
        }
        if (a == GRAVITY_ATOM_NOSCRIPT && !tb->scripting_enabled) {
            insert_html_element(tb, tok);
            tb->mode = InsertionMode::InHeadNoscript;
            return true;
        }
        if (a == GRAVITY_ATOM_SCRIPT) {
            insert_html_element(tb, tok);
            gravity_html_tokenizer_set_state(tb->tokenizer, GRAVITY_TOK_SCRIPT_DATA);
            tb->original_mode = tb->mode;
            tb->mode = InsertionMode::Text;
            return true;
        }
        if (a == GRAVITY_ATOM_TEMPLATE) {
            bool has_body = false;
            for (GravityNodeId n : tb->open_elements) {
                if (gravity_dom_node_namespace(tb->doc, n) == GRAVITY_NS_HTML &&
                    gravity_dom_node_local_name(tb->doc, n) == GRAVITY_ATOM_BODY) {
                    has_body = true;
                    break;
                }
            }
            tb->template_saved_frameset_ok.push_back(has_body ? false : tb->frameset_ok);
            if (has_body) {
                tb->frameset_ok = false;
            }
            const GravityNodeId parent_host = tb->current_node();
            const GravityNodeId tpl = insert_html_element(tb, tok);
            if (tpl != GRAVITY_NODE_INVALID && parent_host != GRAVITY_NODE_INVALID &&
                gravity_dom_node_kind(tb->doc, parent_host) == GRAVITY_NODE_ELEMENT &&
                gravity_dom_node_namespace(tb->doc, parent_host) == GRAVITY_NS_HTML) {
                GravityStrSpan sr_mode{};
                if (gravity_dom_element_get_attr(tb->doc, tpl, GRAVITY_ATOM_ATTR_SHADOWROOTMODE, &sr_mode)) {
                    const bool is_open =
                        gravity_str_eq_ascii_ci(sr_mode, GravityStrSpan{"open", 4U});
                    const bool is_closed =
                        !is_open && gravity_str_eq_ascii_ci(sr_mode, GravityStrSpan{"closed", 6U});
                    if (is_open || is_closed) {
                        const GravityNodeId sr = gravity_dom_attach_shadow(
                            tb->doc, parent_host,
                            is_open ? GRAVITY_SHADOW_MODE_OPEN : GRAVITY_SHADOW_MODE_CLOSED);
                        if (sr != GRAVITY_NODE_INVALID) {
                            const GravityAtom sa = gravity_atom_lookup(
                                gravity_document_atoms_const(tb->doc), "shadowrootslotassignment", 24U);
                            GravityStrSpan sasp{};
                            if (sa != GRAVITY_ATOM_INVALID &&
                                gravity_dom_element_get_attr(tb->doc, tpl, sa, &sasp) &&
                                gravity_str_eq_ascii_ci(sasp, GravityStrSpan{"manual", 6U})) {
                                (void)gravity_dom_shadow_set_manual_slotting(tb->doc, sr, true);
                            }
                            gravity_dom_set_template_content(tb->doc, tpl, sr);
                            tb->declarative_shadow_templates.push_back(tpl);
                        }
                    }
                }
            }
            push_active_formatting_marker(tb);
            tb->mode = InsertionMode::InTemplate;
            tb->template_modes.push_back(InsertionMode::InTemplate);
            return true;
        }
        if (a == GRAVITY_ATOM_HEAD) {
            record_tree_error(tb);
            return true;
        }
    }
    if (tok->kind == GRAVITY_HTML_TOK_END_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a == GRAVITY_ATOM_HEAD) {
            if (!tb->open_elements.empty()) {
                tb->open_elements.pop_back();
            }
            tb->mode = InsertionMode::AfterHead;
            return true;
        }
        if (a == GRAVITY_ATOM_TEMPLATE) {
            GravityNodeId closing_tpl = GRAVITY_NODE_INVALID;
            for (size_t i = tb->open_elements.size(); i > 0U; --i) {
                const GravityNodeId n = tb->open_elements[i - 1U];
                if (gravity_dom_node_namespace(tb->doc, n) == GRAVITY_NS_HTML &&
                    gravity_dom_node_local_name(tb->doc, n) == GRAVITY_ATOM_TEMPLATE) {
                    closing_tpl = n;
                    break;
                }
            }
            if (closing_tpl == GRAVITY_NODE_INVALID) {
                record_tree_error(tb);
                return true;
            }
            generate_implied_end_tags_thoroughly(tb);
            pop_until(tb, GRAVITY_NS_HTML, GRAVITY_ATOM_TEMPLATE);
            clear_active_formatting_to_marker(tb);
            if (!tb->template_modes.empty()) {
                tb->template_modes.pop_back();
            }
            if (!tb->template_saved_frameset_ok.empty()) {
                tb->frameset_ok = tb->template_saved_frameset_ok.back();
                tb->template_saved_frameset_ok.pop_back();
            }
            for (size_t di = 0U; di < tb->declarative_shadow_templates.size(); ++di) {
                if (tb->declarative_shadow_templates[di] == closing_tpl) {
                    tb->declarative_shadow_templates.erase(
                        tb->declarative_shadow_templates.begin() + static_cast<std::ptrdiff_t>(di));
                    gravity_dom_remove_child(tb->doc, closing_tpl);
                    break;
                }
            }
            reset_insertion_mode_appropriately(tb);
            return true;
        }
        if (a != GRAVITY_ATOM_BODY && a != GRAVITY_ATOM_HTML && a != GRAVITY_ATOM_BR) {
            record_tree_error(tb);
            return true;
        }
    }
    if (!tb->open_elements.empty()) {
        tb->open_elements.pop_back();
    }
    tb->mode = InsertionMode::AfterHead;
    return process_in_html(tb, tok);
}

bool handle_in_head_noscript(TreeBuilder* tb, const GravityHtmlToken* tok) {
    if (tok->kind == GRAVITY_HTML_TOK_DOCTYPE) {
        record_tree_error(tb);
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_START_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a == GRAVITY_ATOM_HTML) {
            return process_in_body(tb, tok);
        }
        if (a == GRAVITY_ATOM_BASEFONT || a == GRAVITY_ATOM_BGSOUND || a == GRAVITY_ATOM_LINK ||
            a == GRAVITY_ATOM_META || a == GRAVITY_ATOM_NOFRAMES || a == GRAVITY_ATOM_STYLE) {
            return handle_in_head(tb, tok);
        }
        if (a == GRAVITY_ATOM_HEAD || a == GRAVITY_ATOM_NOSCRIPT) {
            record_tree_error(tb);
            return true;
        }
    }
    if (tok->kind == GRAVITY_HTML_TOK_END_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a == GRAVITY_ATOM_NOSCRIPT) {
            if (!tb->open_elements.empty()) {
                tb->open_elements.pop_back();
            }
            tb->mode = InsertionMode::InHead;
            return true;
        }
        if (a != GRAVITY_ATOM_BR) {
            record_tree_error(tb);
            return true;
        }
    }
    if (tok->kind == GRAVITY_HTML_TOK_COMMENT || tok->kind == GRAVITY_HTML_TOK_PROCESSING_INSTRUCTION) {
        return handle_in_head(tb, tok);
    }
    if (tok->kind == GRAVITY_HTML_TOK_CHARACTER) {
        size_t ws = 0U;
        split_leading_ws_run(tok->data.data, tok->data.length, &ws);
        if (ws == tok->data.length) {
            return handle_in_head(tb, tok);
        }
        if (ws > 0U) {
            insert_character_span(tb, tok->data.data, ws);
        }
        GravityHtmlToken rest = *tok;
        rest.data = GravityStrSpan{tok->data.data + ws, tok->data.length - ws};
        record_tree_error(tb);
        if (!tb->open_elements.empty()) {
            tb->open_elements.pop_back();
        }
        tb->mode = InsertionMode::InHead;
        return process_in_html(tb, &rest);
    }
    record_tree_error(tb);
    if (!tb->open_elements.empty()) {
        tb->open_elements.pop_back();
    }
    tb->mode = InsertionMode::InHead;
    return process_in_html(tb, tok);
}

bool handle_after_head(TreeBuilder* tb, const GravityHtmlToken* tok) {
    if (tok->kind == GRAVITY_HTML_TOK_CHARACTER) {
        size_t ws = 0U;
        split_leading_ws_run(tok->data.data, tok->data.length, &ws);
        if (ws > 0U) {
            insert_character_span(tb, tok->data.data, ws);
        }
        if (ws == tok->data.length) {
            return true;
        }
        GravityHtmlToken rest = *tok;
        rest.data = GravityStrSpan{tok->data.data + ws, tok->data.length - ws};
        GravityHtmlToken body_tok{};
        body_tok.kind = GRAVITY_HTML_TOK_START_TAG;
        body_tok.tag_name = gravity_str_from_cstr("body");
        insert_html_element(tb, &body_tok);
        tb->mode = InsertionMode::InBody;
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
    if (tok->kind == GRAVITY_HTML_TOK_START_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a == GRAVITY_ATOM_HTML) {
            return process_in_body(tb, tok);
        }
        if (a == GRAVITY_ATOM_BODY) {
            insert_html_element(tb, tok);
            tb->frameset_ok = false;
            tb->mode = InsertionMode::InBody;
            return true;
        }
        if (a == GRAVITY_ATOM_FRAMESET) {
            insert_html_element(tb, tok);
            tb->mode = InsertionMode::InFrameset;
            return true;
        }
        if (a == GRAVITY_ATOM_BASE || a == GRAVITY_ATOM_BASEFONT || a == GRAVITY_ATOM_BGSOUND ||
            a == GRAVITY_ATOM_LINK || a == GRAVITY_ATOM_META || a == GRAVITY_ATOM_NOFRAMES ||
            a == GRAVITY_ATOM_SCRIPT || a == GRAVITY_ATOM_STYLE || a == GRAVITY_ATOM_TEMPLATE ||
            a == GRAVITY_ATOM_TITLE) {
            record_tree_error(tb);
            if (tb->head_pointer != GRAVITY_NODE_INVALID) {
                tb->open_elements.push_back(tb->head_pointer);
                const bool ok = handle_in_head(tb, tok);
                for (size_t i = tb->open_elements.size(); i > 0U; --i) {
                    if (tb->open_elements[i - 1U] == tb->head_pointer) {
                        tb->open_elements.erase(
                            tb->open_elements.begin() + static_cast<std::ptrdiff_t>(i - 1U));
                        break;
                    }
                }
                return ok;
            }
            return true;
        }
        if (a == GRAVITY_ATOM_HEAD) {
            record_tree_error(tb);
            return true;
        }
    }
    if (tok->kind == GRAVITY_HTML_TOK_END_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a == GRAVITY_ATOM_TEMPLATE) {
            return handle_in_head(tb, tok);
        }
        if (a != GRAVITY_ATOM_BODY && a != GRAVITY_ATOM_HTML && a != GRAVITY_ATOM_BR) {
            record_tree_error(tb);
            return true;
        }
    }
    GravityHtmlToken body_tok{};
    body_tok.kind = GRAVITY_HTML_TOK_START_TAG;
    body_tok.tag_name = gravity_str_from_cstr("body");
    insert_html_element(tb, &body_tok);
    tb->mode = InsertionMode::InBody;
    return process_in_html(tb, tok);
}

bool handle_text_mode(TreeBuilder* tb, const GravityHtmlToken* tok) {
    if (tok->kind == GRAVITY_HTML_TOK_CHARACTER) {
        insert_character_span(tb, tok->data.data, tok->data.length);
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_EOF) {
        record_tree_error(tb);
        if (!tb->open_elements.empty()) {
            tb->open_elements.pop_back();
        }
        tb->mode = tb->original_mode;
        return process_in_html(tb, tok);
    }
    if (tok->kind == GRAVITY_HTML_TOK_END_TAG) {
        GravityNodeId popped = GRAVITY_NODE_INVALID;
        if (!tb->open_elements.empty()) {
            popped = tb->open_elements.back();
            tb->open_elements.pop_back();
        }
        tb->mode = tb->original_mode;
        if (tb->scripting_enabled && tb->opts.on_script_end != nullptr &&
            popped != GRAVITY_NODE_INVALID &&
            gravity_dom_node_namespace(tb->doc, popped) == GRAVITY_NS_HTML &&
            gravity_dom_node_local_name(tb->doc, popped) == GRAVITY_ATOM_SCRIPT) {
            tb->paused_for_script = true;
            tb->pending_script_node = popped;
            gravity_html_tokenizer_request_pause(tb->tokenizer);
        }
        return true;
    }
    return true;
}

bool handle_after_body(TreeBuilder* tb, const GravityHtmlToken* tok) {
    if (tok->kind == GRAVITY_HTML_TOK_CHARACTER &&
        is_whitespace_only_str(tok->data.data, tok->data.length)) {
        return process_in_body(tb, tok);
    }
    if (tok->kind == GRAVITY_HTML_TOK_COMMENT) {
        insert_comment_node(tb, tok, tb->open_elements.empty() ? GRAVITY_NODE_INVALID : tb->open_elements[0]);
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_PROCESSING_INSTRUCTION) {
        insert_pi_node(tb, tok, tb->open_elements.empty() ? GRAVITY_NODE_INVALID : tb->open_elements[0]);
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_DOCTYPE) {
        record_tree_error(tb);
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_START_TAG &&
        gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length) == GRAVITY_ATOM_HTML) {
        return process_in_body(tb, tok);
    }
    if (tok->kind == GRAVITY_HTML_TOK_END_TAG &&
        gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length) == GRAVITY_ATOM_HTML) {
        if (tb->is_fragment) {
            record_tree_error(tb);
            return true;
        }
        tb->mode = InsertionMode::AfterAfterBody;
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_EOF) {
        tb->stop_parsing = true;
        return true;
    }
    record_tree_error(tb);
    tb->mode = InsertionMode::InBody;
    return process_in_html(tb, tok);
}

bool handle_in_frameset(TreeBuilder* tb, const GravityHtmlToken* tok) {
    if (tok->kind == GRAVITY_HTML_TOK_CHARACTER) {
        for (size_t i = 0U; i < tok->data.length; ++i) {
            const char ch = tok->data.data[i];
            if (ch == '\t' || ch == '\n' || ch == '\f' || ch == '\r' || ch == ' ') {
                insert_character_span(tb, &ch, 1U);
            } else {
                record_tree_error(tb);
            }
        }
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
    if (tok->kind == GRAVITY_HTML_TOK_START_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a == GRAVITY_ATOM_HTML) {
            return process_in_body(tb, tok);
        }
        if (a == GRAVITY_ATOM_FRAMESET) {
            insert_html_element(tb, tok);
            return true;
        }
        if (a == GRAVITY_ATOM_FRAME) {
            insert_html_element(tb, tok);
            if (!tb->open_elements.empty()) {
                tb->open_elements.pop_back();
            }
            return true;
        }
        if (a == GRAVITY_ATOM_NOFRAMES) {
            return handle_in_head(tb, tok);
        }
    }
    if (tok->kind == GRAVITY_HTML_TOK_END_TAG &&
        gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length) == GRAVITY_ATOM_FRAMESET) {
        if (tb->open_elements.size() <= 1U) {
            record_tree_error(tb);
            return true;
        }
        tb->open_elements.pop_back();
        if (!tb->is_fragment &&
            gravity_dom_node_local_name(tb->doc, tb->current_node()) != GRAVITY_ATOM_FRAMESET) {
            tb->mode = InsertionMode::AfterFrameset;
        }
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_EOF) {
        if (tb->open_elements.size() > 1U) {
            record_tree_error(tb);
        }
        tb->stop_parsing = true;
        return true;
    }
    record_tree_error(tb);
    return true;
}

bool handle_after_frameset(TreeBuilder* tb, const GravityHtmlToken* tok) {
    if (tok->kind == GRAVITY_HTML_TOK_CHARACTER) {
        for (size_t i = 0U; i < tok->data.length; ++i) {
            const char ch = tok->data.data[i];
            if (ch == '\t' || ch == '\n' || ch == '\f' || ch == '\r' || ch == ' ') {
                insert_character_span(tb, &ch, 1U);
            } else {
                record_tree_error(tb);
            }
        }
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
    if (tok->kind == GRAVITY_HTML_TOK_START_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a == GRAVITY_ATOM_HTML) {
            return process_in_body(tb, tok);
        }
        if (a == GRAVITY_ATOM_NOFRAMES) {
            return handle_in_head(tb, tok);
        }
    }
    if (tok->kind == GRAVITY_HTML_TOK_END_TAG &&
        gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length) == GRAVITY_ATOM_HTML) {
        tb->mode = InsertionMode::AfterAfterFrameset;
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_EOF) {
        tb->stop_parsing = true;
        return true;
    }
    record_tree_error(tb);
    return true;
}

bool handle_after_after_body(TreeBuilder* tb, const GravityHtmlToken* tok) {
    if (tok->kind == GRAVITY_HTML_TOK_COMMENT) {
        insert_comment_node(tb, tok, gravity_document_root(tb->doc));
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_PROCESSING_INSTRUCTION) {
        insert_pi_node(tb, tok, gravity_document_root(tb->doc));
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_DOCTYPE) {
        return process_in_body(tb, tok);
    }
    if (tok->kind == GRAVITY_HTML_TOK_CHARACTER &&
        is_whitespace_only_str(tok->data.data, tok->data.length)) {
        return process_in_body(tb, tok);
    }
    if (tok->kind == GRAVITY_HTML_TOK_START_TAG &&
        gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length) == GRAVITY_ATOM_HTML) {
        return process_in_body(tb, tok);
    }
    if (tok->kind == GRAVITY_HTML_TOK_EOF) {
        tb->stop_parsing = true;
        return true;
    }
    record_tree_error(tb);
    tb->mode = InsertionMode::InBody;
    return process_in_html(tb, tok);
}

bool handle_after_after_frameset(TreeBuilder* tb, const GravityHtmlToken* tok) {
    if (tok->kind == GRAVITY_HTML_TOK_COMMENT) {
        insert_comment_node(tb, tok, gravity_document_root(tb->doc));
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_PROCESSING_INSTRUCTION) {
        insert_pi_node(tb, tok, gravity_document_root(tb->doc));
        return true;
    }
    if (tok->kind == GRAVITY_HTML_TOK_DOCTYPE) {
        return process_in_body(tb, tok);
    }
    if (tok->kind == GRAVITY_HTML_TOK_CHARACTER &&
        is_whitespace_only_str(tok->data.data, tok->data.length)) {
        return process_in_body(tb, tok);
    }
    if (tok->kind == GRAVITY_HTML_TOK_START_TAG) {
        const GravityAtom a = gravity_atom_lookup(tb->atoms, tok->tag_name.data, tok->tag_name.length);
        if (a == GRAVITY_ATOM_HTML) {
            return process_in_body(tb, tok);
        }
        if (a == GRAVITY_ATOM_NOFRAMES) {
            return handle_in_head(tb, tok);
        }
    }
    if (tok->kind == GRAVITY_HTML_TOK_EOF) {
        tb->stop_parsing = true;
        return true;
    }
    record_tree_error(tb);
    return true;
}

} /* namespace */

bool handle_in_head_rules(TreeBuilder* tb, const GravityHtmlToken* tok) {
    return handle_in_head(tb, tok);
}

bool process_doc_modes(TreeBuilder* tb, const GravityHtmlToken* tok) {
    switch (tb->mode) {
        case InsertionMode::Initial: return handle_initial(tb, tok);
        case InsertionMode::BeforeHtml: return handle_before_html(tb, tok);
        case InsertionMode::BeforeHead: return handle_before_head(tb, tok);
        case InsertionMode::InHead: return handle_in_head(tb, tok);
        case InsertionMode::InHeadNoscript: return handle_in_head_noscript(tb, tok);
        case InsertionMode::AfterHead: return handle_after_head(tb, tok);
        case InsertionMode::Text: return handle_text_mode(tb, tok);
        case InsertionMode::AfterBody: return handle_after_body(tb, tok);
        case InsertionMode::InFrameset: return handle_in_frameset(tb, tok);
        case InsertionMode::AfterFrameset: return handle_after_frameset(tb, tok);
        case InsertionMode::AfterAfterBody: return handle_after_after_body(tb, tok);
        case InsertionMode::AfterAfterFrameset: return handle_after_after_frameset(tb, tok);
        default: return true;
    }
}

} /* namespace gravity::html_internal */
