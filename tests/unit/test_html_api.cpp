#include "gravity/gravity.hpp"
#include "test_harness.h"

#include <cstring>
#include <string>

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

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_html_serialize_and_fragment);
    GRAVITY_RUN_TEST(test_streaming_chunked_vs_single_shot);
    GRAVITY_RUN_TEST(test_depth_limit_dos_protection);
    GRAVITY_TEST_SUMMARY();
}
