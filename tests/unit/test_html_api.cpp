#include "gravity/gravity.hpp"
#include "test_harness.h"

#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace {

int test_html_serialize_and_fragment() {
    const std::string html =
        "<!DOCTYPE html><html><head><title>Gravity &amp; Test</title></head>"
        "<body><p class=\"lead &quot;hi&quot;\">Hello <br><span>World</span></p>"
        "<script>if (a < b && c > d) {}</script></body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(doc != nullptr);

    GravityOwnedBuffer ser{};
    GRAVITY_TEST_CHECK(gravity_html_serialize(doc, GRAVITY_NODE_INVALID, nullptr, &ser) == GRAVITY_OK);
    const std::string out(reinterpret_cast<const char*>(ser.data), ser.length);
    GRAVITY_TEST_CHECK(out.find("<title>Gravity &amp; Test</title>") != std::string::npos);
    GRAVITY_TEST_CHECK(out.find("<p class=\"lead &quot;hi&quot;\">Hello <br><span>World</span></p>") !=
                       std::string::npos);
    GRAVITY_TEST_CHECK(out.find("<script>if (a < b && c > d) {}</script>") != std::string::npos);
    gravity_owned_buffer_free(&ser);

    /* Fragment innerHTML test */
    const GravityAtom div_atom = gravity_atom_intern(gravity_document_atoms(doc), "div", 3U);
    const GravityNodeId ctx = gravity_dom_create_element(doc, GRAVITY_NS_HTML, div_atom);
    GravityNodeId frag = GRAVITY_NODE_INVALID;
    const std::string frag_html = "<b>1<p>2</b>3</p>";
    GRAVITY_TEST_CHECK(gravity_html_parse_fragment_utf8(
        doc, ctx, frag_html.data(), frag_html.size(), nullptr, &frag) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_html_serialize(doc, frag, nullptr, &ser) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string(reinterpret_cast<const char*>(ser.data), ser.length) ==
                       "<b>1</b><p><b>2</b>3</p>");
    gravity_owned_buffer_free(&ser);
    gravity_document_destroy(doc);
    return 0;
}

int test_streaming_chunked_vs_single_shot() {
    const std::string doc_str =
        "<!DOCTYPE html><html><meta charset=\"utf-8\"><body>"
        "<div data-x='1'>Merhaba D\xC3\xBCnya &copy; 2026</div>"
        "<table><tr><td>A<td>B</table></body></html>";

    GravityDocument* single_doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_bytes(
        reinterpret_cast<const uint8_t*>(doc_str.data()), doc_str.size(), nullptr, &single_doc) == GRAVITY_OK);

    GravityHtmlParser* parser = gravity_html_parser_create(nullptr);
    GRAVITY_TEST_CHECK(parser != nullptr);
    for (size_t i = 0U; i < doc_str.size(); ++i) {
        const uint8_t b = static_cast<uint8_t>(doc_str[i]);
        GRAVITY_TEST_CHECK(gravity_html_parser_feed(parser, &b, 1U) == GRAVITY_OK);
    }
    GravityDocument* chunked_doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parser_finish(parser, &chunked_doc) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_html_parser_encoding(parser) == GRAVITY_ENC_UTF8);

    GravityOwnedBuffer d1{};
    GravityOwnedBuffer d2{};
    GRAVITY_TEST_CHECK(gravity_html_dump_tree(single_doc, GRAVITY_NODE_INVALID, nullptr, &d1) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_html_dump_tree(chunked_doc, GRAVITY_NODE_INVALID, nullptr, &d2) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(d1.length == d2.length);
    GRAVITY_TEST_CHECK(std::memcmp(d1.data, d2.data, d1.length) == 0);

    gravity_owned_buffer_free(&d1);
    gravity_owned_buffer_free(&d2);
    gravity_html_parser_destroy(parser);
    gravity_document_destroy(single_doc);
    gravity_document_destroy(chunked_doc);
    return 0;
}

int test_depth_limit_dos_protection() {
    std::string deep;
    for (size_t i = 0U; i < 64U; ++i) {
        deep.append("<div>");
    }
    GravityHtmlParseOptions opts = gravity_html_default_options();
    opts.limits.max_open_elements_depth = 16U;

    GravityDocument* doc = nullptr;
    const GravityStatus st = gravity_html_parse_utf8(deep.data(), deep.size(), &opts, &doc);
    GRAVITY_TEST_CHECK(st == GRAVITY_ERR_DEPTH_LIMIT);
    GRAVITY_TEST_CHECK(doc == nullptr);
    return 0;
}

int test_phase13_shadow_form_svg_and_scanner() {
    /* 1. Declarative Shadow DOM + form owner + SVG </script> pause + fragment script pause */
    const std::string html =
        "<!DOCTYPE html><html><body>"
        "<div id='card'><template shadowrootmode='open'><span class='in'>Shadow</span></template>"
        "<p class='light'>Light</p></div>"
        "<form id='f1'><input name='u'><output>0</output></form>"
        "<svg><script>svg_exec</script></svg>"
        "</body></html>";

    struct Ctx {
        std::vector<std::string> scripts;
        size_t writes = 0U;
    } ctx{};

    GravityHtmlParseOptions opts = gravity_html_default_options();
    opts.scripting_enabled = true;
    opts.on_script_end = [](GravityDocument*, GravityNodeId, const char* txt, size_t len,
                            GravityOwnedBuffer* out_write, void* u) -> GravityStatus {
        auto* c = static_cast<Ctx*>(u);
        c->scripts.emplace_back(txt, len);
        if (c->writes++ == 0U && std::string_view(txt, len) == "svg_exec") {
            constexpr std::string_view kInjected = "<b id='aftersvg'>OK</b>";
            out_write->data = static_cast<uint8_t*>(gravity_alloc_aligned(
                gravity_default_allocator(), kInjected.size() + 1U, 1U));
            std::memcpy(out_write->data, kInjected.data(), kInjected.size() + 1U);
            out_write->length = kInjected.size();
            out_write->capacity = kInjected.size() + 1U;
            out_write->allocator = gravity_default_allocator();
        }
        return GRAVITY_OK;
    };
    opts.script_ctx = &ctx;

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), &opts, &doc) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(ctx.scripts.size() == 1U && ctx.scripts[0] == "svg_exec");

    /* Verify Declarative ShadowRoot attached to #card and <template> removed */
    const GravityAtom a_div = gravity_atom_lookup(gravity_document_atoms(doc), "div", 3U);
    GravityNodeId card = GRAVITY_NODE_INVALID;
    GravityNodeId input = GRAVITY_NODE_INVALID;
    GravityNodeId output = GRAVITY_NODE_INVALID;
    GravityNodeId form = GRAVITY_NODE_INVALID;
    GravityNodeId aftersvg = GRAVITY_NODE_INVALID;
    std::vector<GravityNodeId> stack{gravity_document_root(doc)};
    while (!stack.empty()) {
        const GravityNodeId cur = stack.back();
        stack.pop_back();
        if (gravity_dom_node_kind(doc, cur) == GRAVITY_NODE_ELEMENT) {
            const GravityAtom ln = gravity_dom_node_local_name(doc, cur);
            if (ln == a_div) card = cur;
            else if (ln == GRAVITY_ATOM_FORM) form = cur;
            else if (ln == GRAVITY_ATOM_INPUT) input = cur;
            else if (ln == GRAVITY_ATOM_OUTPUT) output = cur;
            else if (ln == gravity_atom_lookup(gravity_document_atoms(doc), "b", 1U)) aftersvg = cur;
        }
        for (GravityNodeId c = gravity_dom_node_first_child(doc, cur);
             c != GRAVITY_NODE_INVALID;
             c = gravity_dom_node_next_sibling(doc, c)) {
            stack.push_back(c);
        }
    }
    GRAVITY_TEST_CHECK(card != GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(aftersvg != GRAVITY_NODE_INVALID);
    const GravityNodeId sr = gravity_dom_shadow_root(doc, card);
    GRAVITY_TEST_CHECK(sr != GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(gravity_dom_shadow_host(doc, sr) == card);
    GRAVITY_TEST_CHECK(gravity_dom_shadow_mode(doc, sr) == GRAVITY_SHADOW_MODE_OPEN);
    GRAVITY_TEST_CHECK(gravity_dom_node_first_child(doc, sr) != GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(gravity_dom_form_owner(doc, input) == form);
    GRAVITY_TEST_CHECK(gravity_dom_form_owner(doc, output) == form);

    /* Serializer <pre> leading newline step 10.3 round-trip */
    GravityNodeId pre_frag = GRAVITY_NODE_INVALID;
    const std::string pre_src = "<pre>\n\nline1</pre>";
    GRAVITY_TEST_CHECK(gravity_html_parse_fragment_utf8(
        doc, card, pre_src.data(), pre_src.size(), nullptr, &pre_frag) == GRAVITY_OK);
    GravityOwnedBuffer pre_ser{};
    GRAVITY_TEST_CHECK(gravity_html_serialize(doc, pre_frag, nullptr, &pre_ser) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string(reinterpret_cast<const char*>(pre_ser.data), pre_ser.length) ==
                       "<pre>\n\nline1</pre>");
    gravity_owned_buffer_free(&pre_ser);

    /* Document.write depth guard */
    const std::string rec_html = "<script>recurse</script>";
    GravityHtmlParseOptions rec_opts = gravity_html_default_options();
    rec_opts.scripting_enabled = true;
    rec_opts.limits.max_document_write_depth = 3U;
    rec_opts.on_script_end = [](GravityDocument*, GravityNodeId, const char*, size_t,
                                GravityOwnedBuffer* out_write, void*) -> GravityStatus {
        constexpr std::string_view kLoop = "<script>recurse</script>";
        out_write->data = static_cast<uint8_t*>(gravity_alloc_aligned(
            gravity_default_allocator(), kLoop.size() + 1U, 1U));
        std::memcpy(out_write->data, kLoop.data(), kLoop.size() + 1U);
        out_write->length = kLoop.size();
        out_write->capacity = kLoop.size() + 1U;
        out_write->allocator = gravity_default_allocator();
        return GRAVITY_OK;
    };
    GravityDocument* rec_doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(rec_html.data(), rec_html.size(), &rec_opts, &rec_doc) ==
                       GRAVITY_ERR_BUDGET_EXCEEDED);
    GRAVITY_TEST_CHECK(rec_doc == nullptr);

    /* Speculative scanner: entity decode, srcset, <template>/<noscript> skip */
    const std::string scan_html =
        "<template><img src='ignored.png'></template>"
        "<noscript><img src='noscript.png'></noscript>"
        "<img src='/a?x=1&amp;y=2' srcset='/b.png 1x, /c.png 2x'>";
    std::vector<std::string> urls;
    GravityPreloadSink sink{};
    sink.user_ctx = &urls;
    sink.emit = [](const GravityPreloadHint* h, void* u) {
        static_cast<std::vector<std::string>*>(u)->emplace_back(h->url.data, h->url.length);
    };
    GRAVITY_TEST_CHECK(gravity_html_speculative_scan_ex(
        scan_html.data(), scan_html.size(), true, &sink) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(urls.size() == 3U);
    GRAVITY_TEST_CHECK(urls[0] == "/a?x=1&y=2");
    GRAVITY_TEST_CHECK(urls[1] == "/b.png");
    GRAVITY_TEST_CHECK(urls[2] == "/c.png");

    /* Strict bogus comment on '<?' flag */
    GravityHtmlTokenizerConfig strict_cfg{};
    std::string tok_kind;
    strict_cfg.bogus_comment_on_question_mark = true;
    strict_cfg.token_ctx = &tok_kind;
    strict_cfg.on_token = [](const GravityHtmlToken* t, void* u) {
        if (t->kind == GRAVITY_HTML_TOK_COMMENT) {
            *static_cast<std::string*>(u) = std::string(t->data.data, t->data.length);
        }
    };
    GravityHtmlTokenizer* stok = gravity_html_tokenizer_create(&strict_cfg);
    const char qpi[] = "<?xml foo?>";
    GRAVITY_TEST_CHECK(gravity_html_tokenizer_feed_utf8(
        stok, reinterpret_cast<const uint8_t*>(qpi), sizeof(qpi) - 1U, true) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(tok_kind == "?xml foo?");
    gravity_html_tokenizer_destroy(stok);

    /* Large multi-chunk streaming parser (> 1024B prescan) with <meta charset> switch */
    std::string big_stream = "<!DOCTYPE html><html><head>";
    big_stream.append(300U, ' ');
    big_stream.append("<meta charset=\"windows-1252\"></head><body><p>A");
    big_stream.push_back(static_cast<char>(0x80U)); /* Euro sign in windows-1252 */
    big_stream.append("</p>");
    big_stream.append(2048U, 'x');
    big_stream.append("</body></html>");

    GravityDocument* big_single = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_bytes(
        reinterpret_cast<const uint8_t*>(big_stream.data()), big_stream.size(), nullptr, &big_single) == GRAVITY_OK);

    GravityHtmlParser* big_parser = gravity_html_parser_create(nullptr);
    for (size_t off = 0U; off < big_stream.size(); off += 17U) {
        const size_t chunk = (big_stream.size() - off < 17U) ? (big_stream.size() - off) : 17U;
        GRAVITY_TEST_CHECK(gravity_html_parser_feed(
            big_parser, reinterpret_cast<const uint8_t*>(big_stream.data() + off), chunk) == GRAVITY_OK);
    }
    GravityDocument* big_stream_doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parser_finish(big_parser, &big_stream_doc) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_html_parser_encoding(big_parser) == GRAVITY_ENC_WINDOWS_1252);
    GravityOwnedBuffer d_single{};
    GravityOwnedBuffer d_stream{};
    GRAVITY_TEST_CHECK(gravity_html_dump_tree(big_single, GRAVITY_NODE_INVALID, nullptr, &d_single) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_html_dump_tree(big_stream_doc, GRAVITY_NODE_INVALID, nullptr, &d_stream) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(d_single.length == d_stream.length);
    GRAVITY_TEST_CHECK(std::memcmp(d_single.data, d_stream.data, d_single.length) == 0);
    gravity_owned_buffer_free(&d_single);
    gravity_owned_buffer_free(&d_stream);
    gravity_html_parser_destroy(big_parser);
    gravity_document_destroy(big_single);
    gravity_document_destroy(big_stream_doc);

    gravity_document_destroy(doc);
    return 0;
}

int test_phase20_tokenizer_error_positions() {
    struct ErrPos {
        GravityHtmlParseErrorCode code;
        size_t line;
        size_t col;
    };
    auto collect_errs = [](std::string_view input) -> std::vector<ErrPos> {
        std::vector<ErrPos> out;
        GravityHtmlTokenizerConfig cfg{};
        cfg.limits = gravity_html_default_limits();
        cfg.error_ctx = &out;
        cfg.on_error = [](GravityHtmlParseErrorCode c, size_t l, size_t col, void* u) {
            static_cast<std::vector<ErrPos>*>(u)->push_back(ErrPos{c, l, col});
        };
        GravityHtmlTokenizer* tok = gravity_html_tokenizer_create(&cfg);
        (void)gravity_html_tokenizer_feed_utf8(
            tok, reinterpret_cast<const uint8_t*>(input.data()), input.size(), true);
        gravity_html_tokenizer_destroy(tok);
        return out;
    };

    /* Delimiter-triggered duplicate attribute error position matches WPT/html5lib (col of delimiter) */
    const auto dup1 = collect_errs("<a a A>");
    GRAVITY_TEST_CHECK(dup1.size() == 1U &&
                       dup1[0].code == GRAVITY_HTML_ERR_DUPLICATE_ATTRIBUTE &&
                       dup1[0].line == 1U && dup1[0].col == 7U);
    const auto dup2 = collect_errs("<a a=1 a=2>");
    GRAVITY_TEST_CHECK(dup2.size() == 1U &&
                       dup2[0].code == GRAVITY_HTML_ERR_DUPLICATE_ATTRIBUTE &&
                       dup2[0].line == 1U && dup2[0].col == 9U);

    /* Processing instruction EOF error position matches html5lib target-end column */
    const auto pi1 = collect_errs("<?a a");
    GRAVITY_TEST_CHECK(pi1.size() == 1U &&
                       pi1[0].code == GRAVITY_HTML_ERR_EOF_IN_PROCESSING_INSTRUCTION &&
                       pi1[0].line == 1U && pi1[0].col == 4U);
    const auto pi2 = collect_errs("<?");
    GRAVITY_TEST_CHECK(pi2.size() == 1U &&
                       pi2[0].code == GRAVITY_HTML_ERR_EOF_IN_PROCESSING_INSTRUCTION &&
                       pi2[0].line == 1U && pi2[0].col == 3U);
    return 0;
}

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_html_serialize_and_fragment);
    GRAVITY_RUN_TEST(test_streaming_chunked_vs_single_shot);
    GRAVITY_RUN_TEST(test_depth_limit_dos_protection);
    GRAVITY_RUN_TEST(test_phase13_shadow_form_svg_and_scanner);
    GRAVITY_RUN_TEST(test_phase20_tokenizer_error_positions);
    GRAVITY_TEST_SUMMARY();
}
