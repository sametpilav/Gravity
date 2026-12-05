#include "tree_state.hpp"

#include <cstring>
#include <new>
#include <vector>

namespace gravity::html_internal {

bool process_in_html(TreeBuilder* tb, const GravityHtmlToken* tok) {
    if (tb->stop_parsing || tb->hit_depth_limit) {
        return false;
    }
    switch (tb->mode) {
        case InsertionMode::Initial:
        case InsertionMode::BeforeHtml:
        case InsertionMode::BeforeHead:
        case InsertionMode::InHead:
        case InsertionMode::InHeadNoscript:
        case InsertionMode::AfterHead:
        case InsertionMode::Text:
        case InsertionMode::AfterBody:
        case InsertionMode::InFrameset:
        case InsertionMode::AfterFrameset:
        case InsertionMode::AfterAfterBody:
        case InsertionMode::AfterAfterFrameset:
            return process_doc_modes(tb, tok);
        case InsertionMode::InBody:
            return process_in_body(tb, tok);
        case InsertionMode::InTable:
        case InsertionMode::InTableText:
        case InsertionMode::InCaption:
        case InsertionMode::InColumnGroup:
        case InsertionMode::InTableBody:
        case InsertionMode::InRow:
        case InsertionMode::InCell:
            return process_table_modes(tb, tok);
        case InsertionMode::InSelect:
        case InsertionMode::InSelectInTable:
        case InsertionMode::InTemplate:
            return process_select_and_template_modes(tb, tok);
    }
    return true;
}

bool process_token(TreeBuilder* tb, const GravityHtmlToken* tok) {
    if (tb->stop_parsing || tb->hit_depth_limit || tok == nullptr) {
        return false;
    }

    if (tok->kind == GRAVITY_HTML_TOK_START_TAG && tok->tag_name.data != nullptr) {
        gravity_html_tokenizer_set_last_start_tag(
            tb->tokenizer, tok->tag_name.data, tok->tag_name.length);
    }

    GravityHtmlToken adjusted_tok = *tok;
    if (tb->ignore_next_lf) {
        tb->ignore_next_lf = false;
        if (tok->kind == GRAVITY_HTML_TOK_CHARACTER && tok->data.length > 0U &&
            tok->data.data[0] == '\n') {
            if (tok->data.length == 1U) {
                return true;
            }
            adjusted_tok.data = GravityStrSpan{tok->data.data + 1U, tok->data.length - 1U};
        }
    }

    const bool ok = should_use_foreign_content(tb, &adjusted_tok)
                        ? process_foreign_content(tb, &adjusted_tok)
                        : process_in_html(tb, &adjusted_tok);

    const bool allow_cdata =
        !tb->open_elements.empty() &&
        gravity_dom_node_namespace(tb->doc, tb->adjusted_current_node()) != GRAVITY_NS_HTML;
    gravity_html_tokenizer_set_allow_cdata(tb->tokenizer, allow_cdata);
    return ok;
}

namespace {

void on_tb_token(const GravityHtmlToken* tok, void* ctx) {
    auto* tb = static_cast<TreeBuilder*>(ctx);
    process_token(tb, tok);
}

void on_tb_error(GravityHtmlParseErrorCode code, size_t line, size_t col, void* ctx) {
    auto* tb = static_cast<TreeBuilder*>(ctx);
    tb->error_count += 1U;
    if (tb->opts.diagnostic_sink.emit != nullptr) {
        GravityDiagnostic d{};
        d.severity = GRAVITY_DIAG_PARSE_ERROR;
        d.code = static_cast<uint32_t>(code);
        d.line = line;
        d.column = col;
        d.message = gravity_html_parse_error_name(code);
        tb->opts.diagnostic_sink.emit(&d, tb->opts.diagnostic_sink.user_ctx);
    }
}

GravityStatus run_utf8_document_parse(const uint8_t* utf8,
                                      size_t utf8_len,
                                      GravityEncodingId enc,
                                      GravityEncodingConfidence conf,
                                      const GravityHtmlParseOptions& opts,
                                      GravityDocument** out_doc,
                                      bool* out_switch_requested,
                                      GravityEncodingId* out_next_encoding) {
    GravityDocument* doc = gravity_document_create(opts.allocator, opts.limits.max_arena_bytes);
    if (doc == nullptr) {
        return GRAVITY_ERR_OOM;
    }

    TreeBuilder tb{};
    tb.doc = doc;
    tb.atoms = gravity_document_atoms(doc);
    tb.opts = opts;
    tb.scripting_enabled = opts.scripting_enabled;
    tb.active_encoding = enc;
    tb.encoding_confidence = conf;

    GravityHtmlTokenizerConfig tcfg{};
    tcfg.allocator = opts.allocator;
    tcfg.limits = opts.limits;
    tcfg.on_token = &on_tb_token;
    tcfg.token_ctx = &tb;
    tcfg.on_error = opts.track_parse_errors ? &on_tb_error : nullptr;
    tcfg.error_ctx = &tb;
    tcfg.discard_bom = true;

    tb.tokenizer = gravity_html_tokenizer_create(&tcfg);
    if (tb.tokenizer == nullptr) {
        gravity_document_destroy(doc);
        return GRAVITY_ERR_OOM;
    }

    GravityStatus st = GRAVITY_OK;
    if (opts.on_script_end == nullptr || !opts.scripting_enabled) {
        st = gravity_html_tokenizer_feed_utf8(tb.tokenizer, utf8, utf8_len, true);
    } else {
        size_t offset = 0U;
        while (true) {
            const uint8_t* ptr = (utf8 != nullptr) ? (utf8 + offset) : nullptr;
            const size_t rem = utf8_len - offset;
            size_t consumed = 0U;
            bool paused = false;
            st = gravity_html_tokenizer_feed_utf8_step(
                tb.tokenizer, ptr, rem, true, &consumed, &paused);
            offset += consumed;
            if (st != GRAVITY_OK || tb.hit_depth_limit) break;

            if (paused && tb.paused_for_script) {
                tb.paused_for_script = false;
                const GravityNodeId script_node = tb.pending_script_node;
                tb.pending_script_node = GRAVITY_NODE_INVALID;

                std::string script_text;
                for (GravityNodeId ch = gravity_dom_node_first_child(tb.doc, script_node);
                     ch != GRAVITY_NODE_INVALID;
                     ch = gravity_dom_node_next_sibling(tb.doc, ch)) {
                    if (gravity_dom_node_kind(tb.doc, ch) == GRAVITY_NODE_TEXT) {
                        const GravityStrSpan sp = gravity_dom_node_text(tb.doc, ch);
                        if (sp.data != nullptr && sp.length > 0U) {
                            script_text.append(sp.data, sp.length);
                        }
                    }
                }

                GravityOwnedBuffer write_buf{};
                const GravityStatus sst = opts.on_script_end(
                    tb.doc, script_node, script_text.data(), script_text.size(), &write_buf,
                    opts.script_ctx);
                if (sst != GRAVITY_OK) {
                    gravity_owned_buffer_free(&write_buf);
                    st = sst;
                    break;
                }
                if (write_buf.data != nullptr && write_buf.length > 0U) {
                    st = gravity_html_tokenizer_insert_utf8(
                        tb.tokenizer, write_buf.data, write_buf.length);
                }
                gravity_owned_buffer_free(&write_buf);
                if (st != GRAVITY_OK) break;
                gravity_html_tokenizer_resume(tb.tokenizer);
                continue;
            }
            break;
        }
    }
    gravity_html_tokenizer_destroy(tb.tokenizer);

    if (out_switch_requested != nullptr) {
        *out_switch_requested = tb.encoding_switch_requested;
    }
    if (out_next_encoding != nullptr) {
        *out_next_encoding = tb.requested_encoding;
    }

    if (st != GRAVITY_OK || tb.hit_depth_limit) {
        gravity_document_destroy(doc);
        return tb.hit_depth_limit ? GRAVITY_ERR_DEPTH_LIMIT : st;
    }

    *out_doc = doc;
    return GRAVITY_OK;
}

} /* namespace */

} /* namespace gravity::html_internal */

struct GravityHtmlParser {
    GravityHtmlParseOptions opts{};
    std::vector<uint8_t> raw_bytes;
    GravityEncodingId resolved_encoding = GRAVITY_ENC_UTF8;
};

extern "C" {

GravityHtmlParseOptions gravity_html_default_options(void) {
    GravityHtmlParseOptions opts{};
    opts.allocator = gravity_default_allocator();
    opts.fallback_encoding = GRAVITY_ENC_WINDOWS_1252;
    opts.scripting_enabled = false;
    opts.iframe_srcdoc = false;
    opts.track_parse_errors = false;
    opts.limits = gravity_html_default_limits();
    return opts;
}

GravityStatus gravity_html_parse_bytes(const uint8_t* bytes,
                                       size_t len,
                                       const GravityHtmlParseOptions* opts,
                                       GravityDocument** out_doc) {
    if (out_doc == nullptr || (bytes == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    *out_doc = nullptr;
    const GravityHtmlParseOptions effective =
        opts != nullptr ? *opts : gravity_html_default_options();
    const GravityAllocator* alloc =
        effective.allocator != nullptr ? effective.allocator : gravity_default_allocator();

    const GravitySniffResult sniff = gravity_encoding_sniff_html(
        bytes, len, effective.transport_encoding_label, effective.fallback_encoding);
    GravityEncodingId active_enc = sniff.encoding;
    GravityEncodingConfidence conf = sniff.confidence;
    const size_t skip = sniff.bom_bytes_to_skip <= len ? sniff.bom_bytes_to_skip : 0U;

    const size_t max_switches = effective.limits.max_reparse_switches > 0U
                                    ? effective.limits.max_reparse_switches
                                    : static_cast<size_t>(GRAVITY_DEFAULT_MAX_REPARSE_SWITCHES);

    for (size_t attempt = 0U; attempt <= max_switches; ++attempt) {
        GravityOwnedBuffer utf8_buf{};
        const GravityStatus dec_st = gravity_decode_all_to_utf8(
            active_enc,
            GRAVITY_DECODE_REPLACEMENT,
            bytes != nullptr ? bytes + skip : nullptr,
            len - skip,
            alloc,
            &utf8_buf);
        if (dec_st != GRAVITY_OK) {
            return dec_st;
        }

        bool switch_req = false;
        GravityEncodingId next_enc = GRAVITY_ENC_UNKNOWN;
        GravityDocument* doc = nullptr;
        const GravityStatus p_st = gravity::html_internal::run_utf8_document_parse(
            utf8_buf.data,
            utf8_buf.length,
            active_enc,
            conf,
            effective,
            &doc,
            &switch_req,
            &next_enc);
        gravity_owned_buffer_free(&utf8_buf);

        if (p_st != GRAVITY_OK) {
            return p_st;
        }
        if (switch_req && next_enc != GRAVITY_ENC_UNKNOWN && next_enc != active_enc &&
            attempt < max_switches) {
            gravity_document_destroy(doc);
            active_enc = next_enc;
            conf = GRAVITY_CONFIDENCE_CERTAIN;
            continue;
        }
        *out_doc = doc;
        return GRAVITY_OK;
    }
    return GRAVITY_ERR_BUDGET_EXCEEDED;
}

GravityStatus gravity_html_parse_utf8(const char* utf8,
                                      size_t len,
                                      const GravityHtmlParseOptions* opts,
                                      GravityDocument** out_doc) {
    if (out_doc == nullptr || (utf8 == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    *out_doc = nullptr;
    const GravityHtmlParseOptions effective =
        opts != nullptr ? *opts : gravity_html_default_options();
    return gravity::html_internal::run_utf8_document_parse(
        reinterpret_cast<const uint8_t*>(utf8),
        len,
        GRAVITY_ENC_UTF8,
        GRAVITY_CONFIDENCE_CERTAIN,
        effective,
        out_doc,
        nullptr,
        nullptr);
}

GravityStatus gravity_html_parse_fragment_utf8(GravityDocument* doc,
                                               GravityNodeId context_elem,
                                               const char* utf8,
                                               size_t len,
                                               const GravityHtmlParseOptions* opts,
                                               GravityNodeId* out_fragment) {
    if (doc == nullptr || out_fragment == nullptr || (utf8 == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    *out_fragment = GRAVITY_NODE_INVALID;
    const GravityHtmlParseOptions effective =
        opts != nullptr ? *opts : gravity_html_default_options();

    const GravityNodeId frag = gravity_dom_create_fragment(doc);
    if (frag == GRAVITY_NODE_INVALID) {
        return GRAVITY_ERR_OOM;
    }

    gravity::html_internal::TreeBuilder tb{};
    tb.doc = doc;
    tb.atoms = gravity_document_atoms(doc);
    tb.opts = effective;
    tb.scripting_enabled = effective.scripting_enabled;
    tb.is_fragment = true;
    tb.context_element = context_elem;
    tb.active_encoding = GRAVITY_ENC_UTF8;
    tb.encoding_confidence = GRAVITY_CONFIDENCE_CERTAIN;

    GravityHtmlTokenizerConfig tcfg{};
    tcfg.allocator = effective.allocator;
    tcfg.limits = effective.limits;
    tcfg.on_token = &gravity::html_internal::on_tb_token;
    tcfg.token_ctx = &tb;
    tcfg.on_error = effective.track_parse_errors ? &gravity::html_internal::on_tb_error : nullptr;
    tcfg.error_ctx = &tb;

    tb.tokenizer = gravity_html_tokenizer_create(&tcfg);
    if (tb.tokenizer == nullptr) {
        return GRAVITY_ERR_OOM;
    }

    if (context_elem != GRAVITY_NODE_INVALID &&
        gravity_dom_node_namespace(doc, context_elem) == GRAVITY_NS_HTML) {
        const GravityAtom ctx_atom = gravity_dom_node_local_name(doc, context_elem);
        if (ctx_atom == GRAVITY_ATOM_TITLE || ctx_atom == GRAVITY_ATOM_TEXTAREA) {
            gravity_html_tokenizer_set_state(tb.tokenizer, GRAVITY_TOK_RCDATA);
        } else if (ctx_atom == GRAVITY_ATOM_STYLE || ctx_atom == GRAVITY_ATOM_XMP ||
                   ctx_atom == GRAVITY_ATOM_IFRAME || ctx_atom == GRAVITY_ATOM_NOEMBED ||
                   ctx_atom == GRAVITY_ATOM_NOFRAMES) {
            gravity_html_tokenizer_set_state(tb.tokenizer, GRAVITY_TOK_RAWTEXT);
        } else if (ctx_atom == GRAVITY_ATOM_SCRIPT) {
            gravity_html_tokenizer_set_state(tb.tokenizer, GRAVITY_TOK_SCRIPT_DATA);
        } else if (ctx_atom == GRAVITY_ATOM_NOSCRIPT && effective.scripting_enabled) {
            gravity_html_tokenizer_set_state(tb.tokenizer, GRAVITY_TOK_RAWTEXT);
        } else if (ctx_atom == GRAVITY_ATOM_PLAINTEXT) {
            gravity_html_tokenizer_set_state(tb.tokenizer, GRAVITY_TOK_PLAINTEXT);
        }
    }

    const GravityNodeId root_html =
        gravity_dom_create_element(doc, GRAVITY_NS_HTML, GRAVITY_ATOM_HTML);
    if (root_html == GRAVITY_NODE_INVALID) {
        gravity_html_tokenizer_destroy(tb.tokenizer);
        return GRAVITY_ERR_OOM;
    }
    tb.open_elements.push_back(root_html);

    if (context_elem != GRAVITY_NODE_INVALID &&
        gravity_dom_node_namespace(doc, context_elem) == GRAVITY_NS_HTML &&
        gravity_dom_node_local_name(doc, context_elem) == GRAVITY_ATOM_TEMPLATE) {
        tb.template_modes.push_back(gravity::html_internal::InsertionMode::InTemplate);
    }

    gravity::html_internal::reset_insertion_mode_appropriately(&tb);

    /* Walk context ancestors for nearest <form> pointer per WHATWG 13.4 */
    GravityNodeId anc = context_elem;
    while (anc != GRAVITY_NODE_INVALID) {
        if (gravity_dom_node_namespace(doc, anc) == GRAVITY_NS_HTML &&
            gravity_dom_node_local_name(doc, anc) == GRAVITY_ATOM_FORM) {
            tb.form_pointer = anc;
            break;
        }
        anc = gravity_dom_node_parent(doc, anc);
    }

    const bool allow_cdata =
        context_elem != GRAVITY_NODE_INVALID &&
        gravity_dom_node_namespace(doc, context_elem) != GRAVITY_NS_HTML;
    gravity_html_tokenizer_set_allow_cdata(tb.tokenizer, allow_cdata);

    const GravityStatus st = gravity_html_tokenizer_feed_utf8(
        tb.tokenizer, reinterpret_cast<const uint8_t*>(utf8), len, true);
    gravity_html_tokenizer_destroy(tb.tokenizer);

    if (st != GRAVITY_OK || tb.hit_depth_limit) {
        return tb.hit_depth_limit ? GRAVITY_ERR_DEPTH_LIMIT : st;
    }

    while (true) {
        const GravityNodeId child = gravity_dom_node_first_child(doc, root_html);
        if (child == GRAVITY_NODE_INVALID) {
            break;
        }
        gravity_dom_remove_child(doc, child);
        gravity_dom_append_child(doc, frag, child);
    }
    *out_fragment = frag;
    return GRAVITY_OK;
}

GravityHtmlParser* gravity_html_parser_create(const GravityHtmlParseOptions* opts) {
    const GravityHtmlParseOptions effective =
        opts != nullptr ? *opts : gravity_html_default_options();
    const GravityAllocator* alloc =
        effective.allocator != nullptr ? effective.allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityHtmlParser), alignof(GravityHtmlParser));
    if (mem == nullptr) {
        return nullptr;
    }
    auto* p = new (mem) GravityHtmlParser{};
    p->opts = effective;
    p->opts.allocator = alloc;
    return p;
}

GravityStatus gravity_html_parser_feed(GravityHtmlParser* parser, const uint8_t* bytes, size_t len) {
    if (parser == nullptr || (bytes == nullptr && len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    if (len > 0U) {
        if (parser->opts.limits.max_arena_bytes > 0U &&
            parser->raw_bytes.size() + len > parser->opts.limits.max_arena_bytes) {
            return GRAVITY_ERR_BUDGET_EXCEEDED;
        }
        parser->raw_bytes.insert(parser->raw_bytes.end(), bytes, bytes + len);
    }
    return GRAVITY_OK;
}

GravityStatus gravity_html_parser_finish(GravityHtmlParser* parser, GravityDocument** out_doc) {
    if (parser == nullptr || out_doc == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    const GravitySniffResult sniff = gravity_encoding_sniff_html(
        parser->raw_bytes.data(),
        parser->raw_bytes.size(),
        parser->opts.transport_encoding_label,
        parser->opts.fallback_encoding);
    parser->resolved_encoding = sniff.encoding;

    /* Run full parse including 13.2.3.4 reparse and capture final encoding */
    GravityEncodingId active_enc = sniff.encoding;
    GravityEncodingConfidence conf = sniff.confidence;
    const size_t skip =
        sniff.bom_bytes_to_skip <= parser->raw_bytes.size() ? sniff.bom_bytes_to_skip : 0U;
    const size_t max_switches = parser->opts.limits.max_reparse_switches > 0U
                                    ? parser->opts.limits.max_reparse_switches
                                    : static_cast<size_t>(GRAVITY_DEFAULT_MAX_REPARSE_SWITCHES);

    for (size_t attempt = 0U; attempt <= max_switches; ++attempt) {
        GravityOwnedBuffer utf8_buf{};
        const GravityStatus dec_st = gravity_decode_all_to_utf8(
            active_enc,
            GRAVITY_DECODE_REPLACEMENT,
            parser->raw_bytes.empty() ? nullptr : parser->raw_bytes.data() + skip,
            parser->raw_bytes.size() - skip,
            parser->opts.allocator,
            &utf8_buf);
        if (dec_st != GRAVITY_OK) {
            return dec_st;
        }

        bool switch_req = false;
        GravityEncodingId next_enc = GRAVITY_ENC_UNKNOWN;
        GravityDocument* doc = nullptr;
        const GravityStatus p_st = gravity::html_internal::run_utf8_document_parse(
            utf8_buf.data,
            utf8_buf.length,
            active_enc,
            conf,
            parser->opts,
            &doc,
            &switch_req,
            &next_enc);
        gravity_owned_buffer_free(&utf8_buf);
        if (p_st != GRAVITY_OK) {
            return p_st;
        }
        if (switch_req && next_enc != GRAVITY_ENC_UNKNOWN && next_enc != active_enc &&
            attempt < max_switches) {
            gravity_document_destroy(doc);
            active_enc = next_enc;
            conf = GRAVITY_CONFIDENCE_CERTAIN;
            continue;
        }
        parser->resolved_encoding = active_enc;
        *out_doc = doc;
        return GRAVITY_OK;
    }
    return GRAVITY_ERR_BUDGET_EXCEEDED;
}

void gravity_html_parser_destroy(GravityHtmlParser* parser) {
    if (parser == nullptr) {
        return;
    }
    const GravityAllocator* alloc = parser->opts.allocator;
    parser->~GravityHtmlParser();
    gravity_free_aligned(alloc, parser, sizeof(GravityHtmlParser), alignof(GravityHtmlParser));
}

GravityEncodingId gravity_html_parser_encoding(const GravityHtmlParser* parser) {
    return parser != nullptr ? parser->resolved_encoding : GRAVITY_ENC_UNKNOWN;
}

} /* extern "C" */
