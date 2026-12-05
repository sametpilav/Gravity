#include "gravity/gravity.hpp"
#include "test_harness.h"

#include <array>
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

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_block_margin_collapse_and_centering);
    GRAVITY_RUN_TEST(test_flexbox_and_grid_solvers);
    GRAVITY_RUN_TEST(test_paint_sdf_opacity_hit_test_and_damage);
    GRAVITY_RUN_TEST(test_phase17_flow_bfc_collapse_abspos_and_svg_forms);
    GRAVITY_RUN_TEST(test_phase17_flex_grid_and_table_enhancements);
    GRAVITY_RUN_TEST(test_phase17_inline_uax14_ellipsis_and_bdo);
    GRAVITY_RUN_TEST(test_phase18_gradients_clip_path_shadows_filters_blend_3d_and_stacking);
    GRAVITY_TEST_SUMMARY();
}
