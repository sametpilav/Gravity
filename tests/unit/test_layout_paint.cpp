#include "gravity/gravity.hpp"
#include "test_harness.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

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

int test_phase17_flow_bfc_collapse_abspos_and_svg_forms() {
    const std::string html =
        "<!DOCTYPE html><html><body style='margin:0'>"
        "<div id='m_outer' style='width:200px'>"
        "  <div id='m_inner' style='margin-top:20px;height:10px'></div>"
        "</div>"
        "<div id='b_before' style='height:10px;margin-bottom:10px'></div>"
        "<div id='b_empty' style='margin-top:25px;margin-bottom:15px'></div>"
        "<div id='b_after' style='margin-top:5px;height:10px'></div>"
        "<div id='abs_cb' style='position:relative;width:200px;height:100px'>"
        "  <div id='abs_center' style='position:absolute;top:0;right:0;bottom:0;left:0;"
        "                               width:40px;height:20px;margin:auto'></div>"
        "</div>"
        "<div style='width:200px'><span id='inl_cb' style='position:relative'>"
        "  <span style='display:inline'><span><div id='inl_abs' "
        "    style='position:absolute;left:6px;top:4px;width:12px;height:8px'></div></span></span>"
        "</span></div>"
        "<div id='scroll_c' style='width:100px;height:50px;overflow:auto'>"
        "  <div style='width:220px;height:140px'></div>"
        "</div>"
        "<div style='display:contents'><div id='dc_child' style='height:25px'>DC</div></div>"
        "<svg id='svg_vb' viewBox='0 0 200 100' style='width:100px'></svg>"
        "<input id='chk' type='checkbox'>"
        "<textarea id='ta'></textarea>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    auto styles = gravity::StyleTree::resolve_document(doc);
    GravityLayoutOptions lopts = gravity_layout_default_options();
    lopts.viewport_width_px = 800.0F;
    lopts.viewport_height_px = 600.0F;
    auto layout = gravity::LayoutTree::compute(doc, styles.handle(), &lopts);
    GRAVITY_TEST_CHECK(layout.valid());

    auto get_view = [&](const char* sel) -> GravityLayoutBoxView {
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        GravityLayoutBoxView v{};
        gravity_layout_get_box(layout.handle(), layout.box_for(n), &v);
        return v;
    };

    const auto m_outer = get_view("#m_outer");
    const auto m_inner = get_view("#m_inner");
    GRAVITY_TEST_CHECK(approx(m_inner.border_box.y, m_outer.border_box.y));

    /* Empty self-collapsing block absorbs 25px across 10px & 5px neighbors */
    const auto b_before = get_view("#b_before");
    const auto b_after = get_view("#b_after");
    GRAVITY_TEST_CHECK(approx(b_after.border_box.y - (b_before.border_box.y + 10.0F), 25.0F));

    /* inset: 0; margin: auto centers 40x20 inside 200x100 containing block */
    const auto abs_cb = get_view("#abs_cb");
    const auto abs_center = get_view("#abs_center");
    GRAVITY_TEST_CHECK(approx(abs_center.border_box.x - abs_cb.content_box.x, 80.0F));
    GRAVITY_TEST_CHECK(approx(abs_center.border_box.y - abs_cb.content_box.y, 40.0F));

    /* Nested inline position:relative containing block */
    const auto inl_cb = get_view("#inl_cb");
    const auto inl_abs = get_view("#inl_abs");
    GRAVITY_TEST_CHECK(approx(inl_abs.border_box.x - inl_cb.content_box.x, 6.0F));
    GRAVITY_TEST_CHECK(approx(inl_abs.border_box.y - inl_cb.content_box.y, 4.0F));

    /* Scrollport overflow content extents */
    const GravityNodeId sc_nid = gravity::CssSelector::parse("#scroll_c").query_first(doc);
    float sw = 0.0F, sh = 0.0F;
    GRAVITY_TEST_CHECK(gravity_layout_box_scroll_size(layout.handle(), layout.box_for(sc_nid), &sw, &sh));
    GRAVITY_TEST_CHECK(sw >= 220.0F && sh >= 140.0F);

    /* display: contents child lays out directly; SVG aspect ratio & form controls */
    const auto dc = get_view("#dc_child");
    const auto svg_vb = get_view("#svg_vb");
    const auto chk = get_view("#chk");
    const auto ta = get_view("#ta");
    GRAVITY_TEST_CHECK(approx(dc.border_box.height, 25.0F));
    GRAVITY_TEST_CHECK(approx(svg_vb.border_box.width, 100.0F));
    GRAVITY_TEST_CHECK(approx(svg_vb.border_box.height, 50.0F));
    GRAVITY_TEST_CHECK(approx(chk.border_box.width,
                              static_cast<float>(GRAVITY_LAYOUT_CHECKBOX_DEFAULT_SIZE)));
    GRAVITY_TEST_CHECK(approx(ta.border_box.width,
                              static_cast<float>(GRAVITY_LAYOUT_TEXTAREA_DEFAULT_WIDTH)));

    gravity_document_destroy(doc);
    return 0;
}

int test_phase17_flex_grid_and_table_enhancements() {
    const std::string html =
        "<!DOCTYPE html><html><body style='margin:0'>"
        "<div id='fl_col' style='display:flex;flex-direction:column;width:120px'>"
        "  <div id='fc1' style='height:30px'>A</div>"
        "  <div id='fc2' style='height:40px;margin:auto'>B</div>"
        "  <div id='fc_abs' style='position:absolute;top:2px;left:2px;width:10px;height:10px'>X</div>"
        "</div>"
        "<div style='display:flex;flex-wrap:wrap-reverse;align-content:space-between;width:120px;height:100px'>"
        "  <div id='wr1' style='width:80px;height:20px'>1</div>"
        "  <div id='wr2' style='width:80px;height:20px'>2</div>"
        "</div>"
        "<div style='display:grid;width:160px;grid-template-columns:repeat(auto-fill, 50px);justify-items:end'>"
        "  <div id='ga1' style='width:20px;height:15px'>1</div>"
        "  <div id='ga2' style='width:20px;height:15px'>2</div>"
        "  <div id='ga3' style='width:20px;height:15px'>3</div>"
        "  <div id='g_span' style='grid-column:1 / -1;justify-self:center;width:40px;height:15px'>S</div>"
        "</div>"
        "<div style='display:grid;grid-auto-flow:column;grid-auto-columns:60px'>"
        "  <div id='gcol1' style='height:20px'>C1</div>"
        "  <div id='gcol2' style='height:20px'>C2</div>"
        "</div>"
        "<table id='tbl' style='width:200px;border-collapse:collapse'>"
        "  <caption id='tcap' style='height:20px'>Cap</caption>"
        "  <tfoot><tr><td id='tf' style='height:15px'>Foot</td></tr></tfoot>"
        "  <tbody><tr><td id='tb' style='height:25px'>Body</td></tr></tbody>"
        "  <thead><tr><td id='th' style='height:20px'>Head</td></tr></thead>"
        "</table>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    auto styles = gravity::StyleTree::resolve_document(doc);
    GravityLayoutOptions lopts = gravity_layout_default_options();
    lopts.viewport_width_px = 800.0F;
    auto layout = gravity::LayoutTree::compute(doc, styles.handle(), &lopts);
    GRAVITY_TEST_CHECK(layout.valid());

    auto get_view = [&](const char* sel) -> GravityLayoutBoxView {
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        GravityLayoutBoxView v{};
        gravity_layout_get_box(layout.handle(), layout.box_for(n), &v);
        return v;
    };

    const auto fl_col = get_view("#fl_col");
    const auto fc1 = get_view("#fc1");
    const auto fc2 = get_view("#fc2");
    GRAVITY_TEST_CHECK(approx(fl_col.border_box.height, 70.0F));
    GRAVITY_TEST_CHECK(approx(fc2.border_box.y, fc1.border_box.y + 30.0F));

    /* wrap-reverse + align-content: space-between puts line 1 ABOVE line 0 */
    const auto wr1 = get_view("#wr1");
    const auto wr2 = get_view("#wr2");
    GRAVITY_TEST_CHECK(wr1.border_box.y > wr2.border_box.y + 40.0F);

    /* auto-fill 50px into 160px -> 3 columns; justify-items: end + justify-self: center on 1 / -1 */
    const auto ga1 = get_view("#ga1");
    const auto ga3 = get_view("#ga3");
    const auto g_span = get_view("#g_span");
    GRAVITY_TEST_CHECK(approx(ga1.border_box.x, 30.0F));
    GRAVITY_TEST_CHECK(approx(ga3.border_box.y, ga1.border_box.y));
    GRAVITY_TEST_CHECK(approx(g_span.border_box.x, 55.0F)); /* centered in 3x50 = 150px width: (150-40)/2 */

    /* grid-auto-flow: column places gcol2 side by side at x=60 */
    const auto gcol1 = get_view("#gcol1");
    const auto gcol2 = get_view("#gcol2");
    GRAVITY_TEST_CHECK(approx(gcol2.border_box.x - gcol1.border_box.x, 60.0F));
    GRAVITY_TEST_CHECK(approx(gcol2.border_box.y, gcol1.border_box.y));

    /* Visual CSS Table ordering: caption -> thead -> tbody -> tfoot */
    const auto tcap = get_view("#tcap");
    const auto th = get_view("#th");
    const auto tb = get_view("#tb");
    const auto tf = get_view("#tf");
    GRAVITY_TEST_CHECK(tcap.border_box.y < th.border_box.y);
    GRAVITY_TEST_CHECK(th.border_box.y < tb.border_box.y);
    GRAVITY_TEST_CHECK(tb.border_box.y < tf.border_box.y);

    gravity_document_destroy(doc);
    return 0;
}

int test_phase17_inline_uax14_ellipsis_and_bdo() {
    const std::string html =
        "<!DOCTYPE html><html><body style='margin:0'>"
        "<div id='cjk' style='width:24px;font-size:16px'>\xE4\xB8\xAD\xE6\x96\x87\xE6\xB5\x8B\xE8\xAF\x95</div>"
        "<div id='hyph' style='width:45px;font-size:16px'>auto-matic</div>"
        "<div id='ell' style='width:60px;overflow:hidden;white-space:nowrap;text-overflow:ellipsis'>"
        "  <span id='ell_s'>VeryLongSingleLineWordThatOverflows</span>"
        "</div>"
        "<div style='width:200px'><bdo id='bdo_rtl' dir='rtl'>ABC</bdo></div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    auto styles = gravity::StyleTree::resolve_document(doc);
    auto layout = gravity::LayoutTree::compute(doc, styles.handle());
    GRAVITY_TEST_CHECK(layout.valid());

    auto get_view = [&](const char* sel) -> GravityLayoutBoxView {
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        GravityLayoutBoxView v{};
        gravity_layout_get_box(layout.handle(), layout.box_for(n), &v);
        return v;
    };

    const auto cjk = get_view("#cjk");
    const auto hyph = get_view("#hyph");
    const auto ell = get_view("#ell");
    const auto ell_s = get_view("#ell_s");
    const auto bdo = get_view("#bdo_rtl");
    GRAVITY_TEST_CHECK(cjk.border_box.height > 25.0F);
    GRAVITY_TEST_CHECK(hyph.border_box.height > 25.0F);
    GRAVITY_TEST_CHECK(approx(ell.border_box.width, 60.0F));
    GRAVITY_TEST_CHECK(ell_s.border_box.width <= 60.5F);
    GRAVITY_TEST_CHECK(bdo.border_box.width > 0.0F);

    gravity_document_destroy(doc);
    return 0;
}

int test_phase18_gradients_clip_path_shadows_filters_blend_3d_and_stacking() {
    constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        /* Row 0 (y=0..40): radial-gradient + conic-gradient + rounded border */
        "<div style='display:flex'>"
        "  <div style='width:40px;height:40px;background:radial-gradient(#ff0000, #0000ff)'></div>"
        "  <div style='width:40px;height:40px;background:conic-gradient(from 0deg, #00ff00, #ff0000, #0000ff)'></div>"
        "  <div style='width:40px;height:40px;background:#ffffff;border:4px solid #112233;border-radius:12px;box-sizing:border-box'></div>"
        "</div>"
        /* Row 1 (y=40..80): clip-path circle, inset box-shadow, mix-blend-mode:multiply */
        "<div style='display:flex'>"
        "  <div style='width:40px;height:40px;background:#ff00ff;clip-path:circle(15px at 50% 50%)'></div>"
        "  <div style='width:40px;height:40px;background:#ffffff;box-shadow:inset 8px 0px 0px #00aa00'></div>"
        "  <div style='width:40px;height:40px;background:#ff0000'>"
        "    <div style='width:40px;height:40px;background:#00ffff;mix-blend-mode:multiply'></div>"
        "  </div>"
        "</div>"
        /* Row 2 (y=80..120): filter grayscale + opacity, text-shadow + text-decoration, perspective rotateX */
        "<div style='display:flex'>"
        "  <div style='width:40px;height:40px;background:#00ff00;filter:grayscale(1)'></div>"
        "  <div style='width:40px;height:40px;color:#0000ff;text-decoration:underline;text-shadow:2px 2px 0px #880000;font-size:16px'>T</div>"
        "  <div style='width:40px;height:40px;background:#2244cc;transform:perspective(200px) rotateX(25deg)'></div>"
        "</div>"
        /* Row 3 (y=120..160): Global CSS 2.2 Appendix E stacking hoisting + trapped context */
        "<div style='position:relative;height:40px'>"
        "  <div id='hoist_parent' style='position:relative;z-index:auto'>"
        "    <div id='hoist_top' style='position:absolute;left:0;top:0;width:30px;height:30px;z-index:20;background:#ff0000'></div>"
        "  </div>"
        "  <div id='hoist_mid' style='position:absolute;left:0;top:0;width:30px;height:30px;z-index:5;background:#0000ff'></div>"
        "  <div id='trap_low' style='position:absolute;left:50px;top:0;width:30px;height:30px;z-index:1;background:#00ff00'>"
        "    <div id='trap_inner' style='position:absolute;left:0;top:0;width:30px;height:30px;z-index:99;background:#ffff00'></div>"
        "  </div>"
        "  <div id='trap_win' style='position:absolute;left:50px;top:0;width:30px;height:30px;z-index:2;background:#00ffff'></div>"
        "</div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK);
    auto styles = gravity::StyleTree::resolve_document(doc);
    GravityLayoutOptions lopts = gravity_layout_default_options();
    lopts.viewport_width_px = 160.0F;
    lopts.viewport_height_px = 180.0F;
    auto layout = gravity::LayoutTree::compute(doc, styles.handle(), &lopts);
    GRAVITY_TEST_CHECK(layout.valid());

    auto dl = gravity::DisplayList::build(layout.handle());
    GRAVITY_TEST_CHECK(dl.valid());
    auto fb = gravity::Framebuffer::create(160U, 180U);
    fb.clear({255, 255, 255, 255});
    GRAVITY_TEST_CHECK(fb.rasterize(dl.handle()) == GRAVITY_OK);

    size_t fb_len = 0U;
    const uint8_t* px = gravity_framebuffer_pixels(fb.handle(), &fb_len);
    GRAVITY_TEST_CHECK(px != nullptr);
    auto at = [&](uint32_t x, uint32_t y) {
        const size_t i = (static_cast<size_t>(y) * 160U + x) * 4U;
        return std::array<uint8_t, 4>{px[i], px[i + 1U], px[i + 2U], px[i + 3U]};
    };

    /* Radial center (20, 20) red-dominant */
    const auto rad_c = at(20U, 20U);
    GRAVITY_TEST_CHECK(rad_c[0] > 200U && rad_c[2] < 40U);
    /* Conic top vs top-left quadrant hue transition */
    const auto con_a = at(60U, 5U);
    const auto con_b = at(50U, 10U);
    GRAVITY_TEST_CHECK(con_a[1] > con_a[2] && con_b[2] > 100U);
    /* Rounded border box at (80..120, 0..40): top-left pixel (81, 1) outside circle curve -> stays white! */
    const auto brd_corner = at(80U, 0U);
    GRAVITY_TEST_CHECK(brd_corner[0] == 255U && brd_corner[1] == 255U && brd_corner[2] == 255U);
    const auto brd_edge = at(100U, 1U);
    GRAVITY_TEST_CHECK(brd_edge[0] == 0x11U && brd_edge[1] == 0x22U && brd_edge[2] == 0x33U);

    /* clip-path circle(15px at 50% 50%): corner (1, 41) clipped white, center (20, 60) #ff00ff */
    const auto cp_out = at(1U, 41U);
    const auto cp_in = at(20U, 60U);
    GRAVITY_TEST_CHECK(cp_out[0] == 255U && cp_out[1] == 255U && cp_out[2] == 255U);
    GRAVITY_TEST_CHECK(cp_in[0] == 255U && cp_in[1] == 0U && cp_in[2] == 255U);

    /* Inset shadow +8px left edge at x=43, y=60 -> green (#00aa00), center x=65, y=60 -> white */
    const auto ins_hit = at(43U, 60U);
    const auto ins_clr = at(65U, 60U);
    GRAVITY_TEST_CHECK(ins_hit[0] < 20U && ins_hit[1] >= 150U && ins_hit[2] < 20U);
    GRAVITY_TEST_CHECK(ins_clr[0] == 255U && ins_clr[1] == 255U && ins_clr[2] == 255U);

    /* mix-blend-mode: multiply (#ff0000 * #00ffff = #000000 black) at (100, 60) */
    const auto blend_px = at(100U, 60U);
    GRAVITY_TEST_CHECK(blend_px[0] == 0U && blend_px[1] == 0U && blend_px[2] == 0U);

    /* filter: grayscale(1) on pure green #00ff00 -> uniform RGB gray ~182 (luma 0.7152 * 255) */
    const auto gs_px = at(20U, 100U);
    GRAVITY_TEST_CHECK(std::abs(static_cast<int>(gs_px[0]) - static_cast<int>(gs_px[1])) <= 2 &&
                       std::abs(static_cast<int>(gs_px[1]) - static_cast<int>(gs_px[2])) <= 2 &&
                       gs_px[0] > 160U && gs_px[0] < 200U);

    /* Stack hoisting (#hoist_top z=20 escapes z=auto parent over z=5 #hoist_mid -> red at (10, 130)) */
    const auto hoist_px = at(10U, 130U);
    GRAVITY_TEST_CHECK(hoist_px[0] == 255U && hoist_px[1] == 0U && hoist_px[2] == 0U);
    const GravityNodeId hit_hoist = gravity_layout_hit_test(layout.handle(), 10.0F, 130.0F);
    GRAVITY_TEST_CHECK(hit_hoist == gravity::CssSelector::parse("#hoist_top").query_first(doc));

    /* Trapped context (#trap_inner z=99 inside z=1 parent CANNOT beat sibling #trap_win z=2 -> cyan at (60, 130)) */
    const auto trap_px = at(60U, 130U);
    GRAVITY_TEST_CHECK(trap_px[0] == 0U && trap_px[1] == 255U && trap_px[2] == 255U);
    const GravityNodeId hit_trap = gravity_layout_hit_test(layout.handle(), 60.0F, 130.0F);
    GRAVITY_TEST_CHECK(hit_trap == gravity::CssSelector::parse("#trap_win").query_first(doc));

    /* 3D perspective transform still renders non-white blue pixels in row 2 card */
    const auto p3d_px = at(100U, 100U);
    GRAVITY_TEST_CHECK(p3d_px[2] > 180U && p3d_px[0] < 60U);

    gravity_document_destroy(doc);
    return 0;
}

int test_wpt_layout_grid_flex_table_and_layer_backgrounds() {
    constexpr std::string_view kHtml =
        "<!doctype html><html><head><style>"
        "body { margin: 0; font-size: 16px; }"
        ".fl_blk::first-line { color: #008000; }"
        ".flet_blk::first-letter { color: #0000ff; }"
        ".grid_no_fl { display: grid; grid-template-columns: 100px; }"
        ".grid_no_fl::first-line { color: #ff0000; }"
        ".grid_svg { display: grid; grid-template-columns: 80px 80px; grid-template-rows: 80px; position: relative; width: 160px; height: 80px; }"
        ".svg_norm { background: #112233; }"
        ".svg_stretch { justify-self: stretch; align-self: stretch; background: #223344; }"
        ".oof_neg { position: absolute; grid-column: -5 / -6; grid-row: -5 / -6; width: 10px; height: 10px; left: 0; top: 0; }"
        ".col_wrap { display: flex; flex-direction: column; flex-wrap: wrap; max-height: 45px; width: 100px; }"
        ".cw_item { width: 30px; height: 20px; }"
        ".td_min_h { height: 20px; overflow: hidden; padding: 0; }"
        ".tbl_cap_bot { border: 10px solid #ffff00; overflow: hidden; width: 80px; height: 60px; caption-side: bottom; border-collapse: separate; }"
        ".tbl_col_bg { border-collapse: separate; border-spacing: 10px; width: 90px; }"
        ".col_bg { background: #00ff00; }"
        ".tbl_vis { border-collapse: collapse; }"
        ".vis_col { visibility: collapse; height: 30px; }"
        ".anon_wrap > .inner_rg { display: table-row-group; }"
        ".va_line { line-height: 60px; }"
        ".va_top { display: inline-block; vertical-align: top; width: 20px; height: 20px; }"
        ".va_tall { display: inline-block; width: 20px; height: 60px; }"
        "</style></head><body>"
        "<div id='fl_blk' class='fl_blk' style='width:60px'>Line1 Line2Wrap</div>"
        "<div id='flet_blk' class='flet_blk'>Hello</div>"
        "<div id='grid_no_fl' class='grid_no_fl'><div>G</div></div>"
        "<div class='grid_svg'>"
        "  <svg id='svg_norm' class='svg_norm'></svg>"
        "  <svg id='svg_str' class='svg_stretch'></svg>"
        "  <div id='oof_neg' class='oof_neg'></div>"
        "</div>"
        "<div class='col_wrap'><div id='cw1' class='cw_item'></div><div id='cw2' class='cw_item'></div><div id='cw3' class='cw_item'></div></div>"
        "<table style='border-collapse:collapse'><tr><td id='td_mh' class='td_min_h'><div style='height:55px;width:20px'></div></td></tr></table>"
        "<table id='tbl_cb' class='tbl_cap_bot'><caption id='cap_b' style='height:25px'>Cap</caption><tr><td>T</td></tr></table>"
        "<table id='tbl_cb2' class='tbl_col_bg'><colgroup><col id='col_g' class='col_bg' style='width:30px'><col style='width:30px'></colgroup>"
        "  <tr><td id='c_td0' style='height:30px;padding:0'></td><td style='height:30px;padding:0'></td></tr></table>"
        "<table class='tbl_vis'><tr><td id='rspan' rowspan='0' style='padding:0'><div style='height:80px;width:20px'></div></td><td style='height:25px;padding:0'>A</td></tr>"
        "  <tr class='vis_col'><td style='height:40px;padding:0'>B</td></tr></table>"
        "<div id='anon_host' class='anon_wrap'><div class='inner_rg'><div style='display:table-row'><div id='anon_td' style='display:table-cell;width:45px;height:15px'></div></div></div></div>"
        "<div id='va_box' class='va_line'><div id='va_t' class='va_top'></div><div id='va_b' class='va_tall'></div></div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK);
    auto styles = gravity::StyleTree::resolve_document(doc);
    GravityLayoutOptions lopts = gravity_layout_default_options();
    lopts.viewport_width_px = 400.0F;
    lopts.viewport_height_px = 600.0F;
    auto layout = gravity::LayoutTree::compute(doc, styles.handle(), &lopts);
    GRAVITY_TEST_CHECK(layout.valid());

    auto get_view = [&](const char* sel) -> GravityLayoutBoxView {
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        GravityLayoutBoxView v{};
        gravity_layout_get_box(layout.handle(), layout.box_for(n), &v);
        return v;
    };

    /* 1. ::first-line split clone + ::first-letter wrapper + skipped on grid container */
    const auto fl_blk = get_view("#fl_blk");
    GRAVITY_TEST_CHECK(fl_blk.first_child != GRAVITY_BOX_INVALID);
    GravityLayoutBoxView fl_first{};
    GRAVITY_TEST_CHECK(gravity_layout_get_box(layout.handle(), fl_blk.first_child, &fl_first));
    GRAVITY_TEST_CHECK(fl_first.style.color.g == 128U && fl_first.style.color.r == 0U);
    GRAVITY_TEST_CHECK(fl_first.next_sibling != GRAVITY_BOX_INVALID);
    const auto flet_blk = get_view("#flet_blk");
    GravityLayoutBoxView flet_first{};
    GRAVITY_TEST_CHECK(gravity_layout_get_box(layout.handle(), flet_blk.first_child, &flet_first));
    GRAVITY_TEST_CHECK(flet_first.style.color.b == 255U);
    const auto g_nfl = get_view("#grid_no_fl");
    GRAVITY_TEST_CHECK(g_nfl.first_child != GRAVITY_BOX_INVALID);

    /* 2. Grid replaced SVG normal=start vs stretch, plus out-of-range OOF lines -> auto padding edge */
    const auto svg_norm = get_view("#svg_norm");
    const auto svg_str = get_view("#svg_str");
    GRAVITY_TEST_CHECK(svg_norm.border_box.width > 80.0F || svg_norm.border_box.height > 80.0F);
    GRAVITY_TEST_CHECK(approx(svg_str.border_box.width, 80.0F));
    GRAVITY_TEST_CHECK(approx(svg_str.border_box.height, 80.0F));
    const auto oof_neg = get_view("#oof_neg");
    GRAVITY_TEST_CHECK(approx(oof_neg.border_box.x, 0.0F) && oof_neg.border_box.y > 0.0F);

    /* 3. Flexbox column-wrap bounded by max-height: cw3 wraps into second column */
    const auto cw1 = get_view("#cw1");
    const auto cw3 = get_view("#cw3");
    GRAVITY_TEST_CHECK(cw3.border_box.x >= cw1.border_box.x + 29.0F);
    GRAVITY_TEST_CHECK(approx(cw3.border_box.y, cw1.border_box.y));

    /* 4. Table cell height min-bound despite overflow:hidden, bottom caption outside grid clip, rowspan=0 + collapsed tr */
    const auto td_mh = get_view("#td_mh");
    GRAVITY_TEST_CHECK(td_mh.border_box.height >= 54.5F);
    const auto cap_b = get_view("#cap_b");
    const auto tbl_cb = get_view("#tbl_cb");
    GRAVITY_TEST_CHECK(cap_b.border_box.y >= tbl_cb.border_box.y + 59.0F);
    GRAVITY_TEST_CHECK(approx(cap_b.border_box.width, tbl_cb.border_box.width));
    /* CSS Tables L3: proportional rowspan height redistribution across row 0 (25px) and collapsed row 1 (40px):
     * 80 * 25 / (25 + 40) = 30.769px (not full 80px). */
    const auto rspan = get_view("#rspan");
    constexpr float kExpectedRspanPropH = 80.0F * 25.0F / (25.0F + 40.0F);
    GRAVITY_TEST_CHECK(std::fabs(rspan.border_box.height - kExpectedRspanPropH) <= 1.0F);

    /* 5. Anonymous table fixup around table-row-group, vertical-align:top, and <col> cell background paint */
    const auto anon_host = get_view("#anon_host");
    GravityLayoutBoxView anon_tbl{};
    GRAVITY_TEST_CHECK(gravity_layout_get_box(layout.handle(), anon_host.first_child, &anon_tbl));
    GRAVITY_TEST_CHECK(anon_tbl.kind == GRAVITY_BOX_TABLE);
    const auto anon_td = get_view("#anon_td");
    GRAVITY_TEST_CHECK(approx(anon_td.content_box.width, 45.0F));
    const auto va_t = get_view("#va_t");
    const auto va_b = get_view("#va_b");
    GRAVITY_TEST_CHECK(approx(va_t.border_box.y, va_b.border_box.y));

    auto dl = gravity::DisplayList::build(layout.handle());
    GRAVITY_TEST_CHECK(dl.valid());
    auto fb = gravity::Framebuffer::create(400U, 600U);
    fb.clear({255, 255, 255, 255});
    GRAVITY_TEST_CHECK(fb.rasterize(dl.handle()) == GRAVITY_OK);
    size_t fb_len = 0U;
    const uint8_t* px = gravity_framebuffer_pixels(fb.handle(), &fb_len);
    GRAVITY_TEST_CHECK(px != nullptr);
    const auto c_td0 = get_view("#c_td0");
    const uint32_t sx = static_cast<uint32_t>(c_td0.border_box.x + 5.0F);
    const uint32_t sy = static_cast<uint32_t>(c_td0.border_box.y + 5.0F);
    const size_t idx = (static_cast<size_t>(sy) * 400U + sx) * 4U;
    GRAVITY_TEST_CHECK(px[idx] == 0U && px[idx + 1U] == 255U && px[idx + 2U] == 0U);

    gravity_document_destroy(doc);
    return 0;
}

GravityTextMetrics wpt100_ahem_measure(const char* utf8,
                                       size_t len,
                                       float font_size_px,
                                       uint16_t /*font_weight*/,
                                       void* /*user_ctx*/) {
    size_t cps = 0U;
    for (size_t i = 0U; i < len; ++i) {
        if ((static_cast<uint8_t>(utf8[i]) & 0xC0U) != 0x80U) {
            ++cps;
        }
    }
    return GravityTextMetrics{static_cast<float>(cps) * font_size_px,
                              0.8F * font_size_px,
                              0.2F * font_size_px};
}

struct ReplayCoalesceSpy {
    int green_fill_count = 0;
    float max_green_fill_w = 0.0F;
    int first_green_fill_step = -1;
    int first_text_step = -1;
    int step = 0;
};

void spy_fill_rect(const GravityRect* rect,
                   const GravityCssCornerRadii* /*radii*/,
                   GravityCssColor color,
                   void* user_ctx) {
    auto* spy = static_cast<ReplayCoalesceSpy*>(user_ctx);
    if (color.r == 0U && color.g == 255U && color.b == 0U && color.a == 255U) {
        if (spy->first_green_fill_step < 0) {
            spy->first_green_fill_step = spy->step;
        }
        ++spy->green_fill_count;
        if (rect != nullptr && rect->width > spy->max_green_fill_w) {
            spy->max_green_fill_w = rect->width;
        }
    }
    ++spy->step;
}

void spy_draw_text(const GravityRect* /*baseline_rect*/,
                   const char* /*utf8*/,
                   size_t /*len*/,
                   float /*font_size_px*/,
                   uint16_t /*font_weight*/,
                   GravityCssColor /*color*/,
                   void* user_ctx) {
    auto* spy = static_cast<ReplayCoalesceSpy*>(user_ctx);
    if (spy->first_text_step < 0) {
        spy->first_text_step = spy->step;
    }
    ++spy->step;
}

int test_wpt_100_layout_bidi_paint_fixes() {
    const std::string layout_html =
        "<!doctype html><html><head><style>"
        "body { margin: 0; font-family: Ahem; font-size: 10px; line-height: 10px; }"
        "</style></head><body>"
        "<div id='ib_clamp_host' style='display:inline-block'>"
        "  <div id='ib_clamp' style='width:1px;min-width:calc(5em - 0%);height:10px'></div>"
        "</div>"
        "<div id='ib_pct_host' style='display:inline-block'>"
        "  <div id='ib_pct_min' style='width:10px;min-width:calc(50% - 2px);height:10px'></div>"
        "</div>"
        "<div id='ib_stack' style='display:inline-block'>"
        "  <div style='width:10px;height:10px'></div>"
        "  <div style='width:20px;height:10px'></div>"
        "</div>"
        "<div id='rel_indef_cb' style='width:100px'>"
        "  <div id='rel_indef_tgt' style='position:relative;top:calc(40px + 10% - 10%);height:20px'></div>"
        "</div>"
        "<div id='rel_def_cb' style='width:100px;height:100px'>"
        "  <div id='rel_def_tgt' style='position:relative;top:calc(20px + 10%);height:20px'></div>"
        "</div>"
        "<div id='bl_line' style='width:200px;font-size:10px;line-height:10px'>"
        "  <span id='bl_txt'>A</span>"
        "  <div id='bl_if' style='display:inline-flex;flex-direction:column;width:20px'>"
        "    <div style='height:15px'></div>"
        "  </div>"
        "</div>"
        "<div id='col_wrap_bl' style='display:flex;flex-direction:column;flex-wrap:wrap-reverse;align-items:baseline;width:100px;height:40px'>"
        "  <div id='bw1' style='width:20px;height:30px'></div>"
        "  <div id='bw2' style='width:30px;height:30px'></div>"
        "</div>"
        "<div id='fl_rr_right' style='display:flex;flex-direction:row-reverse;justify-content:right;width:100px'>"
        "  <div id='fr_r1' style='width:20px;height:10px'></div>"
        "  <div id='fr_r2' style='width:30px;height:10px'></div>"
        "</div>"
        "<div id='fl_rr_left' style='display:flex;flex-direction:row-reverse;justify-content:left;width:100px'>"
        "  <div id='fr_l1' style='width:20px;height:10px'></div>"
        "</div>"
        "<table style='border-collapse:collapse'><tr>"
        "  <td id='td_clamp' style='max-width:0;width:50px;height:10px;padding:0'></td>"
        "</tr></table>"
        "<div id='rtl_cb' dir='rtl' style='position:relative;width:200px;font-size:10px;line-height:10px'>"
        "  <span id='ltr_a'>AA</span><span id='ltr_b'>BB</span>"
        "</div>"
        "<div id='rtl_heb_cb' dir='rtl' style='position:relative;width:200px;font-size:10px;line-height:10px'>"
        "  <span id='heb_a'>&#x05D0;</span><span id='heb_b'>&#x05D1;</span>"
        "</div>"
        "<div id='rtl_br_cb' dir='rtl' style='position:relative;width:200px;font-size:10px;line-height:10px'>"
        "  <span>&#x05D0;</span><br><span id='rtl_br_abs' style='position:absolute;width:10px;height:10px'></span>"
        "</div>"
        "</body></html>";

    GravityDocument* ldoc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(layout_html.data(), layout_html.size(), nullptr, &ldoc) == GRAVITY_OK);
    auto lstyles = gravity::StyleTree::resolve_document(ldoc);
    GravityLayoutOptions lopts = gravity_layout_default_options();
    lopts.viewport_width_px = 400.0F;
    lopts.viewport_height_px = 600.0F;
    lopts.text_port.measure_text = wpt100_ahem_measure;
    lopts.text_port.user_ctx = nullptr;
    auto layout = gravity::LayoutTree::compute(ldoc, lstyles.handle(), &lopts);
    GRAVITY_TEST_CHECK(layout.valid());

    auto get_box = [&](const char* sel) -> GravityLayoutBoxView {
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(ldoc);
        GravityLayoutBoxView v{};
        if (n != GRAVITY_NODE_INVALID) {
            (void)gravity_layout_get_box(layout.handle(), layout.box_for(n), &v);
        }
        return v;
    };

    /* Intrinsic min-width with non-pct calc clamps to 50px; pct calc leaves 10px intact */
    GRAVITY_TEST_CHECK(approx(get_box("#ib_clamp_host").border_box.width, 50.0F));
    GRAVITY_TEST_CHECK(approx(get_box("#ib_pct_host").border_box.width, 10.0F));
    /* Stacked block children inside inline-block take max(10, 20) == 20px, not sum 30px */
    GRAVITY_TEST_CHECK(approx(get_box("#ib_stack").border_box.width, 20.0F));

    /* Relative percentage/calc top resolves to 0 in indefinite-height CB, and resolves normally in definite CB */
    const auto rel_indef_cb = get_box("#rel_indef_cb");
    const auto rel_indef_tgt = get_box("#rel_indef_tgt");
    GRAVITY_TEST_CHECK(approx(rel_indef_tgt.border_box.y, rel_indef_cb.content_box.y));
    const auto rel_def_cb = get_box("#rel_def_cb");
    const auto rel_def_tgt = get_box("#rel_def_tgt");
    GRAVITY_TEST_CHECK(approx(rel_def_tgt.border_box.y - rel_def_cb.content_box.y, 30.0F));

    /* inline-flex baseline alignment: empty column inline-flex (15px baseline) pushes down A (8px ascent) to y+7 */
    const auto bl_txt = get_box("#bl_txt");
    const auto bl_if = get_box("#bl_if");
    GRAVITY_TEST_CHECK(approx(bl_txt.border_box.y - bl_if.border_box.y, 7.0F));

    /* flex-direction: column; flex-wrap: wrap-reverse; align-items: baseline cross separation */
    const auto bw1 = get_box("#bw1");
    const auto bw2 = get_box("#bw2");
    GRAVITY_TEST_CHECK(bw1.border_box.x >= 79.0F && bw2.border_box.x < bw1.border_box.x - 1.0F);

    /* flex-direction: row-reverse with physical justify-content: right vs left */
    const auto fr_r1 = get_box("#fr_r1");
    const auto fr_r2 = get_box("#fr_r2");
    GRAVITY_TEST_CHECK(approx(fr_r1.border_box.x, 80.0F) && approx(fr_r2.border_box.x, 50.0F));
    GRAVITY_TEST_CHECK(approx(get_box("#fr_l1").border_box.x, 0.0F));

    /* Table-cell max-width: 0 clamps cell border_box width */
    GRAVITY_TEST_CHECK(approx(get_box("#td_clamp").border_box.width, 0.0F));

    /* UAX #9 inside dir=rtl: strong-LTR spans stay LTR flush right; Hebrew spans reverse RTL */
    const auto ltr_a = get_box("#ltr_a");
    const auto ltr_b = get_box("#ltr_b");
    GRAVITY_TEST_CHECK(ltr_a.border_box.x < ltr_b.border_box.x && ltr_a.border_box.x >= 159.0F);
    const auto heb_a = get_box("#heb_a");
    const auto heb_b = get_box("#heb_b");
    GRAVITY_TEST_CHECK(heb_a.border_box.x > heb_b.border_box.x);
    /* Logical <br> before OOF marker advances static Y on next line */
    const auto rtl_br_cb = get_box("#rtl_br_cb");
    const auto rtl_br_abs = get_box("#rtl_br_abs");
    GRAVITY_TEST_CHECK(rtl_br_abs.border_box.y >= rtl_br_cb.content_box.y + 9.0F);

    gravity_document_destroy(ldoc);

    /* Paint verification: ::first-line coalesced FILL_RECT, U+00A0 NBSP, affine calc gradient */
    const std::string paint_html =
        "<!doctype html><html><head><style>"
        "body { margin: 0; font-family: Ahem; font-size: 10px; line-height: 10px; }"
        ".fl_bg::first-line { background: #00ff00; color: #000000; }"
        "</style></head><body>"
        "<div id='fl_bg_box' class='fl_bg' style='width:200px'><span>AA</span><span>BB</span></div>"
        "<div id='nbsp_box' style='width:40px;height:20px;font-size:16px;color:#ff0000'>&#160;&#160;</div>"
        "<div id='grad_box' style='width:100px;height:20px;background:linear-gradient(to right, #ff0000 calc(100% - 20px), #0000ff calc(100% - 20px))'></div>"
        "</body></html>";

    GravityDocument* pdoc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(paint_html.data(), paint_html.size(), nullptr, &pdoc) == GRAVITY_OK);
    auto pstyles = gravity::StyleTree::resolve_document(pdoc);
    GravityLayoutOptions popts = gravity_layout_default_options();
    popts.viewport_width_px = 200.0F;
    popts.viewport_height_px = 100.0F;
    popts.text_port.measure_text = wpt100_ahem_measure;
    auto playout = gravity::LayoutTree::compute(pdoc, pstyles.handle(), &popts);
    auto pdl = gravity::DisplayList::build(playout.handle());
    GRAVITY_TEST_CHECK(pdl.valid());

    ReplayCoalesceSpy spy{};
    GravityRenderPort rport{};
    rport.fill_rect = spy_fill_rect;
    rport.draw_text = spy_draw_text;
    rport.user_ctx = &spy;
    gravity_display_list_replay(pdl.handle(), &rport);
    GRAVITY_TEST_CHECK(spy.green_fill_count == 1);
    GRAVITY_TEST_CHECK(spy.max_green_fill_w >= 39.5F);
    GRAVITY_TEST_CHECK(spy.first_green_fill_step >= 0 && spy.first_text_step > spy.first_green_fill_step);

    auto fb = gravity::Framebuffer::create(200U, 100U);
    fb.clear({255U, 255U, 255U, 255U});
    GRAVITY_TEST_CHECK(fb.rasterize(pdl.handle()) == GRAVITY_OK);
    const auto ppx = fb.pixels();

    auto get_pbox = [&](const char* sel) -> GravityLayoutBoxView {
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(pdoc);
        GravityLayoutBoxView v{};
        gravity_layout_get_box(playout.handle(), playout.box_for(n), &v);
        return v;
    };

    /* U+00A0 NBSP draws zero ink pixels: background remains white */
    const auto nbsp_v = get_pbox("#nbsp_box");
    const uint32_t nb_y0 = static_cast<uint32_t>(nbsp_v.border_box.y);
    const uint32_t nb_y1 = nb_y0 + 18U;
    for (uint32_t py = nb_y0; py < nb_y1; ++py) {
        for (uint32_t px_i = 0U; px_i < 35U; ++px_i) {
            const size_t idx = (static_cast<size_t>(py) * 200U + px_i) * 4U;
            GRAVITY_TEST_CHECK(ppx[idx] == 255U && ppx[idx + 1U] == 255U && ppx[idx + 2U] == 255U);
        }
    }

    /* Affine calc gradient stop (100% - 20px = 80px on 100px width) */
    const auto grad_v = get_pbox("#grad_box");
    const uint32_t gy = static_cast<uint32_t>(grad_v.border_box.y + 10.0F);
    const size_t gl_idx = (static_cast<size_t>(gy) * 200U + 50U) * 4U;
    const size_t gr_idx = (static_cast<size_t>(gy) * 200U + 90U) * 4U;
    GRAVITY_TEST_CHECK(ppx[gl_idx] == 255U && ppx[gl_idx + 1U] == 0U && ppx[gl_idx + 2U] == 0U);
    GRAVITY_TEST_CHECK(ppx[gr_idx] == 0U && ppx[gr_idx + 1U] == 0U && ppx[gr_idx + 2U] == 255U);

    gravity_document_destroy(pdoc);
    return 0;
}

int test_phase21a_calc_layout_fixes() {
    const std::string html =
        "<!doctype html><html><head><meta charset='utf-8'><style>"
        "body { margin: 0; font-family: Ahem; font-size: 10px; line-height: 10px; }"
        "#fl_flag::first-letter { font-size: 20px; }"
        "</style></head><body>"
        "<p id='fl_flag'>&#x1F1EC;&#x1F1E7; UK</p>"
        "<div id='ti_host' style='float:left;clear:left'><div style='display:inline-block;width:10px'></div></div>"
        "<div id='ti_calc' style='float:left;clear:left;text-indent:calc(5em - 0%)'><div style='display:inline-block;width:10px'></div></div>"
        "<div id='ti_neg' style='float:left;clear:left;text-indent:calc(50% - 3px)'><div style='display:inline-block;width:10px'></div></div>"
        "<div id='intr_w' style='float:left;clear:left'><div style='width:calc(5em - 0%)'><div style='width:200px;height:5px'></div></div></div>"
        "<div id='intr_max' style='float:left;clear:left'><div style='width:400px;max-width:calc(5em - 0%)'><div style='width:200px;height:5px'></div></div></div>"
        "<div style='width:10px'><div id='indef_maxh' style='max-height:calc(40px + 10% - 20% / 2)'><div style='height:300px'></div></div></div>"
        "<div style='width:10px'><div id='indef_minh' style='min-height:calc(25px + 50%)'><div style='height:10px'></div></div></div>"
        "<table id='tbl_fix' style='table-layout:fixed;width:500px;border-spacing:0'>"
        "  <tr><td id='tf_x' style='width:calc(50% + 1px);padding:0'>x</td><td id='tf_y' style='width:100px;padding:0'>y</td></tr>"
        "</table>"
        "<p style='width:400px'><span id='if_parent' style='display:inline-flex'>"
        "  <span id='if_child' style='display:inline-flex;font-family:Ahem;min-width:0;max-width:calc(100% - 16px);box-sizing:border-box;padding:0 4px'>iiiiiiiiiiiii</span>"
        "  <span style='display:inline-flex;width:16px;box-sizing:border-box;padding:0 4px'></span>"
        "</span></p>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    auto styles = gravity::StyleTree::resolve_document(doc);
    GravityLayoutOptions opts = gravity_layout_default_options();
    opts.viewport_width_px = 600.0F;
    opts.viewport_height_px = 600.0F;
    opts.text_port.measure_text = wpt100_ahem_measure;
    auto layout = gravity::LayoutTree::compute(doc, styles.handle(), &opts);
    GRAVITY_TEST_CHECK(layout.valid());

    auto get_box = [&](const char* sel) -> GravityLayoutBoxView {
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        GravityLayoutBoxView v{};
        if (n != GRAVITY_NODE_INVALID) {
            (void)gravity_layout_get_box(layout.handle(), layout.box_for(n), &v);
        }
        return v;
    };

    /* Flag pair ::first-letter wraps full 8-byte UTF-8 cluster (2 regional indicators) */
    const auto fl = get_box("#fl_flag");
    GravityLayoutBoxView fl_first{};
    GRAVITY_TEST_CHECK(gravity_layout_get_box(layout.handle(), fl.first_child, &fl_first));
    GRAVITY_TEST_CHECK(approx(fl_first.style.font_size_px, 20.0F));
    GRAVITY_TEST_CHECK(fl_first.border_box.width >= 39.5F);

    /* Intrinsic text-indent + width/max-width calc(5em - 0%) + indefinite max-height vs min-height */
    GRAVITY_TEST_CHECK(approx(get_box("#ti_calc").border_box.width, 60.0F));
    GRAVITY_TEST_CHECK(approx(get_box("#ti_neg").border_box.width, 7.0F));
    GRAVITY_TEST_CHECK(approx(get_box("#intr_w").border_box.width, 200.0F));
    GRAVITY_TEST_CHECK(approx(get_box("#intr_max").border_box.width, 400.0F));
    GRAVITY_TEST_CHECK(approx(get_box("#indef_maxh").border_box.height, 300.0F));
    GRAVITY_TEST_CHECK(approx(get_box("#indef_minh").border_box.height, 25.0F));

    /* Fixed table mixed calc(% + px) falls back to auto (500 - 100 = 400px) */
    GRAVITY_TEST_CHECK(approx(get_box("#tf_x").border_box.width, 400.0F));

    /* inline-flex max-width: calc(100% - 16px) resolves % against flex container content_width */
    const auto if_child = get_box("#if_child");
    GRAVITY_TEST_CHECK(approx(if_child.content_box.width, 130.0F));
    GRAVITY_TEST_CHECK(approx(if_child.border_box.width, 138.0F));

    gravity_document_destroy(doc);
    return 0;
}

int test_phase21b_grid_and_table_fixes() {
    /* 1. Grid BFC isolation, negative indices + abspos, overflow clip min-size auto,
     * indefinite % row shrinkwrap, aspect-ratio definite grid height, fit-content, unitless lh */
    const std::string grid_html =
        "<!doctype html><html><body style='margin:0;font-size:10px;line-height:2'>"
        "<div id='g_bfc' style='display:grid;background:#eee'>"
        "  <div id='g_bfc_ch' style='margin:12px 0;height:20px'></div>"
        "</div>"
        "<div id='g_neg' style='display:grid;position:relative;width:400px;height:80px;padding:10px'>"
        "  <div id='gn_abs' style='position:absolute;width:100%;height:100%;grid-column:-3 / span 6;grid-row:1/2'></div>"
        "  <div id='gn_item' style='grid-column:-5 / span 8'></div>"
        "</div>"
        "<div id='g_ov' style='display:grid;width:50px;height:50px'>"
        "  <div id='gov_hid' style='overflow:hidden;font-size:100px;line-height:1'>X</div>"
        "</div>"
        "<div id='g_pct' style='display:grid;grid-template-rows:auto 20% auto;grid-auto-flow:column;height:auto;font:20px/1 Ahem'>"
        "  <div id='gp_a'>X</div>"
        "  <div id='gp_b' style='grid-row:3'>X</div>"
        "  <div id='gp_c' style='grid-row:2'>X<br>X<br>X</div>"
        "</div>"
        "<div id='g_ar' style='display:grid;width:100px;aspect-ratio:2/1;grid-template-rows:50%'>"
        "  <div id='gar_item'></div>"
        "</div>"
        "<div id='fit_row' style='display:flex;width:fit-content'>"
        "  <div style='width:25px;height:10px'></div><div style='width:15px;height:10px'></div>"
        "</div>"
        "<div id='lh_child' style='font-size:20px'>A</div>"
        "</body></html>";
    GravityDocument* doc1 = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(grid_html.data(), grid_html.size(), nullptr, &doc1) == GRAVITY_OK);
    auto st1 = gravity::StyleTree::resolve_document(doc1);
    GravityLayoutOptions opts = gravity_layout_default_options();
    opts.viewport_width_px = 600.0F;
    opts.viewport_height_px = 600.0F;
    opts.text_port.measure_text = wpt100_ahem_measure;
    auto l1 = gravity::LayoutTree::compute(doc1, st1.handle(), &opts);
    GRAVITY_TEST_CHECK(l1.valid());
    auto box1 = [&](const char* sel) -> GravityLayoutBoxView {
        GravityLayoutBoxView v{};
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc1);
        if (n != GRAVITY_NODE_INVALID) (void)gravity_layout_get_box(l1.handle(), l1.box_for(n), &v);
        return v;
    };
    GRAVITY_TEST_CHECK(approx(box1("#g_bfc").border_box.height, 44.0F));
    GRAVITY_TEST_CHECK(approx(box1("#g_bfc_ch").border_box.y, 12.0F));
    GRAVITY_TEST_CHECK(approx(box1("#gn_item").border_box.width, 400.0F));
    GRAVITY_TEST_CHECK(approx(box1("#gn_abs").border_box.width, 300.0F));
    GRAVITY_TEST_CHECK(approx(box1("#gn_abs").border_box.x, 110.0F));
    GRAVITY_TEST_CHECK(approx(box1("#gov_hid").border_box.height, 50.0F));
    GRAVITY_TEST_CHECK(approx(box1("#g_pct").border_box.height, 100.0F));
    GRAVITY_TEST_CHECK(approx(box1("#gp_a").border_box.height, 40.0F));
    GRAVITY_TEST_CHECK(approx(box1("#gp_b").border_box.height, 40.0F));
    GRAVITY_TEST_CHECK(approx(box1("#g_ar").border_box.height, 50.0F));
    GRAVITY_TEST_CHECK(approx(box1("#gar_item").border_box.height, 25.0F));
    GRAVITY_TEST_CHECK(approx(box1("#fit_row").border_box.width, 40.0F));
    GRAVITY_TEST_CHECK(approx(box1("#lh_child").style.line_height_px, 40.0F));
    gravity_document_destroy(doc1);

    /* 2. Table subpixel collapsed border floor, lattice shift, <col visibility:collapse> clip,
     * table max-width floor, and <html display:table> single centered margin */
    const std::string tbl_html =
        "<!doctype html><html><body style='margin:8px'>"
        "<table id='sub_t' style='border-collapse:collapse;border:5.95px solid red'>"
        "  <tr><td style='width:50px;height:50px;padding:0;border:5px solid green'></td></tr>"
        "</table>"
        "<table id='col_t'>"
        "  <col style='width:60px'><col style='visibility:collapse'><col style='width:120px'>"
        "  <tr><td>a</td><td>collapsed</td><td>b</td></tr>"
        "  <tr><td id='span_col' colspan='3'>superlongcontentclipped</td></tr>"
        "</table>"
        "<table id='max_t' style='max-width:40px;border-spacing:0'>"
        "  <tr><td style='padding:0'><div style='width:90px;height:10px'></div></td></tr>"
        "</table>"
        "</body></html>";
    GravityDocument* doc2 = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(tbl_html.data(), tbl_html.size(), nullptr, &doc2) == GRAVITY_OK);
    auto st2 = gravity::StyleTree::resolve_document(doc2);
    auto l2 = gravity::LayoutTree::compute(doc2, st2.handle(), &opts);
    GRAVITY_TEST_CHECK(l2.valid());
    auto box2_id = [&](const char* sel) -> GravityBoxId {
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc2);
        return n != GRAVITY_NODE_INVALID ? l2.box_for(n) : GRAVITY_BOX_INVALID;
    };
    GravityLayoutBoxView sub_v{};
    GRAVITY_TEST_CHECK(gravity_layout_get_box(l2.handle(), box2_id("#sub_t"), &sub_v));
    GRAVITY_TEST_CHECK(approx(sub_v.border.left, 2.5F));
    GRAVITY_TEST_CHECK(approx(sub_v.content_box.width, 55.0F));
    GRAVITY_TEST_CHECK(approx(sub_v.border_box.width, 60.0F));
    GRAVITY_TEST_CHECK(gravity_layout_collapsed_border_count(l2.handle()) >= 4U);
    GravityCollapsedBorderSeg seg0{};
    GRAVITY_TEST_CHECK(gravity_layout_collapsed_border_at(l2.handle(), 0U, &seg0));
    GRAVITY_TEST_CHECK(seg0.color.g == 128U && seg0.color.r == 0U);
    GRAVITY_TEST_CHECK(approx(seg0.rect.height, 5.0F) || approx(seg0.rect.width, 5.0F));
    const GravityBoxId span_box = box2_id("#span_col");
    GRAVITY_TEST_CHECK(gravity_layout_box_has_synthetic_clip(l2.handle(), span_box));
    GravityLayoutBoxView max_v{};
    GRAVITY_TEST_CHECK(gravity_layout_get_box(l2.handle(), box2_id("#max_t"), &max_v));
    GRAVITY_TEST_CHECK(max_v.border_box.width >= 90.0F);
    gravity_document_destroy(doc2);

    const std::string html_tbl =
        "<!doctype html><html id='root' style='display:table;border:10px solid green;margin:auto;padding:0'>"
        "<body style='margin:0;padding:0'>"
        "<div style='width:200px;height:40px;display:inline-block'></div>"
        "</body></html>";
    GravityDocument* doc3 = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html_tbl.data(), html_tbl.size(), nullptr, &doc3) == GRAVITY_OK);
    auto st3 = gravity::StyleTree::resolve_document(doc3);
    auto l3 = gravity::LayoutTree::compute(doc3, st3.handle(), &opts);
    GRAVITY_TEST_CHECK(l3.valid());
    GravityLayoutBoxView root_v{};
    GRAVITY_TEST_CHECK(gravity_layout_get_box(l3.handle(), gravity_layout_root_box(l3.handle()), &root_v));
    GRAVITY_TEST_CHECK(approx(root_v.border_box.width, 220.0F));
    GRAVITY_TEST_CHECK(approx(root_v.border_box.x, 190.0F));
    gravity_document_destroy(doc3);
    return 0;
}

int test_phase21c_flexbox_and_grid_100_fixes() {
    const std::string html =
        "<!doctype html><html><body style='margin:0'>"
        /* 1. flex: 0 0 / flex: 0 1 shorthand -> basis=0px */
        "<div style='display:flex;width:120px'>"
        "  <div id='f00' style='flex:0 0;height:20px'>wide</div>"
        "  <div id='f01' style='flex:0 1;overflow:hidden;height:20px'>wide</div>"
        "</div>"
        /* 2. overflow: clip acts as non-scrolling -> automatic min-width:auto preserves min-content */
        "<div style='display:flex;width:20px;font:10px/1 Ahem'>"
        "  <div id='ov_clip' style='overflow:clip;height:10px'>XXXX</div>"
        "</div>"
        /* 3. min-width: min-content wins over smaller max-width on flex item */
        "<div style='display:flex;width:200px'>"
        "  <div id='min_wins' style='min-width:min-content;max-width:50px;height:20px'>"
        "    <div style='width:100px;height:10px'></div>"
        "  </div>"
        "</div>"
        /* 4. Non-replaced aspect-ratio with definite height under fit-content / inline-flex min-content */
        "<div id='ar_fit' style='height:20px;aspect-ratio:1/1;width:fit-content;font:10px/1 Ahem'>X X X</div>"
        "<div style='display:inline-flex'><div id='ar_if' style='height:20px;aspect-ratio:1/1;font:10px/1 Ahem'>XXX X</div></div>"
        /* 5. Grid spanning intrinsic maximums + fit-content(100px) + stretch auto tracks */
        "<div style='display:grid;width:100px;grid-template:20px / minmax(0px,min-content) 5% minmax(0px,max-content);font:10px/1 Ahem'>"
        "  <div style='grid-column:1 / -1;min-width:15px'>XXXX XXXX</div>"
        "  <div id='gm_c1' style='grid-column:1 / 2'></div>"
        "  <div id='gm_c3' style='grid-column:3 / 4'></div>"
        "</div>"
        "<div style='display:grid;width:100px;grid-template:20px / fit-content(100px) 5px minmax(0px,auto);font:10px/1 Ahem'>"
        "  <div style='grid-column:1 / -1;min-width:15px'>XXXX XXXX</div>"
        "  <div id='gf_c1' style='grid-column:1 / 2'></div>"
        "  <div id='gf_c3' style='grid-column:3 / 4'></div>"
        "</div>"
        /* 6. Indefinite fr and percentage row inner grids */
        "<div id='g_indef_fr' style='display:grid;width:100px;grid:3fr 1fr / 1fr;font:10px/1 Ahem'><div>X<br>X</div></div>"
        "<div id='g_indef_pct' style='display:grid;width:100px;grid:50% / 1fr;font:10px/1 Ahem'>"
        "  <div id='g_indef_pct_ch' style='height:75%'>X<br>X</div>"
        "</div>"
        /* 7. Self-collapsing block containing clearing float preserves earlier float clearance */
        "<div id='clr_host' style='overflow:hidden;width:120px'>"
        "  <div style='float:left;width:60px;height:20px;margin:20px 0'></div>"
        "  <div><div id='clr_tgt' style='float:left;clear:both;width:60px;height:10px;margin:8px 0'></div></div>"
        "</div>"
        /* 8. CSS fill inheritance */
        "<div style='fill:#123456'><span id='svg_inh'></span></div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    auto st = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(st.valid());
    GravityLayoutOptions opts = gravity_layout_default_options();
    opts.viewport_width_px = 600.0F;
    opts.viewport_height_px = 600.0F;
    opts.text_port.measure_text = wpt100_ahem_measure;
    auto l = gravity::LayoutTree::compute(doc, st.handle(), &opts);
    GRAVITY_TEST_CHECK(l.valid());
    auto box = [&](const char* sel) -> GravityLayoutBoxView {
        GravityLayoutBoxView v{};
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        if (n != GRAVITY_NODE_INVALID) (void)gravity_layout_get_box(l.handle(), l.box_for(n), &v);
        return v;
    };

    /* 1. flex: 0 0 -> non-shrinking min_content, flex: 0 1 -> basis=0 with overflow:hidden -> 0px */
    GRAVITY_TEST_CHECK(box("#f00").border_box.width >= 4.0F);
    GRAVITY_TEST_CHECK(approx(box("#f01").border_box.width, 0.0F));
    /* 2. overflow: clip preserves automatic min-width */
    GRAVITY_TEST_CHECK(approx(box("#ov_clip").border_box.width, 40.0F));
    /* 3. min-width: min-content beats smaller max-width */
    GRAVITY_TEST_CHECK(approx(box("#min_wins").border_box.width, 100.0F));
    /* 4. Non-replaced aspect-ratio fit-content uses ratio width, inline-flex floors by min-content */
    GRAVITY_TEST_CHECK(approx(box("#ar_fit").border_box.width, 20.0F));
    GRAVITY_TEST_CHECK(approx(box("#ar_if").border_box.width, 30.0F));
    /* 5. Grid intrinsic spanning tracks + fit-content + stretch auto */
    GRAVITY_TEST_CHECK(approx(box("#gm_c1").border_box.width, 17.5F));
    GRAVITY_TEST_CHECK(approx(box("#gm_c3").border_box.width, 67.5F));
    GRAVITY_TEST_CHECK(approx(box("#gf_c1").border_box.width, 47.5F));
    GRAVITY_TEST_CHECK(approx(box("#gf_c3").border_box.width, 47.5F));
    /* 6. Indefinite fr & % inner grids */
    GRAVITY_TEST_CHECK(approx(box("#g_indef_fr").border_box.height, 26.67F));
    GRAVITY_TEST_CHECK(approx(box("#g_indef_pct").border_box.height, 20.0F));
    GRAVITY_TEST_CHECK(approx(box("#g_indef_pct_ch").border_box.height, 7.5F));
    /* 7. Clearing float stops at margin-bottom of earlier float (60) + own margin-top (8) = 68 below #clr_host.y */
    const GravityLayoutBoxView host_v = box("#clr_host");
    const GravityLayoutBoxView tgt_v = box("#clr_tgt");
    GRAVITY_TEST_CHECK(approx(tgt_v.border_box.y - host_v.border_box.y, 68.0F));
    /* 8. CSS fill inheritance */
    const GravityNodeId inh_nid = gravity::CssSelector::parse("#svg_inh").query_first(doc);
    const GravityComputedStyleExt* inh_ext = gravity_css_style_ext_for_node(st.handle(), inh_nid);
    GRAVITY_TEST_CHECK(inh_ext != nullptr && inh_ext->has_svg_fill &&
                       inh_ext->svg_fill.r == 0x12U && inh_ext->svg_fill.g == 0x34U &&
                       inh_ext->svg_fill.b == 0x56U);

    gravity_document_destroy(doc);
    return 0;
}

int test_phase22_flex_writing_mode_balance_and_safe_oof() {
    const std::string html =
        "<!doctype html><html><body style='margin:0'>"
        /* 1. flex-wrap: balance splits 4x30px items inside 100px row evenly as 2+2 */
        "<div style='display:flex;flex-wrap:balance;width:100px'>"
        "  <div id='bal1' style='width:30px;height:20px'></div>"
        "  <div id='bal2' style='width:30px;height:20px'></div>"
        "  <div id='bal3' style='width:30px;height:20px'></div>"
        "  <div id='bal4' style='width:30px;height:20px'></div>"
        "</div>"
        /* 2. -webkit-box vertical reverse + pack:end + align:center */
        "<div id='wk_host' style='display:-webkit-box;-webkit-box-orient:vertical;-webkit-box-direction:reverse;"
        "                         -webkit-box-pack:end;-webkit-box-align:center;width:100px;height:100px'>"
        "  <div id='wk1' style='width:40px;height:20px'></div>"
        "  <div id='wk2' style='width:40px;height:20px'></div>"
        "</div>"
        /* 3. Vertical-rl flex column orders children top-to-bottom */
        "<div style='display:flex;writing-mode:vertical-rl;flex-direction:row;width:100px;height:100px'>"
        "  <div id='vm1' style='width:20px;height:30px'></div>"
        "  <div id='vm2' style='width:20px;height:30px'></div>"
        "</div>"
        /* 4. Vertical-rl block float placement (float:left top, float:right bottom) */
        "<div id='vflt_host' style='writing-mode:vertical-rl;width:100px;height:100px'>"
        "  <div id='vflt_l' style='float:left;width:20px;height:30px'></div>"
        "  <div id='vflt_r' style='float:right;width:20px;height:30px'></div>"
        "</div>"
        /* 5. Grid outer-CB safe alignment clamps overflowing abspos item to CB origin */
        "<div id='gs_outer' style='width:60px;height:60px;position:relative'>"
        "  <div style='display:grid;position:static;width:40px;height:40px'>"
        "    <div id='gs_oof' style='position:absolute;width:100px;height:20px;justify-self:safe center;align-self:safe center'></div>"
        "  </div>"
        "</div>"
        /* 6. Nested %-basis flex item inside column flex preserves non-zero percentage resolution */
        "<div style='display:flex;width:120px;height:80px'>"
        "  <div style='display:flex;flex-direction:column;width:60px'>"
        "    <div id='nest_pct' style='flex:0 0 50%'></div>"
        "  </div>"
        "</div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    auto st = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(st.valid());
    GravityLayoutOptions opts = gravity_layout_default_options();
    opts.viewport_width_px = 600.0F;
    opts.viewport_height_px = 600.0F;
    opts.text_port.measure_text = wpt100_ahem_measure;
    auto l = gravity::LayoutTree::compute(doc, st.handle(), &opts);
    GRAVITY_TEST_CHECK(l.valid());
    auto box = [&](const char* sel) -> GravityLayoutBoxView {
        GravityLayoutBoxView v{};
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        if (n != GRAVITY_NODE_INVALID) (void)gravity_layout_get_box(l.handle(), l.box_for(n), &v);
        return v;
    };

    /* 1. Balanced 2+2 flex lines place item #3 on row 2 */
    const auto b1 = box("#bal1");
    const auto b3 = box("#bal3");
    GRAVITY_TEST_CHECK(approx(b3.border_box.x - b1.border_box.x, 0.0F));
    GRAVITY_TEST_CHECK(approx(b3.border_box.y - b1.border_box.y, 20.0F));

    /* 2. -webkit-box vertical reverse + end pack + center cross align */
    const auto wk_h = box("#wk_host");
    const auto wk1 = box("#wk1");
    const auto wk2 = box("#wk2");
    GRAVITY_TEST_CHECK(approx(wk2.border_box.y - wk_h.border_box.y, 0.0F));
    GRAVITY_TEST_CHECK(approx(wk1.border_box.y - wk_h.border_box.y, 20.0F));
    GRAVITY_TEST_CHECK(approx(wk1.border_box.x - wk_h.border_box.x, 30.0F));

    /* 3. Vertical-rl flex-direction: row flows downward along vertical axis */
    const auto vm1 = box("#vm1");
    const auto vm2 = box("#vm2");
    GRAVITY_TEST_CHECK(approx(vm2.border_box.y - vm1.border_box.y, 30.0F));

    /* 4. Vertical block floats anchor to top (left) and bottom (right) */
    const auto vf_h = box("#vflt_host");
    const auto vf_l = box("#vflt_l");
    const auto vf_r = box("#vflt_r");
    GRAVITY_TEST_CHECK(approx(vf_l.border_box.y - vf_h.border_box.y, 0.0F));
    GRAVITY_TEST_CHECK(approx(vf_r.border_box.y - vf_h.border_box.y, 70.0F));

    /* 5. Grid outer-CB safe alignment prevents overflowing left/top past outer CB */
    const auto gs_o = box("#gs_outer");
    const auto gs_c = box("#gs_oof");
    GRAVITY_TEST_CHECK(approx(gs_c.border_box.x, gs_o.border_box.x));
    GRAVITY_TEST_CHECK(approx(gs_c.border_box.y - gs_o.border_box.y, 10.0F));

    /* 6. Nested % flex-basis resolves against stretched 80px parent height */
    GRAVITY_TEST_CHECK(approx(box("#nest_pct").border_box.height, 40.0F));

    gravity_document_destroy(doc);
    return 0;
}

int test_phase22b6_container_backdrop_and_subgrid() {
    const std::string html =
        "<!doctype html><html><head><meta charset='utf-8'><style>"
        "body { margin: 0; }"
        "#cq { width: 320px; container-type: inline-size; }"
        "#cq_ch { width: 40px; height: 20px; }"
        "@container (min-width: 280px) { #cq_ch { width: 160px; } }"
        "#bg { position: relative; width: 40px; height: 40px; background: rgb(255,0,0); }"
        "#glass { position: absolute; left: 0; top: 0; width: 40px; height: 40px; "
        "         backdrop-filter: blur(4px); }"
        "</style></head><body>"
        "<div id='cq'><div id='cq_ch'></div></div>"
        "<div id='bg'><div id='glass'></div></div>"
        "</body></html>";

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = 400U;
    cfg.viewport_height = 200U;
    GravityPage* page = gravity_page_create(&cfg);
    GRAVITY_TEST_CHECK(page != nullptr);
    GRAVITY_TEST_CHECK(gravity_page_load_html(page, reinterpret_cast<const uint8_t*>(html.data()),
                                              html.size(), nullptr, 0U) == GRAVITY_OK);
    const GravityDocument* doc = gravity_page_document(page);
    const GravityLayoutTree* lyt = gravity_page_layout(page);
    GRAVITY_TEST_CHECK(doc != nullptr && lyt != nullptr);

    const GravityNodeId cq_ch_node = gravity::CssSelector::parse("#cq_ch").query_first(doc);
    GRAVITY_TEST_CHECK(cq_ch_node != GRAVITY_NODE_INVALID);
    GravityLayoutBoxView bv{};
    const GravityBoxId b_id = gravity_layout_box_for_node(lyt, cq_ch_node);
    GRAVITY_TEST_CHECK(gravity_layout_get_box(lyt, b_id, &bv));
    GRAVITY_TEST_CHECK(approx(bv.border_box.width, 160.0F));

    const GravityDisplayList* dl = gravity_page_display_list(page);
    GRAVITY_TEST_CHECK(dl != nullptr);
    bool has_backdrop = false;
    const size_t n_cmds = gravity_display_list_command_count(dl);
    for (size_t i = 0U; i < n_cmds; ++i) {
        GravityPaintCommand cmd{};
        if (gravity_display_list_get_command(dl, i, &cmd) &&
            cmd.kind == GRAVITY_PAINT_PUSH_BACKDROP_FILTER) {
            has_backdrop = true;
            break;
        }
    }
    GRAVITY_TEST_CHECK(has_backdrop);
    gravity_page_destroy(page);
    return 0;
}

int test_phase25_uax9_bidi_and_overflow_scrollbars() {
    const std::string html =
        "<!doctype html><html><head><meta charset='utf-8'><style>"
        "body { margin: 0; font-size: 16px; }"
        "#rtl_line { width: 240px; direction: rtl; }"
        "#sc { width: 100px; height: 80px; overflow: scroll; background: white; }"
        "#sc_in { width: 180px; height: 200px; background: blue; }"
        "</style></head><body>"
        "<div id='rtl_line'>"
        "<span id='l0'>abc</span> "
        "<span id='r0' style='unicode-bidi:isolate;direction:rtl'>\xD7\x90\xD7\x91</span>"
        "</div>"
        "<div id='sc'><div id='sc_in'></div></div>"
        "</body></html>";

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = 300U;
    cfg.viewport_height = 200U;
    cfg.enable_scrollbar_chrome = true;
    GravityPage* page = gravity_page_create(&cfg);
    GRAVITY_TEST_CHECK(page != nullptr);
    GRAVITY_TEST_CHECK(gravity_page_load_html(page, reinterpret_cast<const uint8_t*>(html.data()),
                                              html.size(), nullptr, 0U) == GRAVITY_OK);
    const GravityDocument* doc = gravity_page_document(page);
    const GravityLayoutTree* lyt = gravity_page_layout(page);
    const GravityDisplayList* dl = gravity_page_display_list(page);
    GRAVITY_TEST_CHECK(doc != nullptr && lyt != nullptr && dl != nullptr);

    /* UAX #9 RTL visual order: isolate r0 appears left of l0? Wait in RTL visual order, first logical item (l0) is rightmost! */
    const GravityNodeId n_l0 = gravity::CssSelector::parse("#l0").query_first(doc);
    const GravityNodeId n_r0 = gravity::CssSelector::parse("#r0").query_first(doc);
    GravityLayoutBoxView bv_l0{}, bv_r0{};
    GRAVITY_TEST_CHECK(gravity_layout_get_box(lyt, gravity_layout_box_for_node(lyt, n_l0), &bv_l0));
    GRAVITY_TEST_CHECK(gravity_layout_get_box(lyt, gravity_layout_box_for_node(lyt, n_r0), &bv_r0));
    if (!(bv_r0.border_box.x < bv_l0.border_box.x)) {
        std::printf("Phase25 BiDi debug: l0=(%.1f,w=%.1f) r0=(%.1f,w=%.1f)\n",
                    bv_l0.border_box.x, bv_l0.border_box.width,
                    bv_r0.border_box.x, bv_r0.border_box.width);
    }
    GRAVITY_TEST_CHECK(bv_r0.border_box.x < bv_l0.border_box.x);

    /* Overflow scrollbar chrome emitted for #sc (track at x = 100 - 8 = 92) */
    bool found_vscroll_track = false;
    bool found_hscroll_track = false;
    const size_t n_cmds = gravity_display_list_command_count(dl);
    for (size_t i = 0U; i < n_cmds; ++i) {
        GravityPaintCommand cmd{};
        if (gravity_display_list_get_command(dl, i, &cmd) &&
            cmd.kind == GRAVITY_PAINT_FILL_RECT &&
            cmd.rect.width == static_cast<float>(GRAVITY_SCROLLBAR_THICKNESS_PX) &&
            approx(cmd.rect.x, 100.0F - static_cast<float>(GRAVITY_SCROLLBAR_THICKNESS_PX))) {
            found_vscroll_track = true;
        }
        if (cmd.kind == GRAVITY_PAINT_FILL_RECT &&
            cmd.rect.height == static_cast<float>(GRAVITY_SCROLLBAR_THICKNESS_PX)) {
            found_hscroll_track = true;
        }
    }
    GRAVITY_TEST_CHECK(found_vscroll_track && found_hscroll_track);

    gravity_page_destroy(page);
    return 0;
}

int test_phase27_vertical_baseline_subgrid_and_br_clear() {
    constexpr float kViewportSpanPx = 600.0F;
    constexpr float kExpectedVlrLargeX = 0.0F;
    constexpr float kExpectedVlrSmallShiftX = 8.0F; /* (64 - 24) * (1 - 0.8) = 40 * 0.2 = 8.0px */
    constexpr float kExpectedVrlLargeWidthPx = 64.0F;
    constexpr float kExpectedBrClearAfterY = 20.0F;
    constexpr float kExpectedVrlGridTotalWidth = 76.0F; /* 24.8px (20+0.2*24) left + 51.2px (0.8*64) right = 76.0px */

    const std::string html =
        "<!doctype html><html><head><meta charset='utf-8'><style>"
        "body { margin: 0; font-family: Ahem; }"
        ".vlr { writing-mode: vertical-lr; text-orientation: sideways; height: 200px; }"
        ".vrl { writing-mode: vertical-rl; text-orientation: sideways; height: 200px; }"
        ".ib { display: inline-block; }"
        ".s24 { font-size: 24px; line-height: 1; }"
        ".s64 { font-size: 64px; line-height: 1; }"
        ".flt { float: left; width: 30px; height: 20px; }"
        "#vg { float: left; display: grid; grid: auto / repeat(2, auto); align-items: baseline; height: 200px; }"
        "</style></head><body>"
        "<div id='vlr_host' class='vlr'>"
        "  <div id='vlr_sm' class='ib s24'>X</div><div id='vlr_lg' class='ib s64'>X</div>"
        "</div>"
        "<div style='width:200px'>"
        "  <div id='flt_a' class='flt'></div><br clear='all'><div id='flt_b' class='flt'></div>"
        "</div>"
        "<div id='vg' class='vrl'>"
        "  <div id='vg_1' class='s24' style='padding-left:20px'>X</div>"
        "  <div id='vg_2' class='s64'>X</div>"
        "</div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    auto st = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(st.valid());
    GravityLayoutOptions opts = gravity_layout_default_options();
    opts.viewport_width_px = kViewportSpanPx;
    opts.viewport_height_px = kViewportSpanPx;
    opts.text_port.measure_text = wpt100_ahem_measure;
    auto l = gravity::LayoutTree::compute(doc, st.handle(), &opts);
    GRAVITY_TEST_CHECK(l.valid());
    auto box = [&](const char* sel) -> GravityLayoutBoxView {
        GravityLayoutBoxView v{};
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        if (n != GRAVITY_NODE_INVALID) (void)gravity_layout_get_box(l.handle(), l.box_for(n), &v);
        return v;
    };

    /* 1. Vertical-lr inline-block alphabetic baseline aligns 0.2*em descent from left */
    const auto vlr_h = box("#vlr_host");
    const auto vlr_s = box("#vlr_sm");
    const auto vlr_l = box("#vlr_lg");
    GRAVITY_TEST_CHECK(approx(vlr_l.border_box.x - vlr_h.border_box.x, kExpectedVlrLargeX));
    GRAVITY_TEST_CHECK(approx(vlr_s.border_box.x - vlr_h.border_box.x, kExpectedVlrSmallShiftX));
    GRAVITY_TEST_CHECK(approx(vlr_l.border_box.width, kExpectedVrlLargeWidthPx));

    /* 2. <br clear='all'> clears preceding float box height */
    const auto fa = box("#flt_a");
    const auto fb = box("#flt_b");
    GRAVITY_TEST_CHECK(approx(fb.border_box.y - fa.border_box.y, kExpectedBrClearAfterY));
    GRAVITY_TEST_CHECK(approx(fb.border_box.x, fa.border_box.x));

    /* 3. Vertical-rl grid baseline grows shrink-wrap width when under-edge padding shifts smaller item */
    const auto vg = box("#vg");
    const auto vg1 = box("#vg_1");
    const auto vg2 = box("#vg_2");
    GRAVITY_TEST_CHECK(approx(vg.border_box.width, kExpectedVrlGridTotalWidth));
    /* vg_1: 20px left-pad + 0.2*24 = 24.8, 0.8*24 = 19.2 from right.
     * vg_2: 0.2*64 = 12.8 left, 0.8*64 = 51.2 right -> aligns baseline at x_right - 51.2 -> total 72.0px */
    const float vg1_right = vg1.border_box.x + vg1.border_box.width;
    const float vg2_right = vg2.border_box.x + vg2.border_box.width;
    constexpr float kAscNum = static_cast<float>(GRAVITY_LAYOUT_ASCENT_NUM);
    constexpr float kAscDen = static_cast<float>(GRAVITY_LAYOUT_ASCENT_DEN);
    const float vg1_base = vg1_right - 24.0F * (kAscNum / kAscDen);
    const float vg2_base = vg2_right - 64.0F * (kAscNum / kAscDen);
    GRAVITY_TEST_CHECK(approx(vg1_base, vg2_base));

    gravity_document_destroy(doc);
    return 0;
}

int test_batch9_oof_inline_vertical_grid_and_flex_baselines() {
    constexpr float kViewportW = 600.0F;
    constexpr float kViewportH = 400.0F;
    constexpr float kAbsInlineMinX = 18.0F;
    constexpr float kAbsInlineLineY = 10.0F;
    constexpr float kExpectedShrinkVrlGridW = 50.0F;
    constexpr float kExpectedColAOffsetX = 20.0F; /* row 0 (30px) sits at right edge of 50px box: 50 - 30 = 20px */
    constexpr float kExpectedColBOffsetX = 0.0F;
    constexpr float kMinBaseGroupDeltaPx = 5.0F;

    const std::string html =
        "<!doctype html><html><head><meta charset='utf-8'><style>"
        "body { margin: 0; font: 10px/1 Ahem; }"
        "#grid_oof { display: grid; width: 200px; }"
        "#item_oof { position: relative; font-size: 10px; line-height: 10px; }"
        ".abs_in { position: absolute; display: inline; width: 10px; height: 10px; }"
        "#vrl_grid { display: grid; writing-mode: vertical-rl; grid-template-columns: 60px; height: 120px; }"
        "#vg_a { width: 30px; height: 60px; }"
        "#vg_b { width: 20px; height: 60px; }"
        "#flex_base { display: flex; flex-direction: column; width: 160px; border: solid 2px black; }"
        ".fb_vrl { writing-mode: vertical-rl; align-self: first baseline; font-size: 20px; line-height: 20px; }"
        ".fb_vlr { writing-mode: vertical-lr; align-self: first baseline; font-size: 20px; line-height: 20px; }"
        ".fb_empty { display: inline-block; width: 1em; height: 1em; }"
        "</style></head><body>"
        "<div id='grid_oof'><div id='item_oof'>X<br>XX<span id='abs_mark' class='abs_in'></span></div></div>"
        "<div id='vrl_grid'><div id='vg_a'></div><div id='vg_b'></div></div>"
        "<div id='flex_base'>"
        "  <div id='fb1' class='fb_vrl'>AA<br>BB</div>"
        "  <div id='fb2' class='fb_vlr'>CC<br>DD</div>"
        "  <div id='fb3' class='fb_vrl'><span class='fb_empty'></span></div>"
        "</div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    auto st = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(st.valid());
    GravityLayoutOptions opts = gravity_layout_default_options();
    opts.viewport_width_px = kViewportW;
    opts.viewport_height_px = kViewportH;
    opts.text_port.measure_text = wpt100_ahem_measure;
    auto l = gravity::LayoutTree::compute(doc, st.handle(), &opts);
    GRAVITY_TEST_CHECK(l.valid());

    auto box = [&](const char* sel) -> GravityLayoutBoxView {
        GravityLayoutBoxView v{};
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        if (n != GRAVITY_NODE_INVALID) (void)gravity_layout_get_box(l.handle(), l.box_for(n), &v);
        return v;
    };

    /* 1. Inline OOF child static position stays inline after 'XX' on line 2 */
    const auto item_oof = box("#item_oof");
    const auto abs_mark = box("#abs_mark");
    GRAVITY_TEST_CHECK(abs_mark.border_box.x - item_oof.border_box.x >= kAbsInlineMinX);
    GRAVITY_TEST_CHECK(approx(abs_mark.border_box.y - item_oof.border_box.y, kAbsInlineLineY));

    /* 2. Auto-width vertical-rl grid shrink-wraps to track widths & places rows R->L */
    const auto vrl_g = box("#vrl_grid");
    const auto vg_a = box("#vg_a");
    const auto vg_b = box("#vg_b");
    GRAVITY_TEST_CHECK(approx(vrl_g.border_box.width, kExpectedShrinkVrlGridW));
    GRAVITY_TEST_CHECK(approx(vg_a.border_box.x - vrl_g.border_box.x, kExpectedColAOffsetX));
    GRAVITY_TEST_CHECK(approx(vg_b.border_box.x - vrl_g.border_box.x, kExpectedColBOffsetX));

    /* 3. Vertical-rl first baseline (right group) separates cleanly from vertical-lr (left group) */
    const auto fb1 = box("#fb1");
    const auto fb2 = box("#fb2");
    const auto fb3 = box("#fb3");
    GRAVITY_TEST_CHECK(fb1.border_box.x > fb2.border_box.x + kMinBaseGroupDeltaPx);
    GRAVITY_TEST_CHECK(fb3.border_box.x > fb2.border_box.x + kMinBaseGroupDeltaPx);

    gravity_document_destroy(doc);
    return 0;
}

int test_css_tables_conformance_fixes() {
    constexpr float kViewportW = 600.0F;
    constexpr float kViewportH = 800.0F;
    /* 50 'X' chars at default 16px * 0.55em = 440px + 1px collapsed border = 441px (> 400px),
     * so col 0 (width: 90%) computes to 441 * 0.9 = 396.9px. */
    constexpr float kExpectedCol0PctPx = 441.0F * 0.9F;
    constexpr float kColPctTolPx = 2.5F;
    constexpr float kExpectedEmptyTbodyMinY = 20.0F;
    constexpr float kExpectedTbodyRowSumH = 90.0F;
    constexpr float kExpectedVertAbsHeightPx = 50.0F;
    constexpr float kExpectedVertColBorderW = 132.0F;

    const std::string html =
        "<!doctype html><html><body style='margin:0'>"
        /* 1. Replaced <input> with display:table stacks vertically rather than collapsing */
        "<div>"
        "  <input id='inp_a' type='text' style='display:table'>"
        "  <input id='inp_b' type='text' style='display:table'>"
        "</div>"
        /* 2. Mixed 90% + auto column with wide nowrap colspan preserves 90% column */
        "<table style='border-collapse:collapse;width:400px'>"
        "  <tr><td id='pct_c0' style='width:90%;border:1px solid #000;padding:0'><div style='height:10px'></div></td><td style='border:1px solid #000;padding:0'></td></tr>"
        "  <tr><td colspan='2' style='white-space:nowrap;border:1px solid #000;padding:0'>XXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXX</td></tr>"
        "</table>"
        /* 3. Explicit tbody height and empty tbody geometry */
        "<table id='grp_tbl' style='border-spacing:0'>"
        "  <tbody style='height:90px'><tr id='grp_r1'><td style='height:20px;padding:0'>A</td></tr><tr id='grp_r2'><td style='height:40px;padding:0'>B</td></tr></tbody>"
        "  <tbody id='empty_tb'></tbody>"
        "</table>"
        /* 4. Vertical-rl collapsed borders on tbody and abspos vertical-lr definite height shrink */
        "<table id='v_brd_tbl' style='writing-mode:vertical-rl;border-collapse:collapse'>"
        "  <tbody style='border-top:10px solid red;border-bottom:20px solid green;border-left:10px solid blue;border-right:20px solid yellow'>"
        "    <tr><td style='width:100px;height:100px;padding:1px'>X</td></tr>"
        "  </tbody>"
        "</table>"
        "<div style='position:relative;width:200px;height:200px'>"
        "  <table id='v_abs_tbl' style='position:absolute;height:50px;writing-mode:vertical-lr;border-spacing:2px'>"
        "    <tr><td style='border:1px solid green;height:100px;padding:1px'><div style='height:20px'></div></td></tr>"
        "  </table>"
        "</div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    auto st = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(st.valid());
    GravityLayoutOptions opts = gravity_layout_default_options();
    opts.viewport_width_px = kViewportW;
    opts.viewport_height_px = kViewportH;
    opts.text_port.measure_text = wpt100_ahem_measure;
    auto l = gravity::LayoutTree::compute(doc, st.handle(), &opts);
    GRAVITY_TEST_CHECK(l.valid());
    auto box = [&](const char* sel) -> GravityLayoutBoxView {
        GravityLayoutBoxView v{};
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        if (n != GRAVITY_NODE_INVALID) (void)gravity_layout_get_box(l.handle(), l.box_for(n), &v);
        return v;
    };

    const auto inp_a = box("#inp_a");
    const auto inp_b = box("#inp_b");
    GRAVITY_TEST_CHECK(inp_a.border_box.height > 1.0F);
    GRAVITY_TEST_CHECK(inp_b.border_box.y >= inp_a.border_box.y + inp_a.border_box.height - kColPctTolPx);

    const auto pct_c0 = box("#pct_c0");
    GRAVITY_TEST_CHECK(std::fabs(pct_c0.border_box.width - kExpectedCol0PctPx) <= kColPctTolPx);

    const auto grp_tbl = box("#grp_tbl");
    const auto grp_r1 = box("#grp_r1");
    const auto grp_r2 = box("#grp_r2");
    const auto empty_tb = box("#empty_tb");
    GRAVITY_TEST_CHECK(approx(grp_r1.border_box.height + grp_r2.border_box.height, kExpectedTbodyRowSumH));
    GRAVITY_TEST_CHECK(empty_tb.border_box.y >= grp_tbl.border_box.y + kExpectedEmptyTbodyMinY);

    const auto v_brd_tbl = box("#v_brd_tbl");
    const auto v_abs_tbl = box("#v_abs_tbl");
    GRAVITY_TEST_CHECK(approx(v_brd_tbl.border_box.width, kExpectedVertColBorderW));
    GRAVITY_TEST_CHECK(approx(v_brd_tbl.border_box.height, kExpectedVertColBorderW));
    GRAVITY_TEST_CHECK(approx(v_abs_tbl.border_box.height, kExpectedVertAbsHeightPx));

    gravity_document_destroy(doc);
    return 0;
}

int test_grid_empty_fit_content_zoom_and_fr_freeze() {
    constexpr float kViewportW = 600.0F;
    constexpr float kViewportH = 800.0F;
    constexpr float kFitCapPx = 40.0F;
    constexpr float kFreezeRow0Px = 120.0F;
    constexpr float kFreezeRow1Px = 80.0F;
    constexpr size_t kSerBufCap = 8192U;

    const std::string html =
        "<!doctype html><html><body style='margin:0'>"
        "<div id='empty_g' style='display:grid;width:min-content;grid-auto-columns:200px;grid-auto-rows:200px'></div>"
        "<div id='fc_g' style='display:grid;grid-template-columns:60px;grid-auto-rows:fit-content(40px);height:300px'>"
        "  <div style='min-height:0'><div style='height:100px'></div></div>"
        "</div>"
        "<div id='zoom_g' style='display:grid;zoom:2;grid-template-columns:60px;grid-auto-rows:fit-content(40px);height:300px'>"
        "  <div style='min-height:0'><div style='height:400px'></div></div>"
        "</div>"
        "<div id='fr_g' style='display:grid;grid-template-columns:50px;min-height:200px;max-height:100px;grid-template-rows:1fr 1fr'>"
        "  <div style='height:120px'></div>"
        "  <div style='height:20px'></div>"
        "</div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    auto st = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(st.valid());
    GravityLayoutOptions opts = gravity_layout_default_options();
    opts.viewport_width_px = kViewportW;
    opts.viewport_height_px = kViewportH;
    auto l = gravity::LayoutTree::compute(doc, st.handle(), &opts);
    GRAVITY_TEST_CHECK(l.valid());

    auto box = [&](const char* sel) -> GravityLayoutBoxView {
        GravityLayoutBoxView v{};
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        if (n != GRAVITY_NODE_INVALID) (void)gravity_layout_get_box(l.handle(), l.box_for(n), &v);
        return v;
    };
    const auto empty_g = box("#empty_g");
    GRAVITY_TEST_CHECK(approx(empty_g.border_box.width, 0.0F));
    GRAVITY_TEST_CHECK(approx(empty_g.border_box.height, 0.0F));

    const GravityNodeId fc_n = gravity::CssSelector::parse("#fc_g").query_first(doc);
    const GravityNodeId zoom_n = gravity::CssSelector::parse("#zoom_g").query_first(doc);
    const GravityNodeId fr_n = gravity::CssSelector::parse("#fr_g").query_first(doc);
    const GravityLayoutBoxView fc_v = box("#fc_g");
    const GravityLayoutBoxView fr_v = box("#fr_g");
    GravityLayoutBoxView fc_ch{}, fr_c0{}, fr_c1{};
    GRAVITY_TEST_CHECK(gravity_layout_get_box(l.handle(), fc_v.first_child, &fc_ch));
    GRAVITY_TEST_CHECK(approx(fc_ch.border_box.height, kFitCapPx));
    GRAVITY_TEST_CHECK(gravity_layout_get_box(l.handle(), fr_v.first_child, &fr_c0));
    GRAVITY_TEST_CHECK(gravity_layout_get_box(l.handle(), fr_c0.next_sibling, &fr_c1));
    GRAVITY_TEST_CHECK(approx(fr_c0.border_box.height, kFreezeRow0Px));
    GRAVITY_TEST_CHECK(approx(fr_c1.border_box.y - fr_c0.border_box.y, kFreezeRow0Px));
    GRAVITY_TEST_CHECK(approx(fr_v.border_box.height, kFreezeRow0Px + kFreezeRow1Px));

    std::string buf(kSerBufCap, '\0');
    size_t slen = 0U;
    const GravityLayoutBoxView zoom_v = box("#zoom_g");
    GravityLayoutBoxView zoom_ch{};
    GRAVITY_TEST_CHECK(gravity_layout_get_box(l.handle(), zoom_v.first_child, &zoom_ch));
    const float zoom_rows[1] = {zoom_ch.border_box.height};
    slen = 0U;
    GRAVITY_TEST_CHECK(gravity_css_serialize_node_computed_style_ex(
        st.handle(), zoom_n, nullptr, 0U, zoom_rows, 1U, buf.data(), buf.size(), &slen) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string_view(buf.data(), slen).find("grid-template-rows: 40px;") != std::string_view::npos);
    (void)fc_n;
    (void)fr_n;

    gravity_document_destroy(doc);
    return 0;
}

int test_grid_abspos_placement_fr_freeze_clip_and_implicit_offsets() {
    static constexpr float kGapEndExpectedW = 115.0F;
    static constexpr float kSpanBeforeLine1W = 15.0F;
    static constexpr float kLeadOuterW = 30.0F;
    static constexpr float kLeadInnerW = 10.0F;
    static constexpr float kFrFreezeRow1H = 27.0F;
    static constexpr float kSubUnitAutoW = 150.0F;
    static constexpr float kSubUnitFrW = 50.0F;
    static constexpr float kClipAutoMinW = 100.0F;
    static constexpr float kBorderBoxMinW = 20.0F;
    static constexpr float kMinHeightStretchH = 100.0F;
    static constexpr size_t kSerBufCap = 8192U;

    static constexpr float kViewportW = 800.0F;
    static constexpr float kViewportH = 600.0F;
    const std::string html =
        "<!doctype html><html><body style='margin:0'>"
        "<div id='ag' style='display:grid;position:relative;padding:15px;width:500px;height:200px;"
        "  grid-template-columns:100px 200px;grid-template-rows:50px 100px;column-gap:50px'>"
        "  <div id='a_gap' style='position:absolute;left:0;right:0;top:0;height:10px;grid-column:auto / 2'></div>"
        "  <div id='a_sp1' style='position:absolute;left:0;right:0;top:0;height:10px;grid-column:span 2 / 1'></div>"
        "</div>"
        "<div id='neg' style='display:grid;width:max-content;grid-template-columns:50px;"
        "  grid-auto-columns:30px 10px'>"
        "  <div id='n1' style='grid-column:-4 / -3'></div>"
        "  <div id='n2' style='grid-column:-3 / -2'></div>"
        "  <div id='n3' style='grid-column:1 / 2'></div>"
        "</div>"
        "<div id='imp_ser' style='display:grid;grid-template-columns:1px [a];width:max-content'>"
        "  <div style='grid-column:-3 / -2;width:10px'></div>"
        "</div>"
        "<div id='fr_def' style='display:grid;height:70px;row-gap:33px;"
        "  grid-template-rows:minmax(10px,1fr) minmax(10px,4fr)'>"
        "  <div id='fr0'></div><div id='fr1'></div>"
        "</div>"
        "<div id='fr_sub' style='display:grid;width:200px;grid-template-columns:auto 0.25fr'>"
        "  <div id='fs0'></div><div id='fs1'></div>"
        "</div>"
        "<div id='clip_g' style='display:grid;width:0;grid-template-columns:auto'>"
        "  <div id='clip_i' style='overflow-x:clip;overflow-y:hidden'><div style='width:100px;height:10px'></div></div>"
        "</div>"
        "<div id='bb_g' style='display:grid;width:0;grid-template-columns:auto'>"
        "  <div id='bb_i' style='box-sizing:border-box;width:10px;padding-left:20px'></div>"
        "</div>"
        "<div id='mh_g' style='display:grid;width:100px;min-height:100px'>"
        "  <div id='mh_i'></div>"
        "</div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    auto st = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(st.valid());
    GravityLayoutOptions l_opts = gravity_layout_default_options();
    l_opts.viewport_width_px = kViewportW;
    l_opts.viewport_height_px = kViewportH;
    auto l = gravity::LayoutTree::compute(doc, st.handle(), &l_opts);
    GRAVITY_TEST_CHECK(l.valid());

    auto box = [&](const char* sel) -> GravityLayoutBoxView {
        GravityLayoutBoxView v{};
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        if (n != GRAVITY_NODE_INVALID) (void)gravity_layout_get_box(l.handle(), l.box_for(n), &v);
        return v;
    };

    GRAVITY_TEST_CHECK(approx(box("#a_gap").border_box.width, kGapEndExpectedW));
    GRAVITY_TEST_CHECK(approx(box("#a_sp1").border_box.width, kSpanBeforeLine1W));
    GRAVITY_TEST_CHECK(approx(box("#n1").border_box.width, kLeadOuterW));
    GRAVITY_TEST_CHECK(approx(box("#n2").border_box.width, kLeadInnerW));
    GRAVITY_TEST_CHECK(approx(box("#fr1").border_box.height, kFrFreezeRow1H));
    GRAVITY_TEST_CHECK(approx(box("#fs0").border_box.width, kSubUnitAutoW));
    GRAVITY_TEST_CHECK(approx(box("#fs1").border_box.width, kSubUnitFrW));
    GRAVITY_TEST_CHECK(approx(box("#clip_i").border_box.width, kClipAutoMinW));
    GRAVITY_TEST_CHECK(approx(box("#bb_i").border_box.width, kBorderBoxMinW));
    GRAVITY_TEST_CHECK(approx(box("#mh_i").border_box.height, kMinHeightStretchH));

    const GravityNodeId imp_n = gravity::CssSelector::parse("#imp_ser").query_first(doc);
    const GravityBoxId imp_b = l.box_for(imp_n);
    const float* r_cols = nullptr;
    size_t r_col_cnt = 0U;
    size_t col_off = 0U;
    size_t col_exp = 0U;
    GRAVITY_TEST_CHECK(gravity_layout_grid_resolved_tracks(l.handle(), imp_b, &r_cols, &r_col_cnt, nullptr, nullptr));
    GRAVITY_TEST_CHECK(gravity_layout_grid_resolved_track_bounds(l.handle(), imp_b, &col_off, &col_exp, nullptr, nullptr));
    std::string buf(kSerBufCap, '\0');
    size_t slen = 0U;
    GRAVITY_TEST_CHECK(gravity_css_serialize_node_pre_anim_computed_style_with_grid_bounds(
        st.handle(), imp_n, r_cols, r_col_cnt, nullptr, 0U, col_off, col_exp, 0U, 0U,
        0.0F, 0.0F, false, false, 0.0F, 0.0F, false, nullptr, nullptr,
        buf.data(), buf.size(), &slen) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string_view(buf.data(), slen).find("grid-template-columns: 10px 1px [a];") !=
                       std::string_view::npos);

    gravity_document_destroy(doc);
    return 0;
}

int test_grid_placement_flex_fr_hit_test_first_line_and_rtl_baseline() {
    static constexpr float kVpSize = 400.0F;
    static constexpr float kExpectedNamedSpan1W = 50.0F;
    static constexpr float kExpectedClampedRowH = 0.0F;
    static constexpr float kExpectedSubFrGridH = 63.0F;
    static constexpr float kExpectedFirstLineH = 100.0F;
    static constexpr float kExpectedRtlColBlX = 15.0F;
    static constexpr float kHitX = 150.0F;
    static constexpr float kHitY = 150.0F;
    static const std::string html =
        "<!DOCTYPE html><html><head><style>"
        "body{margin:0;}"
        "#ht_g{display:grid;}"
        "#ht_i1{height:100px;}"
        "#ht_fl{float:left;width:50%;height:400px;background:hotpink;}"
        "#ht_t{height:100px;background:cyan;}"
        "#sp_g{display:grid;grid-template-columns:50px 100px [line] 200px [line];grid-auto-rows:20px;}"
        "#sp_i{grid-column:span 2 line;grid-row:1;}"
        "#mh_g{display:grid;width:150px;grid-template-rows:minmax(auto,0px);font:25px/1 Ahem;}"
        "#mh_i{min-height:0px;}"
        "#fr_g{display:grid;grid-template:minmax(10px,0.5fr) minmax(10px,2fr)/50px;grid-row-gap:33px;}"
        "#fl_g{display:grid;}"
        "#fl_i::first-line{line-height:100px;}"
        "#rb_f{display:flex;flex-direction:column;direction:rtl;width:50px;height:20px;position:relative;}"
        "#rb_s{width:10px;height:10px;align-self:baseline;}"
        "#rb_b{width:30px;height:10px;margin-left:2px;margin-right:5px;align-self:baseline;}"
        "</style></head><body>"
        "<div id='ht_g'><div id='ht_i1'><div id='ht_fl'></div></div><div id='ht_t'></div></div>"
        "<div id='sp_g'><div id='sp_i'></div></div>"
        "<div id='mh_g'><div id='mh_i'>XXXX</div></div>"
        "<div id='fr_g'><div></div><div></div></div>"
        "<div id='fl_g'><div id='fl_i'>Hello</div></div>"
        "<div id='rb_f'><span id='rb_s'></span><span id='rb_b'></span></div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    auto st = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(st.valid());
    GravityLayoutOptions opts = gravity_layout_default_options();
    opts.viewport_width_px = kVpSize;
    opts.viewport_height_px = kVpSize;
    opts.text_port.measure_text = wpt100_ahem_measure;
    auto l = gravity::LayoutTree::compute(doc, st.handle(), &opts);
    GRAVITY_TEST_CHECK(l.valid());
    auto box = [&](const char* sel) -> GravityLayoutBoxView {
        GravityLayoutBoxView v{};
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        if (n != GRAVITY_NODE_INVALID) (void)gravity_layout_get_box(l.handle(), l.box_for(n), &v);
        return v;
    };

    const GravityNodeId ht_t = gravity::CssSelector::parse("#ht_t").query_first(doc);
    GRAVITY_TEST_CHECK(gravity_layout_hit_test(l.handle(), kHitX, kHitY) == ht_t);
    GRAVITY_TEST_CHECK(approx(box("#sp_i").border_box.width, kExpectedNamedSpan1W));
    GRAVITY_TEST_CHECK(approx(box("#mh_i").border_box.height, kExpectedClampedRowH));
    GRAVITY_TEST_CHECK(approx(box("#fr_g").border_box.height, kExpectedSubFrGridH));
    GRAVITY_TEST_CHECK(approx(box("#fl_i").border_box.height, kExpectedFirstLineH));
    const GravityLayoutBoxView rbf = box("#rb_f");
    const GravityLayoutBoxView rbs = box("#rb_s");
    GRAVITY_TEST_CHECK(approx(rbs.border_box.x - rbf.border_box.x, kExpectedRtlColBlX));

    gravity_document_destroy(doc);
    return 0;
}

int test_grid_fit_content_minmax_pseudo_overflow_subgrid_and_lanes() {
    static constexpr float kVpSize = 800.0F;
    static constexpr float kZero = 0.0F;
    static constexpr float kExpectedFloatWrapH = 100.0F;
    static constexpr float kExpectedFitGridW = 100.0F;
    static constexpr float kExpectedMinContentSpanW = 80.0F;
    static constexpr float kExpectedAutoSpanW = 110.0F;
    static constexpr float kExpectedTblRatioW = 16.0F;
    static constexpr float kExpectedTblRatioH = 32.0F;
    static constexpr float kExpectedEndOverflowX = 0.0F;
    static constexpr float kExpectedCenterOverflowX = 20.0F;
    static constexpr float kExpectedSmallItemY = 41.0F;
    static constexpr float kExpectedLaneTrackW = 100.0F;
    static constexpr float kExpectedLaneZeroW = 0.0F;
    static constexpr float kExpectedMaxHeightEndY = -150.0F;

    const std::string html =
        "<!doctype html><html><head><style>"
        "body{margin:0;font:10px/1 Ahem;}"
        "#fc_g,#fc_c{display:inline-grid;}"
        "#fc_g{grid-template-columns:fit-content(0%);}"
        "#fc_c{grid-template-columns:fit-content(calc(0px + 0%));}"
        ".fci{min-width:0;}"
        ".fci::before,.fci::after{content:'';float:left;width:50px;height:50px;}"
        "#mm_mc{display:inline-grid;grid-template-columns:minmax(30px,min-content) minmax(30px,min-content);width:max-content;}"
        "#mm_au{display:inline-grid;grid-template-columns:auto auto;width:max-content;}"
        ".sp2{grid-column:1/3;grid-row:1;}"
        ".c2{grid-column:2;grid-row:1;}"
        "#tb_g{display:inline-grid;width:24px;height:32px;}"
        "#tb_i{display:table;height:100%;box-sizing:border-box;aspect-ratio:1/2;justify-self:start;}"
        "#ov_e,#ov_c{display:inline-grid;position:relative;width:0;height:0;padding:40px;font:40px/1 Ahem;}"
        "#ov_e{place-content:end;}#ov_c{place-content:center;}"
        "#mh_ov{display:inline-grid;position:relative;grid-template-columns:50px 50px;grid-template-rows:150px 100px;max-width:100px;max-height:100px;align-content:unsafe end;}"
        "#mh_i1{grid-column:2;grid-row:1;}"
        "#ps_host::before{content:'';display:inline-block;width:25px;height:25px;vertical-align:top;}"
        ".sgi{inline-size:40px;box-sizing:border-box;border:5px solid #f0f;line-height:0;margin:3px 0 5px;}"
        ".sgs{width:20px;height:20px;box-sizing:border-box;border:5px solid #0ff;margin:3px 0 5px;}"
        ".sgi span{display:inline-block;width:20px;height:20px;box-sizing:border-box;border:5px solid #fa0;}"
        "#sg_o{display:grid;position:relative;grid-template:150px 150px 150px/100px 100px 100px;}"
        "#sg_1{display:grid;grid-column:1/span 2;grid-row:1/span 3;grid-template:subgrid/subgrid;margin:5px 0 10px;border:5px solid #000;padding:10px 0 20px;}"
        "#sg_2{display:grid;grid-column:1/span 2;grid-row:1/span 2;grid-template:subgrid/subgrid;margin:3px 0 7px;border:5px solid #000;padding:5px 0 10px;}"
        "#gl_af{display:grid-lanes;width:1000px;grid-template-columns:repeat(auto-fit,100px);}"
        "#gl_fc{display:inline grid-lanes;grid-template-columns:fit-content(0%);}"
        "</style></head><body>"
        "<div id='fc_g'><div id='fc_gi' class='fci'></div></div>"
        "<div id='fc_c'><div id='fc_ci' class='fci'></div></div>"
        "<div id='mm_mc'><div class='sp2'>XXXXX XXXXX</div><div class='c2'>XXXXX XXXXX</div></div>"
        "<div id='mm_au'><div class='sp2'>XX XX XX</div><div class='c2'>XX XX XX</div></div>"
        "<div id='tb_g'><div id='tb_i'></div></div>"
        "<div id='ov_e'><div id='ov_ei'>X</div></div>"
        "<div id='ov_c'><div id='ov_ci'>X</div></div>"
        "<div id='mh_ov'><div id='mh_i1'></div></div>"
        "<div id='ps_host'></div>"
        "<div id='sg_o'>"
        "  <div id='sg_1'><div id='sg_2'><div class='sgi' style='align-self:baseline;'><span></span><br><span></span></div></div></div>"
        "  <div id='sg_sm' class='sgs' style='grid-column:3;grid-row:1;align-self:baseline;'></div>"
        "</div>"
        "<div id='gl_af'><div style='grid-column:1;height:100px;'></div><div style='grid-column:3;height:100px;'></div><div style='height:100px;'></div><div style='height:100px;'></div><div style='height:100px;'></div></div>"
        "<div id='gl_fc'><div id='gl_fci' class='fci'></div></div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    auto st = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(st.valid());
    GravityLayoutOptions opts = gravity_layout_default_options();
    opts.viewport_width_px = kVpSize;
    opts.viewport_height_px = kVpSize;
    opts.text_port.measure_text = wpt100_ahem_measure;
    auto l = gravity::LayoutTree::compute(doc, st.handle(), &opts);
    GRAVITY_TEST_CHECK(l.valid());
    auto box = [&](const char* sel) -> GravityLayoutBoxView {
        GravityLayoutBoxView v{};
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        if (n != GRAVITY_NODE_INVALID) (void)gravity_layout_get_box(l.handle(), l.box_for(n), &v);
        return v;
    };

    /* 1. fit-content(0%) & fit-content(calc(0px + 0%)) float wrapping at content_width == 0 */
    GRAVITY_TEST_CHECK(approx(box("#fc_g").border_box.width, kExpectedFitGridW));
    GRAVITY_TEST_CHECK(approx(box("#fc_gi").border_box.width, kZero));
    GRAVITY_TEST_CHECK(approx(box("#fc_gi").border_box.height, kExpectedFloatWrapH));
    GRAVITY_TEST_CHECK(approx(box("#fc_c").border_box.width, kExpectedFitGridW));
    GRAVITY_TEST_CHECK(approx(box("#fc_ci").border_box.height, kExpectedFloatWrapH));

    /* 2. §11.5.2 apply_intr_span min-content cap vs auto growth-limit distribution */
    GRAVITY_TEST_CHECK(approx(box("#mm_mc").border_box.width, kExpectedMinContentSpanW));
    GRAVITY_TEST_CHECK(approx(box("#mm_au").border_box.width, kExpectedAutoSpanW));

    /* 3. display: table with aspect-ratio + definite height */
    const GravityLayoutBoxView tbi = box("#tb_i");
    GRAVITY_TEST_CHECK(approx(tbi.border_box.width, kExpectedTblRatioW));
    GRAVITY_TEST_CHECK(approx(tbi.border_box.height, kExpectedTblRatioH));

    /* 4. Negative free-space place-content & max-height overflow */
    GRAVITY_TEST_CHECK(approx(box("#ov_ei").border_box.x - box("#ov_e").border_box.x, kExpectedEndOverflowX));
    GRAVITY_TEST_CHECK(approx(box("#ov_ci").border_box.x - box("#ov_c").border_box.x, kExpectedCenterOverflowX));
    GRAVITY_TEST_CHECK(approx(box("#mh_i1").border_box.y - box("#mh_ov").border_box.y, kExpectedMaxHeightEndY));

    /* 5. ::before GravityComputedStyleExt getter preserves vertical-align: top (1U) */
    const GravityNodeId ps_n = gravity::CssSelector::parse("#ps_host").query_first(doc);
    const GravityComputedStyleExt* ps_bext = gravity_css_before_style_ext_for_node(st.handle(), ps_n);
    GRAVITY_TEST_CHECK(ps_bext != nullptr && ps_bext->vertical_align == 1U);

    /* 6. Nested subgrid baseline aligns outer border-box synthetic item to nested item */
    GRAVITY_TEST_CHECK(approx(box("#sg_sm").border_box.y - box("#sg_o").border_box.y, kExpectedSmallItemY));

    /* 7. grid-lanes §11.5 fit-content(0%) + §4.1 sequential auto-fit placement */
    GRAVITY_TEST_CHECK(approx(box("#gl_fci").border_box.width, kExpectedLaneZeroW));
    GRAVITY_TEST_CHECK(approx(box("#gl_fci").border_box.height, kExpectedFloatWrapH));
    const GravityNodeId gl_af_n = gravity::CssSelector::parse("#gl_af").query_first(doc);
    const float* gl_cols = nullptr;
    size_t gl_col_cnt = 0U;
    GRAVITY_TEST_CHECK(gravity_layout_grid_resolved_tracks(
        l.handle(), l.box_for(gl_af_n), &gl_cols, &gl_col_cnt, nullptr, nullptr));
    GRAVITY_TEST_CHECK(gl_cols != nullptr && gl_col_cnt >= 4U);
    GRAVITY_TEST_CHECK(approx(gl_cols[0], kExpectedLaneTrackW));
    GRAVITY_TEST_CHECK(approx(gl_cols[1], kExpectedLaneTrackW));
    GRAVITY_TEST_CHECK(approx(gl_cols[2], kExpectedLaneTrackW));
    GRAVITY_TEST_CHECK(approx(gl_cols[3], kExpectedLaneZeroW));

    gravity_document_destroy(doc);
    return 0;
}

int test_grid_lanes_aspect_ratio_nogrid_and_baseline_clamp() {
    static constexpr float kVpW = 800.0F;
    static constexpr float kVpH = 600.0F;
    static constexpr float kExpectedZero = 0.0F;
    static constexpr float kExpectedRowItemCX = 20.0F;
    static constexpr float kExpectedRowItemCY = 60.0F;
    static constexpr float kExpectedPctH = 10.0F;
    static constexpr float kExpectedPctW = 30.0F;
    static constexpr float kExpectedSubgridRepeatW = 150.0F;
    static constexpr float kExpectedOofStackH = 100.0F;
    static constexpr float kExpectedRtlScrollW = 150.0F;
    static constexpr float kExpectedTableRatioW = 24.0F;
    static constexpr float kExpectedTableRatioH = 48.0F;

    const std::string_view html =
        "<!doctype html><html><head><style>"
        "body{margin:0;}"
        "#gl_row{display:grid-lanes;grid-template-rows:repeat(2,60px);position:relative;}"
        "#gl_row div{height:60px;}"
        "#gl_pct{display:inline grid-lanes;width:10px;height:10px;"
        "grid-template-columns:3px auto 4px;place-items:start;}"
        "#gl_pct_i{grid-area:2/2;max-height:100%;max-width:100%;}"
        "#gl_pct_c{width:30px;height:30px;}"
        "#gl_sg{display:grid-lanes;grid-template-columns:repeat(auto-fill,auto);"
        "width:600px;height:200px;}"
        "#gl_sg_sub{display:grid;grid-template-columns:subgrid;grid-auto-rows:50px;}"
        "#gl_oof{display:grid-lanes;position:relative;width:100px;height:100px;"
        "grid-template-columns:45px 45px;grid-template-rows:repeat(auto-fit,5px);gap:10px;}"
        "#gl_oof_abs{position:absolute;grid-column:1;grid-row:1/-1;inset:0;}"
        "#gl_rtl{display:grid-lanes;direction:rtl;width:100px;height:50px;"
        "grid-template-rows:50px;overflow:hidden;}"
        "#gl_rtl_i{width:150px;height:50px;}"
        "#tbl_grid{display:inline-grid;width:24px;height:32px;}"
        "#tbl_ar{display:table;height:100%;box-sizing:border-box;aspect-ratio:1/2;"
        "justify-self:stretch;}"
        "#nogrid{display:block;grid-template-columns:1px repeat(auto-fill,auto) 3px;}"
        "#gt_area{display:grid;grid-template-areas:'a b' 'a b';"
        "grid-template-columns:50px 50px;}"
        "</style></head><body>"
        "<div id='gl_row'>"
        "  <div id='r_a' style='width:40px'></div>"
        "  <div id='r_b' style='width:20px'></div>"
        "  <div id='r_c' style='width:30px'></div>"
        "</div>"
        "<div id='gl_pct'><div id='gl_pct_i'><div id='gl_pct_c'></div></div></div>"
        "<div id='gl_sg'>"
        "  <div style='width:100px;height:100px'></div>"
        "  <div id='gl_sg_sub' style='grid-column:auto/span 1'>"
        "    <div style='width:100px'></div><div style='width:130px'></div>"
        "  </div>"
        "</div>"
        "<div id='gl_oof'>"
        "  <div style='height:45px'></div>"
        "  <div style='height:100px'></div>"
        "  <div style='height:45px'></div>"
        "  <div id='gl_oof_abs'></div>"
        "</div>"
        "<div id='gl_rtl'><div id='gl_rtl_i'></div></div>"
        "<div id='tbl_grid'><div id='tbl_ar'></div></div>"
        "<div id='nogrid'></div>"
        "<div id='gt_area'></div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    auto st = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(st.valid());
    GravityLayoutOptions opts = gravity_layout_default_options();
    opts.viewport_width_px = kVpW;
    opts.viewport_height_px = kVpH;
    auto l = gravity::LayoutTree::compute(doc, st.handle(), &opts);
    GRAVITY_TEST_CHECK(l.valid());

    auto box = [&](const char* sel) -> GravityLayoutBoxView {
        GravityLayoutBoxView v{};
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        if (n != GRAVITY_NODE_INVALID) (void)gravity_layout_get_box(l.handle(), l.box_for(n), &v);
        return v;
    };

    /* 1. Row grid-lanes cycles strictly inside explicit rows (no spurious implicit rows) */
    const GravityLayoutBoxView gl_row = box("#gl_row");
    const GravityLayoutBoxView rc = box("#r_c");
    GRAVITY_TEST_CHECK(approx(rc.border_box.x - gl_row.border_box.x, kExpectedRowItemCX));
    GRAVITY_TEST_CHECK(approx(rc.border_box.y - gl_row.border_box.y, kExpectedRowItemCY));

    /* 2. Column grid-lanes resolves item percentage block max-height against definite height */
    const GravityLayoutBoxView gl_pct_i = box("#gl_pct_i");
    GRAVITY_TEST_CHECK(approx(gl_pct_i.border_box.width, kExpectedPctW));
    GRAVITY_TEST_CHECK(approx(gl_pct_i.border_box.height, kExpectedPctH));

    /* 3. grid-lanes repeat(auto-fill, auto) with subgrid floor stretches tracks to 150px */
    const GravityNodeId gl_sg_n = gravity::CssSelector::parse("#gl_sg").query_first(doc);
    const float* sg_cols = nullptr;
    size_t sg_col_cnt = 0U;
    GRAVITY_TEST_CHECK(gravity_layout_grid_resolved_tracks(
        l.handle(), l.box_for(gl_sg_n), &sg_cols, &sg_col_cnt, nullptr, nullptr));
    GRAVITY_TEST_CHECK(sg_cols != nullptr && sg_col_cnt == 4U);
    for (size_t i = 0U; i < 4U; ++i) {
        GRAVITY_TEST_CHECK(approx(sg_cols[i], kExpectedSubgridRepeatW));
    }

    /* 4. grid-lanes stacking-axis OOF lines 1 / -1 span stacking range, not stacking template */
    GRAVITY_TEST_CHECK(approx(box("#gl_oof_abs").border_box.height, kExpectedOofStackH));

    /* 5. RTL row grid-lanes reports full stacking scrollWidth */
    const GravityNodeId gl_rtl_n = gravity::CssSelector::parse("#gl_rtl").query_first(doc);
    float rtl_sw = kExpectedZero;
    float rtl_sh = kExpectedZero;
    GRAVITY_TEST_CHECK(gravity_layout_box_scroll_size(l.handle(), l.box_for(gl_rtl_n), &rtl_sw, &rtl_sh));
    GRAVITY_TEST_CHECK(approx(rtl_sw, kExpectedRtlScrollW));

    /* 6. Stretched display:table grid item honors aspect-ratio over smaller % height */
    const GravityLayoutBoxView tbl_ar = box("#tbl_ar");
    GRAVITY_TEST_CHECK(approx(tbl_ar.border_box.width, kExpectedTableRatioW));
    GRAVITY_TEST_CHECK(approx(tbl_ar.border_box.height, kExpectedTableRatioH));

    /* 7. Non-grid intrinsic auto-repeat computes to "none" */
    const GravityNodeId ng_n = gravity::CssSelector::parse("#nogrid").query_first(doc);
    static constexpr size_t kCssBufCap = 8192U;
    std::string cs_buf(kCssBufCap, '\0');
    size_t cs_len = 0U;
    GRAVITY_TEST_CHECK(gravity_css_serialize_node_computed_style(
        st.handle(), ng_n, cs_buf.data(), cs_buf.size(), &cs_len) == GRAVITY_OK);
    const std::string_view ng_cs(cs_buf.data(), cs_len);
    GRAVITY_TEST_CHECK(ng_cs.find("grid-template-columns: none;") != std::string_view::npos);

    /* 8. grid-template shorthand omits unnamed all-auto rows beside grid-template-areas */
    const GravityNodeId gt_n = gravity::CssSelector::parse("#gt_area").query_first(doc);
    cs_len = 0U;
    GRAVITY_TEST_CHECK(gravity_css_serialize_node_computed_style(
        st.handle(), gt_n, cs_buf.data(), cs_buf.size(), &cs_len) == GRAVITY_OK);
    const std::string_view gt_cs(cs_buf.data(), cs_len);
    GRAVITY_TEST_CHECK(
        gt_cs.find("grid-template: \"a b\" \"a b\" / 50px 50px;") != std::string_view::npos);

    gravity_document_destroy(doc);
    return 0;
}

int test_rule_index_subgrid_autofill_and_vertical_baseline() {
    static constexpr float kVpW = 800.0F;
    static constexpr float kVpH = 600.0F;
    static constexpr size_t kCssBufCap = 8192U;
    static constexpr float kExpectedGlRow0 = 20.0F;
    static constexpr float kExpectedGlRow1 = 30.0F;
    static constexpr float kExpectedSgMidY = 30.0F;
    static constexpr float kVrlBorderPx = 5.0F;
    static constexpr float kVrlHalfSpanPx = 10.0F;
    static constexpr float kHalfFactor = 0.5F;

    /* 1. Multi-rule stylesheet (>16 rules) exercises RuleHashIndex + CombinedSheetRuleIndex
     *    and lazy ::before/::after storage while preserving cascade source order. */
    std::string html = "<!doctype html><html><head><style>\n";
    html += "body{margin:0;}\n";
    for (int i = 0; i < 20; ++i) {
        html += ".dummy_" + std::to_string(i) + "{color:rgb(1,2,3);}\n";
    }
    html += "#idx_tgt{width:40px;height:20px;color:rgb(10,20,30);}\n";
    html += ".idx_cls{color:rgb(1,2,3);}\n";
    html += "div.idx_cls{color:rgb(4,5,6);}\n";
    html += "#idx_pseudo::before{content:'x';width:5px;}\n";

    /* 2. Orthogonal (vertical-lr) subgrid inside grid-lanes expands repeat(auto-fill, [...])
     *    to span+1 bracketed line-name slots without swapping resolved axes. */
    html += ".gl_sg_p{display:inline grid-lanes;grid-template-columns:20px 20px 20px 20px 20px 20px;}\n";
    html += ".gl_sg_c{display:grid;grid-column:2/span 4;writing-mode:vertical-lr;"
            "grid-template-rows:subgrid [] [] repeat(auto-fill,[x]) [] [] [x];}\n";
    html += ".gl_sg_i{min-width:0;min-height:10px;}\n";

    /* 3. Row grid-lanes does not leak implicit column widths across items in the same column. */
    html += ".gl_row_wrap{width:10px;height:10px;}\n";
    html += ".gl_row_g{display:grid-lanes;grid-template-rows:auto auto;font:10px/1 monospace;}\n";
    html += ".gl_row_a{grid-row:1;grid-column:1;}\n";
    html += ".gl_row_b{grid-row:1/-1;grid-column:1;min-height:50px;}\n";

    /* 4. Subgrid Pass 1 line-name inheritance places grid-row: middle at row 2 (y=30). */
    html += ".sg_root{display:inline-grid;grid-template-columns:auto;grid-template-rows:"
            "[top-start] min-content [top-end middle-start] min-content [middle-end];}\n";
    html += ".sg_axis{display:grid;grid-template-columns:subgrid;grid-template-rows:subgrid;"
            "grid-column:1/-1;grid-row:1/-1;align-items:baseline;}\n";
    html += ".sg_top{grid-row:top;height:30px;width:40px;}\n";
    html += ".sg_mid{grid-row:middle;height:20px;width:40px;}\n";

    /* 5. Vertical-rl empty box synthesizes central baseline (height/width*0.5). */
    html += ".vrl_g{writing-mode:vertical-rl;display:grid;width:200px;"
            "grid-template:100px/100px 100px;}\n";
    html += ".vrl_a{width:40px;height:40px;align-self:baseline;box-sizing:border-box;"
            "border:5px solid black;line-height:0;}\n";
    html += ".vrl_b{width:30px;height:30px;align-self:baseline;}\n";
    html += ".vrl_sp{display:inline-block;width:20px;height:20px;}\n";

    html += "</style></head><body>\n";
    html += "<div id='idx_tgt' class='idx_cls'></div>\n";
    html += "<div id='idx_pseudo'></div>\n";
    html += "<div class='gl_sg_p'><div id='sg_orth' class='gl_sg_c'><div class='gl_sg_i'></div></div></div>\n";
    html += "<div class='gl_row_wrap'><div id='gl_row_t' class='gl_row_g'>"
            "<div class='gl_row_a'>XX XX</div>"
            "<div class='gl_row_b'>XXXXXX X XXX</div></div></div>\n";
    html += "<div class='sg_root'><div class='sg_axis'>"
            "<div class='sg_top'></div><div id='sg_mid_el' class='sg_mid'></div>"
            "</div></div>\n";
    html += "<div class='vrl_g'><div id='vrl_a' class='vrl_a'><span class='vrl_sp'></span></div>"
            "<div id='vrl_b' class='vrl_b'></div></div>\n";
    html += "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    auto st = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(st.valid());
    GravityLayoutOptions opts = gravity_layout_default_options();
    opts.viewport_width_px = kVpW;
    opts.viewport_height_px = kVpH;
    auto l = gravity::LayoutTree::compute(doc, st.handle(), &opts);
    GRAVITY_TEST_CHECK(l.valid());

    std::string cs_buf(kCssBufCap, '\0');
    auto cs_of = [&](const char* sel) -> std::string {
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        size_t len = 0U;
        if (n == GRAVITY_NODE_INVALID) return {};
        GravityLayoutBoxView bv{};
        const GravityBoxId bid = l.box_for(n);
        const float* rc = nullptr;
        size_t rcc = 0U;
        const float* rr = nullptr;
        size_t rrc = 0U;
        if (bid != GRAVITY_BOX_INVALID && gravity_layout_get_box(l.handle(), bid, &bv)) {
            (void)gravity_layout_grid_resolved_tracks(l.handle(), bid, &rc, &rcc, &rr, &rrc);
        }
        (void)gravity_css_serialize_node_computed_style_ex(
            st.handle(), n, rc, rcc, rr, rrc, cs_buf.data(), cs_buf.size(), &len);
        return std::string(cs_buf.data(), len);
    };
    auto box = [&](const char* sel) -> GravityLayoutBoxView {
        GravityLayoutBoxView v{};
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        if (n != GRAVITY_NODE_INVALID) (void)gravity_layout_get_box(l.handle(), l.box_for(n), &v);
        return v;
    };

    /* 1. RuleHashIndex + CombinedSheetRuleIndex + lazy ::before */
    GRAVITY_TEST_CHECK(cs_of("#idx_tgt").find("color: rgb(10, 20, 30);") != std::string::npos);
    const GravityNodeId ps_n = gravity::CssSelector::parse("#idx_pseudo").query_first(doc);
    GravityStrSpan ps_txt{};
    GRAVITY_TEST_CHECK(gravity_css_before_style_for_node(st.handle(), ps_n, &ps_txt) != nullptr);
    GRAVITY_TEST_CHECK(ps_txt.length == 1U && ps_txt.data[0] == 'x');

    /* 2. Orthogonal subgrid repeat(auto-fill, [x]) line-name expansion */
    GRAVITY_TEST_CHECK(
        cs_of("#sg_orth").find("grid-template-rows: subgrid [] [] [] [] [x];") != std::string::npos);

    /* 3. Row grid-lanes auto-placed sizing tracks wrap cleanly */
    const GravityNodeId gr_n = gravity::CssSelector::parse("#gl_row_t").query_first(doc);
    const float* gr_rows = nullptr;
    size_t gr_cnt = 0U;
    GRAVITY_TEST_CHECK(gravity_layout_grid_resolved_tracks(
        l.handle(), l.box_for(gr_n), nullptr, nullptr, &gr_rows, &gr_cnt));
    GRAVITY_TEST_CHECK(gr_rows != nullptr && gr_cnt == 2U);
    GRAVITY_TEST_CHECK(approx(gr_rows[0], kExpectedGlRow0) && approx(gr_rows[1], kExpectedGlRow1));

    /* 4. Subgrid Pass 1 line-name inheritance */
    const GravityLayoutBoxView sg_root = box(".sg_root");
    const GravityLayoutBoxView sg_mid = box("#sg_mid_el");
    GRAVITY_TEST_CHECK(approx(sg_mid.border_box.y - sg_root.border_box.y, kExpectedSgMidY));

    /* 5. Vertical-rl empty box central baseline matches inline-block sibling center */
    const GravityLayoutBoxView vrl_a = box("#vrl_a");
    const GravityLayoutBoxView vrl_b = box("#vrl_b");
    const float vrl_a_base = vrl_a.border_box.x + vrl_a.border_box.width - kVrlBorderPx - kVrlHalfSpanPx;
    const float vrl_b_center = vrl_b.border_box.x + vrl_b.border_box.width * kHalfFactor;
    GRAVITY_TEST_CHECK(approx(vrl_a_base, vrl_b_center));

    gravity_document_destroy(doc);
    return 0;
}

int test_leading_br_grid_baseline_and_vert_inline_grid_over_offset() {
    static constexpr float kViewportW = 800.0F;
    static constexpr float kViewportH = 600.0F;
    static constexpr float kTolPx = 1.0F;
    static constexpr float kExpectedVertBlackX = 75.0F;
    static constexpr std::string_view kHtml =
        "<!doctype html><html><head><style>"
        "body { margin: 0; }"
        ".g { display: grid; grid-auto-columns: 200px; font: 20px/1 monospace; width: 600px; position: relative; }"
        ".g > div { grid-row: 1; align-self: baseline; }"
        "#b4 { grid-column: 1; }"
        "#b5 { grid-column: 2; }"
        "#w { writing-mode: vertical-rl; text-orientation: sideways; line-height: 0; position: relative; }"
        ".ig { display: inline-grid; grid-auto-flow: column; }"
        ".i1 { width: 150px; height: 100px; }"
        ".i2 { align-self: baseline; width: 75px; height: 50px; }"
        ".i3 { width: 100px; height: 75px; }"
        "#blk { display: inline-block; width: 20px; height: 10px; }"
        "</style></head><body>"
        "<div class='g'><div id='b4'>ahem</div><div id='b5'><br><div style='display:inline-block;width:10px;height:50px;'></div></div></div>"
        "<div id='w'><div id='blk'></div><div class='ig'><div class='i1'></div><div class='i2'></div><div class='i3'></div></div></div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK);
    auto st = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(st.valid());
    GravityLayoutOptions lopts = gravity_layout_default_options();
    lopts.viewport_width_px = kViewportW;
    lopts.viewport_height_px = kViewportH;
    auto l = gravity::LayoutTree::compute(doc, st.handle(), &lopts);
    GRAVITY_TEST_CHECK(l.valid());

    auto box_of = [&](const char* sel) -> GravityLayoutBoxView {
        GravityLayoutBoxView v{};
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        if (n != GRAVITY_NODE_INVALID) (void)gravity_layout_get_box(l.handle(), l.box_for(n), &v);
        return v;
    };

    /* 1. Leading <br> creates a first line box whose baseline aligns with sibling text line. */
    const GravityLayoutBoxView b4 = box_of("#b4");
    const GravityLayoutBoxView b5 = box_of("#b5");
    GRAVITY_TEST_CHECK(std::fabs(b4.border_box.y - b5.border_box.y) <= kTolPx);

    /* 2. vertical-rl inline-grid over-offset selects baseline-aligned child (.i2 at x=75). */
    const GravityLayoutBoxView w = box_of("#w");
    const GravityLayoutBoxView blk = box_of("#blk");
    GRAVITY_TEST_CHECK(std::fabs((blk.border_box.x - w.border_box.x) - kExpectedVertBlackX) <= kTolPx);

    gravity_document_destroy(doc);
    return 0;
}

int test_vert_align_baselines_multicol_and_flex_wrap() {
    static constexpr float kTolPx = 1.0F;
    static constexpr float kMcExpectedGridW = 150.0F;
    static constexpr float kMcExpectedDivOffX = 105.0F;
    static constexpr float kMcExpectedBoxOffX = 10.0F;
    static constexpr float kMcExpectedBoxW = 130.0F;
    static constexpr float kFxExpectedGridW = 121.0F;
    static constexpr float kFxExpectedDivOffX = 70.0F;
    static constexpr float kFxExpectedBoxOffX = 10.0F;
    static constexpr float kFxExpectedBoxW = 95.0F;
    static constexpr float kFxExpectedLine1X = 50.0F;
    static constexpr float kFxExpectedLine2X = 15.0F;
    const std::string_view html =
        "<!DOCTYPE html><style>"
        ".t_mc { display:grid; grid-auto-flow:column; inline-size:200px; position:relative; line-height:0; margin:40px; padding:10px; writing-mode:vertical-rl; }"
        ".t_mc > div { font-size:20px; }"
        ".mc { columns:3; column-fill:auto; padding:10px; border:solid 10px; }"
        ".mc > div { break-inside:avoid; break-before:column; break-after:column; }"
        ".mc span, .t_mc span, .t_fx span { display:inline-block; width:1em; height:1em; }"
        ".t_fx { display:grid; grid-auto-flow:column; position:relative; line-height:0; font-size:20px; inline-size:200px; padding:10px; border:solid 3px; writing-mode:vertical-rl; }"
        ".fx { display:flex; border:solid 5px; padding:10px; }"
        "</style>"
        "<div id='mc_g' class='t_mc' style='align-items:first baseline;'>"
        "  <div id='mc_d'><span></span></div>"
        "  <div id='mc_b' class='mc'>"
        "    <div id='mc_c1' style='font-size:10px'><span></span><br><span></span><br><span></span></div>"
        "    <div id='mc_c2' style='font-size:30px'><span></span><br><span></span><br><span></span></div>"
        "    <div id='mc_c3' style='font-size:20px'><span></span><br><span></span><br><span></span></div>"
        "  </div>"
        "</div>"
        "<div id='fx_g' class='t_fx' style='align-items:first baseline;'>"
        "  <div id='fx_d'><span></span></div>"
        "  <div id='fx_b' class='fx' style='flex-wrap:wrap;inline-size:50px;'>"
        "    <div id='fx_i1' style='font-size:20px'><span></span></div>"
        "    <div id='fx_i2' style='font-size:30px'><span></span></div>"
        "    <div id='fx_i3' style='font-size:10px'><span></span></div>"
        "    <div id='fx_i4' style='font-size:35px'><span></span></div>"
        "  </div>"
        "</div>";
    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    auto st = gravity::StyleTree::resolve_document(doc);
    GravityLayoutOptions l_opts = gravity_layout_default_options();
    auto l = gravity::LayoutTree::compute(doc, st.handle(), &l_opts);
    auto box_of = [&](const char* sel) -> GravityLayoutBoxView {
        GravityLayoutBoxView v{};
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        if (n != GRAVITY_NODE_INVALID) (void)gravity_layout_get_box(l.handle(), l.box_for(n), &v);
        return v;
    };
    const auto mc_g = box_of("#mc_g");
    const auto mc_d = box_of("#mc_d");
    const auto mc_b = box_of("#mc_b");
    GRAVITY_TEST_CHECK(std::fabs(mc_g.border_box.width - kMcExpectedGridW) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs((mc_d.border_box.x - mc_g.border_box.x) - kMcExpectedDivOffX) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs((mc_b.border_box.x - mc_g.border_box.x) - kMcExpectedBoxOffX) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs(mc_b.border_box.width - kMcExpectedBoxW) <= kTolPx);

    const auto fx_g = box_of("#fx_g");
    const auto fx_d = box_of("#fx_d");
    const auto fx_b = box_of("#fx_b");
    const auto fx_i1 = box_of("#fx_i1");
    const auto fx_i3 = box_of("#fx_i3");
    GRAVITY_TEST_CHECK(std::fabs(fx_g.border_box.width - kFxExpectedGridW) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs((fx_d.border_box.x - (fx_g.border_box.x + fx_g.border.left)) - kFxExpectedDivOffX) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs((fx_b.border_box.x - (fx_g.border_box.x + fx_g.border.left)) - kFxExpectedBoxOffX) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs(fx_b.border_box.width - kFxExpectedBoxW) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs((fx_i1.border_box.x - fx_b.border_box.x) - kFxExpectedLine1X) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs((fx_i3.border_box.x - fx_b.border_box.x) - kFxExpectedLine2X) <= kTolPx);

    gravity_document_destroy(doc);
    return 0;
}

int test_vert_mixed_and_sideways_middle_baselines() {
    constexpr float kTolPx = 1.0F;
    constexpr float kVgmB6OffX = 15.0F;
    constexpr float kVgmB6W = 20.0F;
    constexpr float kVgmB7OffX = 0.0F;
    constexpr float kVgmB7W = 50.0F;
    constexpr float kVgmB8OffX = 8.0F;
    constexpr float kVgmB8W = 50.0F;
    constexpr float kVgsSidewaysB3OffX = 50.0F;
    constexpr float kVgsSidewaysB3W = 50.0F;
    constexpr float kVgsSidewaysB4W = 20.0F;
    constexpr float kVgsSidewaysB5W = 74.0F;
    constexpr float kVgsLrB6OffX = 13.0F;
    constexpr float kVgsLrB8OffX = 0.0F;
    const std::string_view html =
        "<!DOCTYPE html><style>"
        ".vg { display:grid; grid-auto-columns:1fr; position:relative; font:20px/1 Ahem; height:600px; }"
        ".vlr { writing-mode:vertical-lr; }"
        ".vrl { writing-mode:vertical-rl; }"
        ".bl { align-self:baseline; }"
        "</style>"
        "<div id='vg_m' class='vg vlr'>"
        "  <div id='mb6' class='bl' style='grid-row:1;grid-column:1'>ahem</div>"
        "  <div id='mb7' class='bl' style='grid-row:1;grid-column:2'><div style='display:inline-block;width:50px;height:1px'></div></div>"
        "  <div id='mb8' class='bl' style='grid-row:1;grid-column:3'><div style='display:inline-block;width:50px;height:1px;vertical-align:middle'></div></div>"
        "  <div style='grid-row:1;grid-column:4;width:100px'></div>"
        "</div>"
        "<div id='vg_s' class='vg vrl' style='text-orientation:sideways'>"
        "  <div id='sb4' class='bl' style='grid-row:1;grid-column:1'>ahem</div>"
        "  <div id='sb5' class='bl' style='grid-row:1;grid-column:2'><br><div style='display:inline-block;width:50px;height:1px'></div></div>"
        "  <div id='sb3' class='bl' style='grid-row:1;grid-column:3'><div style='display:inline-block;width:50px;height:1px;vertical-align:middle'></div></div>"
        "  <div style='grid-row:1;grid-column:4;width:100px'></div>"
        "</div>"
        "<div id='vg_slr' class='vg vlr' style='text-orientation:sideways'>"
        "  <div id='lb6' class='bl' style='grid-row:1;grid-column:1'>ahem</div>"
        "  <div id='lb7' class='bl' style='grid-row:1;grid-column:2'><div style='display:inline-block;width:50px;height:1px'></div></div>"
        "  <div id='lb8' class='bl' style='grid-row:1;grid-column:3'><div style='display:inline-block;width:50px;height:1px;vertical-align:middle'></div></div>"
        "  <div style='grid-row:1;grid-column:4;width:100px'></div>"
        "</div>";
    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    auto st = gravity::StyleTree::resolve_document(doc);
    GravityLayoutOptions l_opts = gravity_layout_default_options();
    auto l = gravity::LayoutTree::compute(doc, st.handle(), &l_opts);
    auto bo = [&](const char* sel) -> GravityLayoutBoxView {
        GravityLayoutBoxView v{};
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        if (n != GRAVITY_NODE_INVALID) (void)gravity_layout_get_box(l.handle(), l.box_for(n), &v);
        return v;
    };
    const auto vgm = bo("#vg_m"), mb6 = bo("#mb6"), mb7 = bo("#mb7"), mb8 = bo("#mb8");
    GRAVITY_TEST_CHECK(std::fabs((mb6.border_box.x - vgm.border_box.x) - kVgmB6OffX) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs(mb6.border_box.width - kVgmB6W) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs((mb7.border_box.x - vgm.border_box.x) - kVgmB7OffX) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs(mb7.border_box.width - kVgmB7W) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs((mb8.border_box.x - vgm.border_box.x) - kVgmB8OffX) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs(mb8.border_box.width - kVgmB8W) <= kTolPx);

    const auto vgs = bo("#vg_s"), sb4 = bo("#sb4"), sb5 = bo("#sb5"), sb3 = bo("#sb3");
    GRAVITY_TEST_CHECK(std::fabs(sb4.border_box.width - kVgsSidewaysB4W) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs(sb5.border_box.width - kVgsSidewaysB5W) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs(sb3.border_box.width - kVgsSidewaysB3W) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs((sb3.border_box.x - vgs.border_box.x) - kVgsSidewaysB3OffX) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs((sb4.border_box.x + sb4.border_box.width) -
                                 (sb5.border_box.x + sb5.border_box.width)) <= kTolPx);

    const auto vglr = bo("#vg_slr"), lb6 = bo("#lb6"), lb7 = bo("#lb7"), lb8 = bo("#lb8");
    GRAVITY_TEST_CHECK(std::fabs((lb6.border_box.x - vglr.border_box.x) - kVgsLrB6OffX) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs((lb7.border_box.x - vglr.border_box.x) - kVgsLrB6OffX) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs((lb8.border_box.x - vglr.border_box.x) - kVgsLrB8OffX) <= kTolPx);

    gravity_document_destroy(doc);
    return 0;
}

int test_grid_baseline_borderbox_last_span_cyclic_orth_and_table_lh() {
    static constexpr float kTolPx = 1.0F;
    static constexpr float kExpectedTableRowSumPx = 90.0F;
    static constexpr float kExpectedCyclicPctHPx = 43.0F;
    static constexpr float kExpectedCyclicOffYPx = 56.0F;
    static constexpr float kExpectedLastSpanBaseOffYPx = 40.0F;
    static constexpr float kExpectedVertSpan2dOffYPx = 30.0F;
    static constexpr float kExpectedVertSpan2dGridOffYPx = 10.0F;

    const std::string html =
        "<!doctype html><style>"
        "body{margin:0;}"
        "#tbl{border-spacing:0;border-collapse:collapse;font-size:16px;}"
        "#tbl td{border:1px solid blue;padding:5px;}"
        "#cyc{display:inline-grid;grid:minmax(0px,1fr)/auto 50px 100px;align-items:baseline;text-orientation:sideways;font:15px/1 Ahem;}"
        "#bwrap{font:10px/1 Ahem;position:relative;}"
        "#g7,#g8{display:inline-grid;grid-template-columns:50px 50px;grid-template-rows:50px 50px;width:150px;}"
        "#g7 .r1,#g8 .r1{grid-row:1;grid-column:1;}"
        "#g7 .lb,#g8 .b1{grid-row:1/3;grid-column:1;margin:10px 10px 10px 0;}"
        "#om{display:inline-grid;grid:min-content min-content/min-content;font:50px/1 Ahem;align-items:start;}"
        "#g2d{display:grid;grid-template-columns:repeat(4,auto);width:fit-content;align-items:baseline;justify-items:baseline;font:16px/1 Ahem;}"
        "#g2d span{border-width:2px 5px 8px 4px;border-style:solid;padding:6px 3px 7px 8px;margin:10px 6px 4px 12px;}"
        "</style>"
        "<table id='tbl'>"
        "<tr><td id='sc' rowspan='5'>B<br>B<br>B<br>B<br>B</td></tr>"
        "<tr id='r1'><td>a</td></tr>"
        "<tr id='r2' style='visibility:collapse'><td>b</td></tr>"
        "<tr id='r3'><td>c</td></tr>"
        "<tr id='r4'><td>d</td></tr>"
        "</table>"
        "<div id='cyc'>"
        "<div id='c1' style='font-size:30px;height:50%'>E</div>"
        "<div style='font-size:20px'>E</div>"
        "<div style='font-size:80px;height:80px;writing-mode:vertical-lr'>E</div>"
        "</div>"
        "<div id='bwrap'>"
        "<div id='g7'><div class='r1'></div><div class='lb' style='align-self:last baseline'></div></div>"
        "<div id='g8'><div class='b1'></div><div class='r1'></div></div>"
        "</div>"
        "<div id='om'>"
        "<div id='omv' style='writing-mode:vertical-lr;grid-row:1/3;grid-column:1'>XX X X</div>"
        "<div style='grid-row:1;grid-column:1'>X X</div>"
        "</div>"
        "<div id='g2d'>"
        "<span id='s20' style='writing-mode:vertical-lr;font:20px/1 Ahem;height:20px;padding-left:30px'>A<br>A</span>"
        "<span style='font:40px/1 Ahem;height:40px;writing-mode:vertical-lr'>A<br>A</span>"
        "</div>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    auto st = gravity::StyleTree::resolve_document(doc);
    GravityLayoutOptions l_opts = gravity_layout_default_options();
    auto l = gravity::LayoutTree::compute(doc, st.handle(), &l_opts);
    auto bo = [&](const char* sel) -> GravityLayoutBoxView {
        GravityLayoutBoxView v{};
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        if (n != GRAVITY_NODE_INVALID) (void)gravity_layout_get_box(l.handle(), l.box_for(n), &v);
        return v;
    };

    const auto sc = bo("#sc"), r1 = bo("#r1"), r3 = bo("#r3"), r4 = bo("#r4");
    const float rsum = std::round(r1.border_box.height) +
                       std::round(r3.border_box.height) +
                       std::round(r4.border_box.height);
    GRAVITY_TEST_CHECK(std::fabs(std::round(sc.border_box.height) - kExpectedTableRowSumPx) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs(std::round(sc.border_box.height) - rsum) <= 0.01F);

    const auto cyc = bo("#cyc"), c1 = bo("#c1");
    GRAVITY_TEST_CHECK(std::fabs((c1.border_box.y - cyc.border_box.y) - kExpectedCyclicOffYPx) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs(c1.border_box.height - kExpectedCyclicPctHPx) <= kTolPx);

    const auto g7 = bo("#g7"), bwrap = bo("#bwrap");
    GRAVITY_TEST_CHECK(std::fabs((g7.border_box.y - bwrap.border_box.y) - kExpectedLastSpanBaseOffYPx) <= kTolPx);

    constexpr float kDefaultOmvCols = 3.0F;
    constexpr float kDefaultOmvFontPx = 50.0F;
    const auto omv = bo("#omv");
    /* Spanned min-content rows derive 2x glyph vertical height so "XX X X" wraps to 3x50px = 150px. */
    static_assert(kDefaultOmvCols * kDefaultOmvFontPx == 150.0F);
    GRAVITY_TEST_CHECK(omv.border_box.width >= kDefaultOmvCols * kDefaultOmvFontPx - kTolPx);

    const auto g2d = bo("#g2d"), s20 = bo("#s20");
    GRAVITY_TEST_CHECK(std::fabs((s20.border_box.y - g2d.border_box.y) - kExpectedVertSpan2dOffYPx) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs((bo("#g2d span:nth-child(2)").border_box.y - g2d.border_box.y) -
                                 kExpectedVertSpan2dGridOffYPx) <= kTolPx);

    gravity_document_destroy(doc);
    return 0;
}

int test_grid_orthogonal_row_col_row_rerun_and_definite_baseline_cap() {
    constexpr float kViewportPx = 600.0F;
    constexpr float kTolPx = 1.0F;
    constexpr float kG1BlueWidthPx = 20.0F;
    constexpr float kG1BlueHeightPx = 105.0F;
    constexpr float kG1MagOffsetXPx = 180.0F;
    constexpr float kG1MagWidthPx = 120.0F;
    constexpr float kG1MagHeightPx = 60.0F;
    constexpr float kG1OrgOffsetYPx = 105.0F;
    constexpr float kG1OrgHeightPx = 95.0F;
    constexpr float kG2MagOffsetXPx = 35.0F;
    constexpr float kG2MagWidthPx = 265.0F;
    constexpr float kG2OrgWidthPx = 100.0F;
    constexpr float kG2OrgHeightPx = 170.0F;
    constexpr float kG5BlueHeightPx = 115.0F;
    constexpr float kG5MagWidthPx = 280.0F;
    constexpr float kG5OrgHeightPx = 170.0F;
    constexpr float kDefBaseItem3OffsetXPx = 175.0F;
    constexpr float kDefBaseItem2OffsetXPx = 35.0F;

    const std::string html =
        "<!doctype html><html><body style='margin:0'>"
        "<div id='g1' style='display:grid;width:300px;height:200px;align-items:start;justify-items:start;font:10px/1 Ahem'>"
        "  <div id='g1b' style='writing-mode:vertical-lr;grid-row:1;grid-column:1'>XX XXX X XXX XX</div>"
        "  <div id='g1m' style='grid-row:1;grid-column:3'>XXXX XX X XX XX X XXX XX XXXXX XXX XXX XX X XXX XX XXX X XXX XX XX</div>"
        "  <div id='g1o' style='writing-mode:vertical-lr;grid-row:2;grid-column:2'>XXX X XXX XXX XXX XX X XXXXX XXX XX X XXXXX XX X XX XX X XXX XXX XXX XX X XXXX XXX XXX XXX XX X XXX XX XXXXX XXX XXX XX X XXX XX XXX  XXX XXX XX X XXX XX X XXX XX XX</div>"
        "</div>"
        "<div id='g2' style='display:grid;width:300px;height:200px;align-items:start;justify-items:start;font:10px/1 Ahem'>"
        "  <div id='g2b' style='writing-mode:vertical-lr;grid-row:1/3;grid-column:1'>XX XXX X XXX XX</div>"
        "  <div id='g2m' style='grid-row:1;grid-column:3'>XXXX XX X XX XX X XXX XX XXXXX XXX XXX XX X XXX XX XXX X XXX XX XX</div>"
        "  <div id='g2o' style='writing-mode:vertical-lr;grid-row:2;grid-column:2/4'>XXX X XXX XXX XXX XX X XXXXX XXX XX X XXXXX XX X XX XX X XXX XXX XXX XX X XXXX XXX XXX XXX XX X XXX XX XXXXX XXX XXX XX X XXX XX XXX  XXX XXX XX X XXX XX X XXX XX XX</div>"
        "</div>"
        "<div id='g5' style='display:grid;width:300px;height:200px;align-items:start;justify-items:start;font:10px/1 Ahem'>"
        "  <div id='g5b' style='writing-mode:vertical-lr;grid-row:1/3;grid-column:1'>XX XXX X XXX XX</div>"
        "  <div id='g5m' style='grid-row:1;grid-column:2'>XXXX XX X XX XX X XXX XX XXXXX XXX XXX XX X XXX XX XXX X XXX XX XX</div>"
        "  <div id='g5o' style='writing-mode:vertical-lr;grid-row:2/4;grid-column:2/3'>XXX X XXX XXX XXX XX X XXXXX XXX XX X XXXXX XX X XX XX X XXX XXX XXX XX X XXXX XXX XXX XXX XX X XXX XX XXXXX XXX XXX XX X XXX XX XXX  XXX XXX XX X XXX XX X XXX XX XX</div>"
        "</div>"
        "<div id='cb' style='display:inline-grid;justify-items:baseline;grid-template-rows:100px 100px;width:200px;text-orientation:sideways;font:15px/1 Ahem'>"
        "  <div style='grid-row:1;grid-column:1;writing-mode:vertical-lr;font-size:50px;padding-left:25px'>E</div>"
        "  <div id='cb2' style='grid-row:2;grid-column:1'>EE E EE EEEE E EE EEE EE E</div>"
        "  <div id='cb3' style='grid-row:1/3;grid-column:2;width:25px'></div>"
        "</div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    auto st = gravity::StyleTree::resolve_document(doc);
    GravityLayoutOptions opts = gravity_layout_default_options();
    opts.viewport_width_px = kViewportPx;
    opts.viewport_height_px = kViewportPx;
    opts.text_port.measure_text = wpt100_ahem_measure;
    auto l = gravity::LayoutTree::compute(doc, st.handle(), &opts);
    GRAVITY_TEST_CHECK(l.valid());
    auto bo = [&](const char* sel) -> GravityLayoutBoxView {
        GravityLayoutBoxView v{};
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        if (n != GRAVITY_NODE_INVALID) (void)gravity_layout_get_box(l.handle(), l.box_for(n), &v);
        return v;
    };

    const auto g1 = bo("#g1"), g1b = bo("#g1b"), g1m = bo("#g1m"), g1o = bo("#g1o");
    GRAVITY_TEST_CHECK(std::fabs(g1b.border_box.width - kG1BlueWidthPx) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs(g1b.border_box.height - kG1BlueHeightPx) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs((g1m.border_box.x - g1.border_box.x) - kG1MagOffsetXPx) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs(g1m.border_box.width - kG1MagWidthPx) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs(g1m.border_box.height - kG1MagHeightPx) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs((g1o.border_box.y - g1.border_box.y) - kG1OrgOffsetYPx) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs(g1o.border_box.height - kG1OrgHeightPx) <= kTolPx);

    const auto g2 = bo("#g2"), g2m = bo("#g2m"), g2o = bo("#g2o");
    GRAVITY_TEST_CHECK(std::fabs((g2m.border_box.x - g2.border_box.x) - kG2MagOffsetXPx) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs(g2m.border_box.width - kG2MagWidthPx) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs(g2o.border_box.width - kG2OrgWidthPx) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs(g2o.border_box.height - kG2OrgHeightPx) <= kTolPx);

    const auto g5b = bo("#g5b"), g5m = bo("#g5m"), g5o = bo("#g5o");
    GRAVITY_TEST_CHECK(std::fabs(g5b.border_box.height - kG5BlueHeightPx) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs(g5m.border_box.width - kG5MagWidthPx) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs(g5o.border_box.height - kG5OrgHeightPx) <= kTolPx);

    const auto cb = bo("#cb"), cb2 = bo("#cb2"), cb3 = bo("#cb3");
    GRAVITY_TEST_CHECK(std::fabs((cb2.border_box.x - cb.border_box.x) - kDefBaseItem2OffsetXPx) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs((cb3.border_box.x - cb.border_box.x) - kDefBaseItem3OffsetXPx) <= kTolPx);

    gravity_document_destroy(doc);
    return 0;
}

int test_flex_intrinsic_height_bounds_and_grid_max_size_padding() {
    static constexpr float kVpW = 800.0F;
    static constexpr float kVpH = 600.0F;
    static constexpr float kTolPx = 1.0F;
    static constexpr float kFlexSingleHPx = 45.0F;
    static constexpr float kFlexColWrapMinHPx = 70.0F;
    static constexpr float kFlexColWrapMaxHPx = 130.0F;
    static constexpr float kGridPadPctHPx = 160.0F;

    static constexpr std::string_view kHtml =
        "<!doctype html><html><head><style>"
        "body{margin:0;}"
        ".fx{display:inline-flex;border:5px solid black;}"
        ".fx > div{width:25px;height:25px;border:5px solid gray;}"
        ".min{height:0;min-height:min-content;}"
        ".max{height:200px;max-height:min-content;}"
        ".wrap_c{flex-flow:column wrap;}"
        ".wrap_c > div{width:25px;height:50px;border:5px solid gray;flex-shrink:0;}"
        ".gm{display:grid;grid:repeat(auto-fill,50px)/repeat(auto-fill,100px);"
        "max-width:300px;max-height:200px;box-sizing:border-box;padding:10%;}"
        ".gi{grid-column:-2;grid-row:-2;background:lime;}"
        "</style></head><body>"
        "<div id='fmin' class='fx min'><div></div></div>"
        "<div id='fmax' class='fx max'><div></div></div>"
        "<div id='fcmin' class='fx min wrap_c'><div></div><div></div></div>"
        "<div id='fcmax' class='fx max wrap_c'><div></div><div></div></div>"
        "<div style='width:min-content'><div id='gm' class='gm'><div class='gi'>x</div></div></div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK);
    auto st = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(st.valid());
    GravityLayoutOptions opts = gravity_layout_default_options();
    opts.viewport_width_px = kVpW;
    opts.viewport_height_px = kVpH;
    auto lt = gravity::LayoutTree::compute(doc, st.handle(), &opts);
    GRAVITY_TEST_CHECK(lt.valid());

    auto h_of = [&](const char* sel) -> float {
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        GravityLayoutBoxView bv{};
        if (n == GRAVITY_NODE_INVALID || !gravity_layout_get_box(lt.handle(), lt.box_for(n), &bv)) {
            return -1.0F;
        }
        return bv.border_box.height;
    };

    const float fmin_h = h_of("#fmin");
    const float fmax_h = h_of("#fmax");
    const float fcmin_h = h_of("#fcmin");
    const float fcmax_h = h_of("#fcmax");
    const float gm_h = h_of("#gm");
    GRAVITY_TEST_CHECK(std::fabs(fmin_h - kFlexSingleHPx) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs(fmax_h - kFlexSingleHPx) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs(fcmin_h - kFlexColWrapMinHPx) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs(fcmax_h - kFlexColWrapMaxHPx) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs(gm_h - kGridPadPctHPx) <= kTolPx);

    gravity_document_destroy(doc);
    return 0;
}

int test_line_clamp_baselines_horz_and_vertical() {
    static constexpr float kVpW = 800.0F;
    static constexpr float kVpH = 600.0F;
    static constexpr float kTolPx = 1.0F;
    static constexpr float kHorzLastOffsetYPx = 110.0F;
    static constexpr float kVrlFirstOffsetXPx = 105.0F;
    static constexpr float kVrlLastOffsetXPx = 25.0F;
    static constexpr float kVlrFirstOffsetXPx = 25.0F;
    static constexpr float kVlrLastOffsetXPx = 105.0F;

    static constexpr std::string_view kHtml =
        "<!doctype html><html><head><style>"
        "body{margin:0;}"
        ".t{display:flex;inline-size:100px;position:relative;line-height:0;padding:10px;}"
        ".t > div{font-size:30px;}"
        ".lc{display:-webkit-box;-webkit-box-orient:vertical;-webkit-line-clamp:3;"
        "line-clamp:3 no-ellipsis;border:solid 10px;font-size:40px !important;overflow:hidden;}"
        "span{display:inline-block;width:1em;height:1em;}"
        ".vrl{writing-mode:vertical-rl;}"
        ".vlr{writing-mode:vertical-lr;}"
        "</style></head><body>"
        "<div id='th' class='t' style='align-items:last baseline'>"
        "  <div id='ph'><span></span></div>"
        "  <div class='lc'><span></span><br><span></span><br><span></span><br><span></span><br><span></span></div>"
        "</div>"
        "<div id='tvrl1' class='t vrl' style='align-items:first baseline'>"
        "  <div id='pvrl1'><span></span></div>"
        "  <div class='lc'><span></span><div><span></span><br><span></span><br><span></span><br><span></span></div></div>"
        "</div>"
        "<div id='tvrl2' class='t vrl' style='align-items:last baseline'>"
        "  <div id='pvrl2'><span></span></div>"
        "  <div class='lc'><span></span><div><span></span><br><span></span><br><span></span><br><span></span></div></div>"
        "</div>"
        "<div id='tvlr1' class='t vlr' style='align-items:first baseline'>"
        "  <div id='pvlr1'><span></span></div>"
        "  <div class='lc'><span></span><div><span></span><br><span></span><br><span></span><br><span></span></div></div>"
        "</div>"
        "<div id='tvlr2' class='t vlr' style='align-items:last baseline'>"
        "  <div id='pvlr2'><span></span></div>"
        "  <div class='lc'><span></span><div><span></span><br><span></span><br><span></span><br><span></span></div></div>"
        "</div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK);
    auto st = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(st.valid());
    GravityLayoutOptions opts = gravity_layout_default_options();
    opts.viewport_width_px = kVpW;
    opts.viewport_height_px = kVpH;
    auto lt = gravity::LayoutTree::compute(doc, st.handle(), &opts);
    GRAVITY_TEST_CHECK(lt.valid());

    auto bo = [&](const char* sel) -> GravityLayoutBoxView {
        GravityLayoutBoxView bv{};
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        if (n != GRAVITY_NODE_INVALID) (void)gravity_layout_get_box(lt.handle(), lt.box_for(n), &bv);
        return bv;
    };

    GRAVITY_TEST_CHECK(std::fabs((bo("#ph").border_box.y - bo("#th").border_box.y) - kHorzLastOffsetYPx) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs((bo("#pvrl1").border_box.x - bo("#tvrl1").border_box.x) - kVrlFirstOffsetXPx) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs((bo("#pvrl2").border_box.x - bo("#tvrl2").border_box.x) - kVrlLastOffsetXPx) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs((bo("#pvlr1").border_box.x - bo("#tvlr1").border_box.x) - kVlrFirstOffsetXPx) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs((bo("#pvlr2").border_box.x - bo("#tvlr2").border_box.x) - kVlrLastOffsetXPx) <= kTolPx);

    gravity_document_destroy(doc);
    return 0;
}

int test_table_width_redistribution_and_empty_baseline_rules() {
    static constexpr float kVpW = 800.0F;
    static constexpr float kVpH = 600.0F;
    static constexpr float kTolPx = 1.0F;
    static constexpr float kColAutoExpectedW = 120.0F;
    static constexpr float kColPctExpectedW = 55.0F;
    static constexpr float kInlineTblExpectedH = 50.0F;
    static constexpr float kNormEmptyTblExpectedH = 50.0F;
    static constexpr float kAfterRowspanExpectedY = 15.0F;

    static constexpr std::string_view kHtml =
        "<!doctype html><html><head><style>"
        "body { margin: 0; }"
        ".twr td { padding: 0; }"
        ".twr div { height: 10px; }"
        ".itbl { display: inline-table; border: 15px solid green; width: 0; height: 0; vertical-align: baseline; border-spacing: 0; }"
        ".itbl td { padding: 4px; }"
        ".cbox { position: relative; font: 50px/1 monospace; height: 100px; }"
        "</style></head><body>"
        "<table id='t4' class='twr' style='width:max-content; border-spacing:0'><tr>"
        "<td id='t4_c0'><div style='display:inline-block;width:50px'></div><div style='display:inline-block;width:50px'></div></td>"
        "<td style='width:100px'><div style='display:inline-block;width:50px'></div><div style='display:inline-block;width:25px'></div></td>"
        "<td id='t4_c2' style='width:20%'><div style='display:inline-block;width:50px'></div><div style='display:inline-block;width:25px'></div></td>"
        "</tr></table>"
        "<div class='cbox'>Xp<table id='it1' class='itbl'><tr style='height:20px'></tr><tr></tr></table></div>"
        "<div id='c2' class='cbox'>Xp<table class='itbl'>"
        "<tr><td rowspan='2' style='height:80px'></td><td></td></tr>"
        "<tr><td></td></tr>"
        "</table><div id='after_rs' style='display:inline-block'>pX</div></div>"
        "<div id='norm_empty' style='display:table; min-width:50px; height:50px;'>"
        "<div style='display:table-row; height:100px;'></div></div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK);
    auto st = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(st.valid());
    GravityLayoutOptions opts = gravity_layout_default_options();
    opts.viewport_width_px = kVpW;
    opts.viewport_height_px = kVpH;
    auto lt = gravity::LayoutTree::compute(doc, st.handle(), &opts);
    GRAVITY_TEST_CHECK(lt.valid());

    auto bo = [&](const char* sel) -> GravityLayoutBoxView {
        GravityLayoutBoxView bv{};
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        if (n != GRAVITY_NODE_INVALID) (void)gravity_layout_get_box(lt.handle(), lt.box_for(n), &bv);
        return bv;
    };

    GRAVITY_TEST_CHECK(std::fabs(bo("#t4_c0").border_box.width - kColAutoExpectedW) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs(bo("#t4_c2").border_box.width - kColPctExpectedW) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs(bo("#it1").border_box.height - kInlineTblExpectedH) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs(bo("#norm_empty").border_box.height - kNormEmptyTblExpectedH) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs((bo("#after_rs").border_box.y - bo("#c2").border_box.y) -
                                 kAfterRowspanExpectedY) <= kTolPx);

    gravity_document_destroy(doc);

    /* Grid Lanes L3: auto-placed span-1 items contribute virtually to non-definite baseline tracks */
    static constexpr float kGlExpectedH = 128.0F;
    static constexpr std::string_view kGlHtml =
        "<!doctype html><html><head><style>"
        "body { margin: 0; }"
        ".gl { display: grid-lanes; width: 300px; align-items: baseline; line-height: 1; "
        "grid-template-rows: minmax(0px, auto) 30px minmax(0px, auto); }"
        "</style></head><body><div id='gl' class='gl'>"
        "<div style='font-size:20px;width:60px'>E</div>"
        "<div style='font-size:20px;width:60px'>E</div>"
        "<div style='font-size:30px;width:60px'>E</div>"
        "<div style='font-size:40px;padding-top:25px;width:60px;grid-row:span 2'>E</div>"
        "<div style='font-size:20px;padding-bottom:5px;width:60px;grid-row:3'>E</div>"
        "</div></body></html>";
    GravityDocument* gl_doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kGlHtml.data(), kGlHtml.size(), nullptr, &gl_doc) == GRAVITY_OK);
    auto gl_st = gravity::StyleTree::resolve_document(gl_doc);
    GRAVITY_TEST_CHECK(gl_st.valid());
    auto gl_lt = gravity::LayoutTree::compute(gl_doc, gl_st.handle(), &opts);
    GRAVITY_TEST_CHECK(gl_lt.valid());
    GravityLayoutBoxView gl_bv{};
    const GravityNodeId gl_n = gravity::CssSelector::parse("#gl").query_first(gl_doc);
    GRAVITY_TEST_CHECK(gravity_layout_get_box(gl_lt.handle(), gl_lt.box_for(gl_n), &gl_bv));
    GRAVITY_TEST_CHECK(std::fabs(gl_bv.border_box.height - kGlExpectedH) <= kTolPx);
    gravity_document_destroy(gl_doc);
    return 0;
}

int test_faz_a_d_position_area_try_fallbacks_stretch_and_overflow() {
    static constexpr float kVpW = 400.0F;
    static constexpr float kVpH = 400.0F;
    static constexpr float kTolPx = 0.5F;
    /* Container 200x200 at (0,0); in-flow anchor at (50,60) size 40x30 -> anchor bottom=90, right=90. */
    static constexpr float kPaLeftTopExpectedX = 30.0F;   /* anchor.x(50) - w(20) = 30 (default anchor-end align) */
    static constexpr float kPaLeftTopExpectedY = 40.0F;   /* anchor.y(60) - h(20) = 40 */
    static constexpr float kTryFlipExpectedX = 90.0F;     /* top left overflows left (w=80 > 50) -> flip-inline -> right track [90,200] */
    static constexpr float kTryFlipExpectedY = 40.0F;
    /* Vertical-rl stretch block-axis margins:
       - inside BFC (abspos) parent width=200 -> margins do not collapse -> 200 - 20 - 10 = 170;
       - inside non-BFC normal block parent width=200 (no padding/border) -> margins collapse -> 200. */
    static constexpr float kStretchVrlBfcExpectedW = 170.0F;
    static constexpr float kStretchVrlCollapseExpectedW = 200.0F;

    static constexpr std::string_view kHtml =
        "<!doctype html><html><head><style>"
        "body { margin: 0; }"
        "#oof_cb { position: absolute; left: 0; top: 0; width: 200px; height: 200px; }"
        "#anc { margin-left: 50px; margin-top: 60px; width: 40px; height: 30px; anchor-name: --a; }"
        "#pa_tl { position: absolute; position-anchor: --a; position-area: top left; width: 20px; height: 20px; }"
        "#pa_fb { position: absolute; position-anchor: --a; position-area: top left; width: 80px; height: 20px; position-try-fallbacks: flip-inline; }"
        "#vrl_cb { position: absolute; left: 0; top: 210px; width: 200px; height: 100px; writing-mode: vertical-rl; }"
        "#vrl_st { width: stretch; height: 40px; margin-right: 20px; margin-left: 10px; }"
        "#vrl_norm { width: 200px; height: 100px; writing-mode: vertical-rl; }"
        "#vrl_st_col { width: stretch; height: 40px; margin-right: 20px; margin-left: 10px; }"
        "#mc { position: absolute; left: 210px; top: 0; width: 120px; column-count: 2; column-gap: 10px; font-size: 16px; line-height: 20px; }"
        "#fl { position: absolute; left: 210px; top: 210px; width: 60px; font-size: 16px; line-height: 20px; }"
        "#fl::first-line { color: rgb(0, 128, 0); }"
        "</style></head><body>"
        "<div id='oof_cb'><div id='anc'></div><div id='pa_tl'></div><div id='pa_fb'></div></div>"
        "<div id='vrl_cb'><div id='vrl_st'></div></div>"
        "<div id='vrl_norm'><div id='vrl_st_col'></div></div>"
        "<div id='mc'>alpha beta gamma delta epsilon zeta eta theta</div>"
        "<div id='fl'>one two three four five six</div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK);
    auto st = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(st.valid());
    GravityLayoutOptions opts = gravity_layout_default_options();
    opts.viewport_width_px = kVpW;
    opts.viewport_height_px = kVpH;
    auto lt = gravity::LayoutTree::compute(doc, st.handle(), &opts);
    GRAVITY_TEST_CHECK(lt.valid());

    auto bv_of = [&](const char* sel) -> GravityLayoutBoxView {
        GravityLayoutBoxView bv{};
        const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
        if (n != GRAVITY_NODE_INVALID) (void)gravity_layout_get_box(lt.handle(), lt.box_for(n), &bv);
        return bv;
    };

    const GravityLayoutBoxView tl = bv_of("#pa_tl");
    GRAVITY_TEST_CHECK(std::fabs(tl.border_box.x - kPaLeftTopExpectedX) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs(tl.border_box.y - kPaLeftTopExpectedY) <= kTolPx);

    const GravityLayoutBoxView fb = bv_of("#pa_fb");
    GRAVITY_TEST_CHECK(std::fabs(fb.border_box.x - kTryFlipExpectedX) <= kTolPx);
    GRAVITY_TEST_CHECK(std::fabs(fb.border_box.y - kTryFlipExpectedY) <= kTolPx);

    const GravityLayoutBoxView vst = bv_of("#vrl_st");
    GRAVITY_TEST_CHECK(std::fabs(vst.border_box.width - kStretchVrlBfcExpectedW) <= kTolPx);
    const GravityLayoutBoxView vst_col = bv_of("#vrl_st_col");
    GRAVITY_TEST_CHECK(std::fabs(vst_col.border_box.width - kStretchVrlCollapseExpectedW) <= kTolPx);

    /* Multicol line-splitting & ::first-line synthetic box growth must keep boxes valid without UAF. */
    const GravityLayoutBoxView mc = bv_of("#mc");
    const GravityLayoutBoxView fl = bv_of("#fl");
    GRAVITY_TEST_CHECK(mc.border_box.height > 0.0F);
    GRAVITY_TEST_CHECK(fl.border_box.height > 0.0F);

    gravity_document_destroy(doc);
    return 0;
}

int test_visual_parity_layout_transforms_flex_shadow_and_markers() {
    static constexpr float kVpW = 1000.0F;
    static constexpr float kVpH = 600.0F;
    static constexpr float kTolPx = 1.0F;
    static constexpr float kClassicScrollbarPx = static_cast<float>(GRAVITY_CLASSIC_SCROLLBAR_PX);
    static constexpr float kExpectedStableIcbW = kVpW - kClassicScrollbarPx;
    static constexpr float kExpectedBothIcbW = kVpW - 2.0F * kClassicScrollbarPx;
    static constexpr float kFlexChildNaturalH = 40.0F;
    static constexpr float kCenterParentW = 400.0F;
    static constexpr float kCenterBtnW = 100.0F;
    static constexpr float kExpectedBtnX = (kCenterParentW - kCenterBtnW) * 0.5F;
    static constexpr float kInlinePadLR = 10.0F;
    static constexpr float kInlineExpectedMaxPadX = 2.0F * kInlinePadLR;
    static constexpr uint32_t kShadowVpW = 120U;
    static constexpr uint32_t kShadowVpH = 120U;
    static constexpr size_t kRgbaStride = 4U;
    static constexpr uint8_t kWhiteMin = 245U;
    static constexpr uint8_t kRedShadowMin = 180U;
    static constexpr uint8_t kRedShadowOtherMax = 30U;

    /* 1. CSS Overflow 4 §2.3 root scrollbar-gutter: stable & stable both-edges ICB width & x-offset */
    {
        const std::string_view html_stable =
            "<!doctype html><html style='scrollbar-gutter:stable;'><body style='margin:0;'>"
            "<div id='f' style='height:20px;'></div></body></html>";
        GravityDocument* doc = nullptr;
        GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html_stable.data(), html_stable.size(), nullptr, &doc) == GRAVITY_OK);
        GravityCssResolveOptions copts = gravity_css_default_resolve_options();
        copts.viewport_width_px = kVpW;
        copts.viewport_height_px = kVpH;
        GravityStyleTree* st = nullptr;
        GRAVITY_TEST_CHECK(gravity_css_resolve_document_styles(doc, nullptr, 0U, &copts, nullptr, &st) == GRAVITY_OK && st != nullptr);
        GravityLayoutOptions lopts = gravity_layout_default_options();
        lopts.viewport_width_px = kVpW;
        lopts.viewport_height_px = kVpH;
        auto lt = gravity::LayoutTree::compute(doc, st, &lopts);
        GravityLayoutBoxView bv{};
        const GravityNodeId fn = gravity::CssSelector::parse("#f").query_first(doc);
        GRAVITY_TEST_CHECK(gravity_layout_get_box(lt.handle(), lt.box_for(fn), &bv));
        GRAVITY_TEST_CHECK(std::fabs(bv.border_box.x) <= kTolPx);
        GRAVITY_TEST_CHECK(std::fabs(bv.border_box.width - kExpectedStableIcbW) <= kTolPx);
        gravity_css_style_tree_destroy(st);
        gravity_document_destroy(doc);
    }
    {
        const std::string_view html_both =
            "<!doctype html><html style='scrollbar-gutter:stable both-edges;'><body style='margin:0;'>"
            "<div id='f' style='height:20px;'></div></body></html>";
        GravityDocument* doc = nullptr;
        GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html_both.data(), html_both.size(), nullptr, &doc) == GRAVITY_OK);
        GravityCssResolveOptions copts = gravity_css_default_resolve_options();
        copts.viewport_width_px = kVpW;
        copts.viewport_height_px = kVpH;
        GravityStyleTree* st = nullptr;
        GRAVITY_TEST_CHECK(gravity_css_resolve_document_styles(doc, nullptr, 0U, &copts, nullptr, &st) == GRAVITY_OK && st != nullptr);
        GravityLayoutOptions lopts = gravity_layout_default_options();
        lopts.viewport_width_px = kVpW;
        lopts.viewport_height_px = kVpH;
        auto lt = gravity::LayoutTree::compute(doc, st, &lopts);
        GravityLayoutBoxView bv{};
        const GravityNodeId fn = gravity::CssSelector::parse("#f").query_first(doc);
        GRAVITY_TEST_CHECK(gravity_layout_get_box(lt.handle(), lt.box_for(fn), &bv));
        GRAVITY_TEST_CHECK(std::fabs(bv.border_box.x - kClassicScrollbarPx) <= kTolPx);
        GRAVITY_TEST_CHECK(std::fabs(bv.border_box.width - kExpectedBothIcbW) <= kTolPx);
        gravity_css_style_tree_destroy(st);
        gravity_document_destroy(doc);
    }

    /* 2. Indefinite column-flex height:auto; max-height non-stretch, <button> margin:0 auto,
          single GRAVITY_BOX_INLINE padding, percentage translateY(-50%), multi-line underline & list markers */
    {
        const std::string_view html =
            "<!doctype html><html><head><style>"
            "body { margin: 0; font-size: 16px; line-height: 20px; }"
            "#col { display: flex; flex-direction: column; max-height: 300px; width: 200px; }"
            "#col_child { flex: 1 0 auto; height: 40px; }"
            "#wrap { width: 400px; }"
            "#btn { display: block; width: 100px; margin: 0 auto; padding: 0; border: 0; }"
            "#inl { padding: 0 10px; border: 0; }"
            "#pct_tr { position: absolute; left: 10px; top: 200px; width: 80px; height: 100px; "
            "  background: rgb(0, 128, 0); transform: translateY(-50%); }"
            "#wrap_u { width: 90px; }"
            "#wrap_u a { text-decoration: underline; }"
            "#ul { list-style-type: disc; padding-left: 30px; }"
            "#ol { list-style-type: decimal; padding-left: 30px; }"
            "</style></head><body>"
            "<div id='col'><div id='col_child'></div></div>"
            "<div id='wrap'><button id='btn'>Go</button></div>"
            "<div><span id='inl'>AB</span></div>"
            "<div id='pct_tr'></div>"
            "<div id='wrap_u'><a href='#'>alpha beta gamma delta epsilon</a></div>"
            "<ul id='ul'><li>Item</li></ul>"
            "<ol id='ol'><li>First</li></ol>"
            "</body></html>";
        GravityDocument* doc = nullptr;
        GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
        auto st = gravity::StyleTree::resolve_document(doc);
        GravityLayoutOptions lopts = gravity_layout_default_options();
        lopts.viewport_width_px = kVpW;
        lopts.viewport_height_px = kVpH;
        auto lt = gravity::LayoutTree::compute(doc, st.handle(), &lopts);

        auto box_of = [&](const char* sel) -> GravityLayoutBoxView {
            GravityLayoutBoxView v{};
            const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
            if (n != GRAVITY_NODE_INVALID) (void)gravity_layout_get_box(lt.handle(), lt.box_for(n), &v);
            return v;
        };

        /* Indefinite column-flex height:auto;max-height:300px stays at natural child height 40px */
        const GravityLayoutBoxView col = box_of("#col");
        const GravityLayoutBoxView child = box_of("#col_child");
        GRAVITY_TEST_CHECK(std::fabs(col.border_box.height - kFlexChildNaturalH) <= kTolPx);
        GRAVITY_TEST_CHECK(std::fabs(child.border_box.height - kFlexChildNaturalH) <= kTolPx);

        /* <button style="display:block;width:100px;margin:0 auto"> centers at x=150 */
        const GravityLayoutBoxView btn = box_of("#btn");
        GRAVITY_TEST_CHECK(std::fabs(btn.border_box.x - kExpectedBtnX) <= kTolPx);

        /* GRAVITY_BOX_INLINE padding applied once (border_box.width - content_box.width == 20px) */
        const GravityLayoutBoxView inl = box_of("#inl");
        GRAVITY_TEST_CHECK(std::fabs((inl.border_box.width - inl.content_box.width) - kInlineExpectedMaxPadX) <= kTolPx);

        /* Display list: percentage translateY(-50%) on 100px box -> translate dy=-50;
           multi-line underlined link emits >= 2 GRAVITY_PAINT_TEXT_DECORATION commands;
           outside list markers emit decimal "1." and disc marker. */
        GravityDisplayList* dl = nullptr;
        GRAVITY_TEST_CHECK(gravity_paint_build_display_list(lt.handle(), nullptr, &dl) == GRAVITY_OK &&
                           dl != nullptr);
        bool saw_pct_translate = false;
        size_t underline_cmd_count = 0U;
        bool saw_decimal_marker = false;
        const size_t ncmd = gravity_display_list_command_count(dl);
        for (size_t i = 0U; i < ncmd; ++i) {
            GravityPaintCommand cmd{};
            if (!gravity_display_list_get_command(dl, i, &cmd)) continue;
            if (cmd.kind == GRAVITY_PAINT_PUSH_TRANSFORM &&
                std::fabs(cmd.transform.ty - (-50.0F)) <= kTolPx) {
                saw_pct_translate = true;
            } else if (cmd.kind == GRAVITY_PAINT_TEXT_DECORATION) {
                ++underline_cmd_count;
            } else if (cmd.kind == GRAVITY_PAINT_DRAW_TEXT && cmd.text.data != nullptr) {
                const std::string_view tv(cmd.text.data, cmd.text.length);
                if (tv.find("1.") != std::string_view::npos) saw_decimal_marker = true;
            }
        }
        GRAVITY_TEST_CHECK(saw_pct_translate);
        GRAVITY_TEST_CHECK(underline_cmd_count >= 2U);
        GRAVITY_TEST_CHECK(saw_decimal_marker);

        gravity_display_list_destroy(dl);
        gravity_document_destroy(doc);
    }

    /* 3. CSS Backgrounds 3 §7.1.1 outer box-shadow border-box interior cutout */
    {
        const std::string_view html =
            "<!doctype html><html><body style='margin:0;background:#ffffff;'>"
            "<div style='position:absolute;left:20px;top:20px;width:60px;height:40px;"
            "background:transparent;box-shadow:0 8px 0 0 rgb(220,0,0);'></div>"
            "</body></html>";
        GravityDocument* doc = nullptr;
        GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
        GravityCssResolveOptions copts = gravity_css_default_resolve_options();
        copts.viewport_width_px = static_cast<float>(kShadowVpW);
        copts.viewport_height_px = static_cast<float>(kShadowVpH);
        GravityStyleTree* st = nullptr;
        GRAVITY_TEST_CHECK(gravity_css_resolve_document_styles(doc, nullptr, 0U, &copts, nullptr, &st) == GRAVITY_OK && st != nullptr);
        GravityLayoutOptions lopts = gravity_layout_default_options();
        lopts.viewport_width_px = static_cast<float>(kShadowVpW);
        lopts.viewport_height_px = static_cast<float>(kShadowVpH);
        auto lt = gravity::LayoutTree::compute(doc, st, &lopts);
        GravityDisplayList* dl = nullptr;
        GRAVITY_TEST_CHECK(gravity_paint_build_display_list(lt.handle(), nullptr, &dl) == GRAVITY_OK);
        GravityFramebuffer* fb = nullptr;
        GRAVITY_TEST_CHECK(gravity_framebuffer_create(kShadowVpW, kShadowVpH, nullptr, &fb) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(gravity_paint_rasterize(dl, nullptr, fb) == GRAVITY_OK);
        size_t fb_len = 0U;
        const uint8_t* px = gravity_framebuffer_pixels(fb, &fb_len);
        GRAVITY_TEST_CHECK(px != nullptr && fb_len == static_cast<size_t>(kShadowVpW) * kShadowVpH * kRgbaStride);
        /* Inside the transparent border-box (x=50, y=40): must remain pure white (cut out). */
        const size_t inside_i = (static_cast<size_t>(40U) * kShadowVpW + 50U) * kRgbaStride;
        GRAVITY_TEST_CHECK(px[inside_i] >= kWhiteMin && px[inside_i + 1U] >= kWhiteMin &&
                           px[inside_i + 2U] >= kWhiteMin);
        /* Directly below border-box in the 8px shadow band (x=50, y=64): must be red shadow. */
        const size_t below_i = (static_cast<size_t>(64U) * kShadowVpW + 50U) * kRgbaStride;
        GRAVITY_TEST_CHECK(px[below_i] >= kRedShadowMin && px[below_i + 1U] <= kRedShadowOtherMax &&
                           px[below_i + 2U] <= kRedShadowOtherMax);
        gravity_framebuffer_destroy(fb);
        gravity_display_list_destroy(dl);
        gravity_css_style_tree_destroy(st);
        gravity_document_destroy(doc);
    }

    return 0;
}

int test_visual_parity_90_valign_button_nowrap_contents_and_shadow_svg() {
    static constexpr float kVpW = 600.0F;
    static constexpr float kVpH = 400.0F;
    static constexpr float kTolPx = 1.0F;
    static constexpr float kExpectedBarHeightPx = 57.4F;
    static constexpr float kExpectedGridItemSizePx = 34.0F;
    static constexpr float kExpectedFlexItemWPx = 28.0F;
    static constexpr float kExpectedFlexItemHPx = 22.0F;
    static constexpr float kExpectedVaLengthShiftPx = 6.0F;

    /* 1. CSS 2.1 §10.8.1 vertical-align (middle/<length>/sub/super), HTML §15.5.4 <button display:inline>
          atomic inline-block, CSS Sizing 3 nowrap outer-space trimming, and CSS Display 3 display:contents
          grid/flex item blockification. */
    {
        const std::string_view html =
            "<!doctype html><html><head><style>"
            "body{margin:0;font-family:sans-serif;}"
            "#bar{display:inline-block;font-size:16px;line-height:16px;padding:5.6px 3.2px 4.8px;}"
            "#inp{display:inline-block;vertical-align:middle;box-sizing:border-box;width:100px;height:37.2px;margin:2px 0;}"
            "#btn{display:inline;vertical-align:middle;white-space:nowrap;box-sizing:border-box;height:40px;padding:0 12px;margin:0 0 7px 0;border:0;}"
            "#va_line{font-size:20px;line-height:20px;}"
            "#va_base{display:inline-block;width:10px;height:10px;vertical-align:baseline;}"
            "#va_up{display:inline-block;width:10px;height:10px;vertical-align:6px;}"
            "#va_sub{display:inline-block;width:10px;height:10px;vertical-align:sub;}"
            "#va_sup{display:inline-block;width:10px;height:10px;vertical-align:super;}"
            "#g{display:grid;grid-template-columns:auto;}"
            "#f{display:flex;}"
            ".c{display:contents;}"
            "#gi{display:inline;width:34px;height:34px;}"
            "#fi{display:inline;width:28px;height:22px;}"
            "</style></head><body>"
            "<div id='bar'><input id='inp' type='text'> <button id='btn'>  GO  </button></div>"
            "<div id='va_line'><span id='va_base'></span><span id='va_up'></span><span id='va_sub'></span><span id='va_sup'></span></div>"
            "<div id='g'><div class='c'><span id='gi'></span></div></div>"
            "<div id='f'><div class='c'><span id='fi'></span></div></div>"
            "</body></html>";
        GravityDocument* doc = nullptr;
        GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
        GravityCssResolveOptions copts = gravity_css_default_resolve_options();
        copts.viewport_width_px = kVpW;
        copts.viewport_height_px = kVpH;
        GravityStyleTree* st = nullptr;
        GRAVITY_TEST_CHECK(gravity_css_resolve_document_styles(doc, nullptr, 0U, &copts, nullptr, &st) == GRAVITY_OK && st != nullptr);
        GravityLayoutOptions lopts = gravity_layout_default_options();
        lopts.viewport_width_px = kVpW;
        lopts.viewport_height_px = kVpH;
        auto lt = gravity::LayoutTree::compute(doc, st, &lopts);
        auto box_of = [&](const char* sel) -> GravityLayoutBoxView {
            GravityLayoutBoxView v{};
            const GravityNodeId n = gravity::CssSelector::parse(sel).query_first(doc);
            if (n != GRAVITY_NODE_INVALID) (void)gravity_layout_get_box(lt.handle(), lt.box_for(n), &v);
            return v;
        };
        const auto bar = box_of("#bar");
        const auto inp = box_of("#inp");
        const auto btn = box_of("#btn");
        /* Button must NOT wrap below input, and its 40px + 7px margin-bottom expands #bar to 57.4px */
        GRAVITY_TEST_CHECK(btn.border_box.x >= inp.border_box.x + inp.border_box.width - kTolPx);
        GRAVITY_TEST_CHECK(btn.border_box.y < inp.border_box.y + inp.border_box.height);
        GRAVITY_TEST_CHECK(std::fabs(bar.border_box.height - kExpectedBarHeightPx) <= kTolPx);

        /* Baseline-relative vertical-align: <length> (+6px upward), sub (downward), super (upward) */
        const auto vb = box_of("#va_base");
        const auto vu = box_of("#va_up");
        const auto vsub = box_of("#va_sub");
        const auto vsup = box_of("#va_sup");
        GRAVITY_TEST_CHECK(std::fabs((vb.border_box.y - vu.border_box.y) - kExpectedVaLengthShiftPx) <= kTolPx);
        GRAVITY_TEST_CHECK(vsub.border_box.y > vb.border_box.y + kTolPx);
        GRAVITY_TEST_CHECK(vsup.border_box.y < vb.border_box.y - kTolPx);

        /* display:contents children inside grid & flex are blockified and honor explicit width/height */
        const auto gi = box_of("#gi");
        const auto fi = box_of("#fi");
        GRAVITY_TEST_CHECK(std::fabs(gi.border_box.width - kExpectedGridItemSizePx) <= kTolPx &&
                           std::fabs(gi.border_box.height - kExpectedGridItemSizePx) <= kTolPx);
        GRAVITY_TEST_CHECK(std::fabs(fi.border_box.width - kExpectedFlexItemWPx) <= kTolPx &&
                           std::fabs(fi.border_box.height - kExpectedFlexItemHPx) <= kTolPx);

        gravity_css_style_tree_destroy(st);
        gravity_document_destroy(doc);
    }

    return 0;
}

int test_sprint3_display_list_fidelity() {
    constexpr float kVpW = 200.0F;
    constexpr float kVpH = 200.0F;
    constexpr uint32_t kFbW = 200U;
    constexpr uint32_t kFbH = 200U;
    constexpr size_t kRgbaStride = 4U;
    constexpr uint8_t kChannelMax = static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
    constexpr uint8_t kGreenMid = 128U;
    constexpr float kGeomEps = 0.5F;

    auto build_dl_and_fb = [&](const std::string& html,
                               const GravityNodeImageBinding* imgs,
                               size_t img_count,
                               GravityDocument** out_doc,
                               GravityStyleTree** out_st,
                               GravityLayoutTree** out_lt,
                               GravityDisplayList** out_dl) -> bool {
        if (gravity_html_parse_utf8(html.data(), html.size(), nullptr, out_doc) != GRAVITY_OK) return false;
        GravityCssResolveOptions copts = gravity_css_default_resolve_options();
        copts.viewport_width_px = kVpW;
        copts.viewport_height_px = kVpH;
        if (gravity_css_resolve_document_styles(*out_doc, nullptr, 0U, &copts, nullptr, out_st) != GRAVITY_OK) {
            return false;
        }
        GravityLayoutOptions lopts = gravity_layout_default_options();
        lopts.viewport_width_px = kVpW;
        lopts.viewport_height_px = kVpH;
        if (gravity_layout_compute(*out_doc, *out_st, &lopts, nullptr, out_lt) != GRAVITY_OK) return false;
        return gravity_paint_build_display_list_ex(*out_lt, imgs, img_count, nullptr, out_dl) == GRAVITY_OK;
    };

    /* 1. CSS Overflow 3 §3.1 & Contain 2 §3.4: body overflow propagates to viewport unless blocked by contain: paint. */
    {
        const std::string html_prop =
            "<!DOCTYPE html><html><head><style>"
            "body { margin: 20px; width: 40px; height: 40px; overflow: hidden; }"
            ".ch { width: 100px; height: 40px; background: rgb(0, 128, 0); }"
            "</style></head><body><div class='ch'></div></body></html>";
        GravityDocument* doc = nullptr;
        GravityStyleTree* st = nullptr;
        GravityLayoutTree* lt = nullptr;
        GravityDisplayList* dl = nullptr;
        GRAVITY_TEST_CHECK(build_dl_and_fb(html_prop, nullptr, 0U, &doc, &st, &lt, &dl));
        auto fb = gravity::Framebuffer::create(kFbW, kFbH);
        fb.clear({kChannelMax, kChannelMax, kChannelMax, kChannelMax});
        GRAVITY_TEST_CHECK(fb.rasterize(dl) == GRAVITY_OK);
        const auto px = fb.pixels();
        constexpr uint32_t kSampleOutX = 80U;
        constexpr uint32_t kSampleY = 30U;
        const size_t idx_out = (static_cast<size_t>(kSampleY) * kFbW + kSampleOutX) * kRgbaStride;
        /* Unclipped by body: pixel at (80, 30) is green. */
        GRAVITY_TEST_CHECK(px[idx_out] == 0U && px[idx_out + 1U] == kGreenMid && px[idx_out + 2U] == 0U);
        gravity_display_list_destroy(dl);
        gravity_layout_destroy(lt);
        gravity_css_style_tree_destroy(st);
        gravity_document_destroy(doc);

        const std::string html_blocked =
            "<!DOCTYPE html><html style='contain: paint'><head><style>"
            "body { margin: 20px; width: 40px; height: 40px; overflow: hidden; }"
            ".ch { width: 100px; height: 40px; background: rgb(0, 128, 0); }"
            "</style></head><body><div class='ch'></div></body></html>";
        doc = nullptr;
        st = nullptr;
        lt = nullptr;
        dl = nullptr;
        GRAVITY_TEST_CHECK(build_dl_and_fb(html_blocked, nullptr, 0U, &doc, &st, &lt, &dl));
        fb.clear({kChannelMax, kChannelMax, kChannelMax, kChannelMax});
        GRAVITY_TEST_CHECK(fb.rasterize(dl) == GRAVITY_OK);
        const auto px_b = fb.pixels();
        constexpr uint32_t kSampleInX = 30U;
        const size_t idx_in = (static_cast<size_t>(kSampleY) * kFbW + kSampleInX) * kRgbaStride;
        const size_t idx_b_out = (static_cast<size_t>(kSampleY) * kFbW + kSampleOutX) * kRgbaStride;
        GRAVITY_TEST_CHECK(px_b[idx_in] == 0U && px_b[idx_in + 1U] == kGreenMid && px_b[idx_in + 2U] == 0U);
        GRAVITY_TEST_CHECK(px_b[idx_b_out] == kChannelMax && px_b[idx_b_out + 1U] == kChannelMax &&
                           px_b[idx_b_out + 2U] == kChannelMax);
        gravity_display_list_destroy(dl);
        gravity_layout_destroy(lt);
        gravity_css_style_tree_destroy(st);
        gravity_document_destroy(doc);
    }

    /* 2. CSS Overflow 3 §3.1/§3.3/§4.1 & Contain 2 §3.2: overflow: clip + overflow-clip-margin + single-axis clip + scroll exclusion. */
    {
        const std::string html =
            "<!DOCTYPE html><html><head><style>"
            "body { margin: 0; }"
            "#c_margin { width: 60px; height: 60px; overflow: clip; border-radius: 10px; overflow-clip-margin: 20px; }"
            "#c_single { width: 60px; height: 60px; overflow-x: clip; overflow-y: visible; border-radius: 20px; }"
            "#c_scroll { width: 60px; height: 60px; overflow: scroll; contain: paint; overflow-clip-margin: 20px; }"
            "#c_paint  { width: 60px; height: 60px; contain: paint; overflow: visible; }"
            "</style></head><body>"
            "<div id='c_margin'></div><div id='c_single'></div><div id='c_scroll'></div><div id='c_paint'></div>"
            "</body></html>";
        GravityDocument* doc = nullptr;
        GravityStyleTree* st = nullptr;
        GravityLayoutTree* lt = nullptr;
        GravityDisplayList* dl = nullptr;
        GRAVITY_TEST_CHECK(build_dl_and_fb(html, nullptr, 0U, &doc, &st, &lt, &dl));

        const GravityNodeId n_margin = gravity::CssSelector::parse("#c_margin").query_first(doc);
        const GravityNodeId n_single = gravity::CssSelector::parse("#c_single").query_first(doc);
        const GravityNodeId n_scroll = gravity::CssSelector::parse("#c_scroll").query_first(doc);
        const GravityNodeId n_paint = gravity::CssSelector::parse("#c_paint").query_first(doc);
        bool saw_margin = false;
        bool saw_single = false;
        bool saw_scroll = false;
        bool saw_paint = false;
        constexpr float kExpectedMarginSpanPx = 100.0F;
        constexpr float kExpectedCubicRadiusPx = 27.5F;
        constexpr float kUnboundedMinSpanPx = 1.0e5F;
        constexpr float kBaseBoxSpanPx = 60.0F;

        const size_t ncmd = gravity_display_list_command_count(dl);
        for (size_t i = 0U; i < ncmd; ++i) {
            GravityPaintCommand cmd{};
            GRAVITY_TEST_CHECK(gravity_display_list_get_command(dl, i, &cmd));
            if (cmd.kind != GRAVITY_PAINT_PUSH_CLIP) continue;
            if (cmd.dom_node == n_margin) {
                saw_margin = true;
                GRAVITY_TEST_CHECK(std::fabs(cmd.rect.width - kExpectedMarginSpanPx) <= kGeomEps);
                GRAVITY_TEST_CHECK(std::fabs(cmd.rect.height - kExpectedMarginSpanPx) <= kGeomEps);
                GRAVITY_TEST_CHECK(std::fabs(cmd.radii.top_left - kExpectedCubicRadiusPx) <= kGeomEps);
            } else if (cmd.dom_node == n_single) {
                saw_single = true;
                GRAVITY_TEST_CHECK(std::fabs(cmd.rect.width - kBaseBoxSpanPx) <= kGeomEps);
                GRAVITY_TEST_CHECK(cmd.rect.height >= kUnboundedMinSpanPx);
                GRAVITY_TEST_CHECK(cmd.radii.top_left == 0.0F && cmd.radii.bottom_right == 0.0F);
            } else if (cmd.dom_node == n_scroll) {
                saw_scroll = true;
                /* Scroll container ignores overflow-clip-margin even with contain: paint. */
                GRAVITY_TEST_CHECK(std::fabs(cmd.rect.width - kBaseBoxSpanPx) <= kGeomEps);
                GRAVITY_TEST_CHECK(std::fabs(cmd.rect.height - kBaseBoxSpanPx) <= kGeomEps);
            } else if (cmd.dom_node == n_paint) {
                saw_paint = true;
                GRAVITY_TEST_CHECK(std::fabs(cmd.rect.width - kBaseBoxSpanPx) <= kGeomEps);
            }
        }
        GRAVITY_TEST_CHECK(saw_margin && saw_single && saw_scroll && saw_paint);
        gravity_display_list_destroy(dl);
        gravity_layout_destroy(lt);
        gravity_css_style_tree_destroy(st);
        gravity_document_destroy(doc);
    }

    /* 3. Canvas URL background propagation + root margin positioning + root clip-path wrapping. */
    {
        const std::string html =
            "<!DOCTYPE html><html style='margin: 20px; clip-path: inset(10px);'><head><style>"
            "body { margin: 0; height: 40px; background-image: url(tile.png); background-repeat: no-repeat; }"
            "</style></head><body></body></html>";
        GravityDocument* doc = nullptr;
        GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
        const GravityNodeId body_n = gravity::CssSelector::parse("body").query_first(doc);
        const GravityNodeId html_n = gravity::CssSelector::parse("html").query_first(doc);
        constexpr uint32_t kTileDim = 20U;
        std::vector<uint8_t> green_tile(static_cast<size_t>(kTileDim) * kTileDim * kRgbaStride, 0U);
        for (size_t i = 0U; i < static_cast<size_t>(kTileDim) * kTileDim; ++i) {
            green_tile[i * kRgbaStride + 1U] = kGreenMid;
            green_tile[i * kRgbaStride + 3U] = kChannelMax;
        }
        GravityNodeImageBinding bind{};
        bind.dom_node = body_n;
        bind.pseudo_kind = static_cast<uint8_t>(GRAVITY_NODE_IMAGE_BACKGROUND);
        bind.width = kTileDim;
        bind.height = kTileDim;
        bind.rgba = green_tile.data();
        bind.rgba_len = green_tile.size();

        GravityCssResolveOptions copts = gravity_css_default_resolve_options();
        copts.viewport_width_px = kVpW;
        copts.viewport_height_px = kVpH;
        GravityStyleTree* st = nullptr;
        GRAVITY_TEST_CHECK(gravity_css_resolve_document_styles(doc, nullptr, 0U, &copts, nullptr, &st) == GRAVITY_OK);
        GravityLayoutOptions lopts = gravity_layout_default_options();
        lopts.viewport_width_px = kVpW;
        lopts.viewport_height_px = kVpH;
        GravityLayoutTree* lt = nullptr;
        GRAVITY_TEST_CHECK(gravity_layout_compute(doc, st, &lopts, nullptr, &lt) == GRAVITY_OK);
        GravityDisplayList* dl = nullptr;
        GRAVITY_TEST_CHECK(gravity_paint_build_display_list_ex(lt, &bind, 1U, nullptr, &dl) == GRAVITY_OK);

        constexpr float kRootMarginPx = 20.0F;
        int img_draw_count = 0;
        bool img_inside_root_clip_path = false;
        int clip_path_depth = 0;
        const size_t ncmd = gravity_display_list_command_count(dl);
        for (size_t i = 0U; i < ncmd; ++i) {
            GravityPaintCommand cmd{};
            GRAVITY_TEST_CHECK(gravity_display_list_get_command(dl, i, &cmd));
            if (cmd.kind == GRAVITY_PAINT_PUSH_CLIP_PATH && cmd.dom_node == html_n) {
                ++clip_path_depth;
            } else if (cmd.kind == GRAVITY_PAINT_POP_CLIP_PATH) {
                if (clip_path_depth > 0) --clip_path_depth;
            } else if (cmd.kind == GRAVITY_PAINT_DRAW_IMAGE) {
                ++img_draw_count;
                GRAVITY_TEST_CHECK(std::fabs(cmd.rect.x - kRootMarginPx) <= kGeomEps);
                GRAVITY_TEST_CHECK(std::fabs(cmd.rect.y - kRootMarginPx) <= kGeomEps);
                if (clip_path_depth > 0) img_inside_root_clip_path = true;
            }
        }
        /* Emitted once for canvas (not duplicated on body) and wrapped in root's clip-path. */
        GRAVITY_TEST_CHECK(img_draw_count == 1 && img_inside_root_clip_path);
        gravity_display_list_destroy(dl);
        gravity_layout_destroy(lt);
        gravity_css_style_tree_destroy(st);
        gravity_document_destroy(doc);
    }

    /* 4. Background-image sub-pixel dense repeat area-average color & fits_single rounded-corner clip fidelity. */
    {
        const std::string html =
            "<!DOCTYPE html><html><head><style>"
            "body { margin: 0; }"
            "#dense { width: 80px; height: 80px; background-image: url(c.png); background-size: 0.2px 0.2px; background-repeat: repeat; }"
            "#corner { width: 100px; height: 100px; border-radius: 20px; background-image: url(g.png); background-repeat: no-repeat; }"
            "</style></head><body><div id='dense'></div><div id='corner'></div></body></html>";
        GravityDocument* doc = nullptr;
        GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
        const GravityNodeId dense_n = gravity::CssSelector::parse("#dense").query_first(doc);
        const GravityNodeId corner_n = gravity::CssSelector::parse("#corner").query_first(doc);

        constexpr uint32_t kCheckerDim = 2U;
        const std::array<uint8_t, kCheckerDim * kCheckerDim * kRgbaStride> checker{
            kChannelMax, 0U, 0U, kChannelMax,
            0U, 0U, kChannelMax, kChannelMax,
            0U, 0U, kChannelMax, kChannelMax,
            kChannelMax, 0U, 0U, kChannelMax
        };
        constexpr uint32_t kSmallTileDim = 20U;
        std::vector<uint8_t> small_green(static_cast<size_t>(kSmallTileDim) * kSmallTileDim * kRgbaStride, 0U);
        for (size_t i = 0U; i < static_cast<size_t>(kSmallTileDim) * kSmallTileDim; ++i) {
            small_green[i * kRgbaStride + 1U] = kGreenMid;
            small_green[i * kRgbaStride + 3U] = kChannelMax;
        }
        std::array<GravityNodeImageBinding, 2U> binds{};
        binds[0].dom_node = dense_n;
        binds[0].pseudo_kind = static_cast<uint8_t>(GRAVITY_NODE_IMAGE_BACKGROUND);
        binds[0].width = kCheckerDim;
        binds[0].height = kCheckerDim;
        binds[0].rgba = checker.data();
        binds[0].rgba_len = checker.size();
        binds[1].dom_node = corner_n;
        binds[1].pseudo_kind = static_cast<uint8_t>(GRAVITY_NODE_IMAGE_BACKGROUND);
        binds[1].width = kSmallTileDim;
        binds[1].height = kSmallTileDim;
        binds[1].rgba = small_green.data();
        binds[1].rgba_len = small_green.size();

        GravityCssResolveOptions copts = gravity_css_default_resolve_options();
        copts.viewport_width_px = kVpW;
        copts.viewport_height_px = kVpH;
        GravityStyleTree* st = nullptr;
        GRAVITY_TEST_CHECK(gravity_css_resolve_document_styles(doc, nullptr, 0U, &copts, nullptr, &st) == GRAVITY_OK);
        GravityLayoutOptions lopts = gravity_layout_default_options();
        lopts.viewport_width_px = kVpW;
        lopts.viewport_height_px = kVpH;
        GravityLayoutTree* lt = nullptr;
        GRAVITY_TEST_CHECK(gravity_layout_compute(doc, st, &lopts, nullptr, &lt) == GRAVITY_OK);
        GravityDisplayList* dl = nullptr;
        GRAVITY_TEST_CHECK(gravity_paint_build_display_list_ex(lt, binds.data(), binds.size(), nullptr, &dl) == GRAVITY_OK);

        bool saw_dense_avg = false;
        bool saw_corner_clip = false;
        bool saw_corner_unrounded_img = false;
        constexpr uint8_t kAvgTol = 2U;
        const size_t ncmd = gravity_display_list_command_count(dl);
        for (size_t i = 0U; i < ncmd; ++i) {
            GravityPaintCommand cmd{};
            GRAVITY_TEST_CHECK(gravity_display_list_get_command(dl, i, &cmd));
            if (cmd.dom_node == dense_n && cmd.kind == GRAVITY_PAINT_FILL_RECT) {
                saw_dense_avg = true;
                GRAVITY_TEST_CHECK(std::abs(static_cast<int>(cmd.color.r) - static_cast<int>(kGreenMid)) <= kAvgTol);
                GRAVITY_TEST_CHECK(cmd.color.g == 0U);
                GRAVITY_TEST_CHECK(std::abs(static_cast<int>(cmd.color.b) - static_cast<int>(kGreenMid)) <= kAvgTol);
            } else if (cmd.dom_node == corner_n && cmd.kind == GRAVITY_PAINT_PUSH_CLIP &&
                       cmd.radii.top_left > 0.0F) {
                saw_corner_clip = true;
            } else if (cmd.dom_node == corner_n && cmd.kind == GRAVITY_PAINT_DRAW_IMAGE) {
                /* Small non-matching image inside rounded box uses container clip, not distorted per-image radii. */
                saw_corner_unrounded_img = (cmd.radii.top_left == 0.0F && cmd.radii.bottom_right == 0.0F);
            }
        }
        GRAVITY_TEST_CHECK(saw_dense_avg && saw_corner_clip && saw_corner_unrounded_img);
        gravity_display_list_destroy(dl);
        gravity_layout_destroy(lt);
        gravity_css_style_tree_destroy(st);
        gravity_document_destroy(doc);
    }

    /* 5. CSS Masking 1 §5.1 clip-path: margin-box radii & CSS Basic UI 4 §4.1 rounded outline radii. */
    {
        const std::string html =
            "<!DOCTYPE html><html><head><style>"
            "body { margin: 0; }"
            "#m { width: 50px; height: 50px; margin: 25px; border-radius: 50px; background: green; "
            "     outline: 40px solid green; clip-path: margin-box; float: left; }"
            "</style></head><body><div id='m'></div></body></html>";
        GravityDocument* doc = nullptr;
        GravityStyleTree* st = nullptr;
        GravityLayoutTree* lt = nullptr;
        GravityDisplayList* dl = nullptr;
        GRAVITY_TEST_CHECK(build_dl_and_fb(html, nullptr, 0U, &doc, &st, &lt, &dl));
        const GravityNodeId m_n = gravity::CssSelector::parse("#m").query_first(doc);

        constexpr float kMarginBoxSpanPx = 100.0F;
        constexpr float kMarginBoxRadiusPx = 50.0F;
        constexpr float kOutlineOuterRadiusPx = 65.0F;
        bool saw_cp = false;
        bool saw_outline = false;
        const size_t ncmd = gravity_display_list_command_count(dl);
        for (size_t i = 0U; i < ncmd; ++i) {
            GravityPaintCommand cmd{};
            GRAVITY_TEST_CHECK(gravity_display_list_get_command(dl, i, &cmd));
            if (cmd.dom_node != m_n) continue;
            if (cmd.kind == GRAVITY_PAINT_PUSH_CLIP_PATH) {
                saw_cp = true;
                GRAVITY_TEST_CHECK(std::fabs(cmd.rect.width - kMarginBoxSpanPx) <= kGeomEps);
                GRAVITY_TEST_CHECK(std::fabs(cmd.radii.top_left - kMarginBoxRadiusPx) <= kGeomEps);
            } else if (cmd.kind == GRAVITY_PAINT_STROKE_BORDER) {
                saw_outline = true;
                GRAVITY_TEST_CHECK(std::fabs(cmd.radii.top_left - kOutlineOuterRadiusPx) <= kGeomEps);
            }
        }
        GRAVITY_TEST_CHECK(saw_cp && saw_outline);
        gravity_display_list_destroy(dl);
        gravity_layout_destroy(lt);
        gravity_css_style_tree_destroy(st);
        gravity_document_destroy(doc);
    }

    /* 6. CSS Backgrounds 4 §2.2: per-layer mixed background-clip: text (div + thead), decoration mask, opaque text occlusion. */
    {
        const std::string html =
            "<!DOCTYPE html><html><head><style>"
            "body { margin: 0; font-size: 20px; }"
            "#mix { background: linear-gradient(rgba(0,128,0,0.2), rgba(0,128,0,0.2)) border-box, "
            "                   linear-gradient(green, yellow) text; color: transparent; }"
            "thead { background: linear-gradient(rgba(0,128,0,0.2), rgba(0,128,0,0.2)) border-box, "
            "                    linear-gradient(green, yellow) text; color: transparent; }"
            "#op { background: red; background-clip: text; color: green; }"
            "#dec { background: green; background-clip: text; color: transparent; text-decoration: underline; }"
            "</style></head><body>"
            "<div id='mix'>Mix</div>"
            "<table><thead><tr><th id='thc'>Cell</th></tr></thead></table>"
            "<div id='op'>Opaque</div>"
            "<div id='dec'>Dec</div>"
            "</body></html>";
        GravityDocument* doc = nullptr;
        GravityStyleTree* st = nullptr;
        GravityLayoutTree* lt = nullptr;
        GravityDisplayList* dl = nullptr;
        GRAVITY_TEST_CHECK(build_dl_and_fb(html, nullptr, 0U, &doc, &st, &lt, &dl));

        const GravityNodeId mix_n = gravity::CssSelector::parse("#mix").query_first(doc);
        const GravityNodeId th_n = gravity::CssSelector::parse("#thc").query_first(doc);
        const GravityNodeId op_n = gravity::CssSelector::parse("#op").query_first(doc);
        const GravityNodeId dec_n = gravity::CssSelector::parse("#dec").query_first(doc);

        int mix_grad_inside_text = 0;
        int mix_grad_outside_text = 0;
        int th_text_fx_pushes = 0;
        bool op_had_text_mask_glyph = false;
        bool dec_had_text_mask_deco = false;
        bool in_text_fx = false;
        bool in_text_mask_region = false;
        GravityNodeId active_text_fx_node = GRAVITY_NODE_INVALID;

        const size_t ncmd = gravity_display_list_command_count(dl);
        for (size_t i = 0U; i < ncmd; ++i) {
            GravityPaintCommand cmd{};
            GRAVITY_TEST_CHECK(gravity_display_list_get_command(dl, i, &cmd));
            if (cmd.kind == GRAVITY_PAINT_PUSH_LAYER_FX && cmd.bg_clip == GRAVITY_BOX_AREA_TEXT) {
                in_text_fx = true;
                active_text_fx_node = cmd.dom_node;
                if (cmd.dom_node == th_n) ++th_text_fx_pushes;
            } else if (cmd.kind == GRAVITY_PAINT_POP_LAYER_FX && cmd.bg_clip == GRAVITY_BOX_AREA_TEXT) {
                in_text_fx = false;
                in_text_mask_region = false;
                active_text_fx_node = GRAVITY_NODE_INVALID;
            } else if (in_text_fx && cmd.kind == GRAVITY_PAINT_PUSH_CLIP && cmd.bg_clip == GRAVITY_BOX_AREA_TEXT) {
                in_text_mask_region = true;
            } else if (in_text_fx && cmd.kind == GRAVITY_PAINT_POP_CLIP && cmd.bg_clip == GRAVITY_BOX_AREA_TEXT) {
                in_text_mask_region = false;
            } else if (cmd.kind == GRAVITY_PAINT_LINEAR_GRADIENT && cmd.dom_node == mix_n) {
                if (in_text_fx) ++mix_grad_inside_text;
                else ++mix_grad_outside_text;
            } else if (in_text_mask_region && cmd.kind == GRAVITY_PAINT_DRAW_TEXT && active_text_fx_node == op_n) {
                op_had_text_mask_glyph = true;
            } else if (in_text_mask_region && cmd.kind == GRAVITY_PAINT_TEXT_DECORATION &&
                       active_text_fx_node == dec_n) {
                dec_had_text_mask_deco = true;
            }
        }
        GRAVITY_TEST_CHECK(mix_grad_inside_text == 1 && mix_grad_outside_text == 1);
        GRAVITY_TEST_CHECK(th_text_fx_pushes == 1);
        GRAVITY_TEST_CHECK(!op_had_text_mask_glyph);
        GRAVITY_TEST_CHECK(dec_had_text_mask_deco);
        gravity_display_list_destroy(dl);
        gravity_layout_destroy(lt);
        gravity_css_style_tree_destroy(st);
        gravity_document_destroy(doc);
    }

    /* 7. Legacy clip: rect(...) clipping hoisted position: fixed child & preserve-3d anonymous table wrapper transparency. */
    {
        const std::string html =
            "<!DOCTYPE html><html><head><style>"
            "body { margin: 0; }"
            "#lclip { position: absolute; left: 0; top: 0; width: 100px; height: 100px; clip: rect(0px, 30px, 30px, 0px); }"
            "#fixch { position: fixed; left: 0; top: 0; width: 100px; height: 100px; background: rgb(0, 128, 0); }"
            "#p3d { margin-top: 120px; transform-style: preserve-3d; transform: rotateY(20deg); }"
            "#cell { display: table-cell; width: 40px; height: 40px; transform: translateZ(10px); background: blue; }"
            "</style></head><body>"
            "<div id='lclip'><div id='fixch'></div></div>"
            "<div id='p3d'><div id='cell'></div></div>"
            "</body></html>";
        GravityDocument* doc = nullptr;
        GravityStyleTree* st = nullptr;
        GravityLayoutTree* lt = nullptr;
        GravityDisplayList* dl = nullptr;
        GRAVITY_TEST_CHECK(build_dl_and_fb(html, nullptr, 0U, &doc, &st, &lt, &dl));

        auto fb = gravity::Framebuffer::create(kFbW, kFbH);
        fb.clear({kChannelMax, kChannelMax, kChannelMax, kChannelMax});
        GRAVITY_TEST_CHECK(fb.rasterize(dl) == GRAVITY_OK);
        const auto px = fb.pixels();
        constexpr uint32_t kClipInCoord = 15U;
        constexpr uint32_t kClipOutX = 50U;
        const size_t idx_in = (static_cast<size_t>(kClipInCoord) * kFbW + kClipInCoord) * kRgbaStride;
        const size_t idx_out = (static_cast<size_t>(kClipInCoord) * kFbW + kClipOutX) * kRgbaStride;
        GRAVITY_TEST_CHECK(px[idx_in] == 0U && px[idx_in + 1U] == kGreenMid && px[idx_in + 2U] == 0U);
        GRAVITY_TEST_CHECK(px[idx_out] == kChannelMax && px[idx_out + 1U] == kChannelMax &&
                           px[idx_out + 2U] == kChannelMax);

        bool saw_anon_preserve_3d = false;
        const size_t ncmd = gravity_display_list_command_count(dl);
        for (size_t i = 0U; i < ncmd; ++i) {
            GravityPaintCommand cmd{};
            GRAVITY_TEST_CHECK(gravity_display_list_get_command(dl, i, &cmd));
            if (cmd.kind == GRAVITY_PAINT_PUSH_TRANSFORM &&
                cmd.dom_node == GRAVITY_NODE_INVALID && cmd.preserve_3d) {
                saw_anon_preserve_3d = true;
            }
        }
        GRAVITY_TEST_CHECK(saw_anon_preserve_3d);
        gravity_display_list_destroy(dl);
        gravity_layout_destroy(lt);
        gravity_css_style_tree_destroy(st);
        gravity_document_destroy(doc);
    }

    return 0;
}

int test_wrapped_inline_fragment_borders_and_zero_area_text_skip() {
    static constexpr float kVpW = 240.0F;
    static constexpr float kVpH = 240.0F;
    static constexpr float kLeftBorderPx = 2.0F;
    static constexpr float kRightBorderPx = 3.0F;
    static constexpr float kBottomBorderPx = 1.0F;
    static constexpr float kBorderEps = 0.01F;
    static constexpr float kMaxWrappedSecondLineW = 140.0F;
    static const std::string kHtml =
        "<!DOCTYPE html><html><head><style>"
        "body{margin:0;font:16px/1.4 Ahem;}"
        ".wrap{width:180px;}"
        ".wrap a{border-bottom:1px solid #ffdf76;border-left:2px solid #00ff00;border-right:3px solid #0000ff;}"
        ".rtl{width:180px;direction:rtl;}"
        ".rtl a{border-bottom:1px solid #ffdf76;border-left:2px solid #00ff00;border-right:3px solid #0000ff;}"
        "pre{margin:0;white-space:pre;}"
        "code{display:inline-block;color:#0d870d;}"
        "</style></head><body>"
        "<div class='wrap'>AAAAA <a id='lnk'>BBB CCC</a></div>"
        "<div class='rtl'>AAAAA <a id='rlnk'>BBB CCC</a></div>"
        "<pre><code><span id='s1'>LINE1</span>\n<span id='s2'>LINE2</span>\n</code></pre>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK);
    auto st = gravity::StyleTree::resolve_document(doc);
    GRAVITY_TEST_CHECK(st.valid());
    GravityLayoutOptions l_opts = gravity_layout_default_options();
    l_opts.viewport_width_px = kVpW;
    l_opts.viewport_height_px = kVpH;
    l_opts.text_port.measure_text = wpt100_ahem_measure;
    auto lt = gravity::LayoutTree::compute(doc, st.handle(), &l_opts);
    GRAVITY_TEST_CHECK(lt.valid());
    GravityDisplayList* dl = nullptr;
    GRAVITY_TEST_CHECK(gravity_paint_build_display_list_ex(lt.handle(), nullptr, 0U, nullptr, &dl) == GRAVITY_OK);

    const GravityNodeId lnk_node = gravity::CssSelector::parse("#lnk").query_first(doc);
    const GravityNodeId rlnk_node = gravity::CssSelector::parse("#rlnk").query_first(doc);
    GRAVITY_TEST_CHECK(lnk_node != GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(rlnk_node != GRAVITY_NODE_INVALID);

    std::vector<GravityPaintCommand> ltr_strokes;
    std::vector<GravityPaintCommand> rtl_strokes;
    const size_t ncmd = gravity_display_list_command_count(dl);
    for (size_t i = 0U; i < ncmd; ++i) {
        GravityPaintCommand cmd{};
        GRAVITY_TEST_CHECK(gravity_display_list_get_command(dl, i, &cmd));
        if (cmd.kind == GRAVITY_PAINT_STROKE_BORDER) {
            if (cmd.dom_node == lnk_node) ltr_strokes.push_back(cmd);
            else if (cmd.dom_node == rlnk_node) rtl_strokes.push_back(cmd);
        } else if (cmd.kind == GRAVITY_PAINT_DRAW_TEXT) {
            /* Zero-area unplaced text boxes (such as standalone "\n" in <pre><code>) must not emit DRAW_TEXT. */
            GRAVITY_TEST_CHECK(cmd.rect.width > 0.0F || cmd.rect.height > 0.0F);
        }
    }

    /* CSS Fragmentation 3 §5: wrapped LTR inline emits 2 sliced border fragments; neither stretches full union width. */
    GRAVITY_TEST_CHECK(ltr_strokes.size() == 2U);
    GRAVITY_TEST_CHECK(ltr_strokes[0].rect.y < ltr_strokes[1].rect.y);
    GRAVITY_TEST_CHECK(std::fabs(ltr_strokes[0].border_widths.left - kLeftBorderPx) <= kBorderEps);
    GRAVITY_TEST_CHECK(std::fabs(ltr_strokes[0].border_widths.right) <= kBorderEps);
    GRAVITY_TEST_CHECK(std::fabs(ltr_strokes[1].border_widths.left) <= kBorderEps);
    GRAVITY_TEST_CHECK(std::fabs(ltr_strokes[1].border_widths.right - kRightBorderPx) <= kBorderEps);
    GRAVITY_TEST_CHECK(std::fabs(ltr_strokes[0].border_widths.bottom - kBottomBorderPx) <= kBorderEps);
    GRAVITY_TEST_CHECK(std::fabs(ltr_strokes[1].border_widths.bottom - kBottomBorderPx) <= kBorderEps);
    GRAVITY_TEST_CHECK(ltr_strokes[1].rect.width < kMaxWrappedSecondLineW);

    /* RTL inline slices right border onto first visual fragment and left border onto last visual fragment. */
    GRAVITY_TEST_CHECK(rtl_strokes.size() == 2U);
    GRAVITY_TEST_CHECK(std::fabs(rtl_strokes[0].border_widths.right - kRightBorderPx) <= kBorderEps);
    GRAVITY_TEST_CHECK(std::fabs(rtl_strokes[0].border_widths.left) <= kBorderEps);
    GRAVITY_TEST_CHECK(std::fabs(rtl_strokes[1].border_widths.left - kLeftBorderPx) <= kBorderEps);
    GRAVITY_TEST_CHECK(std::fabs(rtl_strokes[1].border_widths.right) <= kBorderEps);

    gravity_display_list_destroy(dl);
    gravity_document_destroy(doc);
    return 0;
}

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_block_margin_collapse_and_centering);
    GRAVITY_RUN_TEST(test_flexbox_and_grid_solvers);
    GRAVITY_RUN_TEST(test_paint_sdf_opacity_hit_test_and_damage);
    GRAVITY_RUN_TEST(test_phase17_flow_bfc_collapse_abspos_and_svg_forms);
    GRAVITY_RUN_TEST(test_phase17_flex_grid_and_table_enhancements);
    GRAVITY_RUN_TEST(test_phase17_inline_uax14_ellipsis_and_bdo);
    GRAVITY_RUN_TEST(test_phase18_gradients_clip_path_shadows_filters_blend_3d_and_stacking);
    GRAVITY_RUN_TEST(test_wpt_layout_grid_flex_table_and_layer_backgrounds);
    GRAVITY_RUN_TEST(test_wpt_100_layout_bidi_paint_fixes);
    GRAVITY_RUN_TEST(test_phase21a_calc_layout_fixes);
    GRAVITY_RUN_TEST(test_phase21b_grid_and_table_fixes);
    GRAVITY_RUN_TEST(test_phase21c_flexbox_and_grid_100_fixes);
    GRAVITY_RUN_TEST(test_phase22_flex_writing_mode_balance_and_safe_oof);
    GRAVITY_RUN_TEST(test_phase22b6_container_backdrop_and_subgrid);
    GRAVITY_RUN_TEST(test_phase25_uax9_bidi_and_overflow_scrollbars);
    GRAVITY_RUN_TEST(test_phase27_vertical_baseline_subgrid_and_br_clear);
    GRAVITY_RUN_TEST(test_batch9_oof_inline_vertical_grid_and_flex_baselines);
    GRAVITY_RUN_TEST(test_css_tables_conformance_fixes);
    GRAVITY_RUN_TEST(test_grid_empty_fit_content_zoom_and_fr_freeze);
    GRAVITY_RUN_TEST(test_grid_abspos_placement_fr_freeze_clip_and_implicit_offsets);
    GRAVITY_RUN_TEST(test_grid_placement_flex_fr_hit_test_first_line_and_rtl_baseline);
    GRAVITY_RUN_TEST(test_grid_fit_content_minmax_pseudo_overflow_subgrid_and_lanes);
    GRAVITY_RUN_TEST(test_grid_lanes_aspect_ratio_nogrid_and_baseline_clamp);
    GRAVITY_RUN_TEST(test_rule_index_subgrid_autofill_and_vertical_baseline);
    GRAVITY_RUN_TEST(test_leading_br_grid_baseline_and_vert_inline_grid_over_offset);
    GRAVITY_RUN_TEST(test_vert_align_baselines_multicol_and_flex_wrap);
    GRAVITY_RUN_TEST(test_vert_mixed_and_sideways_middle_baselines);
    GRAVITY_RUN_TEST(test_grid_baseline_borderbox_last_span_cyclic_orth_and_table_lh);
    GRAVITY_RUN_TEST(test_grid_orthogonal_row_col_row_rerun_and_definite_baseline_cap);
    GRAVITY_RUN_TEST(test_flex_intrinsic_height_bounds_and_grid_max_size_padding);
    GRAVITY_RUN_TEST(test_line_clamp_baselines_horz_and_vertical);
    GRAVITY_RUN_TEST(test_table_width_redistribution_and_empty_baseline_rules);
    GRAVITY_RUN_TEST(test_faz_a_d_position_area_try_fallbacks_stretch_and_overflow);
    GRAVITY_RUN_TEST(test_visual_parity_layout_transforms_flex_shadow_and_markers);
    GRAVITY_RUN_TEST(test_visual_parity_90_valign_button_nowrap_contents_and_shadow_svg);
    GRAVITY_RUN_TEST(test_sprint3_display_list_fidelity);
    GRAVITY_RUN_TEST(test_wrapped_inline_fragment_borders_and_zero_area_text_skip);
    GRAVITY_TEST_SUMMARY();
}
