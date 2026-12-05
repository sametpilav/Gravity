#include "gravity/gravity.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

struct DatTestCase {
    std::string file_name;
    size_t index = 0U;
    std::string data;
    bool has_fragment = false;
    std::string fragment_ns;
    std::string fragment_tag;
    bool script_on = false;
    bool script_off = false;
    size_t expected_error_count = 0U;
    std::string expected_doc;
};

std::string trim_cr(std::string s) {
    while (!s.empty() && s.back() == '\r') {
        s.pop_back();
    }
    return s;
}

std::vector<DatTestCase> parse_dat_file(const std::filesystem::path& path) {
    std::ifstream ifs(path, std::ios::binary);
    const std::string raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    std::vector<std::string> lines;
    size_t pos = 0U;
    while (pos <= raw.size()) {
        size_t nl = raw.find('\n', pos);
        if (nl == std::string::npos) {
            lines.push_back(trim_cr(raw.substr(pos)));
            break;
        }
        lines.push_back(trim_cr(raw.substr(pos, nl - pos)));
        pos = nl + 1U;
    }

    std::vector<DatTestCase> cases;
    DatTestCase cur{};
    std::string section;
    bool in_case = false;
    size_t idx = 0U;

    auto flush_case = [&]() {
        if (!in_case) {
            return;
        }
        while (!cur.expected_doc.empty() && cur.expected_doc.back() == '\n') {
            cur.expected_doc.pop_back();
        }
        if (!cur.data.empty() && cur.data.back() == '\n') {
            cur.data.pop_back();
        }
        cases.push_back(std::move(cur));
        cur = DatTestCase{};
        section.clear();
        in_case = false;
    };

    for (const std::string& line : lines) {
        if (line == "#data") {
            flush_case();
            in_case = true;
            cur.file_name = path.filename().string();
            cur.index = ++idx;
            section = "#data";
            continue;
        }
        if (!in_case) {
            continue;
        }
        if (line == "#errors" || line == "#new-errors" || line == "#document" ||
            line == "#document-fragment" || line == "#script-on" || line == "#script-off" ||
            line == "#description") {
            section = line;
            if (line == "#script-on") cur.script_on = true;
            if (line == "#script-off") cur.script_off = true;
            if (line == "#document-fragment") cur.has_fragment = true;
            continue;
        }
        if (section == "#data") {
            cur.data += line;
            cur.data.push_back('\n');
        } else if (section == "#errors" || section == "#new-errors") {
            if (!line.empty()) {
                ++cur.expected_error_count;
            }
        } else if (section == "#document-fragment") {
            const size_t sp = line.find(' ');
            if (sp != std::string::npos) {
                cur.fragment_ns = line.substr(0U, sp);
                cur.fragment_tag = line.substr(sp + 1U);
            } else {
                cur.fragment_ns.clear();
                cur.fragment_tag = line;
            }
        } else if (section == "#document") {
            cur.expected_doc += line;
            cur.expected_doc.push_back('\n');
        }
    }
    flush_case();
    return cases;
}

GravityStatus allocate_owned_str(GravityOwnedBuffer* out, std::string_view s) {
    if (out == nullptr || s.empty()) return GRAVITY_OK;
    const GravityAllocator* alloc = gravity_default_allocator();
    uint8_t* mem = static_cast<uint8_t*>(gravity_alloc_aligned(alloc, s.size() + 1U, alignof(uint8_t)));
    if (mem == nullptr) return GRAVITY_ERR_OOM;
    std::memcpy(mem, s.data(), s.size());
    mem[s.size()] = '\0';
    out->data = mem;
    out->length = s.size();
    out->capacity = s.size() + 1U;
    out->allocator = alloc;
    return GRAVITY_OK;
}

GravityStatus eval_wpt_script_case(GravityDocument* doc,
                                   GravityNodeId /*script_elem*/,
                                   const char* text,
                                   size_t text_len,
                                   GravityOwnedBuffer* out_document_write,
                                   void* /*user_ctx*/) {
    const std::string_view src(text != nullptr ? text : "", text_len);
    if (src == "document.getElementById(\"A\").id = \"B\"") {
        GravityCssSelectorList* sel = nullptr;
        if (gravity_css_parse_selector("#A", 2U, nullptr, &sel) == GRAVITY_OK) {
            const GravityNodeId node = gravity_css_query_selector(sel, doc, GRAVITY_NODE_INVALID);
            if (node != GRAVITY_NODE_INVALID) {
                gravity_dom_element_set_attr(doc, node, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID,
                                             GRAVITY_ATOM_ATTR_ID, "B", 1U);
            }
            gravity_css_selector_destroy(sel);
        }
    } else if (src == "document.getElementsByTagName(\"font\")[2].setAttribute(\"size\", \"5\");") {
        GravityCssSelectorList* sel = nullptr;
        if (gravity_css_parse_selector("font", 4U, nullptr, &sel) == GRAVITY_OK) {
            GravityNodeId* nodes = nullptr;
            size_t cnt = 0U;
            if (gravity_css_query_selector_all(sel, doc, GRAVITY_NODE_INVALID, nullptr, &nodes, &cnt) ==
                    GRAVITY_OK &&
                cnt > 2U) {
                const GravityAtom sz_atom =
                    gravity_atom_intern(gravity_document_atoms(doc), "size", 4U);
                gravity_dom_element_set_attr(doc, nodes[2], GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID,
                                             sz_atom, "5", 1U);
            }
            gravity_css_node_list_free(nullptr, nodes);
            gravity_css_selector_destroy(sel);
        }
    } else if (src ==
               "var t=document.querySelector('table');document.documentElement.remove();document.appendChild(t)") {
        GravityCssSelectorList* sel = nullptr;
        GravityNodeId tbl = GRAVITY_NODE_INVALID;
        if (gravity_css_parse_selector("table", 5U, nullptr, &sel) == GRAVITY_OK) {
            tbl = gravity_css_query_selector(sel, doc, GRAVITY_NODE_INVALID);
            gravity_css_selector_destroy(sel);
        }
        const GravityNodeId html = gravity_document_element(doc);
        if (html != GRAVITY_NODE_INVALID) gravity_dom_remove_child(doc, html);
        if (tbl != GRAVITY_NODE_INVALID) {
            gravity_dom_append_child(doc, gravity_document_root(doc), tbl);
        }
    } else if (src == "document.write(\"2\")") {
        return allocate_owned_str(out_document_write, "2");
    } else if (src ==
               "document.write(\"<script>document.write('2')</scr\"+ \"ipt><script>document.write('3')</scr\" + \"ipt>\")") {
        return allocate_owned_str(
            out_document_write,
            "<script>document.write('2')</script><script>document.write('3')</script>");
    } else if (src == "document.write('2')") {
        return allocate_owned_str(out_document_write, "2");
    } else if (src == "document.write('3')") {
        return allocate_owned_str(out_document_write, "3");
    }
    return GRAVITY_OK;
}

int run_wpt_tree_conformance() {
    namespace fs = std::filesystem;
    const fs::path wpt_dir = fs::path(GRAVITY_SOURCE_DIR) / "third_party" / "specs" / "wpt" /
                             "html" / "syntax" / "parsing" / "resources";
    if (!fs::exists(wpt_dir)) {
        std::fprintf(stderr, "Missing WPT tree-construction resources dir.\n");
        return 1;
    }

    size_t total = 0U;
    size_t passed = 0U;
    size_t printed = 0U;

    std::vector<fs::path> dat_files;
    for (const auto& entry : fs::directory_iterator(wpt_dir)) {
        if (entry.path().extension() == ".dat") {
            dat_files.push_back(entry.path());
        }
    }
    std::sort(dat_files.begin(), dat_files.end());

    for (const fs::path& df : dat_files) {
        const std::string fname = df.filename().string();
        const bool is_scripted_file = (fname.rfind("scripted_", 0U) == 0U);
        const auto cases = parse_dat_file(df);
        for (const auto& tc : cases) {
            ++total;
            GravityHtmlParseOptions opts = gravity_html_default_options();
            opts.scripting_enabled = tc.script_on || is_scripted_file;
            if (is_scripted_file) {
                opts.on_script_end = &eval_wpt_script_case;
            }

            GravityOwnedBuffer dumped{};
            bool ok = false;

            if (tc.has_fragment) {
                GravityDocument* doc = gravity_document_create(nullptr, 0U);
                GravityNamespace ns = GRAVITY_NS_HTML;
                if (tc.fragment_ns == "svg") ns = GRAVITY_NS_SVG;
                else if (tc.fragment_ns == "math") ns = GRAVITY_NS_MATHML;
                const GravityAtom ctx_atom = gravity_atom_intern(
                    gravity_document_atoms(doc), tc.fragment_tag.data(), tc.fragment_tag.size());
                const GravityNodeId ctx_elem = gravity_dom_create_element(doc, ns, ctx_atom);
                GravityNodeId frag = GRAVITY_NODE_INVALID;
                if (gravity_html_parse_fragment_utf8(
                        doc, ctx_elem, tc.data.data(), tc.data.size(), &opts, &frag) == GRAVITY_OK &&
                    gravity_html_dump_tree(doc, frag, nullptr, &dumped) == GRAVITY_OK) {
                    const std::string got(reinterpret_cast<const char*>(dumped.data), dumped.length);
                    ok = (got == tc.expected_doc);
                    if (!ok && printed < 30U) {
                        ++printed;
                        std::cerr << "[TREE FAIL FRAG] " << tc.file_name << " #" << tc.index
                                  << "\nEXP:\n" << tc.expected_doc << "\nGOT:\n" << got << "\n";
                    }
                }
                gravity_owned_buffer_free(&dumped);
                gravity_document_destroy(doc);
            } else {
                GravityDocument* doc = nullptr;
                if (gravity_html_parse_utf8(tc.data.data(), tc.data.size(), &opts, &doc) == GRAVITY_OK &&
                    gravity_html_dump_tree(doc, GRAVITY_NODE_INVALID, nullptr, &dumped) == GRAVITY_OK) {
                    const std::string got(reinterpret_cast<const char*>(dumped.data), dumped.length);
                    ok = (got == tc.expected_doc);
                    if (!ok && printed < 30U) {
                        ++printed;
                        std::cerr << "[TREE FAIL] " << tc.file_name << " #" << tc.index
                                  << "\nDATA:\n" << tc.data
                                  << "\nEXP:\n" << tc.expected_doc << "\nGOT:\n" << got << "\n";
                    }
                }
                gravity_owned_buffer_free(&dumped);
                gravity_document_destroy(doc);
            }
            if (ok) {
                ++passed;
            }
        }
    }

    std::printf("[wpt-tree-conformance] %zu / %zu passed\n", passed, total);

    /* Dual-mode telemetry: test cases without explicit #script-on/#script-off under script_enabled=true */
    size_t dual_total = 0U;
    size_t dual_passed = 0U;
    for (const fs::path& df : dat_files) {
        const auto cases = parse_dat_file(df);
        for (const auto& tc : cases) {
            if (tc.script_on || tc.script_off) continue;
            ++dual_total;
            GravityHtmlParseOptions dopts = gravity_html_default_options();
            dopts.scripting_enabled = true;
            GravityOwnedBuffer dumped{};
            bool dok = false;
            if (tc.has_fragment) {
                GravityDocument* doc = gravity_document_create(nullptr, 0U);
                GravityNamespace ns = GRAVITY_NS_HTML;
                if (tc.fragment_ns == "svg") ns = GRAVITY_NS_SVG;
                else if (tc.fragment_ns == "math") ns = GRAVITY_NS_MATHML;
                const GravityAtom ctx_atom = gravity_atom_intern(
                    gravity_document_atoms(doc), tc.fragment_tag.data(), tc.fragment_tag.size());
                const GravityNodeId ctx_elem = gravity_dom_create_element(doc, ns, ctx_atom);
                GravityNodeId frag = GRAVITY_NODE_INVALID;
                if (gravity_html_parse_fragment_utf8(
                        doc, ctx_elem, tc.data.data(), tc.data.size(), &dopts, &frag) == GRAVITY_OK &&
                    gravity_html_dump_tree(doc, frag, nullptr, &dumped) == GRAVITY_OK) {
                    dok = (std::string(reinterpret_cast<const char*>(dumped.data), dumped.length) ==
                           tc.expected_doc);
                }
                gravity_owned_buffer_free(&dumped);
                gravity_document_destroy(doc);
            } else {
                GravityDocument* doc = nullptr;
                if (gravity_html_parse_utf8(tc.data.data(), tc.data.size(), &dopts, &doc) == GRAVITY_OK &&
                    gravity_html_dump_tree(doc, GRAVITY_NODE_INVALID, nullptr, &dumped) == GRAVITY_OK) {
                    dok = (std::string(reinterpret_cast<const char*>(dumped.data), dumped.length) ==
                           tc.expected_doc);
                }
                gravity_owned_buffer_free(&dumped);
                gravity_document_destroy(doc);
            }
            if (dok) ++dual_passed;
        }
    }
    std::printf("[wpt-tree-dualmode] %zu / %zu passed (%.1f%%)\n", dual_passed, dual_total,
                dual_total > 0U ? (100.0 * static_cast<double>(dual_passed) / static_cast<double>(dual_total))
                                : 0.0);

    /* Parse all official WPT template HTML fixtures cleanly */
    size_t tpl_total = 0U;
    size_t tpl_ok = 0U;
    const fs::path tpl_dir = fs::path(GRAVITY_SOURCE_DIR) / "third_party" / "specs" / "wpt" /
                             "html" / "syntax" / "parsing" / "template";
    if (fs::exists(tpl_dir)) {
        for (const auto& e : fs::recursive_directory_iterator(tpl_dir)) {
            if (!e.is_regular_file() || e.path().extension() != ".html") continue;
            std::ifstream tfs(e.path(), std::ios::binary);
            const std::string tdata((std::istreambuf_iterator<char>(tfs)), std::istreambuf_iterator<char>());
            GravityDocument* tdoc = nullptr;
            ++tpl_total;
            if (gravity_html_parse_utf8(tdata.data(), tdata.size(), nullptr, &tdoc) == GRAVITY_OK &&
                tdoc != nullptr && gravity_document_root(tdoc) != GRAVITY_NODE_INVALID) {
                ++tpl_ok;
            }
            gravity_document_destroy(tdoc);
        }
        std::printf("[wpt-html-template-parse] %zu / %zu passed\n", tpl_ok, tpl_total);
    }

    return (passed == total && total > 0U && tpl_ok == tpl_total) ? 0 : 1;
}

int run_full_encoding_parser_conformance() {
    namespace fs = std::filesystem;
    const fs::path enc_dir = fs::path(GRAVITY_SOURCE_DIR) / "third_party" / "specs" / "html5lib-tests" / "encoding";
    size_t total = 0U;
    size_t passed = 0U;
    for (const fs::path& rel : {fs::path("tests1.dat"), fs::path("tests2.dat"), fs::path("test-yahoo-jp.dat")}) {
        const fs::path p = enc_dir / rel;
        if (!fs::exists(p)) continue;
        std::ifstream ifs(p, std::ios::binary);
        const std::string raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        size_t pos = 0U;
        while (pos < raw.size()) {
            const size_t data_hdr = raw.find("#data\n", pos);
            if (data_hdr == std::string::npos) break;
            const size_t data_start = data_hdr + 6U;
            const size_t enc_hdr = raw.find("\n#encoding\n", data_start);
            if (enc_hdr == std::string::npos) break;
            const size_t enc_start = enc_hdr + 11U;
            size_t enc_end = raw.find('\n', enc_start);
            if (enc_end == std::string::npos) enc_end = raw.size();
            pos = enc_end;

            const std::string input = raw.substr(data_start, enc_hdr - data_start);
            std::string expected_label = raw.substr(enc_start, enc_end - enc_start);
            while (!expected_label.empty() && (expected_label.back() == '\r' || expected_label.back() == ' ')) {
                expected_label.pop_back();
            }
            const GravityEncodingId expected_enc =
                gravity_encoding_from_label(expected_label.data(), expected_label.size());

            GravityHtmlParser* parser = gravity_html_parser_create(nullptr);
            gravity_html_parser_feed(parser, reinterpret_cast<const uint8_t*>(input.data()), input.size());
            GravityDocument* doc = nullptr;
            gravity_html_parser_finish(parser, &doc);
            const GravityEncodingId got_enc = gravity_html_parser_encoding(parser);
            gravity_document_destroy(doc);
            gravity_html_parser_destroy(parser);

            ++total;
            if (got_enc == expected_enc) {
                ++passed;
            } else {
                std::cerr << "[ENC FULL FAIL] " << rel.string() << " #" << total
                          << " exp=" << gravity_encoding_name(expected_enc)
                          << " got=" << gravity_encoding_name(got_enc) << "\n";
            }
        }
    }
    std::printf("[full-encoding-parser] %zu / %zu passed\n", passed, total);
    return (passed == total && total > 0U) ? 0 : 1;
}

} /* namespace */

int main() {
    const int rc1 = run_full_encoding_parser_conformance();
    const int rc2 = run_wpt_tree_conformance();
    return (rc1 == 0 && rc2 == 0) ? 0 : 1;
}
