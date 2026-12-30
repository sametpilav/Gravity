#include "gravity/gravity.hpp"
#include "gravity/adapters/reference_ports.h"
#ifdef GRAVITY_HAVE_BUILTIN_CODECS
#include "gravity/codecs/codecs.h"
#endif
#include "../unit/test_harness.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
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
        "<div dir='rtl' style='width:200px'><span id='hrs1'>\xD7\x90\xD7\x97\xD7\xAA</span>"
        "<span id='hrs2'>\xD7\xA9\xD7\xAA\xD7\x99\xD7\x99\xD7\x9D</span></div>\n"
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
    /* Per UAX #9: strong-LTR Latin runs embedded in dir='rtl' preserve LTR internal order on the right side,
     * while strong-RTL Hebrew spans order strictly right-to-left (#hrs1 to the right of #hrs2). */
    GRAVITY_TEST_CHECK(rs1.border_box.x < rs2.border_box.x && rs2.border_box.x > 100.0F);
    const auto hrs1 = box_for(doc, layout.handle(), "#hrs1");
    const auto hrs2 = box_for(doc, layout.handle(), "#hrs2");
    GRAVITY_TEST_CHECK(hrs1.border_box.x > hrs2.border_box.x);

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
    if (contains_external_webfont_face(html)) {
        return false;
    }
    return true;
}

bool is_orthogonal_wpt_path(const std::string& full_generic_lower,
                            const std::string& fname_lower) noexcept {
    return full_generic_lower.find("/grid-lanes/") != std::string::npos ||
           full_generic_lower.find("/printing/") != std::string::npos ||
           fname_lower.find("-print.") != std::string::npos ||
           fname_lower.find("-scrollbar") != std::string::npos ||
           fname_lower.find("with-scrollbars") != std::string::npos;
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
constexpr size_t kTargetTestsPerDir = 40U;
constexpr int kDefaultChannelTol = 2;
constexpr size_t kSampledFailureLogCap = 12U;
constexpr size_t kFullPoolFailureLogCap = 256U;
constexpr double kPercentScale = 100.0;
constexpr double kMsPerSec = 1000.0;

struct RunnerConfig {
    std::string pattern;
    bool full_pool = false;
    bool extended_pool = false;
    bool strict = false;
    std::string report_json_path;
};

RunnerConfig& mutable_runner_config() noexcept {
    static RunnerConfig cfg;
    return cfg;
}

bool read_env_flag(const char* name) noexcept {
    if (name == nullptr) return false;
#if defined(_MSC_VER)
    char* raw = nullptr;
    size_t len = 0U;
    if (_dupenv_s(&raw, &len, name) != 0 || raw == nullptr) return false;
    const bool enabled = (raw[0] != '\0' && raw[0] != '0');
    std::free(raw);
    return enabled;
#else
    const char* raw = std::getenv(name);
    return raw != nullptr && raw[0] != '\0' && raw[0] != '0';
#endif
}

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8U);
    for (const char ch : s) {
        switch (ch) {
            case '"': out.append("\\\""); break;
            case '\\': out.append("\\\\"); break;
            case '\n': out.append("\\n"); break;
            case '\r': out.append("\\r"); break;
            case '\t': out.append("\\t"); break;
            default: out.push_back(ch); break;
        }
    }
    return out;
}

std::string html_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8U);
    for (const char ch : s) {
        switch (ch) {
            case '&': out.append("&amp;"); break;
            case '<': out.append("&lt;"); break;
            case '>': out.append("&gt;"); break;
            case '"': out.append("&quot;"); break;
            default: out.push_back(ch); break;
        }
    }
    return out;
}

struct TestOutcomeRecord {
    std::string category;
    std::string test_rel;
    std::string ref_rel;
    bool ok = false;
    bool is_mismatch = false;
    bool empty_render = false;
    size_t diff_pixels = 0U;
    int max_ch_diff = 0;
    uint32_t bbox_x0 = kWptViewportWidth;
    uint32_t bbox_y0 = kWptViewportHeight;
    uint32_t bbox_x1 = 0U;
    uint32_t bbox_y1 = 0U;
    uint8_t sample_t[4]{};
    uint8_t sample_r[4]{};
    bool has_sample = false;
};

struct CategoryReport {
    std::string name;
    size_t pool = 0U;
    size_t run = 0U;
    size_t passed = 0U;
    size_t failed = 0U;
    size_t max_diff_pixels = 0U;
    size_t sum_diff_pixels = 0U;
    int max_channel_diff = 0;
    double elapsed_ms = 0.0;
};

std::filesystem::path companion_report_path(const std::filesystem::path& json_path,
                                            std::string_view new_ext) {
    std::filesystem::path p = json_path;
    const std::string ext = ascii_lower_str(p.extension().string());
    if (ext == ".json") {
        p.replace_extension(new_ext);
    } else {
        p += std::string(new_ext);
    }
    return p;
}

void write_reftest_reports(const RunnerConfig& cfg,
                           const std::vector<CategoryReport>& cats,
                           const std::vector<TestOutcomeRecord>& failures,
                           size_t total_pool,
                           size_t total_run,
                           size_t total_passed,
                           double total_ms) {
    if (cfg.report_json_path.empty()) return;
    namespace fs = std::filesystem;
    const fs::path json_path(cfg.report_json_path);
    std::error_code ec;
    if (!json_path.parent_path().empty()) {
        fs::create_directories(json_path.parent_path(), ec);
    }
    const double pass_pct = total_run > 0U
                                ? (kPercentScale * static_cast<double>(total_passed) /
                                   static_cast<double>(total_run))
                                : 0.0;
    const double tps = total_ms > 0.0
                           ? (static_cast<double>(total_run) * kMsPerSec / total_ms)
                           : 0.0;
    const char* mode_str = cfg.full_pool ? "full-pool" : "sampled";

    /* 1. JSON Report */
    {
        std::ofstream jf(json_path, std::ios::binary);
        if (jf.is_open()) {
            jf << "{\n"
               << "  \"mode\": \"" << mode_str << "\",\n"
               << "  \"strict\": " << ((!cfg.full_pool || cfg.strict) ? "true" : "false") << ",\n"
               << std::fixed << std::setprecision(2)
               << "  \"elapsed_ms\": " << total_ms << ",\n"
               << "  \"tests_per_sec\": " << tps << ",\n"
               << "  \"total_pool\": " << total_pool << ",\n"
               << "  \"total_run\": " << total_run << ",\n"
               << "  \"total_passed\": " << total_passed << ",\n"
               << "  \"total_failed\": " << (total_run - total_passed) << ",\n"
               << "  \"pass_rate_pct\": " << pass_pct << ",\n"
               << "  \"categories\": [\n";
            for (size_t i = 0U; i < cats.size(); ++i) {
                const CategoryReport& cr = cats[i];
                const double cpct = cr.run > 0U
                                        ? (kPercentScale * static_cast<double>(cr.passed) /
                                           static_cast<double>(cr.run))
                                        : 0.0;
                jf << "    {\"name\": \"" << json_escape(cr.name) << "\", "
                   << "\"pool\": " << cr.pool << ", "
                   << "\"run\": " << cr.run << ", "
                   << "\"passed\": " << cr.passed << ", "
                   << "\"failed\": " << cr.failed << ", "
                   << "\"pass_rate_pct\": " << cpct << ", "
                   << "\"elapsed_ms\": " << cr.elapsed_ms << ", "
                   << "\"max_diff_pixels\": " << cr.max_diff_pixels << ", "
                   << "\"sum_diff_pixels\": " << cr.sum_diff_pixels << ", "
                   << "\"max_channel_diff\": " << cr.max_channel_diff << "}"
                   << (i + 1U < cats.size() ? "," : "") << "\n";
            }
            jf << "  ],\n  \"edge_cases\": [\n";
            for (size_t i = 0U; i < failures.size(); ++i) {
                const TestOutcomeRecord& f = failures[i];
                const char* fkind = f.empty_render ? "render_empty"
                                                   : (f.is_mismatch ? "unexpected_match" : "pixel_diff");
                jf << "    {\"category\": \"" << json_escape(f.category) << "\", "
                   << "\"test_path\": \"" << json_escape(f.test_rel) << "\", "
                   << "\"ref_path\": \"" << json_escape(f.ref_rel) << "\", "
                   << "\"failure_kind\": \"" << fkind << "\", "
                   << "\"mismatch\": " << (f.is_mismatch ? "true" : "false") << ", "
                   << "\"diff_pixels\": " << f.diff_pixels << ", "
                   << "\"max_channel_diff\": " << f.max_ch_diff << ", "
                   << "\"bbox\": [" << f.bbox_x0 << ", " << f.bbox_y0 << ", "
                   << f.bbox_x1 << ", " << f.bbox_y1 << "], "
                   << "\"test_rgb\": [" << static_cast<unsigned>(f.sample_t[0]) << ", "
                   << static_cast<unsigned>(f.sample_t[1]) << ", "
                   << static_cast<unsigned>(f.sample_t[2]) << "], "
                   << "\"ref_rgb\": [" << static_cast<unsigned>(f.sample_r[0]) << ", "
                   << static_cast<unsigned>(f.sample_r[1]) << ", "
                   << static_cast<unsigned>(f.sample_r[2]) << "]}"
                   << (i + 1U < failures.size() ? "," : "") << "\n";
            }
            jf << "  ]\n}\n";
        }
    }

    /* 2. Markdown Report */
    const fs::path md_path = companion_report_path(json_path, ".md");
    {
        std::ofstream mf(md_path, std::ios::binary);
        if (mf.is_open()) {
            mf << "# WPT CSS Reftest Pixel-Diff Report (" << mode_str << ")\n\n"
               << std::fixed << std::setprecision(2)
               << "- **Total:** `" << total_passed << " / " << total_run << "` (`" << pass_pct
               << "%`, pool=" << total_pool << ")\n"
               << "- **Elapsed:** `" << total_ms << " ms` (`" << tps << " tests/s`)\n\n"
               << "| Category | Pool | Run | Passed | Failed | Pass % | Max Diff px | Sum Diff px | Max Ch | Elapsed (ms) |\n"
               << "| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |\n";
            for (const CategoryReport& cr : cats) {
                const double cpct = cr.run > 0U
                                        ? (kPercentScale * static_cast<double>(cr.passed) /
                                           static_cast<double>(cr.run))
                                        : 0.0;
                mf << "| `" << cr.name << "` | " << cr.pool << " | " << cr.run << " | " << cr.passed
                   << " | " << cr.failed << " | " << cpct << "% | " << cr.max_diff_pixels << " | "
                   << cr.sum_diff_pixels << " | " << cr.max_channel_diff << " | " << cr.elapsed_ms
                   << " |\n";
            }
            mf << "\n## Remaining Edge Cases (" << failures.size() << ")\n\n";
            if (!failures.empty()) {
                mf << "| Category | Test | Diff px | Max Ch | BBox | Test RGB | Ref RGB |\n"
                   << "| --- | --- | ---: | ---: | --- | --- | --- |\n";
                for (const TestOutcomeRecord& f : failures) {
                    mf << "| `" << f.category << "` | `" << f.test_rel << "` | " << f.diff_pixels
                       << " | " << f.max_ch_diff << " | `" << f.bbox_x0 << ".." << f.bbox_x1 << ","
                       << f.bbox_y0 << ".." << f.bbox_y1 << "` | `("
                       << static_cast<unsigned>(f.sample_t[0]) << ","
                       << static_cast<unsigned>(f.sample_t[1]) << ","
                       << static_cast<unsigned>(f.sample_t[2]) << ")` | `("
                       << static_cast<unsigned>(f.sample_r[0]) << ","
                       << static_cast<unsigned>(f.sample_r[1]) << ","
                       << static_cast<unsigned>(f.sample_r[2]) << ")` |\n";
                }
            }
        }
    }

    /* 3. HTML Report */
    const fs::path html_path = companion_report_path(json_path, ".html");
    {
        std::ofstream hf(html_path, std::ios::binary);
        if (hf.is_open()) {
            hf << "<!doctype html><html lang='en'><head><meta charset='utf-8'>"
               << "<title>Gravity WPT CSS Reftest Report</title>"
               << "<style>body{font-family:system-ui,sans-serif;margin:24px;background:#0f172a;color:#e2e8f0}"
               << "h1,h2{color:#f8fafc}table{border-collapse:collapse;width:100%;margin:16px 0;background:#1e293b}"
               << "th,td{border:1px solid #334155;padding:8px 10px;text-align:left;font-size:13px}"
               << "th{background:#0b1324;color:#93c5fd}.bar{height:8px;background:#334155;border-radius:4px;overflow:hidden}"
               << ".fill{height:100%;background:#22c55e}.sw{display:inline-block;width:12px;height:12px;border:1px solid #94a3b8;vertical-align:middle;margin-right:4px}"
               << "</style></head><body>\n"
               << std::fixed << std::setprecision(2)
               << "<h1>Gravity WPT CSS Reftest Pixel-Diff Report (" << mode_str << ")</h1>\n"
               << "<p><strong>Total:</strong> " << total_passed << " / " << total_run << " ("
               << pass_pct << "%, pool=" << total_pool << ") | <strong>Elapsed:</strong> "
               << total_ms << " ms (" << tps << " tests/s)</p>\n"
               << "<table><thead><tr><th>Category</th><th>Pool</th><th>Run</th><th>Passed</th>"
               << "<th>Failed</th><th>Rate</th><th>Max Diff px</th><th>Sum Diff px</th>"
               << "<th>Max Ch</th><th>ms</th></tr></thead><tbody>\n";
            for (const CategoryReport& cr : cats) {
                const double cpct = cr.run > 0U
                                        ? (kPercentScale * static_cast<double>(cr.passed) /
                                           static_cast<double>(cr.run))
                                        : 0.0;
                hf << "<tr><td><code>" << html_escape(cr.name) << "</code></td><td>" << cr.pool
                   << "</td><td>" << cr.run << "</td><td>" << cr.passed << "</td><td>" << cr.failed
                   << "</td><td>" << cpct << "%<div class='bar'><div class='fill' style='width:"
                   << cpct << "%'></div></div></td><td>" << cr.max_diff_pixels << "</td><td>"
                   << cr.sum_diff_pixels << "</td><td>" << cr.max_channel_diff << "</td><td>"
                   << cr.elapsed_ms << "</td></tr>\n";
            }
            hf << "</tbody></table>\n<h2>Remaining Edge Cases (" << failures.size() << ")</h2>\n";
            if (!failures.empty()) {
                hf << "<table><thead><tr><th>Category</th><th>Test</th><th>Kind</th><th>Diff px</th>"
                   << "<th>Max Ch</th><th>BBox</th><th>Test vs Ref RGB</th></tr></thead><tbody>\n";
                for (const TestOutcomeRecord& f : failures) {
                    const char* fkind = f.empty_render ? "render_empty"
                                                       : (f.is_mismatch ? "mismatch" : "pixel_diff");
                    hf << "<tr><td><code>" << html_escape(f.category) << "</code></td><td><code>"
                       << html_escape(f.test_rel) << "</code></td><td>" << fkind << "</td><td>"
                       << f.diff_pixels << "</td><td>" << f.max_ch_diff << "</td><td>"
                       << f.bbox_x0 << ".." << f.bbox_x1 << "," << f.bbox_y0 << ".." << f.bbox_y1
                       << "</td><td><span class='sw' style='background:rgb("
                       << static_cast<unsigned>(f.sample_t[0]) << ","
                       << static_cast<unsigned>(f.sample_t[1]) << ","
                       << static_cast<unsigned>(f.sample_t[2]) << ")'></span>("
                       << static_cast<unsigned>(f.sample_t[0]) << ","
                       << static_cast<unsigned>(f.sample_t[1]) << ","
                       << static_cast<unsigned>(f.sample_t[2]) << ") vs "
                       << "<span class='sw' style='background:rgb("
                       << static_cast<unsigned>(f.sample_r[0]) << ","
                       << static_cast<unsigned>(f.sample_r[1]) << ","
                       << static_cast<unsigned>(f.sample_r[2]) << ")'></span>("
                       << static_cast<unsigned>(f.sample_r[0]) << ","
                       << static_cast<unsigned>(f.sample_r[1]) << ","
                       << static_cast<unsigned>(f.sample_r[2]) << ")</td></tr>\n";
                }
                hf << "</tbody></table>\n";
            }
            hf << "</body></html>\n";
        }
    }
    std::printf("[wpt-css-report] json=%s md=%s html=%s\n",
                json_path.string().c_str(), md_path.string().c_str(), html_path.string().c_str());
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
                    "  cmd#%zu kind=%u rect=(%.2f,%.2f %.2fx%.2f) col=(%u,%u,%u,%u) bside=(%.1f,%.1f,%.1f,%.1f) vtxt=%u vup=%u fs=%.1f txt='%.*s'\n",
                    ci, static_cast<unsigned>(cmd.kind),
                    cmd.rect.x, cmd.rect.y, cmd.rect.width, cmd.rect.height,
                    cmd.color.r, cmd.color.g, cmd.color.b, cmd.color.a,
                    cmd.border_widths.top, cmd.border_widths.right,
                    cmd.border_widths.bottom, cmd.border_widths.left,
                    cmd.vertical_text ? 1U : 0U, cmd.vertical_upright ? 1U : 0U,
                    cmd.font_size_px,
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

    using Clock = std::chrono::steady_clock;
    const RunnerConfig& rcfg = mutable_runner_config();
    const bool use_extended_pool = rcfg.extended_pool;
    const bool use_full_pool = rcfg.full_pool || use_extended_pool || read_env_flag("GRAVITY_WPT_FULL_POOL");
    const std::string& trace_pat = rcfg.pattern;
    const bool do_trace = !trace_pat.empty();
    const float kDefaultAdvRatio =
        static_cast<float>(GRAVITY_LAYOUT_GLYPH_ADVANCE_NUM) /
        static_cast<float>(GRAVITY_LAYOUT_GLYPH_ADVANCE_DEN);
    const float kDefaultAscRatio =
        static_cast<float>(GRAVITY_LAYOUT_ASCENT_NUM) /
        static_cast<float>(GRAVITY_LAYOUT_ASCENT_DEN);
    const float kDefaultDescRatio = 1.0F - kDefaultAscRatio;

    size_t discovered = 0U;
    size_t passed = 0U;
    size_t total_pool = 0U;
    std::vector<CategoryReport> cat_reports;
    std::vector<TestOutcomeRecord> all_failures;
    const auto suite_t0 = Clock::now();

    static constexpr const char* kCoreDirs[] = {
        "css/selectors",
        "css/css-cascade",
        "css/css-values",
        "css/css-flexbox",
        "css/css-grid",
        "css/css-tables",
        "css/css-position",
    };
    static constexpr const char* kExtendedDirs[] = {
        "css/css-sizing",
        "css/css-align",
        "css/css-contain",
        "css/css-anchor-position",
        "css/css-multicol",
        "css/css-writing-modes",
        "css/css-display",
        "css/css-box",
        "css/css-logical",
        "css/css-overflow",
        "css/css-color",
        "css/css-color-adjust",
        "css/css-backgrounds",
        "css/css-text",
        "css/css-fonts",
        "css/css-masking",
        "css/css-images",
        "css/css-transforms",
        "css/css-pseudo",
        "compat",
    };
    std::vector<const char*> dirs;
    if (use_extended_pool) {
        dirs.assign(std::begin(kExtendedDirs), std::end(kExtendedDirs));
    } else {
        dirs.assign(std::begin(kCoreDirs), std::end(kCoreDirs));
    }

    struct CandidateTest {
        fs::path test_path;
        fs::path ref_path;
        ReftestSpec spec;
        bool is_mismatch = false;
    };

    for (const char* rel_dir : dirs) {
        const fs::path d = wpt_root / rel_dir;
        if (!fs::exists(d)) continue;
        const char* dir_name = std::strrchr(rel_dir, '/');
        dir_name = (dir_name != nullptr) ? (dir_name + 1) : rel_dir;
        const auto cat_t0 = Clock::now();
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
                (!use_full_pool && fname_low.find(".tentative.") != std::string::npos) ||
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

        const size_t sample_count =
            use_full_pool ? eligible.size() : std::min(kTargetTestsPerDir, eligible.size());
        std::vector<size_t> selected_indices;
        selected_indices.reserve(sample_count);
        for (size_t k = 0U; k < sample_count; ++k) {
            const size_t idx = (sample_count == eligible.size())
                                   ? k
                                   : (k * eligible.size()) / sample_count;
            const std::string test_rel =
                eligible[idx].test_path.lexically_relative(wpt_root).generic_string();
            if (do_trace && test_rel.find(trace_pat) == std::string::npos) {
                continue;
            }
            selected_indices.push_back(idx);
        }

        std::vector<TestOutcomeRecord> outcomes(selected_indices.size());
        auto eval_case = [&](size_t slot,
                             const GravityFixedTextPortState& text_st,
                             const GravityAhemFontState& ahem_st,
                             GravityTransportPort transport,
                             GravityImageDecoderPort img_p,
                             GravityJobSystemPort jobs) {
            const CandidateTest& ct = eligible[selected_indices[slot]];
            const std::string html = read_file_text(ct.test_path);
            const std::string ref_html = read_file_text(ct.ref_path);
            const bool use_ahem =
                contains_ascii_ci(html, "ahem") || contains_ascii_ci(ref_html, "ahem");
            TestOutcomeRecord rec{};
            rec.category = dir_name;
            rec.test_rel = ct.test_path.lexically_relative(wpt_root).generic_string();
            rec.ref_rel = ct.ref_path.lexically_relative(wpt_root).generic_string();
            rec.is_mismatch = ct.is_mismatch;
            const std::string test_url = std::string(kWptHostPrefix) + rec.test_rel;
            const std::string ref_url = std::string(kWptHostPrefix) + rec.ref_rel;

            const auto fb_test = render_wpt_page(html, test_url, use_ahem, text_st, ahem_st,
                                                 transport, img_p, jobs, do_trace ? "TEST" : nullptr);
            const auto fb_ref = render_wpt_page(ref_html, ref_url, use_ahem, text_st, ahem_st,
                                                transport, img_p, jobs, do_trace ? "REF" : nullptr);

            if (fb_test.empty() || fb_test.size() != fb_ref.size()) {
                rec.empty_render = true;
                outcomes[slot] = std::move(rec);
                return;
            }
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
                if (p_max > rec.max_ch_diff) rec.max_ch_diff = p_max;
                if (p_max > ch_tol) {
                    ++rec.diff_pixels;
                    const uint32_t px = static_cast<uint32_t>(p % kWptViewportWidth);
                    const uint32_t py = static_cast<uint32_t>(p / kWptViewportWidth);
                    if (px < rec.bbox_x0) rec.bbox_x0 = px;
                    if (px > rec.bbox_x1) rec.bbox_x1 = px;
                    if (py < rec.bbox_y0) rec.bbox_y0 = py;
                    if (py > rec.bbox_y1) rec.bbox_y1 = py;
                    if (do_trace && rec.diff_pixels <= 40U) {
                        std::printf("    diff(%u,%u) t=(%u,%u,%u,%u) r=(%u,%u,%u,%u)\n", px, py,
                                    fb_test[off + 0U], fb_test[off + 1U], fb_test[off + 2U],
                                    fb_test[off + 3U], fb_ref[off + 0U], fb_ref[off + 1U],
                                    fb_ref[off + 2U], fb_ref[off + 3U]);
                    }
                    if (!rec.has_sample) {
                        rec.has_sample = true;
                        for (size_t c = 0U; c < kWptChannelCountRgba; ++c) {
                            rec.sample_t[c] = fb_test[off + c];
                            rec.sample_r[c] = fb_ref[off + c];
                        }
                    }
                }
            }
            rec.ok = ct.is_mismatch ? (rec.diff_pixels > 0U) : (rec.diff_pixels <= px_budget);
            outcomes[slot] = std::move(rec);
        };

        auto make_fs_transport = [](WptFilesystemTransportCtx* ctx) {
            GravityTransportPort tp{};
            tp.execute = &wpt_fs_transport_execute;
            tp.user_ctx = ctx;
            return tp;
        };

        if (do_trace || selected_indices.size() <= 1U) {
            GravityFixedTextPortState text_st{};
            GRAVITY_TEST_CHECK(gravity_ref_fixed_text_port_init(
                &text_st, kDefaultAdvRatio, kDefaultAscRatio, kDefaultDescRatio) == GRAVITY_OK);
            GravityAhemFontState ahem_st{};
            GRAVITY_TEST_CHECK(gravity_ref_ahem_font_port_init(&ahem_st, nullptr) == GRAVITY_OK);
            auto pool = gravity::ThreadPool::create(GRAVITY_REF_THREAD_POOL_AUTO_THREADS);
            WptFilesystemTransportCtx transport_ctx{wpt_root, nullptr};
            GravityTransportPort transport = make_fs_transport(&transport_ctx);
            GravityImageDecoderPort img_p{};
#ifdef GRAVITY_HAVE_BUILTIN_CODECS
            GravityImageDecoderRegistry* img_reg = gravity_image_registry_create(nullptr);
            GRAVITY_TEST_CHECK(img_reg != nullptr);
            GRAVITY_TEST_CHECK(gravity_codecs_register_all(img_reg) == GRAVITY_OK);
            img_p = gravity_image_registry_as_image_port(img_reg);
#endif
            for (size_t s = 0U; s < selected_indices.size(); ++s) {
                eval_case(s, text_st, ahem_st, transport, img_p, pool.port());
            }
#ifdef GRAVITY_HAVE_BUILTIN_CODECS
            gravity_image_registry_destroy(img_reg);
#endif
        } else {
            const size_t hw = std::max<size_t>(1U, static_cast<size_t>(std::thread::hardware_concurrency()));
            const size_t worker_cnt = std::min(hw, selected_indices.size());
            std::atomic<size_t> next_slot{0U};
            std::vector<std::thread> workers;
            workers.reserve(worker_cnt);
            for (size_t wi = 0U; wi < worker_cnt; ++wi) {
                workers.emplace_back([&]() {
                    GravityFixedTextPortState text_st{};
                    (void)gravity_ref_fixed_text_port_init(
                        &text_st, kDefaultAdvRatio, kDefaultAscRatio, kDefaultDescRatio);
                    GravityAhemFontState ahem_st{};
                    (void)gravity_ref_ahem_font_port_init(&ahem_st, nullptr);
                    WptFilesystemTransportCtx transport_ctx{wpt_root, nullptr};
                    GravityTransportPort transport = make_fs_transport(&transport_ctx);
                    GravityImageDecoderPort img_p{};
#ifdef GRAVITY_HAVE_BUILTIN_CODECS
                    GravityImageDecoderRegistry* img_reg = gravity_image_registry_create(nullptr);
                    if (img_reg != nullptr && gravity_codecs_register_all(img_reg) == GRAVITY_OK) {
                        img_p = gravity_image_registry_as_image_port(img_reg);
                    }
#endif
                    const GravityJobSystemPort serial_jobs{};
                    for (;;) {
                        const size_t slot = next_slot.fetch_add(1U, std::memory_order_relaxed);
                        if (slot >= selected_indices.size()) break;
                        eval_case(slot, text_st, ahem_st, transport, img_p, serial_jobs);
                    }
#ifdef GRAVITY_HAVE_BUILTIN_CODECS
                    gravity_image_registry_destroy(img_reg);
#endif
                });
            }
            for (std::thread& wt : workers) wt.join();
        }

        size_t dir_pass = 0U;
        size_t failure_logs = 0U;
        const size_t log_cap =
            use_extended_pool ? 0U : (use_full_pool ? kFullPoolFailureLogCap : kSampledFailureLogCap);
        CategoryReport crep{};
        crep.name = dir_name;
        crep.pool = eligible.size();
        crep.run = outcomes.size();
        for (const TestOutcomeRecord& rec : outcomes) {
            ++discovered;
            if (rec.ok) {
                ++dir_pass;
                ++passed;
            } else {
                crep.sum_diff_pixels += rec.diff_pixels;
                if (rec.diff_pixels > crep.max_diff_pixels) crep.max_diff_pixels = rec.diff_pixels;
                if (rec.max_ch_diff > crep.max_channel_diff) crep.max_channel_diff = rec.max_ch_diff;
                all_failures.push_back(rec);
                if (failure_logs < log_cap) {
                    ++failure_logs;
                    if (rec.has_sample) {
                        std::printf(
                            "  [FAIL] %s (diff_px=%zu, max_ch=%d, mismatch=%d, bbox=%u..%u,%u..%u, t=%u,%u,%u r=%u,%u,%u)\n",
                            rec.test_rel.c_str(), rec.diff_pixels, rec.max_ch_diff,
                            rec.is_mismatch ? 1 : 0, rec.bbox_x0, rec.bbox_x1,
                            rec.bbox_y0, rec.bbox_y1, rec.sample_t[0], rec.sample_t[1],
                            rec.sample_t[2], rec.sample_r[0], rec.sample_r[1], rec.sample_r[2]);
                    } else {
                        std::printf("  [FAIL] %s (diff_px=%zu, max_ch=%d, mismatch=%d)\n",
                                    rec.test_rel.c_str(), rec.diff_pixels, rec.max_ch_diff,
                                    rec.is_mismatch ? 1 : 0);
                    }
                }
            }
        }
        crep.passed = dir_pass;
        crep.failed = crep.run - dir_pass;
        crep.elapsed_ms = std::chrono::duration<double, std::milli>(Clock::now() - cat_t0).count();
        total_pool += crep.pool;
        cat_reports.push_back(crep);

        std::printf("%s %-18s %zu / %zu passed (pool=%zu, %.1f ms)\n",
                    use_extended_pool ? "[wpt-css-reftest-ext]" : "[wpt-css-reftest]",
                    dir_name, dir_pass, crep.run, eligible.size(), crep.elapsed_ms);
        if (!do_trace && !use_extended_pool && (!use_full_pool || rcfg.strict)) {
            GRAVITY_TEST_CHECK(sample_count > 0U && dir_pass == sample_count);
        }
    }
    const double total_ms = std::chrono::duration<double, std::milli>(Clock::now() - suite_t0).count();
    const double pass_pct =
        discovered > 0U ? (kPercentScale * static_cast<double>(passed)) / static_cast<double>(discovered) : 0.0;
    std::printf("%s total %s: %zu / %zu passed (%.1f%%, pool=%zu, %.1f ms)\n",
                use_extended_pool ? "[wpt-css-reftests-extended]" : "[wpt-css-reftests]",
                use_extended_pool ? "extended-pool" : (use_full_pool ? "full-pool" : "static sampled"),
                passed, discovered, pass_pct, total_pool, total_ms);
    if (!rcfg.report_json_path.empty()) {
        RunnerConfig eff_cfg = rcfg;
        eff_cfg.full_pool = use_full_pool;
        write_reftest_reports(eff_cfg, cat_reports, all_failures, total_pool, discovered, passed, total_ms);
    }
    if (!do_trace && !use_extended_pool && (!use_full_pool || rcfg.strict)) {
        GRAVITY_TEST_CHECK(discovered > 0U && passed == discovered);
    }
#endif
    return 0;
}

} /* namespace */

int main(int argc, char** argv) {
    RunnerConfig& cfg = mutable_runner_config();
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--trace" && i + 1 < argc) {
            cfg.pattern = argv[++i];
        } else if (arg == "--full-pool") {
            cfg.full_pool = true;
        } else if (arg == "--extended-pool") {
            cfg.extended_pool = true;
        } else if (arg == "--strict") {
            cfg.strict = true;
        } else if (arg == "--report-json" && i + 1 < argc) {
            cfg.report_json_path = argv[++i];
        } else if (arg.starts_with("--report-json=")) {
            cfg.report_json_path = std::string(arg.substr(14U));
        }
    }
    if (!cfg.pattern.empty()) {
        return test_wpt_css_reftests_baseline();
    }
    if (cfg.full_pool || cfg.extended_pool || !cfg.report_json_path.empty()) {
        GRAVITY_RUN_TEST(test_wpt_css_reftests_baseline);
        GRAVITY_TEST_SUMMARY();
    }
    GRAVITY_RUN_TEST(test_css_cascade_layers_specificity_important_and_l4_selectors);
    GRAVITY_RUN_TEST(test_bfc_float_containment_flex_wrap_and_grid_align);
    GRAVITY_RUN_TEST(test_table_colspan_calc_var_and_bidi_order);
    GRAVITY_RUN_TEST(test_wpt_css_reftests_baseline);
    GRAVITY_TEST_SUMMARY();
}
