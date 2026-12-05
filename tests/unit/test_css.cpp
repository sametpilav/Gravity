#include "gravity/gravity.hpp"
#include "test_harness.h"

#include <cmath>
#include <string>

namespace {

bool approx(float a, float b) {
    return std::fabs(a - b) < 0.05F;
}

int test_css_selectors_l4_and_specificity() {
    const std::string html =
        "<!DOCTYPE html><html><body>"
        "<main id='app'>"
        "  <ul class='nav primary'>"
        "    <li data-lang='en-US'>One</li>"
        "    <li class='skip'>Two</li>"
        "    <li class='target'><span class='badge'>3</span></li>"
        "  </ul>"
        "</main></body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);

    auto sel = gravity::CssSelector::parse("#app > ul.nav li:nth-child(3):not(.skip):has(> span.badge)");
    GRAVITY_TEST_CHECK(sel.valid());
    const GravityCssSpecificity sp = sel.specificity();
    GRAVITY_TEST_CHECK(sp.a == 1U); /* #app */
    GRAVITY_TEST_CHECK(sp.b == 4U); /* .nav + :nth-child + .skip + .badge */
    GRAVITY_TEST_CHECK(sp.c == 3U); /* ul + li + span */

    const GravityNodeId match = sel.query_first(doc);
    GRAVITY_TEST_CHECK(match != GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(gravity_dom_node_local_name(doc, match) == GRAVITY_ATOM_LI);

    auto where_sel = gravity::CssSelector::parse(":where(#app .nav li)");
    GRAVITY_TEST_CHECK(where_sel.valid());
    GRAVITY_TEST_CHECK(where_sel.specificity().a == 0U);
    GRAVITY_TEST_CHECK(where_sel.specificity().b == 0U);
    GRAVITY_TEST_CHECK(where_sel.specificity().c == 0U);
    GRAVITY_TEST_CHECK(where_sel.query_first(doc) != GRAVITY_NODE_INVALID);

    auto attr_sel = gravity::CssSelector::parse("[data-lang|='EN' i]");
    GRAVITY_TEST_CHECK(attr_sel.valid());
    GRAVITY_TEST_CHECK(attr_sel.query_first(doc) != GRAVITY_NODE_INVALID);

    gravity_document_destroy(doc);
    return 0;
}

int test_css_colors_and_calc() {
    auto parse_color_sv = [](std::string_view s, GravityCssColor& out) -> bool {
        return gravity_css_parse_color(s.data(), s.size(), &out);
    };
    GravityCssColor c{};
    GRAVITY_TEST_CHECK(parse_color_sv("#369", c));
    GRAVITY_TEST_CHECK(c.r == 0x33U && c.g == 0x66U && c.b == 0x99U && c.a == 0xFFU);

    GRAVITY_TEST_CHECK(parse_color_sv("rgba(100%, 0%, 50%, 0.5)", c));
    GRAVITY_TEST_CHECK(c.r == 255U && c.g == 0U && c.b == 128U && c.a == 128U);

    GRAVITY_TEST_CHECK(parse_color_sv("hsl(120, 100%, 50%)", c));
    GRAVITY_TEST_CHECK(c.r == 0U && c.g == 255U && c.b == 0U && c.a == 255U);

    GRAVITY_TEST_CHECK(parse_color_sv("rebeccapurple", c));
    GRAVITY_TEST_CHECK(c.r == 102U && c.g == 51U && c.b == 153U);

    GravityCssCalcContext ctx{};
    ctx.viewport_width_px = 1000.0F;
    ctx.viewport_height_px = 500.0F;
    ctx.root_font_px = 16.0F;
    ctx.font_px = 20.0F;
    ctx.percentage_basis_px = 400.0F;

    GravityCssLength out{};
    const std::string expr1 = "calc((50% - 20px) * 2 + 1rem)"; /* (200 - 20)*2 + 16 = 376 */
    GRAVITY_TEST_CHECK(gravity_css_calc_eval(expr1.data(), expr1.size(), &ctx, &out) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(out.unit == GRAVITY_LEN_PX);
    GRAVITY_TEST_CHECK(approx(out.value, 376.0F));

    const std::string expr2 = "clamp(50px, 10vw, 120px)"; /* 10vw = 100px */
    GRAVITY_TEST_CHECK(gravity_css_calc_eval(expr2.data(), expr2.size(), &ctx, &out) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(approx(out.value, 100.0F));

    const std::string bad_div = "calc(10px / 0)";
    GRAVITY_TEST_CHECK(gravity_css_calc_eval(bad_div.data(), bad_div.size(), &ctx, &out) != GRAVITY_OK);
    return 0;
}

int test_css_cascade_layers_vars_and_media() {
    const std::string html =
        "<!DOCTYPE html><html><head><style>"
        "@layer base, theme;"
        ":root { --card-pad: 12px; --accent: #ff0000; }"
        "@layer theme { .card { color: #0000ff; padding: 2px; } }"
        "@layer base { .card { padding: 40px !important; } }"
        "@layer theme { .card { padding: 80px !important; } }" /* earlier layer wins !important -> 40px */
        ".card { color: var(--accent); margin: 10px 20px; width: calc(50% - 10px); }"
        ".parent { font-size: 20px; --cycle: var(--cycle); color: var(--cycle, green); }"
        ".child { font-size: 1.5em; padding-left: 2em; display: grid; grid-template-columns: repeat(3, 1fr); }"
        "@media (min-width: 900px) { .card { opacity: 0.75; } }"
        "@media (min-width: 1400px) { .card { opacity: 0.25; } }"
        "</style></head><body>"
        "<div class='card' style='margin-left: 5px'>Hi</div>"
        "<div class='parent'><div class='child'>A</div></div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);

    GravityCssResolveOptions opts = gravity_css_default_resolve_options();
    opts.viewport_width_px = 1200.0F;
    auto styles = gravity::StyleTree::resolve_document(doc, &opts);
    GRAVITY_TEST_CHECK(styles.valid());

    const GravityNodeId card = gravity::CssSelector::parse(".card").query_first(doc);
    const GravityNodeId parent = gravity::CssSelector::parse(".parent").query_first(doc);
    const GravityNodeId child = gravity::CssSelector::parse(".child").query_first(doc);
    GRAVITY_TEST_CHECK(card != GRAVITY_NODE_INVALID && parent != GRAVITY_NODE_INVALID &&
                       child != GRAVITY_NODE_INVALID);

    const GravityComputedStyle* cs_card = styles.style_for(card);
    GRAVITY_TEST_CHECK(cs_card != nullptr);
    /* Unlayered normal rule overrides @layer normal rule: --accent (#ff0000) beats #0000ff */
    GRAVITY_TEST_CHECK(cs_card->color.r == 255U && cs_card->color.b == 0U);
    /* Inverted !important layers: base (!important) beats theme (!important) -> 40px */
    GRAVITY_TEST_CHECK(approx(cs_card->padding.top.value, 40.0F));
    /* Inline style='margin-left: 5px' beats .card margin: 10px 20px */
    GRAVITY_TEST_CHECK(approx(cs_card->margin.top.value, 10.0F));
    GRAVITY_TEST_CHECK(approx(cs_card->margin.right.value, 20.0F));
    GRAVITY_TEST_CHECK(approx(cs_card->margin.left.value, 5.0F));
    /* Media min-width: 900px matches 1200px viewport -> opacity 0.75; 1400px does not */
    GRAVITY_TEST_CHECK(approx(cs_card->opacity, 0.75F));
    /* Deferred calc(50% - 10px) preserves affine components for Layout containing block */
    GRAVITY_TEST_CHECK(cs_card->width.unit == GRAVITY_LEN_CALC);
    GRAVITY_TEST_CHECK(approx(cs_card->width.percent, 50.0F));
    GRAVITY_TEST_CHECK(approx(cs_card->width.value, -10.0F));

    const GravityComputedStyle* cs_parent = styles.style_for(parent);
    const GravityComputedStyle* cs_child = styles.style_for(child);
    GRAVITY_TEST_CHECK(cs_parent->color.g == 128U && cs_parent->color.r == 0U); /* green fallback on cycle */
    GRAVITY_TEST_CHECK(approx(cs_child->font_size_px, 30.0F)); /* 1.5 * 20px */
    GRAVITY_TEST_CHECK(approx(cs_child->padding.left.value, 60.0F)); /* 2em uses child's own 30px font-size */

    size_t track_count = 0U;
    const GravityCssGridTrack* cols = gravity_css_grid_cols_for_node(styles.handle(), child, &track_count);
    GRAVITY_TEST_CHECK(cols != nullptr && track_count == 3U);
    GRAVITY_TEST_CHECK(cols[0].min_size.unit == GRAVITY_LEN_FR && approx(cols[0].min_size.value, 1.0F));

    gravity_document_destroy(doc);
    return 0;
}

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_css_selectors_l4_and_specificity);
    GRAVITY_RUN_TEST(test_css_colors_and_calc);
    GRAVITY_RUN_TEST(test_css_cascade_layers_vars_and_media);
    GRAVITY_TEST_SUMMARY();
}
