#include "gravity/gravity.hpp"
#include "test_harness.h"

#include <cmath>
#include <string>

namespace {

bool approx(float a, float b) {
    return std::fabs(a - b) < 0.2F;
}

int test_block_margin_collapse_and_centering() {
    const std::string html =
        "<!DOCTYPE html><html><head><style>"
        "body { margin: 0; }"
        ".wrap { width: 400px; margin: 0 auto; }"
        ".a { height: 20px; margin-bottom: 30px; }"
        ".b { height: 20px; margin-top: 20px; margin-bottom: 20px; }"
        ".c { height: 20px; margin-top: -10px; }"
        ".bbox { width: 200px; padding: 10px; border: 5px solid #000; box-sizing: border-box; }"
        "</style></head><body>"
        "<div class='wrap'><div class='a'></div><div class='b'></div><div class='c'></div>"
        "<div class='bbox'></div></div></body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);

    GravityCssResolveOptions copts = gravity_css_default_resolve_options();
    copts.viewport_width_px = 1000.0F;
    auto styles = gravity::StyleTree::resolve_document(doc, &copts);

    GravityLayoutOptions lopts = gravity_layout_default_options();
    lopts.viewport_width_px = 1000.0F;
    auto layout = gravity::LayoutTree::compute(doc, styles.handle(), &lopts);
    GRAVITY_TEST_CHECK(layout.valid());

    auto get_view = [&](const char* sel) -> GravityLayoutBoxView {
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        GravityLayoutBoxView v{};
        gravity_layout_get_box(layout.handle(), layout.box_for(n), &v);
        return v;
    };

    const auto wrap = get_view(".wrap");
    const auto a = get_view(".a");
    const auto b = get_view(".b");
    const auto c = get_view(".c");
    const auto bbox = get_view(".bbox");

    /* Centered: (1000 - 400) / 2 = 300 */
    GRAVITY_TEST_CHECK(approx(wrap.border_box.x, 300.0F));
    /* b starts after a(h=20) + collapsed max(30, 20) = 50 */
    GRAVITY_TEST_CHECK(approx(b.border_box.y - a.border_box.y, 50.0F));
    /* c starts after b(y=50, h=20) + collapsed(+20, -10 = 10) = 80 */
    GRAVITY_TEST_CHECK(approx(c.border_box.y - b.border_box.y, 30.0F));
    /* border-box width stays exact 200px total */
    GRAVITY_TEST_CHECK(approx(bbox.border_box.width, 200.0F));
    GRAVITY_TEST_CHECK(approx(bbox.content_box.width, 170.0F));

    gravity_document_destroy(doc);
    return 0;
}

int test_flexbox_and_grid_solvers() {
    const std::string html =
        "<!DOCTYPE html><html><head><style>"
        "body { margin: 0; }"
        ".flex { display: flex; width: 320px; gap: 20px; }"
        ".f1 { flex: 1; height: 40px; }"
        ".f2 { flex: 2; height: 40px; }"
        ".grid { display: grid; width: 320px; grid-template-columns: 100px 1fr 2fr; gap: 10px; }"
        ".g1 { height: 30px; }"
        ".g2 { height: 30px; }"
        ".g3 { height: 50px; }"
        ".gspan { grid-column: 1 span 2; height: 25px; }"
        "</style></head><body>"
        "<div class='flex'><div class='f1'></div><div class='f2'></div></div>"
        "<div class='grid'><div class='g1'></div><div class='g2'></div><div class='g3'></div>"
        "<div class='gspan'></div></div></body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    auto styles = gravity::StyleTree::resolve_document(doc);
    auto layout = gravity::LayoutTree::compute(doc, styles.handle());

    auto get_view = [&](const char* sel) -> GravityLayoutBoxView {
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        GravityLayoutBoxView v{};
        gravity_layout_get_box(layout.handle(), layout.box_for(n), &v);
        return v;
    };

    const auto f1 = get_view(".f1");
    const auto f2 = get_view(".f2");
    /* 320 - 20 gap = 300 free -> 100 and 200 */
    GRAVITY_TEST_CHECK(approx(f1.border_box.width, 100.0F));
    GRAVITY_TEST_CHECK(approx(f2.border_box.width, 200.0F));
    GRAVITY_TEST_CHECK(approx(f2.border_box.x - f1.border_box.x, 120.0F));

    const auto g1 = get_view(".g1");
    const auto g2 = get_view(".g2");
    const auto g3 = get_view(".g3");
    const auto gspan = get_view(".gspan");
    /* 320 - 2*10 gaps - 100px = 200px across (1fr + 2fr = 3fr) -> 66.67 and 133.33 */
    GRAVITY_TEST_CHECK(approx(g1.border_box.width, 100.0F));
    GRAVITY_TEST_CHECK(approx(g2.border_box.width, 66.67F));
    GRAVITY_TEST_CHECK(approx(g3.border_box.width, 133.33F));
    /* span=2 covers col0(100) + gap(10) + col1(66.67) = 176.67 */
    GRAVITY_TEST_CHECK(approx(gspan.border_box.width, 176.67F));
    /* Row 0 tallest is g3 (50px), + row_gap 10 = 60px offset */
    GRAVITY_TEST_CHECK(approx(gspan.border_box.y - g1.border_box.y, 60.0F));

    gravity_document_destroy(doc);
    return 0;
}

int test_paint_sdf_opacity_hit_test_and_damage() {
    const std::string html =
        "<!DOCTYPE html><html><head><style>"
        "body { margin: 0; }"
        ".card { position: relative; width: 100px; height: 100px; background: #ff0000; border-radius: 12px; }"
        ".over { position: absolute; left: 20px; top: 20px; width: 40px; height: 40px; background: rgba(0, 0, 255, 0.5); z-index: 5; }"
        ".under { position: absolute; left: 20px; top: 20px; width: 40px; height: 40px; background: #00ff00; z-index: 1; }"
        "</style></head><body>"
        "<div class='card'><div class='over'></div><div class='under'></div></div></body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    auto styles = gravity::StyleTree::resolve_document(doc);
    auto layout = gravity::LayoutTree::compute(doc, styles.handle());

    const GravityNodeId over_node = gravity::CssSelector::parse(".over").query_first(doc);
    /* z-index 5 wins hit-test at (35, 35) over z-index 1 */
    GRAVITY_TEST_CHECK(layout.hit_test(35.0F, 35.0F) == over_node);

    auto dl = gravity::DisplayList::build(layout.handle());
    GRAVITY_TEST_CHECK(dl.valid() && dl.command_count() >= 3U);

    auto fb = gravity::Framebuffer::create(120U, 120U);
    GRAVITY_TEST_CHECK(fb.valid());
    fb.clear(GravityCssColor{255, 255, 255, 255});
    GRAVITY_TEST_CHECK(fb.rasterize(dl.handle()) == GRAVITY_OK);

    const auto px = fb.pixels();
    /* Corner (0, 0) outside rounded radius 12 should remain white background! */
    const size_t corner_idx = 0U;
    GRAVITY_TEST_CHECK(px[corner_idx + 0U] == 255U && px[corner_idx + 1U] == 255U);

    /* Center (35, 35) composites red card -> green under -> 50% blue over => (~0, ~128, ~128) */
    const size_t mid_idx = (35U * 120U + 35U) * 4U;
    GRAVITY_TEST_CHECK(px[mid_idx + 1U] > 100U && px[mid_idx + 2U] > 100U);

    /* Damage test: identical layout produces empty damage region */
    const GravityDamageRegion same_dmg =
        gravity_paint_compute_damage(layout.handle(), layout.handle(), 120U, 120U);
    GRAVITY_TEST_CHECK(same_dmg.is_empty);

    /* PPM P6 export */
    GravityOwnedBuffer ppm{};
    GRAVITY_TEST_CHECK(gravity_framebuffer_write_ppm(fb.handle(), nullptr, &ppm) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(ppm.length > 10U && ppm.data[0] == 'P' && ppm.data[1] == '6');
    gravity_owned_buffer_free(&ppm);

    gravity_document_destroy(doc);
    return 0;
}

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_block_margin_collapse_and_centering);
    GRAVITY_RUN_TEST(test_flexbox_and_grid_solvers);
    GRAVITY_RUN_TEST(test_paint_sdf_opacity_hit_test_and_damage);
    GRAVITY_TEST_SUMMARY();
}
