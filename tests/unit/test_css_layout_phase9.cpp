#include "gravity/gravity.hpp"
#include "test_harness.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string_view>

namespace {

constexpr float kEps = 0.75F;
constexpr uint8_t kColorTol = 3U;

bool approx_eq(float a, float b, float tol = kEps) noexcept {
    return std::fabs(a - b) <= tol;
}

int test_css_color4_gradients_transforms_and_shadows() {
    GravityCssColor c{};
    /* OKLab pure red: oklab(0.627955 0.224863 0.125846) -> ~(255, 0, 0, 255) */
    constexpr std::string_view kOklabRed = "oklab(0.627955 0.224863 0.125846)";
    GRAVITY_TEST_CHECK(gravity_css_parse_color(kOklabRed.data(), kOklabRed.size(), &c));
    GRAVITY_TEST_CHECK(c.r >= static_cast<uint8_t>(255U - kColorTol) && c.g <= kColorTol &&
                       c.b <= kColorTol && c.a == 255U);

    constexpr std::string_view kOklch = "oklch(70% 0.15 150deg / 0.5)";
    GRAVITY_TEST_CHECK(gravity_css_parse_color(kOklch.data(), kOklch.size(), &c));
    GRAVITY_TEST_CHECK(c.a >= 126U && c.a <= 130U && c.g > c.r);

    constexpr std::string_view kMix = "color-mix(in srgb, #ff0000 50%, #0000ff 50%)";
    GRAVITY_TEST_CHECK(gravity_css_parse_color(kMix.data(), kMix.size(), &c));
    GRAVITY_TEST_CHECK(c.r >= 126U && c.r <= 129U && c.g == 0U && c.b >= 126U && c.b <= 129U);

    constexpr std::string_view kCss =
        "@import \"theme_reset.css\";\n"
        ".card {\n"
        "  border: 2px dashed #112233;\n"
        "  box-shadow: 4px 8px 12px 2px #445566;\n"
        "  background: linear-gradient(90deg, #ff0000, #00ff00 50%, #0000ff);\n"
        "  transform: translate(10px, 20px) scale(2);\n"
        "}\n"
        ".rot { transform: rotate(90deg); }\n";

    constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><body><div class='card'>X</div><div class='rot'>Y</div></body></html>";

    GravityCssStylesheet* sheet = nullptr;
    GRAVITY_TEST_CHECK(gravity_css_parse_stylesheet(
                           kCss.data(), kCss.size(), GRAVITY_CSS_ORIGIN_AUTHOR, nullptr, &sheet) ==
                       GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_css_stylesheet_import_count(sheet) == 1U);
    const GravityStrSpan imp0 = gravity_css_stylesheet_import_at(sheet, 0U);
    GRAVITY_TEST_CHECK(std::string_view(imp0.data, imp0.length) == "theme_reset.css");

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK);
    GravityStyleTree* styles = nullptr;
    const GravityCssStylesheet* arr[1] = {sheet};
    GRAVITY_TEST_CHECK(gravity_css_resolve_document_styles(doc, arr, 1U, nullptr, nullptr, &styles) ==
                       GRAVITY_OK);

    GravityCssSelectorList* card_sel = nullptr;
    constexpr std::string_view kCardSelStr = ".card";
    GRAVITY_TEST_CHECK(gravity_css_parse_selector(kCardSelStr.data(), kCardSelStr.size(), nullptr,
                                                  &card_sel) == GRAVITY_OK);
    const GravityNodeId card = gravity_css_query_selector(card_sel, doc, GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(card != GRAVITY_NODE_INVALID);
    const GravityComputedStyle* cs = gravity_css_style_for_node(styles, card);
    GRAVITY_TEST_CHECK(cs != nullptr);
    GRAVITY_TEST_CHECK(cs->border_style[0] == GRAVITY_BORDER_DASHED &&
                       cs->border_style[3] == GRAVITY_BORDER_DASHED);
    GRAVITY_TEST_CHECK(cs->box_shadow.has_shadow && approx_eq(cs->box_shadow.offset_x_px, 4.0F) &&
                       approx_eq(cs->box_shadow.offset_y_px, 8.0F) &&
                       approx_eq(cs->box_shadow.blur_px, 12.0F) &&
                       approx_eq(cs->box_shadow.spread_px, 2.0F));
    GRAVITY_TEST_CHECK(cs->background_gradient.has_gradient &&
                       cs->background_gradient.stop_count == 3U &&
                       approx_eq(cs->background_gradient.angle_deg, 90.0F) &&
                       approx_eq(cs->background_gradient.stops[1].position, 0.5F));
    GRAVITY_TEST_CHECK(cs->transform.has_transform && approx_eq(cs->transform.a, 2.0F) &&
                       approx_eq(cs->transform.d, 2.0F) && approx_eq(cs->transform.tx, 10.0F) &&
                       approx_eq(cs->transform.ty, 20.0F));

    GravityCssSelectorList* rot_sel = nullptr;
    constexpr std::string_view kRotSelStr = ".rot";
    GRAVITY_TEST_CHECK(gravity_css_parse_selector(kRotSelStr.data(), kRotSelStr.size(), nullptr,
                                                  &rot_sel) == GRAVITY_OK);
    const GravityNodeId rot = gravity_css_query_selector(rot_sel, doc, GRAVITY_NODE_INVALID);
    const GravityComputedStyle* rs = gravity_css_style_for_node(styles, rot);
    GRAVITY_TEST_CHECK(rs != nullptr && rs->transform.has_transform &&
                       approx_eq(rs->transform.a, 0.0F, 0.01F) &&
                       approx_eq(rs->transform.b, 1.0F, 0.01F));

    gravity_css_selector_destroy(card_sel);
    gravity_css_selector_destroy(rot_sel);
    gravity_css_style_tree_destroy(styles);
    gravity_document_destroy(doc);
    gravity_css_stylesheet_destroy(sheet);
    return 0;
}

int test_hover_checked_pseudo_elements_and_keyframes() {
    constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><head><style>\n"
        ".btn { background-color: #222222; }\n"
        ".btn:hover { background-color: #ff0000; }\n"
        "input { opacity: 1; }\n"
        "input:checked { opacity: 0.25; }\n"
        ".badge { width: 100px; }\n"
        ".badge::before { content: \"HI\"; display: inline-block; width: 20px; }\n"
        "@keyframes fadeMove {\n"
        "  from { opacity: 0; transform: translateX(0px); }\n"
        "  to { opacity: 1; transform: translateX(100px); }\n"
        "}\n"
        ".anim { animation: fadeMove 2s infinite; }\n"
        "</style></head><body>\n"
        "<button id='b' class='btn'>Go</button>\n"
        "<input id='cb' type='checkbox' checked>\n"
        "<div id='bdg' class='badge'>Text</div>\n"
        "<div id='an' class='anim'>A</div>\n"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK);

    auto query = [&](std::string_view s) {
        GravityCssSelectorList* sel = nullptr;
        gravity_css_parse_selector(s.data(), s.size(), nullptr, &sel);
        const GravityNodeId id = gravity_css_query_selector(sel, doc, GRAVITY_NODE_INVALID);
        gravity_css_selector_destroy(sel);
        return id;
    };
    const GravityNodeId btn = query("#b");
    const GravityNodeId cb = query("#cb");
    const GravityNodeId bdg = query("#bdg");
    const GravityNodeId an = query("#an");
    GRAVITY_TEST_CHECK(btn != GRAVITY_NODE_INVALID && cb != GRAVITY_NODE_INVALID &&
                       bdg != GRAVITY_NODE_INVALID && an != GRAVITY_NODE_INVALID);

    const std::array<GravityNodeInteractionState, 1> states = {{
        {btn, GRAVITY_STATE_HOVER},
    }};
    GravityCssResolveOptions opts = gravity_css_default_resolve_options();
    opts.interaction_states = states.data();
    opts.interaction_state_count = states.size();

    GravityStyleTree* styles = nullptr;
    GRAVITY_TEST_CHECK(
        gravity_css_tick_animations(doc, nullptr, 0U, 1.0F, &opts, nullptr, &styles) == GRAVITY_OK);

    const GravityComputedStyle* btn_st = gravity_css_style_for_node(styles, btn);
    GRAVITY_TEST_CHECK(btn_st != nullptr && btn_st->background_color.r == 0xFFU &&
                       btn_st->background_color.g == 0x00U);

    const GravityComputedStyle* cb_st = gravity_css_style_for_node(styles, cb);
    GRAVITY_TEST_CHECK(cb_st != nullptr && approx_eq(cb_st->opacity, 0.25F, 0.02F));

    GravityStrSpan before_text{};
    const GravityComputedStyle* before_st =
        gravity_css_before_style_for_node(styles, bdg, &before_text);
    GRAVITY_TEST_CHECK(before_st != nullptr &&
                       std::string_view(before_text.data, before_text.length) == "HI");

    const GravityComputedStyle* an_st = gravity_css_style_for_node(styles, an);
    GRAVITY_TEST_CHECK(an_st != nullptr && approx_eq(an_st->opacity, 0.5F, 0.02F) &&
                       an_st->transform.has_transform &&
                       approx_eq(an_st->transform.tx, 50.0F, 0.5F));

    /* Verify ::before generated a real child box wrapper inside #bdg */
    GravityLayoutOptions lopts = gravity_layout_default_options();
    GravityLayoutTree* layout = nullptr;
    GRAVITY_TEST_CHECK(gravity_layout_compute(doc, styles, &lopts, nullptr, &layout) == GRAVITY_OK);
    const GravityBoxId bdg_box = gravity_layout_box_for_node(layout, bdg);
    GravityLayoutBoxView bv{};
    GRAVITY_TEST_CHECK(gravity_layout_get_box(layout, bdg_box, &bv));
    GRAVITY_TEST_CHECK(bv.first_child != GRAVITY_BOX_INVALID);

    gravity_layout_destroy(layout);
    gravity_css_style_tree_destroy(styles);
    gravity_document_destroy(doc);
    return 0;
}

int test_table_colspan_fixed_and_auto_layout() {
    constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><body style='margin:0'>"
        "<table id='tbl_auto' style='width:300px;border-collapse:collapse'>"
        "  <tr><td id='hspan' colspan='2' style='height:20px'>Full</td></tr>"
        "  <tr><td id='c1' style='height:30px'>A</td><td id='c2' style='height:30px'>B</td></tr>"
        "</table>"
        "<table id='tbl_fix' style='width:300px;table-layout:fixed'>"
        "  <tr><td id='f1' style='width:80px'>1</td><td id='f2'>2</td></tr>"
        "</table>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK);
    GravityStyleTree* styles = nullptr;
    GRAVITY_TEST_CHECK(
        gravity_css_resolve_document_styles(doc, nullptr, 0U, nullptr, nullptr, &styles) == GRAVITY_OK);
    GravityLayoutOptions lopts = gravity_layout_default_options();
    GravityLayoutTree* layout = nullptr;
    GRAVITY_TEST_CHECK(gravity_layout_compute(doc, styles, &lopts, nullptr, &layout) == GRAVITY_OK);

    auto get_box = [&](std::string_view sel_str) -> GravityLayoutBoxView {
        GravityCssSelectorList* sel = nullptr;
        gravity_css_parse_selector(sel_str.data(), sel_str.size(), nullptr, &sel);
        const GravityNodeId nid = gravity_css_query_selector(sel, doc, GRAVITY_NODE_INVALID);
        gravity_css_selector_destroy(sel);
        GravityLayoutBoxView v{};
        gravity_layout_get_box(layout, gravity_layout_box_for_node(layout, nid), &v);
        return v;
    };

    const GravityLayoutBoxView hspan = get_box("#hspan");
    const GravityLayoutBoxView c1 = get_box("#c1");
    const GravityLayoutBoxView c2 = get_box("#c2");
    GRAVITY_TEST_CHECK(approx_eq(hspan.border_box.width, 300.0F, 1.5F));
    GRAVITY_TEST_CHECK(approx_eq(c1.border_box.y, c2.border_box.y));
    GRAVITY_TEST_CHECK(c2.border_box.x >= c1.border_box.x + c1.border_box.width - 1.0F);
    GRAVITY_TEST_CHECK(c1.border_box.y >= hspan.border_box.y + hspan.border_box.height - 1.0F);

    const GravityLayoutBoxView f1 = get_box("#f1");
    const GravityLayoutBoxView f2 = get_box("#f2");
    GRAVITY_TEST_CHECK(approx_eq(f1.content_box.width, 80.0F, 1.5F));
    /* UA table { border-spacing: 2px } leaves 300 - 3*2 = 294px for the 2 columns */
    GRAVITY_TEST_CHECK(approx_eq(f1.border_box.width + f2.border_box.width, 294.0F, 1.5F));

    gravity_layout_destroy(layout);
    gravity_css_style_tree_destroy(styles);
    gravity_document_destroy(doc);
    return 0;
}

int test_grid_areas_dense_sticky_and_bidi_rtl() {
    constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><body style='margin:0'>"
        "<div style='display:grid;width:300px;grid-template-columns:100px 200px;"
        "            grid-template-areas:\"hdr hdr\" \"side main\"'>"
        "  <div id='gh' style='grid-area:hdr;height:20px'>H</div>"
        "  <div id='gm' style='grid-area:main;height:40px'>M</div>"
        "</div>"
        "<div style='display:grid;width:200px;grid-template-columns:100px 100px;grid-auto-flow:dense'>"
        "  <div id='d_col2' style='grid-column:2;height:20px'>2</div>"
        "  <div id='d_backfill' style='height:20px'>1</div>"
        "</div>"
        "<div id='scont' style='width:200px;height:300px'>"
        "  <div id='stky' style='position:sticky;top:10px;height:40px'>S</div>"
        "</div>"
        "<div id='rtlbox' dir='rtl' style='width:200px'><span id='r1'>First</span><span id='r2'>Second</span></div>\n"
        "<div dir='rtl' style='width:200px'><span id='hr1'>\xD7\x90\xD7\x97\xD7\xAA</span><span id='hr2'>\xD7\xA9\xD7\xAA\xD7\x99\xD7\x99\xD7\x9D</span></div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK);
    GravityStyleTree* styles = nullptr;
    GRAVITY_TEST_CHECK(
        gravity_css_resolve_document_styles(doc, nullptr, 0U, nullptr, nullptr, &styles) == GRAVITY_OK);

    auto run_layout = [&](float scroll_y) -> GravityLayoutTree* {
        GravityLayoutOptions lopts = gravity_layout_default_options();
        lopts.scroll_y_px = scroll_y;
        GravityLayoutTree* layout = nullptr;
        if (gravity_layout_compute(doc, styles, &lopts, nullptr, &layout) != GRAVITY_OK) {
            return nullptr;
        }
        return layout;
    };
    auto get_box = [&](GravityLayoutTree* layout, std::string_view sel_str) {
        GravityCssSelectorList* sel = nullptr;
        gravity_css_parse_selector(sel_str.data(), sel_str.size(), nullptr, &sel);
        const GravityNodeId nid = gravity_css_query_selector(sel, doc, GRAVITY_NODE_INVALID);
        gravity_css_selector_destroy(sel);
        GravityLayoutBoxView v{};
        gravity_layout_get_box(layout, gravity_layout_box_for_node(layout, nid), &v);
        return v;
    };

    GravityLayoutTree* l0 = run_layout(0.0F);
    GRAVITY_TEST_CHECK(l0 != nullptr);
    const GravityLayoutBoxView gh = get_box(l0, "#gh");
    const GravityLayoutBoxView gm = get_box(l0, "#gm");
    GRAVITY_TEST_CHECK(approx_eq(gh.border_box.width, 300.0F));
    GRAVITY_TEST_CHECK(approx_eq(gm.border_box.x, 100.0F));
    GRAVITY_TEST_CHECK(approx_eq(gm.border_box.width, 200.0F));

    /* Dense grid places d_backfill into column 0 row 0 (ahead of column 2 item!) */
    const GravityLayoutBoxView d_c2 = get_box(l0, "#d_col2");
    const GravityLayoutBoxView d_bf = get_box(l0, "#d_backfill");
    GRAVITY_TEST_CHECK(approx_eq(d_bf.border_box.x, 0.0F) &&
                       approx_eq(d_bf.border_box.y, d_c2.border_box.y));

    /* Per UAX #9: strong-LTR Latin runs embedded in dir='rtl' remain LTR on the right side,
     * while strong-RTL Hebrew spans order strictly right-to-left (#hr1 to the right of #hr2). */
    const GravityLayoutBoxView r1 = get_box(l0, "#r1");
    const GravityLayoutBoxView r2 = get_box(l0, "#r2");
    GRAVITY_TEST_CHECK(r1.content_box.x < r2.content_box.x && r2.content_box.x > 100.0F);
    const GravityLayoutBoxView hr1 = get_box(l0, "#hr1");
    const GravityLayoutBoxView hr2 = get_box(l0, "#hr2");
    GRAVITY_TEST_CHECK(hr1.content_box.x > hr2.content_box.x);

    /* Sticky positioning moves with scroll_y + inset.top and clamps to container bottom */
    const GravityLayoutBoxView scont = get_box(l0, "#scont");
    const GravityLayoutBoxView st_0 = get_box(l0, "#stky");
    GravityLayoutTree* l_mid = run_layout(st_0.border_box.y + 40.0F);
    GRAVITY_TEST_CHECK(l_mid != nullptr);
    const GravityLayoutBoxView st_mid = get_box(l_mid, "#stky");
    GRAVITY_TEST_CHECK(approx_eq(st_mid.border_box.y, st_0.border_box.y + 40.0F + 10.0F, 1.0F));

    GravityLayoutTree* l_far = run_layout(scont.border_box.y + 5000.0F);
    GRAVITY_TEST_CHECK(l_far != nullptr);
    const GravityLayoutBoxView st_far = get_box(l_far, "#stky");
    GRAVITY_TEST_CHECK(st_far.border_box.y + st_far.border_box.height <=
                       scont.content_box.y + scont.content_box.height + 1.0F);

    gravity_layout_destroy(l_far);
    gravity_layout_destroy(l_mid);
    gravity_layout_destroy(l0);
    gravity_css_style_tree_destroy(styles);
    gravity_document_destroy(doc);
    return 0;
}

int test_faz_b_slice1_grid_lanes_precision_and_alignment() {
    constexpr float kLaneItemHalf = 500.0F;
    constexpr float kVGridRightY = 80.0F;
    constexpr float kExplicitMinGridH = 500.0F;
    constexpr float kRowRepeatFive = 100.0F;
    constexpr float kSpanFiveH = 25.0F;
    constexpr float kFlexThreeTotal = 100.0F;
    constexpr float kFlexSumTol = 0.01F;
    constexpr size_t kMinLaneTracks = 2U;
    constexpr size_t kSerBufSize = 8192U;

    constexpr std::string_view kHtml =
        "<!doctype html><html><body style='margin:0'>"
        /* 1. grid-lanes auto-fit + stretch (cols 1..2 -> 500px each) */
        "<div id='gl_af' style='display:grid-lanes;width:1000px;grid-template-columns:repeat(auto-fit,auto)'>"
        "  <div style='width:100px;height:50px'>A</div>"
        "  <div style='width:100px;height:50px'>B</div>"
        "</div>"
        /* 2. grid-lanes row auto-repeat with percentage min-height (50% of 1000px = 500px -> 5x100px) */
        "<div style='height:1000px'>"
        "  <div id='gl_minh' style='display:grid-lanes;width:100px;min-height:50%;grid-template-rows:repeat(auto-fill,20%)'>"
        "    <div id='gl_mr1' style='height:100%;width:100px'>1</div>"
        "  </div>"
        "</div>"
        /* 3. Vertical-LR grid physical justify-content: right */
        "<div id='vg_cont' style='display:grid;writing-mode:vertical-lr;grid-template-columns:20px;width:100px;height:100px;justify-content:right'>"
        "  <div id='vg_r' style='width:20px;height:20px'>R</div>"
        "</div>"
        /* 4. Grid safe center overflow: stays at start edge (0) when overflowing */
        "<div style='display:grid;width:60px;grid-template-columns:60px;justify-items:safe center'>"
        "  <div id='g_safe' style='width:100px;height:10px'>S</div>"
        "</div>"
        /* 5. Grid unknown named area / span N after explicit grid -> full span * auto-row */
        "<div style='display:grid;grid-template-rows:10px 20px;grid-auto-rows:5px;grid-template-columns:30px'>"
        "  <div id='g_unk' style='grid-row:missing / span 5 other'>U</div>"
        "</div>"
        /* 6. Flexbox double precision sum across 3 equal flex-grow children == 100px */
        "<div id='flex_d' style='display:flex;width:100px'>"
        "  <div id='fx1' style='flex:1;height:10px'></div>"
        "  <div id='fx2' style='flex:1;height:10px'></div>"
        "  <div id='fx3' style='flex:1;height:10px'></div>"
        "</div>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK);
    GravityStyleTree* styles = nullptr;
    GRAVITY_TEST_CHECK(
        gravity_css_resolve_document_styles(doc, nullptr, 0U, nullptr, nullptr, &styles) == GRAVITY_OK);
    const GravityLayoutOptions lopts = gravity_layout_default_options();
    GravityLayoutTree* layout = nullptr;
    GRAVITY_TEST_CHECK(gravity_layout_compute(doc, styles, &lopts, nullptr, &layout) == GRAVITY_OK);

    auto get_node = [&](std::string_view sel_str) -> GravityNodeId {
        GravityCssSelectorList* sel = nullptr;
        gravity_css_parse_selector(sel_str.data(), sel_str.size(), nullptr, &sel);
        const GravityNodeId nid = gravity_css_query_selector(sel, doc, GRAVITY_NODE_INVALID);
        gravity_css_selector_destroy(sel);
        return nid;
    };
    auto get_box = [&](std::string_view sel_str) {
        GravityLayoutBoxView v{};
        gravity_layout_get_box(layout, gravity_layout_box_for_node(layout, get_node(sel_str)), &v);
        return v;
    };

    const GravityNodeId gl_af_nid = get_node("#gl_af");
    const float* cols_ptr = nullptr;
    const float* rows_ptr = nullptr;
    size_t col_cnt = 0U;
    size_t row_cnt = 0U;
    GRAVITY_TEST_CHECK(gravity_layout_grid_resolved_tracks(
        layout, gravity_layout_box_for_node(layout, gl_af_nid), &cols_ptr, &col_cnt, &rows_ptr,
        &row_cnt));
    GRAVITY_TEST_CHECK(cols_ptr != nullptr && col_cnt >= kMinLaneTracks &&
                       approx_eq(cols_ptr[0], kLaneItemHalf) &&
                       approx_eq(cols_ptr[1], kLaneItemHalf));

    std::array<char, kSerBufSize> sbuf{};
    size_t slen = 0U;
    GRAVITY_TEST_CHECK(gravity_css_serialize_node_computed_style_ex(
                           styles, gl_af_nid, cols_ptr, col_cnt, rows_ptr, row_cnt, sbuf.data(),
                           sbuf.size(), &slen) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string_view(sbuf.data(), slen).find("500px 500px") !=
                       std::string_view::npos);

    const GravityLayoutBoxView gl_mh = get_box("#gl_minh");
    const GravityLayoutBoxView gl_mr1 = get_box("#gl_mr1");
    GRAVITY_TEST_CHECK(approx_eq(gl_mh.border_box.height, kExplicitMinGridH));
    GRAVITY_TEST_CHECK(approx_eq(gl_mr1.border_box.height, kRowRepeatFive));

    const GravityLayoutBoxView vg_cont = get_box("#vg_cont");
    const GravityLayoutBoxView vg_r = get_box("#vg_r");
    GRAVITY_TEST_CHECK(approx_eq(vg_r.border_box.y - vg_cont.content_box.y, kVGridRightY));

    const GravityLayoutBoxView g_safe = get_box("#g_safe");
    GRAVITY_TEST_CHECK(approx_eq(g_safe.border_box.x, 0.0F));

    const GravityLayoutBoxView g_unk = get_box("#g_unk");
    GRAVITY_TEST_CHECK(approx_eq(g_unk.border_box.height, kSpanFiveH));

    const GravityLayoutBoxView fx1 = get_box("#fx1");
    const GravityLayoutBoxView fx3 = get_box("#fx3");
    GRAVITY_TEST_CHECK(approx_eq((fx3.border_box.x + fx3.border_box.width) - fx1.border_box.x,
                                 kFlexThreeTotal, kFlexSumTol));

    gravity_layout_destroy(layout);
    gravity_css_style_tree_destroy(styles);
    gravity_document_destroy(doc);
    return 0;
}

int test_css_position_abs_pct_and_vertical_static() {
    constexpr float kImgIntrPx = 1.0F;
    constexpr std::string_view kAbsHtml =
        "<!doctype html><html><body style='margin:0'>"
        "<div id='c' style='position:relative'>"
        "  <div id='w' style='display:flex;position:absolute;height:100%'>"
        "    <img id='t' style='display:block;min-height:100%'>"
        "  </div>"
        "  <div id='r' style='margin-left:30%'>Lorem ipsum dolor sit amet, consetetur sadipscing elitr, sed diam nonumy eirmod tempor invidunt ut labore et dolore magna aliquyam erat, sed diam voluptua.</div>"
        "</div>"
        "</body></html>";

    GravityDocument* doc1 = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kAbsHtml.data(), kAbsHtml.size(), nullptr, &doc1) == GRAVITY_OK);
    GravityStyleTree* st1 = nullptr;
    GRAVITY_TEST_CHECK(gravity_css_resolve_document_styles(doc1, nullptr, 0U, nullptr, nullptr, &st1) == GRAVITY_OK);
    auto get_nid = [&](GravityDocument* d, std::string_view s) {
        GravityCssSelectorList* sel = nullptr;
        gravity_css_parse_selector(s.data(), s.size(), nullptr, &sel);
        const GravityNodeId nid = gravity_css_query_selector(sel, d, GRAVITY_NODE_INVALID);
        gravity_css_selector_destroy(sel);
        return nid;
    };
    const GravityNodeId img_nid = get_nid(doc1, "#t");
    GRAVITY_TEST_CHECK(img_nid != GRAVITY_NODE_INVALID);
    const GravityNodeIntrinsicSize intr_entry{
        img_nid, kImgIntrPx, kImgIntrPx, static_cast<uint8_t>(GRAVITY_NODE_IMAGE_CONTENT)};
    GravityLayoutOptions opts1 = gravity_layout_default_options();
    opts1.intrinsic_sizes = &intr_entry;
    opts1.intrinsic_size_count = 1U;
    GravityLayoutTree* lay1 = nullptr;
    GRAVITY_TEST_CHECK(gravity_layout_compute(doc1, st1, &opts1, nullptr, &lay1) == GRAVITY_OK);
    auto get_b = [&](GravityLayoutTree* l, GravityDocument* d, std::string_view s) {
        GravityLayoutBoxView v{};
        gravity_layout_get_box(l, gravity_layout_box_for_node(l, get_nid(d, s)), &v);
        return v;
    };
    const GravityLayoutBoxView c_v = get_b(lay1, doc1, "#c");
    const GravityLayoutBoxView w_v = get_b(lay1, doc1, "#w");
    const GravityLayoutBoxView t_v = get_b(lay1, doc1, "#t");
    const GravityLayoutBoxView r_v = get_b(lay1, doc1, "#r");
    GRAVITY_TEST_CHECK(r_v.border_box.height > 0.0F);
    GRAVITY_TEST_CHECK(approx_eq(c_v.border_box.height, r_v.border_box.height));
    if (!approx_eq(t_v.border_box.height, r_v.border_box.height) ||
        !approx_eq(t_v.border_box.width, r_v.border_box.height) ||
        !approx_eq(w_v.border_box.width, r_v.border_box.height)) {
        std::printf("[diag abs-pct] c=(%.2f,%.2f) w=(%.2f,%.2f) t=(%.2f,%.2f) r=(%.2f,%.2f)\n",
                    c_v.border_box.width, c_v.border_box.height,
                    w_v.border_box.width, w_v.border_box.height,
                    t_v.border_box.width, t_v.border_box.height,
                    r_v.border_box.width, r_v.border_box.height);
    }
    GRAVITY_TEST_CHECK(approx_eq(t_v.border_box.height, r_v.border_box.height));
    GRAVITY_TEST_CHECK(approx_eq(t_v.border_box.width, r_v.border_box.height));
    GRAVITY_TEST_CHECK(approx_eq(w_v.border_box.width, r_v.border_box.height));

    gravity_layout_destroy(lay1);
    gravity_css_style_tree_destroy(st1);
    gravity_document_destroy(doc1);

    constexpr std::string_view kVertHtml =
        "<!doctype html><html><body style='margin:0'>"
        "<div id='c_rl_ref' style='writing-mode:vertical-rl;transform:translateX(0);font:20px/1 Ahem;width:300px;height:300px'>"
        "XX<br>XX <span id='rel_rl_ref' style='position:relative'>XX<span id='out_rl_ref' style='position:absolute;inline-size:100px'>YY"
        "<div id='i_rl_ref' style='inline-size:5px;block-size:5px'></div></span></span></div>"
        "<div id='c_rl_fix' style='writing-mode:vertical-rl;transform:translateX(0);font:20px/1 Ahem;width:300px;height:300px'>"
        "XX<br>XX <span id='rel_rl_fix' style='position:relative'>XX<span id='out_rl_fix' style='position:absolute;inline-size:100px'>YY"
        "<div id='i_rl_fix' style='inline-size:5px;block-size:5px;position:fixed'></div></span></span></div>"
        "<div id='c_lr_ref' style='writing-mode:vertical-lr;transform:translateX(0);font:20px/1 Ahem;width:300px;height:300px'>"
        "XX<br>XX <span id='rel_lr_ref' style='position:relative'>XX<span id='out_lr_ref' style='position:absolute;inline-size:100px'>YY"
        "<div id='i_lr_ref' style='inline-size:5px;block-size:5px'></div></span></span></div>"
        "<div id='c_lr_fix' style='writing-mode:vertical-lr;transform:translateX(0);font:20px/1 Ahem;width:300px;height:300px'>"
        "XX<br>XX <span id='rel_lr_fix' style='position:relative'>XX<span id='out_lr_fix' style='position:absolute;inline-size:100px'>YY"
        "<div id='i_lr_fix' style='inline-size:5px;block-size:5px;position:fixed'></div></span></span></div>"
        "</body></html>";

    GravityDocument* doc2 = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kVertHtml.data(), kVertHtml.size(), nullptr, &doc2) == GRAVITY_OK);
    GravityStyleTree* st2 = nullptr;
    GRAVITY_TEST_CHECK(gravity_css_resolve_document_styles(doc2, nullptr, 0U, nullptr, nullptr, &st2) == GRAVITY_OK);
    const GravityLayoutOptions opts2 = gravity_layout_default_options();
    GravityLayoutTree* lay2 = nullptr;
    GRAVITY_TEST_CHECK(gravity_layout_compute(doc2, st2, &opts2, nullptr, &lay2) == GRAVITY_OK);
    const GravityLayoutBoxView c_rl_ref = get_b(lay2, doc2, "#c_rl_ref");
    const GravityLayoutBoxView i_rl_ref = get_b(lay2, doc2, "#i_rl_ref");
    const GravityLayoutBoxView c_rl_fix = get_b(lay2, doc2, "#c_rl_fix");
    const GravityLayoutBoxView i_rl_fix = get_b(lay2, doc2, "#i_rl_fix");
    const GravityLayoutBoxView c_lr_ref = get_b(lay2, doc2, "#c_lr_ref");
    const GravityLayoutBoxView i_lr_ref = get_b(lay2, doc2, "#i_lr_ref");
    const GravityLayoutBoxView c_lr_fix = get_b(lay2, doc2, "#c_lr_fix");
    const GravityLayoutBoxView i_lr_fix = get_b(lay2, doc2, "#i_lr_fix");
    const float rl_ref_x = i_rl_ref.border_box.x - c_rl_ref.border_box.x;
    const float rl_fix_x = i_rl_fix.border_box.x - c_rl_fix.border_box.x;
    const float lr_ref_x = i_lr_ref.border_box.x - c_lr_ref.border_box.x;
    const float lr_fix_x = i_lr_fix.border_box.x - c_lr_fix.border_box.x;
    if (!approx_eq(rl_ref_x, rl_fix_x) || !approx_eq(lr_ref_x, lr_fix_x)) {
        const GravityLayoutBoxView out_rl_ref = get_b(lay2, doc2, "#out_rl_ref");
        const GravityLayoutBoxView out_rl_fix = get_b(lay2, doc2, "#out_rl_fix");
        const GravityLayoutBoxView rel_rl_ref = get_b(lay2, doc2, "#rel_rl_ref");
        const GravityLayoutBoxView rel_rl_fix = get_b(lay2, doc2, "#rel_rl_fix");
        const GravityLayoutBoxView out_lr_ref = get_b(lay2, doc2, "#out_lr_ref");
        const GravityLayoutBoxView out_lr_fix = get_b(lay2, doc2, "#out_lr_fix");
        std::printf("[diag vert-static] rl_ref=(%.2f,%.2f) rl_fix=(%.2f,%.2f) lr_ref=(%.2f,%.2f) lr_fix=(%.2f,%.2f)\n"
                    "  rel_rl_ref=(%.2f,w=%.2f) out_rl_ref=(%.2f,w=%.2f) rel_rl_fix=(%.2f,w=%.2f) out_rl_fix=(%.2f,w=%.2f)\n"
                    "  out_lr_ref=(%.2f,w=%.2f) out_lr_fix=(%.2f,w=%.2f)\n",
                    rl_ref_x, i_rl_ref.border_box.y - c_rl_ref.border_box.y,
                    rl_fix_x, i_rl_fix.border_box.y - c_rl_fix.border_box.y,
                    lr_ref_x, i_lr_ref.border_box.y - c_lr_ref.border_box.y,
                    lr_fix_x, i_lr_fix.border_box.y - c_lr_fix.border_box.y,
                    rel_rl_ref.border_box.x, rel_rl_ref.border_box.width,
                    out_rl_ref.border_box.x, out_rl_ref.border_box.width,
                    rel_rl_fix.border_box.x, rel_rl_fix.border_box.width,
                    out_rl_fix.border_box.x, out_rl_fix.border_box.width,
                    out_lr_ref.border_box.x - c_lr_ref.border_box.x, out_lr_ref.border_box.width,
                    out_lr_fix.border_box.x - c_lr_fix.border_box.x, out_lr_fix.border_box.width);
    }
    GRAVITY_TEST_CHECK(approx_eq(rl_ref_x, rl_fix_x));
    GRAVITY_TEST_CHECK(approx_eq(lr_ref_x, lr_fix_x));

    gravity_layout_destroy(lay2);
    gravity_css_style_tree_destroy(st2);
    gravity_document_destroy(doc2);
    return 0;
}

int test_flexbox_fieldset_multicol_table_baseline() {
    constexpr std::string_view kHtml =
        "<!doctype html><html><body style='margin:0'>"
        "<div style='display:flex;position:relative;line-height:0;align-items:first baseline'>"
        "<div id='et_div' style='font-size:20px'><span style='display:inline-block;width:1em;height:1em'></span></div>"
        "<table id='et_tbl' style='border-spacing:0'>"
        "<tr id='et_tr'><td id='et_c1' style='padding:5px;min-width:5px;min-height:5px;border:solid 10px'></td>"
        "<td id='et_c2' style='padding:5px;min-width:5px;min-height:5px;border:solid 5px'></td>"
        "<td id='et_c3' style='padding:5px;min-width:5px;min-height:5px;border:solid 20px'></td></tr>"
        "<tr><td style='padding:5px;min-width:5px;min-height:5px;border:solid 10px'></td>"
        "<td style='padding:5px;min-width:5px;min-height:5px;border:solid 5px'></td>"
        "<td style='padding:5px;min-width:5px;min-height:5px;border:solid 20px'></td></tr>"
        "</table></div></body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), nullptr, &doc) == GRAVITY_OK);
    GravityStyleTree* st = nullptr;
    GRAVITY_TEST_CHECK(gravity_css_resolve_document_styles(doc, nullptr, 0U, nullptr, nullptr, &st) == GRAVITY_OK);
    const GravityLayoutOptions opts = gravity_layout_default_options();
    GravityLayoutTree* lay = nullptr;
    GRAVITY_TEST_CHECK(gravity_layout_compute(doc, st, &opts, nullptr, &lay) == GRAVITY_OK);
    auto by_id = [&](std::string_view sel_s) -> GravityLayoutBoxView {
        GravityCssSelectorList* sel = nullptr;
        gravity_css_parse_selector(sel_s.data(), sel_s.size(), nullptr, &sel);
        const GravityNodeId nid = gravity_css_query_selector(sel, doc, GRAVITY_NODE_INVALID);
        gravity_css_selector_destroy(sel);
        GravityLayoutBoxView v{};
        gravity_layout_get_box(lay, gravity_layout_box_for_node(lay, nid), &v);
        return v;
    };
    const GravityLayoutBoxView div_v = by_id("#et_div");
    GRAVITY_TEST_CHECK(approx_eq(div_v.border_box.y, 20.0F));
    gravity_layout_destroy(lay);
    gravity_css_style_tree_destroy(st);
    gravity_document_destroy(doc);
    return 0;
}

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_css_color4_gradients_transforms_and_shadows);
    GRAVITY_RUN_TEST(test_hover_checked_pseudo_elements_and_keyframes);
    GRAVITY_RUN_TEST(test_table_colspan_fixed_and_auto_layout);
    GRAVITY_RUN_TEST(test_grid_areas_dense_sticky_and_bidi_rtl);
    GRAVITY_RUN_TEST(test_faz_b_slice1_grid_lanes_precision_and_alignment);
    GRAVITY_RUN_TEST(test_css_position_abs_pct_and_vertical_static);
    GRAVITY_RUN_TEST(test_flexbox_fieldset_multicol_table_baseline);
    GRAVITY_TEST_SUMMARY();
}
