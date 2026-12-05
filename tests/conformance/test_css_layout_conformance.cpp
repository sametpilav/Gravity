#include "gravity/gravity.hpp"
#include "gravity/adapters/reference_ports.h"
#ifdef GRAVITY_HAVE_BUILTIN_CODECS
#include "gravity/codecs/codecs.h"
#endif
#include "../unit/test_harness.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr float kTol = 1.0F;

bool approx(float a, float b, float tol = kTol) noexcept {
    return std::fabs(a - b) <= tol;
}

GravityNodeId query_node(GravityDocument* doc, std::string_view sel_s) {
    GravityCssSelectorList* sel = nullptr;
    if (gravity_css_parse_selector(sel_s.data(), sel_s.size(), nullptr, &sel) != GRAVITY_OK ||
        sel == nullptr) {
        return GRAVITY_NODE_INVALID;
    }
    const GravityNodeId nid = gravity_css_query_selector(sel, doc, GRAVITY_NODE_INVALID);
    gravity_css_selector_destroy(sel);
    return nid;
}

GravityLayoutBoxView box_for(GravityDocument* doc, GravityLayoutTree* layout, std::string_view sel) {
    GravityLayoutBoxView v{};
    const GravityNodeId n = query_node(doc, sel);
    if (n == GRAVITY_NODE_INVALID) {
        return v;
    }
    gravity_layout_get_box(layout, gravity_layout_box_for_node(layout, n), &v);
    return v;
}

int test_css_cascade_layers_specificity_important_and_l4_selectors() {
    constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><head><style>\n"
        "@layer base, theme;\n"
        "@layer theme { #hero.box { width: 300px; color: rgb(0, 128, 0); } }\n"
        "@layer base { div.box { width: 500px !important; color: #ff0000; } }\n"
        ":where(#hero) { width: 999px; }\n"
        ".list > li:nth-child(2n+1) { height: 30px; }\n"
        ".list > li:not(.skip) { margin-bottom: 4px; }\n"
        ".wrap:has(.badge) { padding-left: 16px; }\n"
        "a[data-tag^='grav'][data-tag$='ity'][data-tag*='av'] { width: calc(clamp(40px, 120px, 200px) + 10px); }\n"
        "</style></head><body>\n"
        "<div id='hero' class='box'>Hero</div>\n"
        "<ul class='list'><li id='i1'>1</li><li id='i2' class='skip'>2</li><li id='i3'>3</li></ul>\n"
        "<div id='w1' class='wrap'><span class='badge'>ok</span></div>\n"
        "<div id='w2' class='wrap'>plain</div>\n"
        "<a id='lnk' data-tag='gravity' style='display:block'>Link</a>\n"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK);
    auto styles = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(styles.valid());

    /* Per CSS Cascade 5: lower @layer !important overrides higher @layer !important / normal;
       normal author layer @layer theme beats @layer base; :where(#hero) has 0 specificity! */
    const auto* hero_st = gravity_css_style_for_node(styles.handle(), query_node(doc, "#hero"));
    GRAVITY_TEST_CHECK(hero_st != nullptr);
    GRAVITY_TEST_CHECK(approx(hero_st->width.value, 500.0F));
    GRAVITY_TEST_CHECK(hero_st->color.g == 128U && hero_st->color.r == 0U);

    const auto* i1_st = gravity_css_style_for_node(styles.handle(), query_node(doc, "#i1"));
    const auto* i2_st = gravity_css_style_for_node(styles.handle(), query_node(doc, "#i2"));
    GRAVITY_TEST_CHECK(i1_st != nullptr && approx(i1_st->height.value, 30.0F) &&
                       approx(i1_st->margin.bottom.value, 4.0F));
    GRAVITY_TEST_CHECK(i2_st != nullptr && i2_st->margin.bottom.value == 0.0F);

    const auto* w1_st = gravity_css_style_for_node(styles.handle(), query_node(doc, "#w1"));
    const auto* w2_st = gravity_css_style_for_node(styles.handle(), query_node(doc, "#w2"));
    GRAVITY_TEST_CHECK(w1_st != nullptr && approx(w1_st->padding.left.value, 16.0F));
    GRAVITY_TEST_CHECK(w2_st != nullptr && w2_st->padding.left.value == 0.0F);

    const auto* lnk_st = gravity_css_style_for_node(styles.handle(), query_node(doc, "#lnk"));
    GRAVITY_TEST_CHECK(lnk_st != nullptr && approx(lnk_st->width.value, 130.0F));

    gravity_document_destroy(doc);
    return 0;
}

int test_bfc_float_containment_flex_wrap_and_grid_align() {
    constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><body style='margin:0'>\n"
        "<div id='bfc' style='display:flow-root;width:300px'>\n"
        "  <div style='float:left;width:80px;height:90px'>F</div>\n"
        "  <div style='height:20px'>S</div>\n"
        "</div>\n"
        "<div style='display:flex;flex-wrap:wrap;justify-content:space-between;align-items:center;width:240px;height:120px'>\n"
        "  <div id='fw1' style='width:100px;height:40px'>1</div>\n"
        "  <div id='fw2' style='width:100px;height:60px'>2</div>\n"
        "  <div id='fw3' style='width:100px;height:30px'>3</div>\n"
        "</div>\n"
        "<div style='display:grid;width:200px;height:200px;grid-template-columns:repeat(2, 1fr);"
        "            grid-auto-rows:40px;align-content:center'>\n"
        "  <div id='ga1'>A</div><div id='ga2'>B</div>\n"
        "</div>\n"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK);
    auto styles = gravity::StyleTree::resolve_document(doc);
    auto layout = gravity::LayoutTree::compute(doc, styles.handle());
    GRAVITY_TEST_CHECK(layout.valid());

    const auto bfc = box_for(doc, layout.handle(), "#bfc");
    /* BFC root must enclose floated 90px child height */
    GRAVITY_TEST_CHECK(bfc.border_box.height >= 89.0F);

    const auto fw1 = box_for(doc, layout.handle(), "#fw1");
    const auto fw2 = box_for(doc, layout.handle(), "#fw2");
    const auto fw3 = box_for(doc, layout.handle(), "#fw3");
    /* Line 0 fits 100 + 100 <= 240 with space-between (fw2 at x=140), fw3 wraps to second row! */
    GRAVITY_TEST_CHECK(approx(fw1.border_box.x, 0.0F));
    GRAVITY_TEST_CHECK(approx(fw2.border_box.x, 140.0F));
    GRAVITY_TEST_CHECK(fw3.border_box.y > fw1.border_box.y + 30.0F);

    const auto ga1 = box_for(doc, layout.handle(), "#ga1");
    /* align-content:center on 40px single row inside 200px height grid centers row vertically around y=80 */
    GRAVITY_TEST_CHECK(ga1.border_box.y >= 70.0F);

    gravity_document_destroy(doc);
    return 0;
}

int test_table_colspan_calc_var_and_bidi_order() {
    constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><head><style>\n"
        ":root { --col-w: 200px; }\n"
        "body { margin: 0; }\n"
        "table { width: var(--col-w); border-collapse: collapse; }\n"
        "</style></head><body>\n"
        "<table>\n"
        "  <tr><td id='ta' colspan='2' style='height:25px'>Top</td></tr>\n"
        "  <tr><td id='tb' style='height:35px'>L</td><td id='tc' style='height:35px'>R</td></tr>\n"
        "</table>\n"
        "<div dir='rtl' style='width:200px'><span id='rs1'>Alpha</span><span id='rs2'>Beta</span></div>\n"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK);
    auto styles = gravity::StyleTree::resolve_document(doc);
    auto layout = gravity::LayoutTree::compute(doc, styles.handle());

    const auto ta = box_for(doc, layout.handle(), "#ta");
    const auto tb = box_for(doc, layout.handle(), "#tb");
    const auto tc = box_for(doc, layout.handle(), "#tc");
    GRAVITY_TEST_CHECK(approx(ta.border_box.width, 200.0F, 2.0F));
    GRAVITY_TEST_CHECK(tc.border_box.x > tb.border_box.x + 10.0F);

    const auto rs1 = box_for(doc, layout.handle(), "#rs1");
    const auto rs2 = box_for(doc, layout.handle(), "#rs2");
    /* In dir='rtl', first inline box sits to the right of the second inline box */
    GRAVITY_TEST_CHECK(rs1.border_box.x > rs2.border_box.x);

    gravity_document_destroy(doc);
    return 0;
}

std::string read_file_text(const std::filesystem::path& p) {
    std::ifstream ifs(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
}

std::string ascii_lower_str(std::string_view sv) {
    std::string out(sv);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return out;
}

bool contains_ascii_ci(std::string_view hay, std::string_view needle) noexcept {
    if (needle.empty() || hay.size() < needle.size()) return false;
    for (size_t i = 0U; i + needle.size() <= hay.size(); ++i) {
        bool ok = true;
        for (size_t j = 0U; j < needle.size(); ++j) {
            char a = hay[i + j];
            char b = needle[j];
            if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
            if (a != b) {
                ok = false;
                break;
            }
        }
        if (ok) return true;
    }
    return false;
}

std::string extract_html_attr_ci(std::string_view tag, std::string_view attr_lower) {
    size_t pos = 0U;
    while (pos < tag.size()) {
        while (pos < tag.size() &&
               (tag[pos] == ' ' || tag[pos] == '\t' || tag[pos] == '\r' || tag[pos] == '\n' ||
                tag[pos] == '<' || tag[pos] == '/')) {
            ++pos;
        }
        if (pos >= tag.size() || tag[pos] == '>') break;
        const size_t name_start = pos;
        while (pos < tag.size() && tag[pos] != '=' && tag[pos] != ' ' && tag[pos] != '\t' &&
               tag[pos] != '\r' && tag[pos] != '\n' && tag[pos] != '>') {
            ++pos;
        }
        const std::string_view name = tag.substr(name_start, pos - name_start);
        while (pos < tag.size() && (tag[pos] == ' ' || tag[pos] == '\t')) ++pos;
        std::string val;
        if (pos < tag.size() && tag[pos] == '=') {
            ++pos;
            while (pos < tag.size() && (tag[pos] == ' ' || tag[pos] == '\t')) ++pos;
            if (pos < tag.size() && (tag[pos] == '"' || tag[pos] == '\'')) {
                const char q = tag[pos++];
                const size_t vs = pos;
                while (pos < tag.size() && tag[pos] != q) ++pos;
                val = std::string(tag.substr(vs, pos - vs));
                if (pos < tag.size() && tag[pos] == q) ++pos;
            } else {
                const size_t vs = pos;
                while (pos < tag.size() && tag[pos] != ' ' && tag[pos] != '\t' &&
                       tag[pos] != '\r' && tag[pos] != '\n' && tag[pos] != '>') {
                    ++pos;
                }
                val = std::string(tag.substr(vs, pos - vs));
            }
        }
        if (ascii_lower_str(name) == attr_lower) return val;
    }
    return {};
}

bool rel_token_eq_ci(std::string_view rel_val, std::string_view target_lower) noexcept {
    size_t i = 0U;
    while (i < rel_val.size()) {
        while (i < rel_val.size() && std::isspace(static_cast<unsigned char>(rel_val[i]))) ++i;
        const size_t s = i;
        while (i < rel_val.size() && !std::isspace(static_cast<unsigned char>(rel_val[i]))) ++i;
        if (i > s && ascii_lower_str(rel_val.substr(s, i - s)) == target_lower) return true;
    }
    return false;
}

struct ReftestSpec {
    std::string match_href;
    std::string mismatch_href;
    int max_diff_channel = 0;
    size_t max_diff_pixels = 0U;
};

int parse_fuzzy_upper_int(std::string_view expr) noexcept {
    const size_t dash = expr.find('-');
    const std::string_view num_part =
        (dash != std::string_view::npos) ? expr.substr(dash + 1U) : expr;
    int val = 0;
    bool any = false;
    for (char ch : num_part) {
        if (ch >= '0' && ch <= '9') {
            val = val * 10 + (ch - '0');
            any = true;
        }
    }
    return any ? val : 0;
}

ReftestSpec extract_reftest_spec(std::string_view html) {
    ReftestSpec spec{};
    size_t pos = 0U;
    while (pos < html.size()) {
        const size_t lt = html.find('<', pos);
        if (lt == std::string_view::npos) break;
        const size_t gt = html.find('>', lt);
        if (gt == std::string_view::npos) break;
        const std::string_view tag = html.substr(lt, gt - lt + 1U);
        if (contains_ascii_ci(tag.substr(0, std::min<size_t>(tag.size(), 6U)), "<link")) {
            const std::string rel = extract_html_attr_ci(tag, "rel");
            const std::string href = extract_html_attr_ci(tag, "href");
            if (!href.empty()) {
                if (spec.match_href.empty() && rel_token_eq_ci(rel, "match")) {
                    spec.match_href = href;
                } else if (spec.mismatch_href.empty() && rel_token_eq_ci(rel, "mismatch")) {
                    spec.mismatch_href = href;
                }
            }
        } else if (contains_ascii_ci(tag.substr(0, std::min<size_t>(tag.size(), 6U)), "<meta")) {
            if (ascii_lower_str(extract_html_attr_ci(tag, "name")) == "fuzzy") {
                const std::string content = extract_html_attr_ci(tag, "content");
                const std::string low = ascii_lower_str(content);
                if (const size_t md = low.find("maxdifference="); md != std::string::npos) {
                    const size_t end = low.find_first_of("; \t", md + 14U);
                    spec.max_diff_channel = std::max(
                        spec.max_diff_channel,
                        parse_fuzzy_upper_int(std::string_view(low).substr(
                            md + 14U,
                            end == std::string::npos ? std::string_view::npos : end - (md + 14U))));
                }
                if (const size_t tp = low.find("totalpixels="); tp != std::string::npos) {
                    const size_t end = low.find_first_of("; \t", tp + 12U);
                    spec.max_diff_pixels = std::max(
                        spec.max_diff_pixels,
                        static_cast<size_t>(parse_fuzzy_upper_int(std::string_view(low).substr(
                            tp + 12U,
                            end == std::string::npos ? std::string_view::npos : end - (tp + 12U)))));
                }
            }
        }
        pos = gt + 1U;
    }
    return spec;
}

bool contains_writing_mode_vertical(std::string_view html) noexcept {
    const std::string low = ascii_lower_str(html);
    size_t pos = 0U;
    while ((pos = low.find("writing-mode", pos)) != std::string::npos) {
        const size_t colon = low.find(':', pos + 12U);
        const size_t semi = low.find_first_of(";}<\"", pos + 12U);
        if (colon != std::string::npos && (semi == std::string::npos || colon < semi)) {
            const std::string_view val(
                low.data() + colon + 1U,
                (semi == std::string::npos ? low.size() : semi) - (colon + 1U));
            if (val.find("vertical-") != std::string_view::npos ||
                val.find("sideways-") != std::string_view::npos) {
                return true;
            }
        }
        pos += 12U;
    }
    return false;
}

bool contains_external_webfont_face(std::string_view html) noexcept {
    const std::string low = ascii_lower_str(html);
    if (low.find("@font-face") == std::string::npos) return false;
    return low.find(".woff") != std::string::npos || low.find(".ttf") != std::string::npos ||
           low.find(".otf") != std::string::npos;
}

bool wpt_has_all_local_resources(std::string_view html,
                                 const std::filesystem::path& doc_path,
                                 const std::filesystem::path& wpt_root) noexcept {
    size_t pos = 0U;
    std::error_code ec;
    while (pos < html.size()) {
        const size_t lt = html.find('<', pos);
        if (lt == std::string_view::npos) break;
        const size_t gt = html.find('>', lt);
        if (gt == std::string_view::npos) break;
        const std::string_view tag = html.substr(lt, gt - lt + 1U);
        if (contains_ascii_ci(tag.substr(0, std::min<size_t>(tag.size(), 6U)), "<link")) {
            const std::string rel = extract_html_attr_ci(tag, "rel");
            const std::string href = extract_html_attr_ci(tag, "href");
            if (!href.empty() && rel_token_eq_ci(rel, "stylesheet")) {
                const std::string href_low = ascii_lower_str(href);
                if (href_low != "/fonts/ahem.css" && !href_low.starts_with("http://") &&
                    !href_low.starts_with("https://")) {
                    std::string clean_href = href;
                    const size_t q = clean_href.find('?');
                    if (q != std::string::npos) clean_href.resize(q);
                    const std::filesystem::path target =
                        clean_href.starts_with("/")
                            ? (wpt_root / clean_href.substr(1U)).lexically_normal()
                            : (doc_path.parent_path() / clean_href).lexically_normal();
                    if (!std::filesystem::exists(target, ec) ||
                        !std::filesystem::is_regular_file(target, ec)) {
                        return false;
                    }
                }
            }
        }
        pos = gt + 1U;
    }
    return true;
}

bool is_static_self_contained_wpt(std::string_view html) noexcept {
    if (contains_ascii_ci(html, "<script") || contains_ascii_ci(html, "onload=") ||
        contains_ascii_ci(html, "<iframe") ||
        contains_ascii_ci(html, "<object") || contains_ascii_ci(html, "<video") ||
        contains_ascii_ci(html, "<audio") || contains_ascii_ci(html, "<canvas")) {
        return false;
    }
    if (contains_ascii_ci(html, "@scope") || contains_writing_mode_vertical(html) ||
        contains_external_webfont_face(html) || contains_ascii_ci(html, "subgrid") ||
        contains_ascii_ci(html, "text-wrap: balance") ||
        contains_ascii_ci(html, "text-wrap:balance") ||
        contains_ascii_ci(html, "column-count:") || contains_ascii_ci(html, "column-width:") ||
        contains_ascii_ci(html, "columns:") || contains_ascii_ci(html, "anchor-name:") ||
        contains_ascii_ci(html, "position-anchor:")) {
        return false;
    }
    return true;
}

bool is_orthogonal_wpt_path(const std::string& full_generic_lower,
                            const std::string& fname_lower) noexcept {
    return full_generic_lower.find("/grid-lanes/") != std::string::npos ||
           full_generic_lower.find("/multicol/") != std::string::npos ||
           full_generic_lower.find("/subgrid/") != std::string::npos ||
           full_generic_lower.find("/balance/") != std::string::npos ||
           full_generic_lower.find("/printing/") != std::string::npos ||
           fname_lower.find("-print.") != std::string::npos ||
           fname_lower.find("-scrollbar") != std::string::npos ||
           fname_lower.find("with-scrollbars") != std::string::npos ||
           fname_lower.find("masonry") != std::string::npos;
}

struct WptFilesystemTransportCtx {
    std::filesystem::path wpt_root;
    const GravityAllocator* allocator = nullptr;
};

constexpr std::string_view kWptHostPrefix = "https://wpt.local/";
constexpr std::string_view kAhemCssRoute = "https://wpt.local/fonts/ahem.css";
constexpr std::string_view kAhemCssBody = "@font-face { font-family: Ahem; src: local('Ahem'); }\n";

struct WptOwnedResponseData {
    const GravityAllocator* allocator = nullptr;
    uint8_t* body = nullptr;
    size_t body_len = 0U;
    GravityHttpHeaderView* hdr = nullptr;
};

void release_wpt_transport_resp(GravityTransportResponse* resp, void* user_ctx) {
    auto* owned = static_cast<WptOwnedResponseData*>(user_ctx);
    if (owned == nullptr) return;
    const GravityAllocator* alloc =
        owned->allocator != nullptr ? owned->allocator : gravity_default_allocator();
    if (owned->body != nullptr) {
        gravity_free_aligned(alloc, owned->body, owned->body_len, 1U);
    }
    if (owned->hdr != nullptr) {
        gravity_free_aligned(alloc, owned->hdr, sizeof(GravityHttpHeaderView),
                             alignof(GravityHttpHeaderView));
    }
    gravity_free_aligned(alloc, owned, sizeof(WptOwnedResponseData), alignof(WptOwnedResponseData));
    if (resp != nullptr) {
        resp->body = nullptr;
        resp->body_len = 0U;
        resp->headers = nullptr;
        resp->header_count = 0U;
    }
}

std::string_view mime_for_ext(std::string_view ext) noexcept {
    if (ext == ".css") return "text/css";
    if (ext == ".png") return "image/png";
    if (ext == ".gif") return "image/gif";
    if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
    if (ext == ".svg") return "image/svg+xml";
    if (ext == ".webp") return "image/webp";
    if (ext == ".html" || ext == ".htm" || ext == ".xht") return "text/html";
    return "application/octet-stream";
}

GravityStatus wpt_fs_transport_execute(const GravityTransportRequest* req,
                                       GravityTransportResponse* out_resp,
                                       void* user_ctx) {
    const auto* ctx = static_cast<const WptFilesystemTransportCtx*>(user_ctx);
    if (ctx == nullptr || req == nullptr || req->url == nullptr || out_resp == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    std::memset(out_resp, 0, sizeof(*out_resp));
    const GravityAllocator* alloc =
        ctx->allocator != nullptr ? ctx->allocator : gravity_default_allocator();
    const GravityStrSpan href_sp = gravity_url_href(req->url);
    const std::string_view href(href_sp.data != nullptr ? href_sp.data : "", href_sp.length);

    auto make_response = [&](std::string_view bytes, std::string_view mime) -> GravityStatus {
        auto* owned = static_cast<WptOwnedResponseData*>(
            gravity_alloc_aligned(alloc, sizeof(WptOwnedResponseData), alignof(WptOwnedResponseData)));
        if (owned == nullptr) return GRAVITY_ERR_OOM;
        owned->allocator = alloc;
        owned->body = nullptr;
        owned->body_len = bytes.size();
        owned->hdr = nullptr;
        if (!bytes.empty()) {
            owned->body = static_cast<uint8_t*>(gravity_alloc_aligned(alloc, bytes.size(), 1U));
            if (owned->body == nullptr) {
                release_wpt_transport_resp(nullptr, owned);
                return GRAVITY_ERR_OOM;
            }
            std::memcpy(owned->body, bytes.data(), bytes.size());
        }
        owned->hdr = static_cast<GravityHttpHeaderView*>(
            gravity_alloc_aligned(alloc, sizeof(GravityHttpHeaderView),
                                  alignof(GravityHttpHeaderView)));
        if (owned->hdr != nullptr) {
            static constexpr std::string_view kCt = "content-type";
            owned->hdr->name = GravityStrSpan{kCt.data(), kCt.size()};
            owned->hdr->value = GravityStrSpan{mime.data(), mime.size()};
            out_resp->headers = owned->hdr;
            out_resp->header_count = 1U;
        }
        out_resp->status_code = static_cast<uint16_t>(GRAVITY_REF_HTTP_OK);
        out_resp->body = owned->body;
        out_resp->body_len = owned->body_len;
        out_resp->release = &release_wpt_transport_resp;
        out_resp->release_ctx = owned;
        return GRAVITY_OK;
    };

    if (href == kAhemCssRoute) {
        return make_response(kAhemCssBody, "text/css");
    }
    if (!href.starts_with(kWptHostPrefix)) {
        out_resp->status_code = static_cast<uint16_t>(GRAVITY_REF_HTTP_NOT_FOUND);
        return GRAVITY_OK;
    }
    std::string rel(href.substr(kWptHostPrefix.size()));
    const size_t qm = rel.find('?');
    if (qm != std::string::npos) rel.resize(qm);
    if (rel.find("..") != std::string::npos) {
        out_resp->status_code = static_cast<uint16_t>(GRAVITY_REF_HTTP_NOT_FOUND);
        return GRAVITY_OK;
    }
    const std::filesystem::path target = (ctx->wpt_root / std::filesystem::path(rel)).lexically_normal();
    std::error_code ec;
    if (!std::filesystem::exists(target, ec) || !std::filesystem::is_regular_file(target, ec)) {
        out_resp->status_code = static_cast<uint16_t>(GRAVITY_REF_HTTP_NOT_FOUND);
        return GRAVITY_OK;
    }
    const std::string data = read_file_text(target);
    const std::string ext = ascii_lower_str(target.extension().string());
    return make_response(data, mime_for_ext(ext));
}

constexpr uint32_t kWptViewportWidth = 800U;
constexpr uint32_t kWptViewportHeight = 600U;
constexpr uint32_t kWptChannelCountRgba = 4U;

struct TraceConfig {
    std::string pattern;
};

TraceConfig& mutable_trace_config() noexcept {
    static TraceConfig cfg;
    return cfg;
}

void dump_box_tree_diag(const GravityDocument* doc,
                        const GravityLayoutTree* layout,
                        const GravityStyleTree* styles,
                        const char* label) {
    if (doc == nullptr || layout == nullptr) return;
    std::printf("--- BOX DUMP [%s] ---\n", label);
    const size_t n = gravity_layout_box_count(layout);
    for (size_t i = 1U; i <= n; ++i) {
        const GravityBoxId bid = static_cast<GravityBoxId>(i);
        GravityLayoutBoxView lbox{};
        if (!gravity_layout_get_box(layout, bid, &lbox)) continue;
        const GravityComputedStyle* st =
            styles != nullptr ? gravity_css_style_for_node(styles, lbox.dom_node) : nullptr;
        const GravityStrSpan tag =
            lbox.dom_node != GRAVITY_NODE_INVALID ? gravity_dom_node_tag_name(doc, lbox.dom_node)
                                                  : GravityStrSpan{nullptr, 0U};
        GravityStrSpan id_sp{};
        GravityStrSpan cls_sp{};
        if (lbox.dom_node != GRAVITY_NODE_INVALID) {
            (void)gravity_dom_element_get_attr(doc, lbox.dom_node, GRAVITY_ATOM_ATTR_ID, &id_sp);
            (void)gravity_dom_element_get_attr(doc, lbox.dom_node, GRAVITY_ATOM_ATTR_CLASS, &cls_sp);
        }
        std::printf(
            "  box#%u p=%u kind=%u node=%u <%.*s id=%.*s cls=%.*s> disp=%u pos=%u bb=(%.1f,%.1f %.1fx%.1f) cb=(%.1f,%.1f %.1fx%.1f) m=(%.1f,%.1f) bg=(%u,%u,%u,%u) txt='%.*s'\n",
            bid, lbox.parent, static_cast<unsigned>(lbox.kind), lbox.dom_node,
            static_cast<int>(tag.length), tag.data != nullptr ? tag.data : "",
            static_cast<int>(id_sp.length), id_sp.data != nullptr ? id_sp.data : "",
            static_cast<int>(cls_sp.length), cls_sp.data != nullptr ? cls_sp.data : "",
            static_cast<unsigned>(lbox.style.display),
            static_cast<unsigned>(lbox.style.position),
            lbox.border_box.x, lbox.border_box.y, lbox.border_box.width, lbox.border_box.height,
            lbox.content_box.x, lbox.content_box.y, lbox.content_box.width, lbox.content_box.height,
            lbox.margin.left, lbox.margin.top,
            lbox.style.background_color.r,
            lbox.style.background_color.g,
            lbox.style.background_color.b,
            lbox.style.background_color.a,
            static_cast<int>(lbox.text.length),
            lbox.text.data != nullptr ? lbox.text.data : "");
        (void)st;
    }
}

std::vector<uint8_t> render_wpt_page(std::string_view html,
                                     std::string_view base_url,
                                     bool use_ahem,
                                     const GravityFixedTextPortState& fixed_text,
                                     const GravityAhemFontState& ahem_font,
                                     GravityTransportPort transport,
                                     GravityImageDecoderPort image_port,
                                     GravityJobSystemPort jobs,
                                     const char* trace_label = nullptr) {
    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kWptViewportWidth;
    cfg.viewport_height = kWptViewportHeight;
    cfg.text_port = use_ahem ? ahem_font.text_port : fixed_text.port;
    if (use_ahem) cfg.glyph_port = ahem_font.glyph_port;
    cfg.transport = transport;
    cfg.image_port = image_port;
    cfg.job_system = jobs;
    auto page = gravity::Page::create(&cfg);
    if (!page.valid() ||
        gravity_page_load_html(page.handle(), reinterpret_cast<const uint8_t*>(html.data()),
                               html.size(), base_url.data(), base_url.size()) != GRAVITY_OK) {
        return {};
    }
    if (trace_label != nullptr) {
        dump_box_tree_diag(gravity_page_document(page.handle()),
                           gravity_page_layout(page.handle()),
                           gravity_page_styles(page.handle()), trace_label);
        const GravityLayoutTree* lyt = gravity_page_layout(page.handle());
        GravityDisplayList* dlist = nullptr;
        if (lyt != nullptr && gravity_paint_build_display_list(lyt, nullptr, &dlist) == GRAVITY_OK &&
            dlist != nullptr) {
            const size_t ncmd = gravity_display_list_command_count(dlist);
            std::printf("--- DISPLAY LIST [%s] (%zu cmds) ---\n", trace_label, ncmd);
            for (size_t ci = 0U; ci < ncmd; ++ci) {
                GravityPaintCommand cmd{};
                if (!gravity_display_list_get_command(dlist, ci, &cmd)) continue;
                std::printf(
                    "  cmd#%zu kind=%u rect=(%.1f,%.1f %.1fx%.1f) col=(%u,%u,%u,%u) bside=(%.1f,%.1f,%.1f,%.1f) txt='%.*s'\n",
                    ci, static_cast<unsigned>(cmd.kind),
                    cmd.rect.x, cmd.rect.y, cmd.rect.width, cmd.rect.height,
                    cmd.color.r, cmd.color.g, cmd.color.b, cmd.color.a,
                    cmd.border_widths.top, cmd.border_widths.right,
                    cmd.border_widths.bottom, cmd.border_widths.left,
                    static_cast<int>(cmd.text.length),
                    cmd.text.data != nullptr ? cmd.text.data : "");
            }
            gravity_display_list_destroy(dlist);
        }
    }
    size_t blen = 0U;
    const uint8_t* px = gravity_framebuffer_pixels(gravity_page_framebuffer(page.handle()), &blen);
    if (px == nullptr || blen == 0U) return {};
    return std::vector<uint8_t>(px, px + blen);
}

int test_wpt_css_reftests_baseline() {
#ifdef GRAVITY_SOURCE_DIR
    namespace fs = std::filesystem;
    const fs::path wpt_root = fs::path(GRAVITY_SOURCE_DIR) / "third_party" / "specs" / "wpt";
    const fs::path css_root = wpt_root / "css";
    if (!fs::exists(css_root)) return 0;

    GravityFixedTextPortState text_state{};
    const float kDefaultAdvRatio =
        static_cast<float>(GRAVITY_LAYOUT_GLYPH_ADVANCE_NUM) /
        static_cast<float>(GRAVITY_LAYOUT_GLYPH_ADVANCE_DEN);
    const float kDefaultAscRatio =
        static_cast<float>(GRAVITY_LAYOUT_ASCENT_NUM) /
        static_cast<float>(GRAVITY_LAYOUT_ASCENT_DEN);
    const float kDefaultDescRatio = 1.0F - kDefaultAscRatio;
    GRAVITY_TEST_CHECK(gravity_ref_fixed_text_port_init(
        &text_state, kDefaultAdvRatio, kDefaultAscRatio, kDefaultDescRatio) == GRAVITY_OK);
    GravityAhemFontState ahem_state{};
    GRAVITY_TEST_CHECK(gravity_ref_ahem_font_port_init(&ahem_state, nullptr) == GRAVITY_OK);
    auto pool = gravity::ThreadPool::create(GRAVITY_REF_THREAD_POOL_AUTO_THREADS);

    WptFilesystemTransportCtx transport_ctx{wpt_root, nullptr};
    GravityTransportPort transport{};
    transport.execute = &wpt_fs_transport_execute;
    transport.user_ctx = &transport_ctx;

    GravityImageDecoderPort img_port{};
#ifdef GRAVITY_HAVE_BUILTIN_CODECS
    GravityImageDecoderRegistry* img_reg = gravity_image_registry_create(nullptr);
    GRAVITY_TEST_CHECK(img_reg != nullptr);
    GRAVITY_TEST_CHECK(gravity_codecs_register_all(img_reg) == GRAVITY_OK);
    img_port = gravity_image_registry_as_image_port(img_reg);
#endif

    constexpr size_t kTargetTestsPerDir = 40U;
    constexpr int kDefaultChannelTol = 2;
    constexpr size_t kMaxFailureLogsPerDir = 12U;
    size_t discovered = 0U;
    size_t passed = 0U;

    const char* dirs[] = {
        "selectors",
        "css-cascade",
        "css-values",
        "css-flexbox",
        "css-grid",
        "css-tables",
        "css-position",
    };

    struct CandidateTest {
        fs::path test_path;
        fs::path ref_path;
        ReftestSpec spec;
        bool is_mismatch = false;
    };

    for (const char* dir_name : dirs) {
        const fs::path d = css_root / dir_name;
        if (!fs::exists(d)) continue;
        std::vector<fs::path> all_files;
        for (const auto& e : fs::recursive_directory_iterator(d)) {
            if (!e.is_regular_file()) continue;
            const std::string ext = ascii_lower_str(e.path().extension().string());
            if (ext != ".html" && ext != ".htm" && ext != ".xht") continue;
            const std::string full = e.path().generic_string();
            const std::string full_low = ascii_lower_str(full);
            const std::string fname = e.path().filename().string();
            const std::string fname_low = ascii_lower_str(fname);
            if (fname_low.find("-ref") != std::string::npos ||
                full_low.find("/support/") != std::string::npos ||
                full_low.find("/reference/") != std::string::npos ||
                is_orthogonal_wpt_path(full_low, fname_low)) {
                continue;
            }
            all_files.push_back(e.path());
        }
        std::sort(all_files.begin(), all_files.end(),
                  [](const fs::path& a, const fs::path& b) {
                      return a.generic_string() < b.generic_string();
                  });

        std::vector<CandidateTest> eligible;
        for (const fs::path& p : all_files) {
            const std::string html = read_file_text(p);
            const ReftestSpec spec = extract_reftest_spec(html);
            if (spec.match_href.empty() && spec.mismatch_href.empty()) continue;
            if (!is_static_self_contained_wpt(html) ||
                !wpt_has_all_local_resources(html, p, wpt_root)) {
                continue;
            }
            const bool is_mismatch = spec.match_href.empty();
            const std::string& href = is_mismatch ? spec.mismatch_href : spec.match_href;
            const std::string href_low = ascii_lower_str(href);
            if (href_low.find("with-scrollbars") != std::string::npos ||
                href_low.find("-scrollbar") != std::string::npos) {
                continue;
            }
            const fs::path ref_path = (p.parent_path() / href).lexically_normal();
            if (!fs::exists(ref_path) || !fs::is_regular_file(ref_path)) continue;
            const std::string ref_html = read_file_text(ref_path);
            if (!is_static_self_contained_wpt(ref_html) ||
                !wpt_has_all_local_resources(ref_html, ref_path, wpt_root)) {
                continue;
            }
            eligible.push_back(CandidateTest{p, ref_path, spec, is_mismatch});
        }

        const size_t sample_count = std::min(kTargetTestsPerDir, eligible.size());
        size_t dir_pass = 0U;
        size_t failure_logs = 0U;
        for (size_t k = 0U; k < sample_count; ++k) {
            const size_t idx = (sample_count == eligible.size())
                                   ? k
                                   : (k * eligible.size()) / sample_count;
            const CandidateTest& ct = eligible[idx];
            const std::string html = read_file_text(ct.test_path);
            const std::string ref_html = read_file_text(ct.ref_path);
            const bool use_ahem =
                contains_ascii_ci(html, "ahem") || contains_ascii_ci(ref_html, "ahem");
            const std::string test_rel =
                ct.test_path.lexically_relative(wpt_root).generic_string();
            const std::string& trace_pat = mutable_trace_config().pattern;
            if (!trace_pat.empty() && test_rel.find(trace_pat) == std::string::npos) {
                continue;
            }
            const bool do_trace = !trace_pat.empty();
            const std::string ref_rel = ct.ref_path.lexically_relative(wpt_root).generic_string();
            const std::string test_url = std::string(kWptHostPrefix) + test_rel;
            const std::string ref_url = std::string(kWptHostPrefix) + ref_rel;

            const auto fb_test = render_wpt_page(html, test_url, use_ahem, text_state, ahem_state,
                                                 transport, img_port, pool.port(),
                                                 do_trace ? "TEST" : nullptr);
            const auto fb_ref = render_wpt_page(ref_html, ref_url, use_ahem, text_state, ahem_state,
                                                transport, img_port, pool.port(),
                                                do_trace ? "REF" : nullptr);

            ++discovered;
            bool ok = false;
            size_t diff_pixels = 0U;
            int max_ch_diff = 0;
            uint32_t bbox_x0 = kWptViewportWidth;
            uint32_t bbox_y0 = kWptViewportHeight;
            uint32_t bbox_x1 = 0U;
            uint32_t bbox_y1 = 0U;
            uint8_t sample_t[4]{};
            uint8_t sample_r[4]{};
            bool has_sample = false;
            if (!fb_test.empty() && fb_test.size() == fb_ref.size()) {
                const int ch_tol = std::max(kDefaultChannelTol, ct.spec.max_diff_channel);
                const size_t px_budget = ct.spec.max_diff_pixels;
                const size_t pixel_count = fb_test.size() / kWptChannelCountRgba;
                for (size_t p = 0U; p < pixel_count; ++p) {
                    const size_t off = p * kWptChannelCountRgba;
                    int p_max = 0;
                    for (size_t c = 0U; c < kWptChannelCountRgba; ++c) {
                        const int d_c = std::abs(static_cast<int>(fb_test[off + c]) -
                                                 static_cast<int>(fb_ref[off + c]));
                        if (d_c > p_max) p_max = d_c;
                    }
                    if (p_max > max_ch_diff) max_ch_diff = p_max;
                    if (p_max > ch_tol) {
                        ++diff_pixels;
                        const uint32_t px = static_cast<uint32_t>(p % kWptViewportWidth);
                        const uint32_t py = static_cast<uint32_t>(p / kWptViewportWidth);
                        if (px < bbox_x0) bbox_x0 = px;
                        if (px > bbox_x1) bbox_x1 = px;
                        if (py < bbox_y0) bbox_y0 = py;
                        if (py > bbox_y1) bbox_y1 = py;
                        if (!has_sample) {
                            has_sample = true;
                            for (size_t c = 0U; c < kWptChannelCountRgba; ++c) {
                                sample_t[c] = fb_test[off + c];
                                sample_r[c] = fb_ref[off + c];
                            }
                        }
                    }
                }
                if (ct.is_mismatch) {
                    ok = (diff_pixels > 0U);
                } else {
                    ok = (diff_pixels <= px_budget);
                }
            }
            if (ok) {
                ++dir_pass;
                ++passed;
            } else if (failure_logs < kMaxFailureLogsPerDir) {
                ++failure_logs;
                if (has_sample) {
                    std::printf(
                        "  [FAIL] %s (diff_px=%zu, max_ch=%d, mismatch=%d, bbox=%u..%u,%u..%u, t=%u,%u,%u r=%u,%u,%u)\n",
                        test_rel.c_str(), diff_pixels, max_ch_diff, ct.is_mismatch ? 1 : 0,
                        bbox_x0, bbox_x1, bbox_y0, bbox_y1,
                        sample_t[0], sample_t[1], sample_t[2],
                        sample_r[0], sample_r[1], sample_r[2]);
                } else {
                    std::printf("  [FAIL] %s (diff_px=%zu, max_ch=%d, mismatch=%d)\n",
                                test_rel.c_str(), diff_pixels, max_ch_diff, ct.is_mismatch ? 1 : 0);
                }
            }
        }
        std::printf("[wpt-css-reftest] %-14s %zu / %zu passed (pool=%zu)\n", dir_name, dir_pass,
                    sample_count, eligible.size());
        if (mutable_trace_config().pattern.empty()) {
            GRAVITY_TEST_CHECK(sample_count > 0U && dir_pass * 100U >= sample_count * 90U);
        }
    }
#ifdef GRAVITY_HAVE_BUILTIN_CODECS
    gravity_image_registry_destroy(img_reg);
#endif
    std::printf("[wpt-css-reftests] total static sampled: %zu / %zu passed (%.1f%%)\n", passed,
                discovered,
                discovered > 0U ? (100.0 * static_cast<double>(passed)) /
                                      static_cast<double>(discovered)
                                : 0.0);
    if (mutable_trace_config().pattern.empty()) {
        GRAVITY_TEST_CHECK(discovered > 0U && passed * 100U >= discovered * 90U);
    }
#endif
    return 0;
}

} /* namespace */

int main(int argc, char** argv) {
    if (argc >= 3 && std::string_view(argv[1]) == "--trace") {
        mutable_trace_config().pattern = argv[2];
        return test_wpt_css_reftests_baseline();
    }
    GRAVITY_RUN_TEST(test_css_cascade_layers_specificity_important_and_l4_selectors);
    GRAVITY_RUN_TEST(test_bfc_float_containment_flex_wrap_and_grid_align);
    GRAVITY_RUN_TEST(test_table_colspan_calc_var_and_bidi_order);
    GRAVITY_RUN_TEST(test_wpt_css_reftests_baseline);
    GRAVITY_TEST_SUMMARY();
}
