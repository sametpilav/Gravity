#include "gravity/gravity.hpp"
#include "test_harness.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

namespace {

constexpr float kFloatTol = 0.05F;
constexpr float kLayoutTol = 0.5F;
constexpr uint32_t kViewportW = 800U;
constexpr uint32_t kViewportH = 600U;
constexpr size_t kCssBufCap = 8192U;
constexpr const char* kTestBaseUrl = "https://w1c.test/";
constexpr float kArTwo = 2.0F;
constexpr float kArThree = 3.0F;
constexpr float kArFour = 4.0F;
constexpr float kLogicalBlockWidthPx = 90.0F;
constexpr float kLogicalInlineHeightPx = 60.0F;
constexpr float kAnchorQuarterRatio = 0.25F;
constexpr float kAnchorFlippedQuarterRatio = 0.75F;
constexpr float kAnchorFallbackTopPx = 12.0F;
constexpr size_t kExpectedTryCandidateCount = 3U;
constexpr int32_t kOrdinalFirst = 1;
constexpr int32_t kOrdinalSecond = 2;
constexpr float kFlexShrinkZero = 0.0F;
constexpr float kFlexGrowOne = 1.0F;
constexpr uint8_t kGreenChannel = 128U;
constexpr uint8_t kMaxChannel = 255U;
constexpr float kStrokeWidthPx = 2.0F;

bool near_f(float a, float b, float tol = kFloatTol) noexcept {
    return std::fabs(a - b) <= tol;
}

GravityNodeId find_element_by_id(const GravityDocument* doc, std::string_view target_id) {
    if (doc == nullptr) return GRAVITY_NODE_INVALID;
    const GravityAtomTable* atoms = gravity_document_atoms_const(doc);
    const GravityAtom id_atom = gravity_atom_lookup(atoms, "id", 2U);
    if (id_atom == GRAVITY_ATOM_INVALID) return GRAVITY_NODE_INVALID;
    const size_t total = gravity_document_node_count(doc);
    for (size_t i = 1U; i <= total; ++i) {
        const GravityNodeId nid = static_cast<GravityNodeId>(i);
        if (gravity_dom_node_kind(doc, nid) != GRAVITY_NODE_ELEMENT) continue;
        GravityStrSpan val{};
        if (gravity_dom_element_get_attr(doc, nid, id_atom, &val) &&
            val.data != nullptr && std::string_view(val.data, val.length) == target_id) {
            return nid;
        }
    }
    return GRAVITY_NODE_INVALID;
}

bool get_box_view_by_id(const gravity::Page& page,
                        std::string_view target_id,
                        GravityLayoutBoxView& out_view) {
    const GravityDocument* doc = gravity_page_document(page.handle());
    const GravityLayoutTree* lyt = gravity_page_layout(page.handle());
    const GravityNodeId nid = find_element_by_id(doc, target_id);
    if (nid == GRAVITY_NODE_INVALID || lyt == nullptr) return false;
    const GravityBoxId bid = gravity_layout_box_for_node(lyt, nid);
    if (bid == GRAVITY_BOX_INVALID) return false;
    return gravity_layout_get_box(lyt, bid, &out_view);
}

std::string serialize_computed_style(const GravityStyleTree* styles, GravityNodeId nid) {
    if (styles == nullptr || nid == GRAVITY_NODE_INVALID) return {};
    char buf[kCssBufCap]{};
    size_t len = 0U;
    if (gravity_css_serialize_node_computed_style(styles, nid, buf, sizeof(buf), &len) != GRAVITY_OK) {
        return {};
    }
    return std::string(buf, len);
}

std::string serialize_pseudo_style(const GravityStyleTree* styles,
                                   GravityNodeId nid,
                                   std::string_view pseudo) {
    if (styles == nullptr || nid == GRAVITY_NODE_INVALID) return {};
    char buf[kCssBufCap]{};
    size_t len = 0U;
    if (gravity_css_serialize_pseudo_computed_style(
            styles, nid, pseudo.data(), pseudo.size(), buf, sizeof(buf), &len) != GRAVITY_OK) {
        return {};
    }
    return std::string(buf, len);
}

gravity::Page create_test_page(std::string_view html) {
    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kViewportW;
    cfg.viewport_height = kViewportH;
    auto page = gravity::Page::create(&cfg);
    if (page.valid()) {
        (void)page.load_html(html, kTestBaseUrl);
    }
    return page;
}

int test_w1c_abi_and_spec_constants() {
    /* CSS Anchor Positioning 1 named constants */
    GRAVITY_TEST_CHECK(GRAVITY_CSS_ANCHOR_MAX_FALLBACKS == 16);
    GRAVITY_TEST_CHECK(GRAVITY_CSS_POSITION_AREA_GRID_TRACKS == 3);
    GRAVITY_TEST_CHECK(GRAVITY_CSS_ANCHOR_NAME_MAX == 64);

    /* Zero-initialized ABI slots for Track 1C (contain, aspect-ratio auto, anchor-scope, compat) */
    const GravityComputedStyleExt ext{};
    GRAVITY_TEST_CHECK(ext.content_visibility == GRAVITY_CONTENT_VISIBILITY_VISIBLE);
    GRAVITY_TEST_CHECK(!ext.aspect_ratio_auto);
    GRAVITY_TEST_CHECK(!ext.anchor_scope_all && ext.anchor_scope[0] == '\0');
    GRAVITY_TEST_CHECK(!ext.has_text_fill_color && !ext.has_text_stroke_color);
    GRAVITY_TEST_CHECK(ext.appearance == GRAVITY_APPEARANCE_AUTO);
    GRAVITY_TEST_CHECK(!ext.display_run_in);
    GRAVITY_TEST_CHECK((GRAVITY_ALIGN_FLAG_UNSAFE & GRAVITY_ALIGN_FLAG_SAFE) == 0);

    constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><body><div style='display:flex;width:100px;height:50px'></div></body></html>";
    auto page = create_test_page(kHtml);
    GRAVITY_TEST_CHECK(page.valid());
    GRAVITY_TEST_CHECK(gravity_layout_box_count(gravity_page_layout(page.handle())) > 0U);
    return 0;
}

int test_css_sizing4_aspect_ratio_and_math_edge_cases() {
    /* CSS Values 4 §10.6 math functions (atan2/hypot/mod/rem/round) + CSS Sizing 4 aspect-ratio */
    constexpr std::string_view kHtml = R"HTML(<!DOCTYPE html><html><body style="margin:0">
      <div id="m_hypot" style="width:hypot(30px, 40px); height:10px"></div>
      <div id="m_mod_pos" style="width:mod(17px, 5px); height:10px"></div>
      <div id="m_mod_neg" style="width:mod(-17px, 5px); height:10px"></div>
      <div id="m_rem_neg" style="width:calc(20px + rem(-17px, 5px)); height:10px"></div>
      <div id="m_round_near" style="width:round(nearest, 14px, 5px); height:10px"></div>
      <div id="m_round_up" style="width:round(up, 11px, 5px); height:10px"></div>
      <div id="m_round_down" style="width:round(down, 14px, 5px); height:10px"></div>
      <div id="m_round_zero" style="width:calc(30px + round(to-zero, -14px, 5px)); height:10px"></div>
      <div id="m_atan2" style="width:calc(atan2(1, 1) / 1deg * 1px); height:10px"></div>

      <div id="ar_plain" style="width:100px; aspect-ratio:2 / 1"></div>
      <div id="ar_auto_first" style="width:120px; aspect-ratio:auto 3 / 1"></div>
      <div id="ar_auto_last" style="width:120px; aspect-ratio:4 / 1 auto"></div>
      <div id="ar_calc" style="width:100px; aspect-ratio:calc(4 / 2) / 1"></div>

      <div style="display:flex; width:200px; height:100px; align-items:stretch">
        <svg id="flex_svg_auto" width="40" height="20" style="aspect-ratio:auto 1 / 4; height:100px"></svg>
        <svg id="flex_svg_override" width="40" height="20" style="aspect-ratio:1 / 2; height:100px"></svg>
      </div>

      <div style="display:grid; grid-template-columns:200px; grid-template-rows:100px; align-items:stretch; justify-items:start">
        <svg id="grid_svg_auto" width="40" height="20" style="aspect-ratio:auto 1 / 4"></svg>
      </div>
      <div style="display:grid; grid-template-columns:200px; grid-template-rows:100px; align-items:stretch; justify-items:start">
        <svg id="grid_svg_override" width="40" height="20" style="aspect-ratio:1 / 2"></svg>
      </div>

      <div style="width:200px">
        <div id="sz_stretch" style="width:stretch; margin:0 20px; height:10px"></div>
        <div id="sz_fc" style="width:fit-content(80px)"><span style="display:inline-block; width:60px; height:5px"></span> <span style="display:inline-block; width:60px; height:5px"></span></div>
        <div id="sz_fc_floor" style="width:fit-content(40px)"><span style="display:inline-block; width:60px; height:5px"></span> <span style="display:inline-block; width:60px; height:5px"></span></div>
      </div>

      <div style="writing-mode:vertical-lr">
        <table id="vtbl_max" style="width:150px; max-width:min-content; border-spacing:0">
          <tr><td><div style="width:40px; height:40px"></div></td></tr>
        </table>
        <table id="vtbl_small_td" style="border-spacing:0">
          <tr><td id="vtd_small" style="width:1px; padding:0"><div style="width:50px; height:50px"></div></td></tr>
        </table>
      </div>
    </body></html>)HTML";

    auto page = create_test_page(kHtml);
    GRAVITY_TEST_CHECK(page.valid());
    const GravityDocument* doc = gravity_page_document(page.handle());
    const GravityStyleTree* styles = gravity_page_styles(page.handle());

    GravityLayoutBoxView v{};
    constexpr float kHypotExpected = 50.0F;
    constexpr float kModPosExpected = 2.0F;
    constexpr float kModNegExpected = 3.0F;
    constexpr float kRemNegExpected = 18.0F;
    constexpr float kRoundNearExpected = 15.0F;
    constexpr float kRoundUpExpected = 15.0F;
    constexpr float kRoundDownExpected = 10.0F;
    constexpr float kRoundZeroExpected = 20.0F;
    constexpr float kAtan2DegExpected = 45.0F;

    GRAVITY_TEST_CHECK(get_box_view_by_id(page, "m_hypot", v) && near_f(v.content_box.width, kHypotExpected, kLayoutTol));
    GRAVITY_TEST_CHECK(get_box_view_by_id(page, "m_mod_pos", v) && near_f(v.content_box.width, kModPosExpected, kLayoutTol));
    GRAVITY_TEST_CHECK(get_box_view_by_id(page, "m_mod_neg", v) && near_f(v.content_box.width, kModNegExpected, kLayoutTol));
    GRAVITY_TEST_CHECK(get_box_view_by_id(page, "m_rem_neg", v) && near_f(v.content_box.width, kRemNegExpected, kLayoutTol));
    GRAVITY_TEST_CHECK(get_box_view_by_id(page, "m_round_near", v) && near_f(v.content_box.width, kRoundNearExpected, kLayoutTol));
    GRAVITY_TEST_CHECK(get_box_view_by_id(page, "m_round_up", v) && near_f(v.content_box.width, kRoundUpExpected, kLayoutTol));
    GRAVITY_TEST_CHECK(get_box_view_by_id(page, "m_round_down", v) && near_f(v.content_box.width, kRoundDownExpected, kLayoutTol));
    GRAVITY_TEST_CHECK(get_box_view_by_id(page, "m_round_zero", v) && near_f(v.content_box.width, kRoundZeroExpected, kLayoutTol));
    GRAVITY_TEST_CHECK(get_box_view_by_id(page, "m_atan2", v) && near_f(v.content_box.width, kAtan2DegExpected, kLayoutTol));

    /* Aspect-ratio computed ext flags + values */
    const GravityComputedStyleExt* ex_plain = gravity_css_style_ext_for_node(styles, find_element_by_id(doc, "ar_plain"));
    const GravityComputedStyleExt* ex_af = gravity_css_style_ext_for_node(styles, find_element_by_id(doc, "ar_auto_first"));
    const GravityComputedStyleExt* ex_al = gravity_css_style_ext_for_node(styles, find_element_by_id(doc, "ar_auto_last"));
    const GravityNodeId n_ar_calc = find_element_by_id(doc, "ar_calc");
    const GravityComputedStyleExt* ex_calc = gravity_css_style_ext_for_node(styles, n_ar_calc);
    GRAVITY_TEST_CHECK(ex_plain != nullptr && ex_plain->has_aspect_ratio && !ex_plain->aspect_ratio_auto && near_f(ex_plain->aspect_ratio, kArTwo));
    GRAVITY_TEST_CHECK(ex_af != nullptr && ex_af->has_aspect_ratio && ex_af->aspect_ratio_auto && near_f(ex_af->aspect_ratio, kArThree));
    GRAVITY_TEST_CHECK(ex_al != nullptr && ex_al->has_aspect_ratio && ex_al->aspect_ratio_auto && near_f(ex_al->aspect_ratio, kArFour));
    GRAVITY_TEST_CHECK(ex_calc != nullptr && ex_calc->has_aspect_ratio && !ex_calc->aspect_ratio_auto && near_f(ex_calc->aspect_ratio, kArTwo));
    const std::string ser_ar_calc = serialize_computed_style(styles, n_ar_calc);
    GRAVITY_TEST_CHECK(ser_ar_calc.find("aspect-ratio: 2 / 1;") != std::string::npos);

    constexpr float kArPlainH = 50.0F;
    constexpr float kArAutoFirstH = 40.0F;
    constexpr float kArAutoLastH = 30.0F;
    GRAVITY_TEST_CHECK(get_box_view_by_id(page, "ar_plain", v) && near_f(v.content_box.height, kArPlainH, kLayoutTol));
    GRAVITY_TEST_CHECK(get_box_view_by_id(page, "ar_auto_first", v) && near_f(v.content_box.height, kArAutoFirstH, kLayoutTol));
    GRAVITY_TEST_CHECK(get_box_view_by_id(page, "ar_auto_last", v) && near_f(v.content_box.height, kArAutoLastH, kLayoutTol));

    /* Replaced SVG with aspect-ratio: auto 1/4 prefers natural 2/1 ratio in Grid/Flex, while bare 1/2 overrides. */
    constexpr float kExpectedNaturalStretchedW = 200.0F;
    constexpr float kExpectedOverrideStretchedW = 50.0F;
    GRAVITY_TEST_CHECK(get_box_view_by_id(page, "grid_svg_auto", v) && near_f(v.content_box.width, kExpectedNaturalStretchedW, kLayoutTol));
    GRAVITY_TEST_CHECK(get_box_view_by_id(page, "grid_svg_override", v) && near_f(v.content_box.width, kExpectedOverrideStretchedW, kLayoutTol));

    /* stretch & fit-content(<len>): min(max-content, max(min-content, arg)) */
    constexpr float kStretchExpectedW = 160.0F;
    constexpr float kFitContentCapW = 80.0F;
    constexpr float kFitContentMinFloorW = 60.0F;
    GRAVITY_TEST_CHECK(get_box_view_by_id(page, "sz_stretch", v) && near_f(v.content_box.width, kStretchExpectedW, kLayoutTol));
    GRAVITY_TEST_CHECK(get_box_view_by_id(page, "sz_fc", v) && near_f(v.content_box.width, kFitContentCapW, kLayoutTol));
    GRAVITY_TEST_CHECK(get_box_view_by_id(page, "sz_fc_floor", v) && near_f(v.content_box.width, kFitContentMinFloorW, kLayoutTol));

    /* Vertical-WM table block-axis max-width:min-content ignored (keeps 150px) & td min block-size expands to 50px */
    constexpr float kVertTblBigW = 150.0F;
    constexpr float kVertTdMinW = 50.0F;
    GRAVITY_TEST_CHECK(get_box_view_by_id(page, "vtbl_max", v) && near_f(v.content_box.width, kVertTblBigW, kLayoutTol));
    GRAVITY_TEST_CHECK(get_box_view_by_id(page, "vtd_small", v) && near_f(v.content_box.width, kVertTdMinW, kLayoutTol));
    return 0;
}

int test_css_align3_place_shorthands_safe_unsafe_and_baseline() {
    constexpr std::string_view kHtml = R"HTML(<!DOCTYPE html><html><body style="margin:0">
      <div id="pc_base" style="display:grid; place-content:baseline"></div>
      <div id="pc_safe_unsafe" style="display:flex; align-content:safe center; justify-content:unsafe end"></div>
      <div id="pi_legacy" style="display:block; justify-items:legacy right"></div>
      <div id="ps_invalid" style="display:grid; place-self:safe stretch"></div>

      <div id="flex_safe" style="display:flex; width:100px; height:40px; justify-content:safe center">
        <div id="flex_safe_item" style="width:160px; height:20px; flex:none"></div>
      </div>
      <div id="flex_unsafe" style="display:flex; width:100px; height:40px; justify-content:unsafe center">
        <div id="flex_unsafe_item" style="width:160px; height:20px; flex:none"></div>
      </div>

      <div id="grid_rtl_safe" style="display:grid; direction:rtl; width:100px; grid-template-columns:100px; justify-items:safe left">
        <div id="grid_rtl_item" style="width:140px; height:20px"></div>
      </div>

      <table style="border-spacing:0">
        <tr>
          <td id="td_empty_pad" style="vertical-align:baseline; padding:50px 0 0 0; width:10px"></td>
          <td id="td_text_sib" style="vertical-align:baseline; padding:0"><div id="td_text_inner" style="height:20px; font-size:16px">X</div></td>
        </tr>
      </table>
    </body></html>)HTML";

    auto page = create_test_page(kHtml);
    GRAVITY_TEST_CHECK(page.valid());
    const GravityDocument* doc = gravity_page_document(page.handle());
    const GravityStyleTree* styles = gravity_page_styles(page.handle());

    /* CSS Align 3 §5.3: single-value place-content: baseline -> justify-content: start */
    const GravityNodeId n_pc = find_element_by_id(doc, "pc_base");
    const GravityComputedStyle* st_pc = gravity_css_style_for_node(styles, n_pc);
    const GravityComputedStyleExt* ex_pc = gravity_css_style_ext_for_node(styles, n_pc);
    GRAVITY_TEST_CHECK(st_pc != nullptr && ex_pc != nullptr);
    GRAVITY_TEST_CHECK(st_pc->align_content == GRAVITY_ALIGN_BASELINE);
    GRAVITY_TEST_CHECK(st_pc->justify_content == GRAVITY_ALIGN_FLEX_START);
    GRAVITY_TEST_CHECK((ex_pc->justify_content_flags & GRAVITY_ALIGN_FLAG_LOGICAL_START_END) != 0U);

    /* safe / unsafe flags & serialization */
    const GravityNodeId n_su = find_element_by_id(doc, "pc_safe_unsafe");
    const GravityComputedStyleExt* ex_su = gravity_css_style_ext_for_node(styles, n_su);
    GRAVITY_TEST_CHECK(ex_su != nullptr);
    GRAVITY_TEST_CHECK((ex_su->align_content_flags & GRAVITY_ALIGN_FLAG_SAFE) != 0U);
    GRAVITY_TEST_CHECK((ex_su->align_content_flags & GRAVITY_ALIGN_FLAG_UNSAFE) == 0U);
    GRAVITY_TEST_CHECK((ex_su->justify_content_flags & GRAVITY_ALIGN_FLAG_UNSAFE) != 0U);
    GRAVITY_TEST_CHECK((ex_su->justify_content_flags & GRAVITY_ALIGN_FLAG_SAFE) == 0U);
    const std::string ser_su = serialize_computed_style(styles, n_su);
    GRAVITY_TEST_CHECK(ser_su.find("align-content: safe center;") != std::string::npos);
    GRAVITY_TEST_CHECK(ser_su.find("justify-content: unsafe end;") != std::string::npos);

    /* legacy right parsed cleanly */
    const GravityComputedStyleExt* ex_leg = gravity_css_style_ext_for_node(styles, find_element_by_id(doc, "pi_legacy"));
    GRAVITY_TEST_CHECK(ex_leg != nullptr && ex_leg->justify_items == GRAVITY_ALIGN_FLEX_END);
    GRAVITY_TEST_CHECK((ex_leg->justify_items_flags & GRAVITY_ALIGN_FLAG_PHYSICAL_LR) != 0U);

    /* Invalid `safe stretch` rejected -> remains initial auto/normal */
    const GravityNodeId n_inv = find_element_by_id(doc, "ps_invalid");
    const GravityComputedStyle* st_inv = gravity_css_style_for_node(styles, n_inv);
    GRAVITY_TEST_CHECK(st_inv != nullptr && !st_inv->has_align_self);

    /* Flex safe vs unsafe overflow geometry */
    GravityLayoutBoxView v_safe{}, v_unsafe{}, v_rtl{};
    constexpr float kUnsafeCenterOverflowX = -30.0F;
    constexpr float kRtlSafeStartOverflowX = -40.0F;
    GRAVITY_TEST_CHECK(get_box_view_by_id(page, "flex_safe_item", v_safe));
    GRAVITY_TEST_CHECK(get_box_view_by_id(page, "flex_unsafe_item", v_unsafe));
    GRAVITY_TEST_CHECK(near_f(v_safe.border_box.x, 0.0F, kLayoutTol));
    GRAVITY_TEST_CHECK(near_f(v_unsafe.border_box.x, kUnsafeCenterOverflowX, kLayoutTol));

    /* Grid RTL safe left falls back to alignment container's start edge (right edge => x = 100 - 140 = -40) */
    GRAVITY_TEST_CHECK(get_box_view_by_id(page, "grid_rtl_item", v_rtl));
    GRAVITY_TEST_CHECK(near_f(v_rtl.border_box.x, kRtlSafeStartOverflowX, kLayoutTol));

    /* Empty table cell with 50px top padding must NOT shift sibling text cell downward */
    GravityLayoutBoxView v_td{}, v_inner{};
    GRAVITY_TEST_CHECK(get_box_view_by_id(page, "td_text_sib", v_td));
    GRAVITY_TEST_CHECK(get_box_view_by_id(page, "td_text_inner", v_inner));
    GRAVITY_TEST_CHECK(near_f(v_inner.border_box.y, v_td.content_box.y, kLayoutTol));
    return 0;
}

int test_css_contain2_display3_pseudo4() {
    constexpr std::string_view kHtml = R"HTML(<!DOCTYPE html><html><head><style>
      #p_marker { display: list-item; }
      #p_marker::marker { color: rgb(10, 20, 30); }
      #p_fline::first-line { color: rgb(40, 50, 60); }
      #p_dlg::backdrop { background-color: rgb(70, 80, 90); }
      #p_inp::placeholder { color: rgb(100, 110, 120); }
    </style></head><body style="margin:0">
      <div id="grid_cis" style="display:grid; grid-template:1fr 2fr / 3fr 4fr; gap:5px; contain:size; contain-intrinsic-size:70px 80px; width:max-content">
        <div id="gc1"></div><div id="gc2"></div><div id="gc3"></div><div id="gc4"></div>
      </div>
      <div id="grid_logical_cis" style="display:grid; writing-mode:vertical-lr; contain:size; contain-intrinsic-inline-size:60px; contain-intrinsic-block-size:90px; width:max-content"></div>
      <div id="flex_cis" style="display:flex; contain:size; contain-intrinsic-size:120px 50px; width:max-content">
        <div style="width:300px; height:200px"></div>
      </div>

      <span id="c_inline" style="contain:strict">inline</span>
      <table id="c_table" style="contain:size layout paint"><tr><td id="c_cell" style="contain:size paint">cell</td></tr></table>
      <div id="c_paint_blk" style="contain:paint; width:50px; height:50px"></div>
      <div id="c_wc" style="will-change:contain"></div>

      <div id="cv_auto" style="content-visibility:auto">a</div>
      <div id="cv_hidden" style="content-visibility:hidden"><div id="cv_hidden_child">hidden</div></div>
      <ruby id="cv_ruby" style="content-visibility:hidden">base<rt id="cv_rt">ann</rt></ruby>

      <div id="d_flow_root" style="display:flow-root"></div>
      <div id="d_run_in" style="display:run-in"><span id="d_run_in_inh" style="display:inherit"></span></div>
      <div id="d_li_fr" style="display:flow-root list-item"></div>
      <button id="d_btn_cell" style="display:table-cell">btn</button>
      <fieldset id="d_fs_row" style="display:table-row"></fieldset>

      <div id="p_marker">item</div>
      <div id="p_fline">first line text</div>
      <dialog id="p_dlg" open>dialog</dialog>
      <input id="p_inp" placeholder="hint">
    </body></html>)HTML";

    auto page = create_test_page(kHtml);
    GRAVITY_TEST_CHECK(page.valid());
    const GravityDocument* doc = gravity_page_document(page.handle());
    const GravityStyleTree* styles = gravity_page_styles(page.handle());

    /* Grid contain:size + contain-intrinsic-size: 70px 80px */
    GravityLayoutBoxView v{};
    constexpr float kGridCisW = 70.0F;
    constexpr float kGridCisH = 80.0F;
    constexpr float kFlexCisW = 120.0F;
    constexpr float kFlexCisH = 50.0F;
    GRAVITY_TEST_CHECK(get_box_view_by_id(page, "grid_cis", v));
    GRAVITY_TEST_CHECK(near_f(v.content_box.width, kGridCisW, kLayoutTol));
    GRAVITY_TEST_CHECK(near_f(v.content_box.height, kGridCisH, kLayoutTol));

    /* Logical contain-intrinsic-inline/block-size in vertical-lr map to physical height=60, width=90 */
    const GravityComputedStyleExt* ex_lcis =
        gravity_css_style_ext_for_node(styles, find_element_by_id(doc, "grid_logical_cis"));
    GRAVITY_TEST_CHECK(ex_lcis != nullptr);
    GRAVITY_TEST_CHECK(ex_lcis->contain_intrinsic_width.unit == GRAVITY_LEN_PX &&
                       near_f(ex_lcis->contain_intrinsic_width.value, kLogicalBlockWidthPx));
    GRAVITY_TEST_CHECK(ex_lcis->contain_intrinsic_height.unit == GRAVITY_LEN_PX &&
                       near_f(ex_lcis->contain_intrinsic_height.value, kLogicalInlineHeightPx));

    /* Flex contain:size + contain-intrinsic-size */
    GRAVITY_TEST_CHECK(get_box_view_by_id(page, "flex_cis", v));
    GRAVITY_TEST_CHECK(near_f(v.content_box.width, kFlexCisW, kLayoutTol));
    GRAVITY_TEST_CHECK(near_f(v.content_box.height, kFlexCisH, kLayoutTol));

    /* Display-type applicability (CSS Contain 2 §3.1-§3.3) */
    const GravityComputedStyleExt* ex_inl =
        gravity_css_style_ext_for_node(styles, find_element_by_id(doc, "c_inline"));
    GRAVITY_TEST_CHECK(ex_inl != nullptr);
    GRAVITY_TEST_CHECK((ex_inl->contain_flags & (GRAVITY_CONTAIN_SIZE | GRAVITY_CONTAIN_LAYOUT | GRAVITY_CONTAIN_PAINT)) == 0U);
    GRAVITY_TEST_CHECK((ex_inl->contain_flags & GRAVITY_CONTAIN_STYLE) != 0U);

    const GravityComputedStyleExt* ex_tbl =
        gravity_css_style_ext_for_node(styles, find_element_by_id(doc, "c_table"));
    const GravityComputedStyleExt* ex_cell =
        gravity_css_style_ext_for_node(styles, find_element_by_id(doc, "c_cell"));
    GRAVITY_TEST_CHECK(ex_tbl != nullptr && (ex_tbl->contain_flags & GRAVITY_CONTAIN_SIZE) == 0U);
    GRAVITY_TEST_CHECK((ex_tbl->contain_flags & GRAVITY_CONTAIN_PAINT) != 0U);
    GRAVITY_TEST_CHECK(ex_cell != nullptr && (ex_cell->contain_flags & GRAVITY_CONTAIN_SIZE) == 0U);
    GRAVITY_TEST_CHECK((ex_cell->contain_flags & GRAVITY_CONTAIN_PAINT) != 0U);

    /* contain: paint sets clip & stacking context while keeping CSSOM overflow: visible & display: block */
    const GravityNodeId n_pb = find_element_by_id(doc, "c_paint_blk");
    const GravityComputedStyle* st_pb = gravity_css_style_for_node(styles, n_pb);
    const GravityComputedStyleExt* ex_pb = gravity_css_style_ext_for_node(styles, n_pb);
    GRAVITY_TEST_CHECK(st_pb != nullptr && ex_pb != nullptr);
    GRAVITY_TEST_CHECK(ex_pb->isolate);
    GRAVITY_TEST_CHECK(st_pb->overflow_x == GRAVITY_OVERFLOW_CLIP);
    GRAVITY_TEST_CHECK(ex_pb->overflow_x == GRAVITY_OVERFLOW_VISIBLE);
    const std::string ser_pb = serialize_computed_style(styles, n_pb);
    GRAVITY_TEST_CHECK(ser_pb.find("display: block;") != std::string::npos);
    GRAVITY_TEST_CHECK(ser_pb.find("overflow-x: visible;") != std::string::npos);

    /* will-change: contain establishes stacking context and CB */
    const GravityComputedStyleExt* ex_wc =
        gravity_css_style_ext_for_node(styles, find_element_by_id(doc, "c_wc"));
    GRAVITY_TEST_CHECK(ex_wc != nullptr && ex_wc->isolate && ex_wc->will_change_cb);

    /* content-visibility: auto | hidden & non-applicability on <ruby> */
    const GravityComputedStyleExt* ex_cva =
        gravity_css_style_ext_for_node(styles, find_element_by_id(doc, "cv_auto"));
    const GravityComputedStyleExt* ex_cvh =
        gravity_css_style_ext_for_node(styles, find_element_by_id(doc, "cv_hidden"));
    const GravityComputedStyle* st_cvhc =
        gravity_css_style_for_node(styles, find_element_by_id(doc, "cv_hidden_child"));
    const GravityComputedStyle* st_rt =
        gravity_css_style_for_node(styles, find_element_by_id(doc, "cv_rt"));
    GRAVITY_TEST_CHECK(ex_cva != nullptr && ex_cva->content_visibility == GRAVITY_CONTENT_VISIBILITY_AUTO);
    GRAVITY_TEST_CHECK((ex_cva->contain_flags & (GRAVITY_CONTAIN_LAYOUT | GRAVITY_CONTAIN_STYLE | GRAVITY_CONTAIN_PAINT)) ==
                       (GRAVITY_CONTAIN_LAYOUT | GRAVITY_CONTAIN_STYLE | GRAVITY_CONTAIN_PAINT));
    GRAVITY_TEST_CHECK(ex_cvh != nullptr && ex_cvh->content_visibility == GRAVITY_CONTENT_VISIBILITY_HIDDEN);
    GRAVITY_TEST_CHECK((ex_cvh->contain_flags & GRAVITY_CONTAIN_SIZE) != 0U);
    GRAVITY_TEST_CHECK(st_cvhc != nullptr && st_cvhc->display == GRAVITY_DISPLAY_NONE);
    GRAVITY_TEST_CHECK(st_rt != nullptr && st_rt->display != GRAVITY_DISPLAY_NONE);

    /* Display 3: flow-root, run-in, flow-root list-item, widget/fieldset coercion */
    GRAVITY_TEST_CHECK(gravity_css_style_for_node(styles, find_element_by_id(doc, "d_flow_root"))->display == GRAVITY_DISPLAY_FLOW_ROOT);
    const GravityComputedStyleExt* ex_ri =
        gravity_css_style_ext_for_node(styles, find_element_by_id(doc, "d_run_in"));
    const GravityComputedStyleExt* ex_ri_inh =
        gravity_css_style_ext_for_node(styles, find_element_by_id(doc, "d_run_in_inh"));
    GRAVITY_TEST_CHECK(ex_ri != nullptr && ex_ri->display_run_in);
    GRAVITY_TEST_CHECK(ex_ri_inh != nullptr && ex_ri_inh->display_run_in);
    GRAVITY_TEST_CHECK(gravity_css_style_for_node(styles, find_element_by_id(doc, "d_li_fr"))->display == GRAVITY_DISPLAY_LIST_ITEM);
    GRAVITY_TEST_CHECK(gravity_css_style_for_node(styles, find_element_by_id(doc, "d_btn_cell"))->display == GRAVITY_DISPLAY_INLINE_BLOCK);
    GRAVITY_TEST_CHECK(gravity_css_style_for_node(styles, find_element_by_id(doc, "d_fs_row"))->display == GRAVITY_DISPLAY_BLOCK);

    /* Pseudo 4: ::marker, ::first-line, ::backdrop, ::placeholder */
    GRAVITY_TEST_CHECK(serialize_pseudo_style(styles, find_element_by_id(doc, "p_marker"), "::marker").find("rgb(10, 20, 30)") != std::string::npos);
    GRAVITY_TEST_CHECK(serialize_pseudo_style(styles, find_element_by_id(doc, "p_fline"), "::first-line").find("rgb(40, 50, 60)") != std::string::npos);
    GRAVITY_TEST_CHECK(serialize_pseudo_style(styles, find_element_by_id(doc, "p_dlg"), "::backdrop").find("rgb(70, 80, 90)") != std::string::npos);
    GRAVITY_TEST_CHECK(serialize_pseudo_style(styles, find_element_by_id(doc, "p_inp"), "::placeholder").find("rgb(100, 110, 120)") != std::string::npos);
    return 0;
}

int test_css_anchor_positioning1() {
    constexpr std::string_view kHtml = R"HTML(<!DOCTYPE html><html><head><style>
      @position-try --below {
        top: anchor(--a bottom);
        bottom: auto;
      }
    </style></head><body style="margin:0">
      <div id="sc_all" style="anchor-scope:all">
        <div id="anc_multi" style="anchor-name:--a, --b"></div>
      </div>
      <div id="sc_list" style="anchor-scope:--a, --b"></div>
      <div id="sc_none" style="anchor-scope:none"></div>

      <div id="par_anc" style="position:fixed; position-anchor:--a">
        <div id="ch_match" style="position:fixed; position-anchor:match-parent"></div>
      </div>
      <div id="par_stat" style="position:static; position-anchor:--a">
        <div id="ch_nomatch" style="position:fixed; position-anchor:match-parent"></div>
      </div>

      <div id="pa_box" style="position:absolute; position-anchor:--a; position-area:top span-right"></div>
      <div id="afn_box" style="position:absolute; position-anchor:--a;
                               top:anchor(25% --a, 12px);
                               left:anchor(--a right);
                               width:anchor-size();
                               height:anchor-size(block --a, 30px);
                               position-try-fallbacks:flip-block, flip-inline, --below;
                               position-try-order:most-block-size"></div>
    </body></html>)HTML";

    auto page = create_test_page(kHtml);
    GRAVITY_TEST_CHECK(page.valid());
    const GravityDocument* doc = gravity_page_document(page.handle());
    const GravityStyleTree* styles = gravity_page_styles(page.handle());

    /* anchor-name comma list + anchor-scope */
    const GravityComputedStyleExt* ex_am =
        gravity_css_style_ext_for_node(styles, find_element_by_id(doc, "anc_multi"));
    GRAVITY_TEST_CHECK(ex_am != nullptr && std::string_view(ex_am->anchor_name) == "--a");

    const GravityComputedStyleExt* ex_sa =
        gravity_css_style_ext_for_node(styles, find_element_by_id(doc, "sc_all"));
    const GravityComputedStyleExt* ex_sl =
        gravity_css_style_ext_for_node(styles, find_element_by_id(doc, "sc_list"));
    const GravityComputedStyleExt* ex_sn =
        gravity_css_style_ext_for_node(styles, find_element_by_id(doc, "sc_none"));
    GRAVITY_TEST_CHECK(ex_sa != nullptr && ex_sa->anchor_scope_all);
    GRAVITY_TEST_CHECK(ex_sl != nullptr && !ex_sl->anchor_scope_all &&
                       std::string_view(ex_sl->anchor_scope) == "--a, --b");
    GRAVITY_TEST_CHECK(ex_sn != nullptr && !ex_sn->anchor_scope_all && ex_sn->anchor_scope[0] == '\0');

    /* position-anchor: match-parent */
    const GravityComputedStyleExt* ex_cm =
        gravity_css_style_ext_for_node(styles, find_element_by_id(doc, "ch_match"));
    const GravityComputedStyleExt* ex_cn =
        gravity_css_style_ext_for_node(styles, find_element_by_id(doc, "ch_nomatch"));
    GRAVITY_TEST_CHECK(ex_cm != nullptr && std::string_view(ex_cm->position_anchor) == "--a");
    GRAVITY_TEST_CHECK(ex_cn != nullptr && ex_cn->position_anchor[0] == '\0');

    /* position-area 3x3 grid */
    GravityCssPositionAreaTracks tracks{};
    const GravityNodeId n_pa = find_element_by_id(doc, "pa_box");
    GRAVITY_TEST_CHECK(gravity_css_resolve_position_area(
        styles, n_pa, GRAVITY_WM_HORIZONTAL_TB, GRAVITY_DIRECTION_LTR, &tracks));
    GRAVITY_TEST_CHECK(tracks.active && tracks.y0 == 0U && tracks.y1 == 1U &&
                       tracks.x0 == 1U && tracks.x1 == static_cast<uint8_t>(GRAVITY_CSS_POSITION_AREA_GRID_TRACKS));

    /* anchor() reversed arg order + 25% ratio + anchor-size() 0/2 args */
    const GravityNodeId n_afn = find_element_by_id(doc, "afn_box");
    const GravityComputedStyleExt* ex_afn = gravity_css_style_ext_for_node(styles, n_afn);
    const GravityComputedStyle* st_afn = gravity_css_style_for_node(styles, n_afn);
    GRAVITY_TEST_CHECK(ex_afn != nullptr && st_afn != nullptr);
    GRAVITY_TEST_CHECK(ex_afn->anchor_insets[0].has_anchor &&
                       std::string_view(ex_afn->anchor_insets[0].target_name) == "--a" &&
                       near_f(ex_afn->anchor_insets[0].ratio, kAnchorQuarterRatio));
    GRAVITY_TEST_CHECK(st_afn->inset.top.unit == GRAVITY_LEN_PX && near_f(st_afn->inset.top.value, kAnchorFallbackTopPx));
    GRAVITY_TEST_CHECK(ex_afn->anchor_insets[3].has_anchor &&
                       ex_afn->anchor_insets[3].edge == GRAVITY_ANCHOR_RIGHT);
    GRAVITY_TEST_CHECK(ex_afn->anchor_sizes[0].has_anchor &&
                       ex_afn->anchor_sizes[0].edge == GRAVITY_ANCHOR_CENTER);
    GRAVITY_TEST_CHECK(ex_afn->anchor_sizes[1].has_anchor &&
                       ex_afn->anchor_sizes[1].edge == GRAVITY_ANCHOR_SIZE_BLOCK &&
                       std::string_view(ex_afn->anchor_sizes[1].target_name) == "--a");

    /* position-try-fallbacks (flip-block flips 25% -> 75% involution, flip-inline flips left->right, @position-try) */
    GravityCssPositionTryCandidate cands[GRAVITY_CSS_ANCHOR_MAX_FALLBACKS]{};
    GravityCssPositionTryOrder order = GRAVITY_POS_TRY_ORDER_NORMAL;
    const size_t n_cands = gravity_css_build_position_try_candidates(
        styles, n_afn, GRAVITY_WM_HORIZONTAL_TB, GRAVITY_DIRECTION_LTR,
        cands, GRAVITY_CSS_ANCHOR_MAX_FALLBACKS, &order);
    GRAVITY_TEST_CHECK(order == GRAVITY_POS_TRY_ORDER_MOST_BLOCK_SIZE);
    GRAVITY_TEST_CHECK(n_cands == kExpectedTryCandidateCount);
    /* Candidate 0 (flip-block): top -> bottom with flipped ratio 1.0 - 0.25 = 0.75 */
    GRAVITY_TEST_CHECK(cands[0].anchor_insets[2].has_anchor && near_f(cands[0].anchor_insets[2].ratio, kAnchorFlippedQuarterRatio));
    /* Candidate 1 (flip-inline): left: anchor(--a right) -> right: anchor(--a left) */
    GRAVITY_TEST_CHECK(cands[1].anchor_insets[1].has_anchor &&
                       cands[1].anchor_insets[1].edge == GRAVITY_ANCHOR_LEFT);
    /* Candidate 2 (@position-try --below): top: anchor(--a bottom) */
    GRAVITY_TEST_CHECK(cands[2].anchor_insets[0].has_anchor &&
                       cands[2].anchor_insets[0].edge == GRAVITY_ANCHOR_BOTTOM);
    return 0;
}

int test_whatwg_compat_webkit_aliases() {
    constexpr std::string_view kHtml = R"HTML(<!DOCTYPE html><html><body style="margin:0">
      <div id="wb_box" style="display:-webkit-box; width:200px; flex-wrap:wrap">
        <div id="wb_c1" style="width:120px; height:20px; -webkit-box-ordinal-group:2"></div>
        <div id="wb_c2" style="width:120px; height:20px; -webkit-box-ordinal-group:1; -webkit-box-flex:1"></div>
      </div>
      <fieldset id="wb_fs" style="display:-webkit-box"></fieldset>

      <div id="wk_grad_side" style="width:50px; height:50px; background-image:-webkit-linear-gradient(left, red, blue)"></div>
      <div id="wk_grad_deg" style="width:50px; height:50px; background-image:-webkit-linear-gradient(0deg, red, blue)"></div>

      <div id="wk_app" style="-webkit-appearance:none"></div>
      <div id="wk_bgclip" style="-webkit-background-clip:content"></div>

      <div id="wk_tfc_par" style="color:rgb(255, 0, 0); -webkit-text-fill-color:rgb(0, 128, 0); -webkit-text-stroke:2px rgb(0, 0, 255)">
        <span id="wk_tfc_child">text</span>
      </div>
      <div id="wk_stroke_cc" style="color:rgb(255, 0, 0); -webkit-text-fill-color:rgb(0, 128, 0); -webkit-text-stroke:2px">stroke</div>
    </body></html>)HTML";

    auto page = create_test_page(kHtml);
    GRAVITY_TEST_CHECK(page.valid());
    const GravityDocument* doc = gravity_page_document(page.handle());
    const GravityStyleTree* styles = gravity_page_styles(page.handle());

    /* -webkit-box ignores flex-wrap, defaults children flex-shrink:0, maps ordinal-group & box-flex, fieldset->block */
    const GravityComputedStyle* st_wb = gravity_css_style_for_node(styles, find_element_by_id(doc, "wb_box"));
    const GravityComputedStyle* st_c1 = gravity_css_style_for_node(styles, find_element_by_id(doc, "wb_c1"));
    const GravityComputedStyle* st_c2 = gravity_css_style_for_node(styles, find_element_by_id(doc, "wb_c2"));
    const GravityComputedStyle* st_fs = gravity_css_style_for_node(styles, find_element_by_id(doc, "wb_fs"));
    GRAVITY_TEST_CHECK(st_wb != nullptr && st_wb->display == GRAVITY_DISPLAY_FLEX && st_wb->flex_wrap == GRAVITY_FLEX_NOWRAP);
    GRAVITY_TEST_CHECK(st_c1 != nullptr && near_f(st_c1->flex_shrink, kFlexShrinkZero) && st_c1->order == kOrdinalSecond);
    GRAVITY_TEST_CHECK(st_c2 != nullptr && near_f(st_c2->flex_grow, kFlexGrowOne) && st_c2->order == kOrdinalFirst);
    GRAVITY_TEST_CHECK(st_fs != nullptr && st_fs->display == GRAVITY_DISPLAY_BLOCK);

    /* -webkit-linear-gradient: `left` -> 90deg bearing; polar `0deg` -> 90deg modern bearing */
    const GravityComputedStyle* st_gs = gravity_css_style_for_node(styles, find_element_by_id(doc, "wk_grad_side"));
    const GravityComputedStyle* st_gd = gravity_css_style_for_node(styles, find_element_by_id(doc, "wk_grad_deg"));
    constexpr float kRightBearingDeg = 90.0F;
    GRAVITY_TEST_CHECK(st_gs != nullptr && st_gs->background_gradient.has_gradient &&
                       near_f(st_gs->background_gradient.angle_deg, kRightBearingDeg));
    GRAVITY_TEST_CHECK(st_gd != nullptr && st_gd->background_gradient.has_gradient &&
                       near_f(st_gd->background_gradient.angle_deg, kRightBearingDeg));

    /* -webkit-appearance: none & -webkit-background-clip: content -> content-box */
    const GravityComputedStyleExt* ex_app =
        gravity_css_style_ext_for_node(styles, find_element_by_id(doc, "wk_app"));
    GRAVITY_TEST_CHECK(ex_app != nullptr && ex_app->appearance == GRAVITY_APPEARANCE_NONE);
    const std::string ser_bc = serialize_computed_style(styles, find_element_by_id(doc, "wk_bgclip"));
    GRAVITY_TEST_CHECK(ser_bc.find("background-clip: content-box;") != std::string::npos);

    /* -webkit-text-fill-color & -webkit-text-stroke inheritance + CSSOM color preservation */
    const GravityNodeId n_tfc = find_element_by_id(doc, "wk_tfc_par");
    const GravityNodeId n_ch = find_element_by_id(doc, "wk_tfc_child");
    const GravityComputedStyle* st_tfc = gravity_css_style_for_node(styles, n_tfc);
    const GravityComputedStyleExt* ex_ch = gravity_css_style_ext_for_node(styles, n_ch);
    GRAVITY_TEST_CHECK(st_tfc != nullptr && st_tfc->color.r == 0U && st_tfc->color.g == kGreenChannel && st_tfc->color.b == 0U);
    GRAVITY_TEST_CHECK(ex_ch != nullptr && ex_ch->has_text_fill_color &&
                       ex_ch->text_fill_color.g == kGreenChannel &&
                       ex_ch->has_text_stroke_color && ex_ch->text_stroke_color.b == kMaxChannel &&
                       near_f(ex_ch->text_stroke_width_px, kStrokeWidthPx));
    const std::string ser_tfc = serialize_computed_style(styles, n_tfc);
    GRAVITY_TEST_CHECK(ser_tfc.find("color: rgb(255, 0, 0);") != std::string::npos);

    /* -webkit-text-stroke: 2px resolves currentcolor against original color (red), not text-fill-color (green) */
    const GravityComputedStyleExt* ex_scc =
        gravity_css_style_ext_for_node(styles, find_element_by_id(doc, "wk_stroke_cc"));
    GRAVITY_TEST_CHECK(ex_scc != nullptr && ex_scc->has_text_stroke_color &&
                       ex_scc->text_stroke_color.r == kMaxChannel &&
                       ex_scc->text_stroke_color.g == 0U &&
                       ex_scc->text_stroke_color.b == 0U &&
                       near_f(ex_scc->text_stroke_width_px, kStrokeWidthPx));
    return 0;
}

int test_w2_anchor_contain_display_and_float_clearance() {
    /* 1. CSS Anchor Positioning 1: multi-name anchor, anchor-scope isolation, calc(anchor()),
     *    anchor-size(), position-area + flip-block fallback, and position-visibility hiding. */
    {
        constexpr std::string_view kAnchorHtml =
            "<!DOCTYPE html><html><body style='margin:0'>"
            "<div style='position:relative;width:400px;height:200px'>"
            "  <div id='outer_anc' style='position:absolute;left:20px;top:30px;width:60px;height:40px;"
            "       anchor-name:--a, --b'></div>"
            "  <div id='t_multi' style='position:absolute;position-anchor:--b;"
            "       left:calc(anchor(right) + 10px);top:anchor(top);"
            "       width:anchor-size(width);height:20px'></div>"
            "  <div style='position:relative;anchor-scope:--a;width:400px;height:200px'>"
            "    <div id='scoped_anc' style='position:absolute;left:150px;top:10px;width:50px;height:30px;"
            "         anchor-name:--a'></div>"
            "    <div id='t_scoped' style='position:absolute;position-anchor:--a;"
            "         left:anchor(right);top:anchor(bottom);width:20px;height:20px'></div>"
            "  </div>"
            "</div>"
            "<div style='position:relative;width:200px;height:120px'>"
            "  <div style='position:absolute;left:10px;top:5px;width:40px;height:20px;anchor-name:--flip'></div>"
            "  <div id='t_flip' style='position:absolute;position-anchor:--flip;"
            "       position-area:top center;position-try-fallbacks:flip-block;"
            "       width:40px;height:40px'></div>"
            "</div>"
            "</body></html>";
        auto page = create_test_page(kAnchorHtml);
        GRAVITY_TEST_CHECK(page.valid());
        GravityLayoutBoxView v_multi{}, v_scoped{}, v_flip{};
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "t_multi", v_multi));
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "t_scoped", v_scoped));
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "t_flip", v_flip));
        constexpr float kMultiLeftPx = 90.0F;   /* 20 + 60 + 10 */
        constexpr float kMultiTopPx = 30.0F;
        constexpr float kMultiWidthPx = 60.0F;
        constexpr float kScopedLeftPx = 200.0F; /* 150 + 50 */
        constexpr float kScopedTopPx = 40.0F;   /* 10 + 30 */
        constexpr float kFlipTopAfterFlipPx = 225.0F; /* container y=200 + anchor bottom=25 */
        GRAVITY_TEST_CHECK(near_f(v_multi.border_box.x, kMultiLeftPx, kLayoutTol));
        GRAVITY_TEST_CHECK(near_f(v_multi.border_box.y, kMultiTopPx, kLayoutTol));
        GRAVITY_TEST_CHECK(near_f(v_multi.border_box.width, kMultiWidthPx, kLayoutTol));
        GRAVITY_TEST_CHECK(near_f(v_scoped.border_box.x, kScopedLeftPx, kLayoutTol));
        GRAVITY_TEST_CHECK(near_f(v_scoped.border_box.y, kScopedTopPx, kLayoutTol));
        GRAVITY_TEST_CHECK(near_f(v_flip.border_box.y, kFlipTopAfterFlipPx, kLayoutTol));
    }

    /* 2. CSS Contain 2: contain: size on replaced element, contain: layout BFC float avoidance
     *    (including disjoint conflicting float band), contain: style quote & counter scoping with
     *    display: contents exemption, contain: paint table caption clipping, and content-visibility: hidden SVG. */
    {
        constexpr std::string_view kContainHtml =
            "<!DOCTYPE html><html><head><style>"
            "body { margin: 0; contain: size; }"
            ".c_outer { counter-reset: n 0; }"
            ".c_item::before { counter-increment: n 1; content: counter(n); }"
            ".c_scope { contain: style; }"
            ".c_contents { display: contents; contain: style; }"
            "</style></head><body>"
            "<svg id='sz_img' viewBox='0 0 120 80' style='contain:size'></svg>"
            "<svg id='sz_cis' viewBox='0 0 120 80' style='contain:size;contain-intrinsic-size:35px 25px'></svg>"
            "<div id='bfc_wrap' style='width:100px'>"
            "  <div style='float:left;width:60px;height:40px'></div>"
            "  <div id='bfc_zero' style='contain:layout;width:60px;height:10px'></div>"
            "</div>"
            "<table style='contain:paint;width:100px'>"
            "  <caption id='cap_clip'>Caption</caption>"
            "  <tr><td>Cell</td></tr>"
            "</table>"
            "<div class='c_outer'>"
            "  <div id='c1' class='c_item'></div>"
            "  <div class='c_scope'><div id='c_in' class='c_item'></div></div>"
            "  <div class='c_contents'><div id='c_ex' class='c_item'></div></div>"
            "  <div id='c2' class='c_item'></div>"
            "</div>"
            "<svg id='hid_svg' width='50' height='50' style='content-visibility:hidden'>"
            "  <rect width='50' height='50' fill='red' />"
            "</svg>"
            "</body></html>";
        auto page = create_test_page(kContainHtml);
        GRAVITY_TEST_CHECK(page.valid());
        const GravityLayoutTree* lyt = gravity_page_layout(page.handle());
        const GravityDocument* doc = gravity_page_document(page.handle());
        GRAVITY_TEST_CHECK(lyt != nullptr && doc != nullptr);

        GravityLayoutBoxView v_img{}, v_cis{}, v_wrap{}, v_bfc{}, v_cap{};
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "sz_img", v_img));
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "sz_cis", v_cis));
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "bfc_wrap", v_wrap));
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "bfc_zero", v_bfc));
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "cap_clip", v_cap));

        constexpr float kZeroPx = 0.0F;
        constexpr float kCisW = 35.0F;
        constexpr float kCisH = 25.0F;
        constexpr float kExpectedBfcPushY = 40.0F;
        GRAVITY_TEST_CHECK(near_f(v_img.content_box.width, kZeroPx, kLayoutTol));
        GRAVITY_TEST_CHECK(near_f(v_img.content_box.height, kZeroPx, kLayoutTol));
        GRAVITY_TEST_CHECK(near_f(v_cis.content_box.width, kCisW, kLayoutTol));
        GRAVITY_TEST_CHECK(near_f(v_cis.content_box.height, kCisH, kLayoutTol));
        GRAVITY_TEST_CHECK(near_f(v_bfc.border_box.y - v_wrap.content_box.y,
                                  kExpectedBfcPushY, kLayoutTol));
        GRAVITY_TEST_CHECK(v_cap.style.overflow_x == GRAVITY_OVERFLOW_CLIP &&
                           v_cap.style.overflow_y == GRAVITY_OVERFLOW_CLIP);

        /* Verify scoped counter text on ::before boxes: c1="1", c_in="1", c_ex="2", c2="3". */
        auto read_first_text_under = [&](std::string_view id) -> std::string {
            const GravityNodeId nid = find_element_by_id(doc, id);
            if (nid == GRAVITY_NODE_INVALID) return {};
            const GravityBoxId bid = gravity_layout_box_for_node(lyt, nid);
            if (bid == GRAVITY_BOX_INVALID) return {};
            const size_t n = gravity_layout_box_count(lyt);
            for (size_t bi = 1U; bi <= n; ++bi) {
                GravityLayoutBoxView bv{};
                if (!gravity_layout_get_box(lyt, static_cast<GravityBoxId>(bi), &bv)) continue;
                if (bv.kind != GRAVITY_BOX_TEXT || bv.text.data == nullptr || bv.text.length == 0U) {
                    continue;
                }
                for (GravityBoxId a = bv.parent; a != GRAVITY_BOX_INVALID;) {
                    if (a == bid) return std::string(bv.text.data, bv.text.length);
                    GravityLayoutBoxView av{};
                    if (!gravity_layout_get_box(lyt, a, &av)) break;
                    a = av.parent;
                }
            }
            return {};
        };
        GRAVITY_TEST_CHECK(read_first_text_under("c1") == "1");
        GRAVITY_TEST_CHECK(read_first_text_under("c_in") == "1");
        GRAVITY_TEST_CHECK(read_first_text_under("c_ex") == "2");
        GRAVITY_TEST_CHECK(read_first_text_under("c2") == "3");
    }

    /* 3. CSS Display 3: flow-root list-item BFC, closed <details> hiding non-summary, <select size>. */
    {
        constexpr std::string_view kDispHtml =
            "<!DOCTYPE html><html><body style='margin:0'>"
            "<div id='fr_li' style='display:flow-root list-item;margin-left:30px'>"
            "  <div style='float:left;width:20px;height:45px'></div>"
            "</div>"
            "<details id='det_closed'><summary id='det_sum'>Title</summary>"
            "  <div id='det_body' style='height:80px'>Hidden</div>"
            "</details>"
            "<select id='sel3' size='3'><option>A</option><option>B</option><option>C</option></select>"
            "</body></html>";
        auto page = create_test_page(kDispHtml);
        GRAVITY_TEST_CHECK(page.valid());
        GravityLayoutBoxView v_frli{}, v_det{}, v_sum{}, v_sel{};
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "fr_li", v_frli));
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "det_closed", v_det));
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "det_sum", v_sum));
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "sel3", v_sel));
        constexpr float kFloatInsideHeightPx = 45.0F;
        constexpr float kClosedDetailsMaxExtraPx = 2.0F;
        constexpr float kSelectThreeRowMinH = 40.0F;
        GRAVITY_TEST_CHECK(v_frli.content_box.height >= kFloatInsideHeightPx - kLayoutTol);
        GRAVITY_TEST_CHECK(v_det.border_box.height <= v_sum.border_box.height + kClosedDetailsMaxExtraPx);
        GRAVITY_TEST_CHECK(v_sel.border_box.height >= kSelectThreeRowMinH);
    }

    /* 4. CSS 2.2 §9.5 / §9.5.2 Float Clearance on floated <figure> / replaced blocks:
     *    - Cleared block with margin-top places border-top flush with float bottom (no double mt).
     *    - Cleared block whose hypothetical position already clears float introduces no clearance.
     *    - Self-collapsing clear: both expands parent height to float margin-box bottom.
     *    - Line box overlapping a float starting >1px below line top narrows around the float. */
    {
        constexpr std::string_view kClearHtml =
            "<!DOCTYPE html><html><body style='margin:0'>"
            "<div id='case_a' style='width:300px'>"
            "  <figure style='float:right;width:100px;height:100px;margin:0 0 6px 0'></figure>"
            "  <div style='height:40px;margin-bottom:10px'></div>"
            "  <div id='clr_flush' style='clear:both;margin-top:20px;height:20px'></div>"
            "</div>"
            "<div id='case_b' style='width:300px'>"
            "  <figure style='float:left;width:100px;height:50px;margin:0'></figure>"
            "  <div style='height:40px'></div>"
            "  <div id='clr_noclear' style='clear:both;margin-top:30px;height:20px'></div>"
            "</div>"
            "<div id='case_c' style='width:300px'>"
            "  <div style='float:left;width:80px;height:75px;margin-bottom:5px'></div>"
            "  <div id='clr_empty' style='clear:both'></div>"
            "</div>"
            "</body></html>";
        auto page = create_test_page(kClearHtml);
        GRAVITY_TEST_CHECK(page.valid());
        GravityLayoutBoxView v_ca{}, v_flush{}, v_cb{}, v_noclr{}, v_cc{};
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "case_a", v_ca));
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "clr_flush", v_flush));
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "case_b", v_cb));
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "clr_noclear", v_noclr));
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "case_c", v_cc));
        constexpr float kExpectedFlushOffsetY = 106.0F;   /* float 100 + mb 6; NOT 106 + 20 */
        constexpr float kExpectedNoClearOffsetY = 70.0F;  /* 40 + mt 30 (> float 50) */
        constexpr float kExpectedSelfCollapseH = 80.0F;   /* float 75 + mb 5 */
        GRAVITY_TEST_CHECK(near_f(v_flush.border_box.y - v_ca.content_box.y,
                                  kExpectedFlushOffsetY, kLayoutTol));
        GRAVITY_TEST_CHECK(near_f(v_noclr.border_box.y - v_cb.content_box.y,
                                  kExpectedNoClearOffsetY, kLayoutTol));
        GRAVITY_TEST_CHECK(near_f(v_cc.content_box.height, kExpectedSelfCollapseH, kLayoutTol));
    }

    return 0;
}

int test_s3_t05_subgrid_crashtest_webkit_box_anchored_and_vert_table() {
    /* 1. CSS Grid Level 2 §2.1: nested inline-grid subgrid with multiple items must clamp
     *    tracks without OOB vector writes (regression for subgrid-reflow-root crashtest),
     *    and negative-start subgrid placement must preserve exact end line before clamping. */
    {
        constexpr std::string_view kSubgridHtml = R"HTML(<!DOCTYPE html><html><body style="margin:0">
          <div style="display:grid">
            <div id="sg_crash" style="display:inline-grid; grid-template-rows:subgrid; grid-template-columns:40px">
              <div id="sg_c1" style="height:20px">A</div>
              <div id="sg_c2" style="height:20px">B</div>
              <div id="sg_c3" style="height:20px">C</div>
            </div>
          </div>
          <div style="display:grid; grid-template-columns:30px 30px 30px 30px; grid-template-rows:20px">
            <div style="display:grid; grid-column:1 / 5; grid-template-columns:subgrid">
              <div id="sg_neg" style="grid-column:-6 / span 5; height:20px"></div>
            </div>
          </div>
        </body></html>)HTML";
        auto page = create_test_page(kSubgridHtml);
        GRAVITY_TEST_CHECK(page.valid());
        GravityLayoutBoxView v_sg{}, v_c1{}, v_c2{}, v_c3{}, v_neg{};
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "sg_crash", v_sg));
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "sg_c1", v_c1));
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "sg_c2", v_c2));
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "sg_c3", v_c3));
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "sg_neg", v_neg));
        constexpr float kSubgridColPx = 40.0F;
        constexpr float kExpectedClampedSpanW = 120.0F; /* 4 tracks * 30px (-6 -> col -1, span 5 -> end 4 -> clamped [0,4]) */
        GRAVITY_TEST_CHECK(near_f(v_c1.border_box.width, kSubgridColPx, kLayoutTol));
        GRAVITY_TEST_CHECK(v_sg.border_box.width >= kSubgridColPx - kLayoutTol);
        GRAVITY_TEST_CHECK(near_f(v_c1.border_box.y, v_c2.border_box.y, kLayoutTol));
        GRAVITY_TEST_CHECK(near_f(v_c2.border_box.y, v_c3.border_box.y, kLayoutTol));
        GRAVITY_TEST_CHECK(near_f(v_neg.border_box.width, kExpectedClampedSpanW, kLayoutTol));
    }

    /* 2. CSS Anchor Positioning 2 §2 / CSS Containment 3 §2.1: container-type: anchored
     *    (standalone or combined with inline-size/size) implies style containment (counter isolation). */
    {
        constexpr std::string_view kAnchoredHtml = R"HTML(<!DOCTYPE html><html><head><style>
          .outer { counter-reset: k 0; }
          .inc::before { counter-increment: k 1; content: counter(k); }
          #ct_anch { container-type: anchored; }
          #ct_combo { container-type: inline-size anchored; }
        </style></head><body style="margin:0">
          <div class="outer">
            <div id="k1" class="inc"></div>
            <div id="ct_anch"><div id="k_in" class="inc"></div></div>
            <div id="ct_combo"><div id="k_combo" class="inc"></div></div>
            <div id="k2" class="inc"></div>
          </div>
        </body></html>)HTML";
        auto page = create_test_page(kAnchoredHtml);
        GRAVITY_TEST_CHECK(page.valid());
        const GravityDocument* doc = gravity_page_document(page.handle());
        const GravityStyleTree* styles = gravity_page_styles(page.handle());
        const GravityLayoutTree* lyt = gravity_page_layout(page.handle());
        GRAVITY_TEST_CHECK(doc != nullptr && styles != nullptr && lyt != nullptr);

        const GravityComputedStyleExt* ex_anch =
            gravity_css_style_ext_for_node(styles, find_element_by_id(doc, "ct_anch"));
        const GravityComputedStyleExt* ex_combo =
            gravity_css_style_ext_for_node(styles, find_element_by_id(doc, "ct_combo"));
        GRAVITY_TEST_CHECK(ex_anch != nullptr &&
                           ex_anch->container_type == GRAVITY_CONTAINER_NORMAL &&
                           (ex_anch->contain_flags & GRAVITY_CONTAIN_STYLE) != 0U);
        GRAVITY_TEST_CHECK(ex_combo != nullptr &&
                           ex_combo->container_type == GRAVITY_CONTAINER_INLINE_SIZE &&
                           (ex_combo->contain_flags & GRAVITY_CONTAIN_STYLE) != 0U);

        auto first_text_in = [&](std::string_view id) -> std::string {
            const GravityNodeId nid = find_element_by_id(doc, id);
            if (nid == GRAVITY_NODE_INVALID) return {};
            const GravityBoxId bid = gravity_layout_box_for_node(lyt, nid);
            if (bid == GRAVITY_BOX_INVALID) return {};
            const size_t n = gravity_layout_box_count(lyt);
            for (size_t bi = 1U; bi <= n; ++bi) {
                GravityLayoutBoxView bv{};
                if (!gravity_layout_get_box(lyt, static_cast<GravityBoxId>(bi), &bv)) continue;
                if (bv.kind != GRAVITY_BOX_TEXT || bv.text.data == nullptr || bv.text.length == 0U) {
                    continue;
                }
                for (GravityBoxId a = bv.parent; a != GRAVITY_BOX_INVALID;) {
                    if (a == bid) return std::string(bv.text.data, bv.text.length);
                    GravityLayoutBoxView av{};
                    if (!gravity_layout_get_box(lyt, a, &av)) break;
                    a = av.parent;
                }
            }
            return {};
        };
        GRAVITY_TEST_CHECK(first_text_in("k1") == "1");
        GRAVITY_TEST_CHECK(first_text_in("k_in") == "1");
        GRAVITY_TEST_CHECK(first_text_in("k_combo") == "1");
        GRAVITY_TEST_CHECK(first_text_in("k2") == "2");
    }

    /* 3. WHATWG Compatibility §3.3 / CSS Flexbox §4.5: legacy -webkit-box & -webkit-inline-box
     *    suppress automatic minimum sizing on flex items except non-compressible <fieldset>. */
    {
        constexpr std::string_view kWebkitBoxHtml = R"HTML(<!DOCTYPE html><html><head><style>
          .wb_row { display: -webkit-box; width: 50px; height: 50px; }
          .wb_col { display: -webkit-inline-box; -webkit-box-orient: vertical; width: 50px; height: 50px; }
          .wb_row > *, .wb_col > * { display: block; -webkit-box-flex: 1; border: 0; padding: 0; margin: 0; }
        </style></head><body style="margin:0">
          <div class="wb_row"><svg id="wb_r_svg" width="300" height="100"></svg></div>
          <div class="wb_row"><canvas id="wb_r_cvs" width="300" height="100"></canvas></div>
          <div class="wb_row"><img id="wb_r_img" src="data:image/svg+xml,<svg width='300' height='100' xmlns='http://www.w3.org/2000/svg'></svg>"></div>
          <div class="wb_row"><fieldset id="wb_r_fs"><div style="width:140px;height:10px"></div></fieldset></div>
          <div class="wb_col"><svg id="wb_c_svg" width="100" height="300"></svg></div>
          <div class="wb_col"><canvas id="wb_c_cvs" width="100" height="300"></canvas></div>
          <div class="wb_col"><img id="wb_c_img" src="data:image/svg+xml,<svg width='100' height='300' xmlns='http://www.w3.org/2000/svg'></svg>"></div>
          <div class="wb_col"><fieldset id="wb_c_fs"><div style="width:10px;height:140px"></div></fieldset></div>
        </body></html>)HTML";
        auto page = create_test_page(kWebkitBoxHtml);
        GRAVITY_TEST_CHECK(page.valid());
        GravityLayoutBoxView v{};
        constexpr float kWebkitBoxCapPx = 50.0F;
        constexpr float kFieldsetMinPx = 140.0F;
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "wb_r_svg", v) &&
                           near_f(v.border_box.width, kWebkitBoxCapPx, kLayoutTol));
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "wb_r_cvs", v) &&
                           near_f(v.border_box.width, kWebkitBoxCapPx, kLayoutTol));
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "wb_r_img", v) &&
                           near_f(v.border_box.width, kWebkitBoxCapPx, kLayoutTol));
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "wb_r_fs", v) &&
                           v.border_box.width >= kFieldsetMinPx - kLayoutTol);
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "wb_c_svg", v) &&
                           near_f(v.border_box.height, kWebkitBoxCapPx, kLayoutTol));
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "wb_c_cvs", v) &&
                           near_f(v.border_box.height, kWebkitBoxCapPx, kLayoutTol));
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "wb_c_img", v) &&
                           near_f(v.border_box.height, kWebkitBoxCapPx, kLayoutTol));
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "wb_c_fs", v) &&
                           v.border_box.height >= kFieldsetMinPx - kLayoutTol);
    }

    /* 4. CSS Writing Modes 3 §4.1 & CSS Tables 3: vertical table min-content inline shrink
     *    under definite height + orthogonal table cell vertical-align in both directions. */
    {
        constexpr std::string_view kVertTblHtml = R"HTML(<!DOCTYPE html><html><body style="margin:0">
          <table id="vt_cap" style="writing-mode:vertical-rl; height:120px; border-spacing:0; font-size:20px; line-height:1">
            <tr>
              <td style="padding:0">AAA BBB CCC DDD EEE</td>
              <td style="padding:0">FFF GGG HHH</td>
            </tr>
          </table>
          <table style="writing-mode:vertical-rl; height:300px; border-spacing:0">
            <tr>
              <td style="writing-mode:horizontal-tb; height:100px; width:80px; padding:0; vertical-align:top">
                <div id="vh_top" style="width:20px; height:20px"></div>
              </td>
              <td style="writing-mode:horizontal-tb; height:100px; width:80px; padding:0; vertical-align:middle">
                <div id="vh_mid" style="width:20px; height:20px"></div>
              </td>
              <td style="writing-mode:horizontal-tb; height:100px; width:80px; padding:0; vertical-align:bottom">
                <div id="vh_bot" style="width:20px; height:20px"></div>
              </td>
            </tr>
          </table>
          <table style="writing-mode:horizontal-tb; width:300px; border-spacing:0">
            <tr>
              <td style="writing-mode:vertical-rl; width:100px; height:80px; padding:0; vertical-align:top">
                <div id="hv_top" style="width:20px; height:20px"></div>
              </td>
              <td style="writing-mode:vertical-rl; width:100px; height:80px; padding:0; vertical-align:middle">
                <div id="hv_mid" style="width:20px; height:20px"></div>
              </td>
              <td style="writing-mode:vertical-rl; width:100px; height:80px; padding:0; vertical-align:bottom">
                <div id="hv_bot" style="width:20px; height:20px"></div>
              </td>
            </tr>
          </table>
        </body></html>)HTML";
        auto page = create_test_page(kVertTblHtml);
        GRAVITY_TEST_CHECK(page.valid());
        GravityLayoutBoxView v_cap{}, vh_top{}, vh_mid{}, vh_bot{}, hv_top{}, hv_mid{}, hv_bot{};
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "vt_cap", v_cap));
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "vh_top", vh_top));
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "vh_mid", vh_mid));
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "vh_bot", vh_bot));
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "hv_top", hv_top));
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "hv_mid", hv_mid));
        GRAVITY_TEST_CHECK(get_box_view_by_id(page, "hv_bot", hv_bot));

        constexpr float kVertTblDefHeightPx = 120.0F;
        constexpr float kOrthCellStridePx = 100.0F;
        constexpr float kValignStepPx = 40.0F; /* (100 - 20) / 2 */
        GRAVITY_TEST_CHECK(near_f(v_cap.border_box.height, kVertTblDefHeightPx, kLayoutTol));
        /* Horizontal cells inside vertical-rl table: vertical-align shifts along physical Y within each 100px cell. */
        const float vh_mid_y_delta = (vh_mid.border_box.y - vh_top.border_box.y) - kOrthCellStridePx;
        const float vh_bot_y_delta = (vh_bot.border_box.y - vh_top.border_box.y) - (kOrthCellStridePx * kArTwo);
        GRAVITY_TEST_CHECK(near_f(vh_mid_y_delta, kValignStepPx, kLayoutTol));
        GRAVITY_TEST_CHECK(near_f(vh_bot_y_delta, kValignStepPx * kArTwo, kLayoutTol));
        /* Vertical-rl cells inside horizontal-tb table: top=right (+80), middle (+40), bottom=left (+0) within each 100px cell. */
        const float hv_mid_rel_x = (hv_mid.border_box.x - hv_top.border_box.x) - kOrthCellStridePx;
        const float hv_bot_rel_x = (hv_bot.border_box.x - hv_top.border_box.x) - (kOrthCellStridePx * kArTwo);
        GRAVITY_TEST_CHECK(near_f(hv_mid_rel_x, -kValignStepPx, kLayoutTol));
        GRAVITY_TEST_CHECK(near_f(hv_bot_rel_x, -(kValignStepPx * kArTwo), kLayoutTol));
    }

    return 0;
}

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_w1c_abi_and_spec_constants);
    GRAVITY_RUN_TEST(test_css_sizing4_aspect_ratio_and_math_edge_cases);
    GRAVITY_RUN_TEST(test_css_align3_place_shorthands_safe_unsafe_and_baseline);
    GRAVITY_RUN_TEST(test_css_contain2_display3_pseudo4);
    GRAVITY_RUN_TEST(test_css_anchor_positioning1);
    GRAVITY_RUN_TEST(test_whatwg_compat_webkit_aliases);
    GRAVITY_RUN_TEST(test_w2_anchor_contain_display_and_float_clearance);
    GRAVITY_RUN_TEST(test_s3_t05_subgrid_crashtest_webkit_box_anchored_and_vert_table);
    GRAVITY_TEST_SUMMARY();
}
