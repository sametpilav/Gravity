#include "gravity/gravity.hpp"
#include "../unit/test_harness.h"

#include <cmath>
#include <cstdio>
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

std::string extract_reftest_match_href(std::string_view html) {
    size_t pos = 0U;
    while (pos < html.size()) {
        const size_t link_pos = html.find("<link", pos);
        if (link_pos == std::string_view::npos) break;
        const size_t gt = html.find('>', link_pos);
        if (gt == std::string_view::npos) break;
        const std::string_view tag = html.substr(link_pos, gt - link_pos + 1U);
        if (tag.find("match") != std::string_view::npos) {
            const size_t hp = tag.find("href=");
            if (hp != std::string_view::npos && hp + 6U < tag.size()) {
                const char q = tag[hp + 5U];
                if (q == '"' || q == '\'') {
                    const size_t endq = tag.find(q, hp + 6U);
                    if (endq != std::string_view::npos) {
                        return std::string(tag.substr(hp + 6U, endq - (hp + 6U)));
                    }
                }
            }
        }
        pos = gt + 1U;
    }
    return {};
}

bool is_static_self_contained_wpt(std::string_view html) noexcept {
    return html.find("<script") == std::string_view::npos &&
           html.find("<img") == std::string_view::npos &&
           html.find("@import") == std::string_view::npos &&
           html.find("<iframe") == std::string_view::npos;
}

std::vector<uint8_t> render_wpt_page(std::string_view html,
                                     const GravityTextPort& text_port,
                                     GravityJobSystemPort jobs) {
    constexpr uint32_t kRefW = 400U;
    constexpr uint32_t kRefH = 300U;
    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kRefW;
    cfg.viewport_height = kRefH;
    cfg.text_port = text_port;
    cfg.job_system = jobs;
    auto page = gravity::Page::create(&cfg);
    if (!page.valid() || page.load_html(html) != GRAVITY_OK) return {};
    size_t blen = 0U;
    const uint8_t* px = gravity_framebuffer_pixels(gravity_page_framebuffer(page.handle()), &blen);
    if (px == nullptr || blen == 0U) return {};
    return std::vector<uint8_t>(px, px + blen);
}

int test_wpt_css_reftests_baseline() {
#ifdef GRAVITY_SOURCE_DIR
    namespace fs = std::filesystem;
    const fs::path css_root = fs::path(GRAVITY_SOURCE_DIR) / "third_party" / "specs" / "wpt" / "css";
    if (!fs::exists(css_root)) return 0;

    GravityFixedTextPortState text_state{};
    GRAVITY_TEST_CHECK(gravity_ref_fixed_text_port_init(&text_state, 0.55F, 0.8F, 0.2F) == GRAVITY_OK);
    auto pool = gravity::ThreadPool::create(GRAVITY_REF_THREAD_POOL_AUTO_THREADS);

    constexpr size_t kMaxTestsPerDir = 20U;
    constexpr int kPixelTol = 2;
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

    for (const char* dir_name : dirs) {
        const fs::path d = css_root / dir_name;
        if (!fs::exists(d)) continue;
        size_t dir_count = 0U;
        size_t dir_pass = 0U;
        for (const auto& e : fs::recursive_directory_iterator(d)) {
            if (dir_count >= kMaxTestsPerDir) break;
            if (!e.is_regular_file()) continue;
            const std::string ext = e.path().extension().string();
            if (ext != ".html" && ext != ".htm") continue;
            const std::string fname = e.path().filename().string();
            if (fname.find("-ref") != std::string::npos ||
                e.path().string().find("support") != std::string::npos ||
                e.path().string().find("reference") != std::string::npos) {
                continue;
            }
            const std::string html = read_file_text(e.path());
            const std::string match_href = extract_reftest_match_href(html);
            if (match_href.empty() || !is_static_self_contained_wpt(html)) continue;
            const fs::path ref_path = (e.path().parent_path() / match_href).lexically_normal();
            if (!fs::exists(ref_path) || !fs::is_regular_file(ref_path)) continue;
            const std::string ref_html = read_file_text(ref_path);
            if (!is_static_self_contained_wpt(ref_html)) continue;

            ++dir_count;
            ++discovered;
            const auto fb_test = render_wpt_page(html, text_state.port, pool.port());
            const auto fb_ref = render_wpt_page(ref_html, text_state.port, pool.port());
            if (!fb_test.empty() && fb_test.size() == fb_ref.size()) {
                bool eq = true;
                for (size_t i = 0U; i < fb_test.size(); ++i) {
                    if (std::abs(static_cast<int>(fb_test[i]) - static_cast<int>(fb_ref[i])) > kPixelTol) {
                        eq = false;
                        break;
                    }
                }
                if (eq) {
                    ++dir_pass;
                    ++passed;
                }
            }
        }
        std::printf("[wpt-css-reftest] %-14s %zu / %zu passed\n", dir_name, dir_pass, dir_count);
    }
    std::printf("[wpt-css-reftests] total static sampled: %zu / %zu passed\n", passed, discovered);
    GRAVITY_TEST_CHECK(discovered > 0U && passed > 0U);
#endif
    return 0;
}

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_css_cascade_layers_specificity_important_and_l4_selectors);
    GRAVITY_RUN_TEST(test_bfc_float_containment_flex_wrap_and_grid_align);
    GRAVITY_RUN_TEST(test_table_colspan_calc_var_and_bidi_order);
    GRAVITY_RUN_TEST(test_wpt_css_reftests_baseline);
    GRAVITY_TEST_SUMMARY();
}
