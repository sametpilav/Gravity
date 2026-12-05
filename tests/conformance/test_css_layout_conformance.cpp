#include "gravity/gravity.hpp"
#include "../unit/test_harness.h"

#include <cmath>
#include <string_view>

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

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_css_cascade_layers_specificity_important_and_l4_selectors);
    GRAVITY_RUN_TEST(test_bfc_float_containment_flex_wrap_and_grid_align);
    GRAVITY_RUN_TEST(test_table_colspan_calc_var_and_bidi_order);
    GRAVITY_TEST_SUMMARY();
}
