#include "gravity/gravity.hpp"
#include "test_harness.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

int test_encoding_labels_and_decode() {
    GRAVITY_TEST_CHECK(gravity_encoding_from_label("  UTF8 ", 7U) == GRAVITY_ENC_UTF8);
    GRAVITY_TEST_CHECK(gravity_encoding_from_label("latin1", 6U) == GRAVITY_ENC_WINDOWS_1252);
    GRAVITY_TEST_CHECK(gravity_encoding_from_label("iso-8859-1", 10U) == GRAVITY_ENC_WINDOWS_1252);
    GRAVITY_TEST_CHECK(gravity_encoding_from_label("iso8859-2", 9U) == GRAVITY_ENC_ISO_8859_2);
    GRAVITY_TEST_CHECK(gravity_encoding_from_label("euc-jp", 6U) == GRAVITY_ENC_EUC_JP);

    /* UTF-8 maximal subpart replacement check per WHATWG Encoding 8.1 */
    const uint8_t bad_utf8[] = {'A', 0xE0U, 0x80U, 'B'}; /* 0xE0 requires >= 0xA0 */
    GravityOwnedBuffer out{};
    GRAVITY_TEST_CHECK(gravity_decode_all_to_utf8(
        GRAVITY_ENC_UTF8, GRAVITY_DECODE_REPLACEMENT, bad_utf8, sizeof(bad_utf8), nullptr, &out) == GRAVITY_OK);
    const std::string decoded(reinterpret_cast<const char*>(out.data), out.length);
    GRAVITY_TEST_CHECK(decoded == "A\xEF\xBF\xBD\xEF\xBF\xBD" "B");
    gravity_owned_buffer_free(&out);

    GRAVITY_TEST_CHECK(gravity_decode_all_to_utf8(
        GRAVITY_ENC_UTF8, GRAVITY_DECODE_FATAL, bad_utf8, sizeof(bad_utf8), nullptr, &out) == GRAVITY_ERR_DECODE_FATAL);

    /* Windows-1252 Euro sign 0x80 -> U+20AC */
    const uint8_t win1252[] = {0x80U, '1'};
    GRAVITY_TEST_CHECK(gravity_decode_all_to_utf8(
        GRAVITY_ENC_WINDOWS_1252, GRAVITY_DECODE_REPLACEMENT, win1252, sizeof(win1252), nullptr, &out) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string(reinterpret_cast<const char*>(out.data), out.length) == "\xE2\x82\xAC" "1");
    gravity_owned_buffer_free(&out);
    return 0;
}

int test_html5lib_encoding_suite() {
    namespace fs = std::filesystem;
    const fs::path enc_dir = fs::path(GRAVITY_SOURCE_DIR) / "third_party" / "specs" / "html5lib-tests" / "encoding";
    if (!fs::exists(enc_dir)) {
        return 0;
    }

    size_t total = 0U;
    size_t passed = 0U;
    for (const fs::path& rel : {fs::path("tests1.dat"), fs::path("tests2.dat"), fs::path("test-yahoo-jp.dat")}) {
        const fs::path p = enc_dir / rel;
        if (!fs::exists(p)) {
            continue;
        }
        std::ifstream ifs(p, std::ios::binary);
        const std::string raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());

        size_t pos = 0U;
        while (pos < raw.size()) {
            const size_t data_hdr = raw.find("#data\n", pos);
            if (data_hdr == std::string::npos) {
                break;
            }
            const size_t data_start = data_hdr + 6U;
            const size_t enc_hdr = raw.find("\n#encoding\n", data_start);
            if (enc_hdr == std::string::npos) {
                break;
            }
            const size_t enc_start = enc_hdr + 11U;
            size_t enc_end = raw.find('\n', enc_start);
            if (enc_end == std::string::npos) {
                enc_end = raw.size();
            }
            const std::string input = raw.substr(data_start, enc_hdr - data_start);
            std::string expected_label = raw.substr(enc_start, enc_end - enc_start);
            pos = enc_end;
            while (!expected_label.empty() && (expected_label.back() == '\r' || expected_label.back() == ' ')) {
                expected_label.pop_back();
            }

            const GravityEncodingId expected_enc =
                gravity_encoding_from_label(expected_label.data(), expected_label.size());
            const GravitySniffResult sniff = gravity_encoding_sniff_html(
                reinterpret_cast<const uint8_t*>(input.data()),
                input.size(),
                GravityStrSpan{nullptr, 0U},
                GRAVITY_ENC_WINDOWS_1252);

            /*
             * Pure 1024-byte prescan (WHATWG 13.2.3.2) stops at GRAVITY_HTML_PRESCAN_MAX_BYTES;
             * cases whose <meta> lies past byte 1024 require full HTML parser re-encoding (13.2.3.4),
             * verified in Phase 1.6 full HTML parser conformance suite.
             */
            const size_t meta_pos = input.find("<meta");
            const bool requires_post_prescan_parser =
                (meta_pos != std::string::npos &&
                 meta_pos + 24U >= static_cast<size_t>(GRAVITY_HTML_PRESCAN_MAX_BYTES));
            if (requires_post_prescan_parser) {
                GRAVITY_TEST_CHECK(sniff.encoding == GRAVITY_ENC_WINDOWS_1252);
                continue;
            }

            ++total;
            if (sniff.encoding == expected_enc) {
                ++passed;
            } else {
                std::cerr << "Encoding mismatch in " << rel.string()
                          << " case " << total << ": expected=" << gravity_encoding_name(expected_enc)
                          << " got=" << gravity_encoding_name(sniff.encoding) << "\n";
            }
        }
    }
    std::printf("[encoding-conformance] %zu / %zu passed\n", passed, total);
    GRAVITY_TEST_CHECK(total > 0U);
    GRAVITY_TEST_CHECK(passed == total);
    return 0;
}

int test_arena_dom_operations() {
    GravityDocument* doc = gravity_document_create(nullptr, 0U);
    GRAVITY_TEST_CHECK(doc != nullptr);

    const GravityNodeId root = gravity_document_root(doc);
    const GravityNodeId html = gravity_dom_create_element(doc, GRAVITY_NS_HTML, GRAVITY_ATOM_HTML);
    const GravityNodeId body = gravity_dom_create_element(doc, GRAVITY_NS_HTML, GRAVITY_ATOM_BODY);
    const GravityNodeId p = gravity_dom_create_element(doc, GRAVITY_NS_HTML, GRAVITY_ATOM_P);
    const GravityNodeId span = gravity_dom_create_element(doc, GRAVITY_NS_HTML, GRAVITY_ATOM_SPAN);

    GRAVITY_TEST_CHECK(gravity_dom_append_child(doc, root, html) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(doc, html, body) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(doc, body, p) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_insert_before(doc, body, span, p) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_node_first_child(doc, body) == span);
    GRAVITY_TEST_CHECK(gravity_dom_node_next_sibling(doc, span) == p);

    /* Text coalescing */
    GRAVITY_TEST_CHECK(gravity_dom_append_text_to_node(doc, p, "Hello ", 6U) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_append_text_to_node(doc, p, "Gravity", 7U) == GRAVITY_OK);
    const GravityNodeId txt = gravity_dom_node_first_child(doc, p);
    GRAVITY_TEST_CHECK(gravity_dom_node_last_child(doc, p) == txt);
    const GravityStrSpan tv = gravity_dom_node_text(doc, txt);
    GRAVITY_TEST_CHECK(std::string_view(tv.data, tv.length) == "Hello Gravity");

    /* Attributes: add_if_missing preserves first attribute per WHATWG */
    GRAVITY_TEST_CHECK(gravity_dom_element_add_attr_if_missing(
        doc, p, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID, GRAVITY_ATOM_ATTR_CLASS, "lead", 4U) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_element_add_attr_if_missing(
        doc, p, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID, GRAVITY_ATOM_ATTR_CLASS, "ignored", 7U) == GRAVITY_OK);
    GravityStrSpan attr_val{};
    GRAVITY_TEST_CHECK(gravity_dom_element_get_attr(doc, p, GRAVITY_ATOM_ATTR_CLASS, &attr_val));
    GRAVITY_TEST_CHECK(std::string_view(attr_val.data, attr_val.length) == "lead");

    /* Reparent guard against cycle */
    GRAVITY_TEST_CHECK(gravity_dom_append_child(doc, p, html) == GRAVITY_ERR_INVALID_ARG);

    gravity_document_destroy(doc);
    return 0;
}

int test_cjk_multibyte_decoding() {
#ifdef GRAVITY_HAVE_CJK_ENCODINGS
    GravityOwnedBuffer out{};

    /* Shift_JIS: 0x82 0xA0 -> Hiragana A (U+3042 = \xE3\x81\x82) + halfwidth 0xB1 -> U+FF71 (\xEF\xBD\xB1) */
    const uint8_t sjis[] = {0x82U, 0xA0U, 0xB1U};
    GRAVITY_TEST_CHECK(gravity_decode_all_to_utf8(
        GRAVITY_ENC_SHIFT_JIS, GRAVITY_DECODE_REPLACEMENT, sjis, sizeof(sjis), nullptr, &out) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string(reinterpret_cast<const char*>(out.data), out.length) ==
                       "\xE3\x81\x82\xEF\xBD\xB1");
    gravity_owned_buffer_free(&out);

    /* EUC-JP: 0xA4 0xA2 -> Hiragana A (U+3042) */
    const uint8_t eucjp[] = {0xA4U, 0xA2U};
    GRAVITY_TEST_CHECK(gravity_decode_all_to_utf8(
        GRAVITY_ENC_EUC_JP, GRAVITY_DECODE_REPLACEMENT, eucjp, sizeof(eucjp), nullptr, &out) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string(reinterpret_cast<const char*>(out.data), out.length) == "\xE3\x81\x82");
    gravity_owned_buffer_free(&out);

    /* ISO-2022-JP: ESC $ B 0x24 0x22 ESC ( B 'A' -> Hiragana A + 'A' */
    const uint8_t iso2022[] = {0x1BU, '$', 'B', 0x24U, 0x22U, 0x1BU, '(', 'B', 'A'};
    GRAVITY_TEST_CHECK(gravity_decode_all_to_utf8(
        GRAVITY_ENC_ISO_2022_JP, GRAVITY_DECODE_REPLACEMENT, iso2022, sizeof(iso2022), nullptr, &out) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string(reinterpret_cast<const char*>(out.data), out.length) ==
                       "\xE3\x81\x82" "A");
    gravity_owned_buffer_free(&out);

    /* EUC-KR: 0xB0 0xA1 -> Hangul GA (U+AC00 = \xEA\xB0\x80) */
    const uint8_t euckr[] = {0xB0U, 0xA1U};
    GRAVITY_TEST_CHECK(gravity_decode_all_to_utf8(
        GRAVITY_ENC_EUC_KR, GRAVITY_DECODE_REPLACEMENT, euckr, sizeof(euckr), nullptr, &out) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string(reinterpret_cast<const char*>(out.data), out.length) == "\xEA\xB0\x80");
    gravity_owned_buffer_free(&out);

    /* Big5: 0xA4 0x40 -> U+4E00 (\xE4\xB8\x80) */
    const uint8_t big5[] = {0xA4U, 0x40U};
    GRAVITY_TEST_CHECK(gravity_decode_all_to_utf8(
        GRAVITY_ENC_BIG5, GRAVITY_DECODE_REPLACEMENT, big5, sizeof(big5), nullptr, &out) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string(reinterpret_cast<const char*>(out.data), out.length) == "\xE4\xB8\x80");
    gravity_owned_buffer_free(&out);

    /* GB18030 2-byte + 4-byte: 0xB0 0xA1 -> U+554A (\xE5\x95\x8A), 0x81 0x30 0x81 0x30 -> U+0080 */
    const uint8_t gb[] = {0xB0U, 0xA1U, 0x81U, 0x30U, 0x81U, 0x30U};
    GRAVITY_TEST_CHECK(gravity_decode_all_to_utf8(
        GRAVITY_ENC_GB18030, GRAVITY_DECODE_REPLACEMENT, gb, sizeof(gb), nullptr, &out) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string(reinterpret_cast<const char*>(out.data), out.length) ==
                       "\xE5\x95\x8A\xC2\x80");
    gravity_owned_buffer_free(&out);

    /* GB18030 3-byte invalid 4th byte: reprocesses trailing ASCII without drop */
    const uint8_t gb_err[] = {0x81U, 0x30U, 0x81U, '!'};
    GRAVITY_TEST_CHECK(gravity_decode_all_to_utf8(
        GRAVITY_ENC_GB18030, GRAVITY_DECODE_REPLACEMENT, gb_err, sizeof(gb_err), nullptr, &out) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string(reinterpret_cast<const char*>(out.data), out.length) ==
                       "\xEF\xBF\xBD" "0\xEF\xBF\xBD" "!");
    gravity_owned_buffer_free(&out);

    /* ISO-2022-JP empty escape sequence emits U+FFFD, invalid escape reconsumes ASCII, 0x0E emits U+FFFD */
    const uint8_t iso_edge[] = {0x1BU, '$', 'B', 0x1BU, '(', 'B', 0x1BU, 'X', 'A', 0x0EU};
    GRAVITY_TEST_CHECK(gravity_decode_all_to_utf8(
        GRAVITY_ENC_ISO_2022_JP, GRAVITY_DECODE_REPLACEMENT, iso_edge, sizeof(iso_edge), nullptr, &out) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string(reinterpret_cast<const char*>(out.data), out.length) ==
                       "\xEF\xBF\xBD\xEF\xBF\xBDXA\xEF\xBF\xBD");
    gravity_owned_buffer_free(&out);
#endif
    /* BOM handling (ignoreBOM false vs true) & TextEncoder UTF-8 */
    const uint8_t utf8_bom[] = {0xEFU, 0xBBU, 0xBFU, 'H', 'i'};
    GravityDecoderOptions dec_strip{GRAVITY_DECODE_REPLACEMENT, false};
    GravityDecoder* d1 = gravity_decoder_create_ex(GRAVITY_ENC_UTF8, &dec_strip, nullptr);
    GRAVITY_TEST_CHECK(d1 != nullptr);
    GravityOwnedBuffer b1{};
    GRAVITY_TEST_CHECK(gravity_decoder_feed(d1, utf8_bom, sizeof(utf8_bom), true,
                                            &b1.data, &b1.length, &b1.capacity) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string(reinterpret_cast<const char*>(b1.data), b1.length) == "Hi");
    gravity_owned_buffer_free(&b1);
    gravity_decoder_destroy(d1);

    GravityDecoderOptions dec_keep{GRAVITY_DECODE_REPLACEMENT, true};
    GravityDecoder* d2 = gravity_decoder_create_ex(GRAVITY_ENC_UTF8, &dec_keep, nullptr);
    GRAVITY_TEST_CHECK(d2 != nullptr);
    GravityOwnedBuffer b2{};
    GRAVITY_TEST_CHECK(gravity_decoder_feed(d2, utf8_bom, sizeof(utf8_bom), true,
                                            &b2.data, &b2.length, &b2.capacity) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string(reinterpret_cast<const char*>(b2.data), b2.length) ==
                       "\xEF\xBB\xBF" "Hi");
    gravity_owned_buffer_free(&b2);
    gravity_decoder_destroy(d2);

    /* TextEncoder: lone UTF-8/WTF-8 surrogate \xED\xA0\x80 replaced by U+FFFD */
    const char wtf8_in[] = {'a', '\xED', '\xA0', '\x80', 'b'};
    GravityOwnedBuffer enc_out{};
    GRAVITY_TEST_CHECK(gravity_encode_utf8(wtf8_in, sizeof(wtf8_in), nullptr, &enc_out) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string(reinterpret_cast<const char*>(enc_out.data), enc_out.length) ==
                       "a\xEF\xBF\xBD" "b");
    gravity_owned_buffer_free(&enc_out);
    return 0;
}

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_encoding_labels_and_decode);
    GRAVITY_RUN_TEST(test_html5lib_encoding_suite);
    GRAVITY_RUN_TEST(test_arena_dom_operations);
    GRAVITY_RUN_TEST(test_cjk_multibyte_decoding);
    GRAVITY_TEST_SUMMARY();
}
