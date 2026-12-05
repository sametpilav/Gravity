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
    GRAVITY_TEST_SUMMARY();
}
