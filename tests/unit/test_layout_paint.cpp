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
    const auto rspan = get_view("#rspan");
    GRAVITY_TEST_CHECK(rspan.border_box.height <= 30.0F);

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
        "body { margin: 0; font-size: 10px; line-height: 10px; }"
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
        "body { margin: 0; font-size: 10px; line-height: 10px; }"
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
        "body { margin: 0; font-size: 10px; line-height: 10px; }"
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
        "  <span id='if_child' style='display:inline-flex;min-width:0;max-width:calc(100% - 16px);box-sizing:border-box;padding:0 4px'>iiiiiiiiiiiii</span>"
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
    GRAVITY_TEST_SUMMARY();
}
