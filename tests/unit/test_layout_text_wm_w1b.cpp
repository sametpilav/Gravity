#include "gravity/gravity.hpp"
#include "gravity/core/spec_constants.h"
#include "test_harness.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace {

constexpr float kDefaultVpWidthPx = 800.0F;
constexpr float kDefaultVpHeightPx = 600.0F;
constexpr float kGeomEpsPx = 0.5F;
constexpr float kTightEpsPx = 0.1F;
constexpr float kZeroPx = 0.0F;
constexpr uint32_t kZeroCols = 0U;

bool approx_px(float a, float b, float eps = kGeomEpsPx) noexcept {
    return std::fabs(a - b) <= eps;
}

struct LayoutFixture {
    GravityDocument* doc = nullptr;
    gravity::StyleTree styles;
    gravity::LayoutTree layout;

    ~LayoutFixture() {
        if (doc != nullptr) {
            gravity_document_destroy(doc);
        }
    }

    bool load(std::string_view html,
              float vp_w = kDefaultVpWidthPx,
              float vp_h = kDefaultVpHeightPx) {
        if (doc != nullptr) {
            gravity_document_destroy(doc);
            doc = nullptr;
        }
        if (gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) != GRAVITY_OK ||
            doc == nullptr) {
            return false;
        }
        GravityCssResolveOptions copts = gravity_css_default_resolve_options();
        copts.viewport_width_px = vp_w;
        copts.viewport_height_px = vp_h;
        styles = gravity::StyleTree::resolve_document(doc, &copts);
        if (!styles.valid()) return false;

        GravityLayoutOptions lopts = gravity_layout_default_options();
        lopts.viewport_width_px = vp_w;
        lopts.viewport_height_px = vp_h;
        layout = gravity::LayoutTree::compute(doc, styles.handle(), &lopts);
        return layout.valid();
    }

    GravityNodeId query_node(const char* sel) const {
        return gravity::CssSelector::parse(sel).query_first(doc);
    }

    GravityBoxId query_box_id(const char* sel) const {
        const GravityNodeId n = query_node(sel);
        return (n != GRAVITY_NODE_INVALID) ? layout.box_for(n) : GRAVITY_BOX_INVALID;
    }

    bool query_box(const char* sel, GravityLayoutBoxView& out_view) const {
        const GravityBoxId bid = query_box_id(sel);
        return bid != GRAVITY_BOX_INVALID && gravity_layout_get_box(layout.handle(), bid, &out_view);
    }

    const GravityComputedStyleExt* query_ext(const char* sel) const {
        const GravityBoxId bid = query_box_id(sel);
        return (bid != GRAVITY_BOX_INVALID)
                   ? gravity_layout_box_style_ext(layout.handle(), bid)
                   : nullptr;
    }

    size_t count_text_frags_under(GravityBoxId root_box, std::string* out_concat = nullptr) const {
        if (out_concat != nullptr) out_concat->clear();
        size_t total = 0U;
        const size_t n = gravity_layout_box_count(layout.handle());
        for (size_t bi = 1U; bi <= n; ++bi) {
            GravityLayoutBoxView v{};
            if (!gravity_layout_get_box(layout.handle(), static_cast<GravityBoxId>(bi), &v)) continue;
            if (v.kind != GRAVITY_BOX_TEXT) continue;
            /* Walk up to verify root_box is an ancestor. */
            bool under = false;
            for (GravityBoxId a = v.parent; a != GRAVITY_BOX_INVALID;) {
                if (a == root_box) { under = true; break; }
                GravityLayoutBoxView av{};
                if (!gravity_layout_get_box(layout.handle(), a, &av)) break;
                a = av.parent;
            }
            if (!under) continue;
            const size_t fc = gravity_layout_box_text_fragment_count(
                layout.handle(), static_cast<GravityBoxId>(bi));
            if (fc > 1U) {
                for (size_t fi = 0U; fi < fc; ++fi) {
                    GravityTextLineFragmentView fv{};
                    if (gravity_layout_box_text_fragment_at(
                            layout.handle(), static_cast<GravityBoxId>(bi), fi, &fv) &&
                        fv.text.data != nullptr && fv.text.length > 0U) {
                        ++total;
                        if (out_concat != nullptr) {
                            out_concat->append(fv.text.data, fv.text.length);
                        }
                    }
                }
            } else if (v.text.data != nullptr && v.text.length > 0U &&
                       v.content_box.width > kZeroPx && v.content_box.height > kZeroPx) {
                ++total;
                if (out_concat != nullptr) {
                    out_concat->append(v.text.data, v.text.length);
                }
            }
        }
        return total;
    }
};

int test_w1b_abi_and_constants() {
    constexpr int kExpectedSoftHyphenCp = 0x00AD;
    constexpr int kExpectedIdeographicSpaceCp = 0x3000;
    constexpr int kExpectedTabSizeDefault = 8;
    constexpr int kExpectedMulticolGapEm = 1;
    constexpr int kExpectedMaxColumns = 64;
    GRAVITY_TEST_CHECK(GRAVITY_UNICODE_SOFT_HYPHEN == kExpectedSoftHyphenCp);
    GRAVITY_TEST_CHECK(GRAVITY_UNICODE_IDEOGRAPHIC_SPACE == kExpectedIdeographicSpaceCp);
    GRAVITY_TEST_CHECK(GRAVITY_CSS_TAB_SIZE_DEFAULT == kExpectedTabSizeDefault);
    GRAVITY_TEST_CHECK(GRAVITY_CSS_MULTICOL_GAP_DEFAULT_EM == kExpectedMulticolGapEm);
    GRAVITY_TEST_CHECK(GRAVITY_LAYOUT_MAX_COLUMNS == kExpectedMaxColumns);
    GRAVITY_TEST_CHECK(GRAVITY_CSS_MULTICOL_BALANCE_MAX_ITER > 0);

    const GravityComputedStyleExt ext{};
    GRAVITY_TEST_CHECK(ext.writing_mode == GRAVITY_WM_HORIZONTAL_TB);
    GRAVITY_TEST_CHECK(ext.white_space_collapse == GRAVITY_WS_COLLAPSE_INHERIT_SHORTHAND);
    GRAVITY_TEST_CHECK(ext.word_break == GRAVITY_WORD_BREAK_NORMAL);
    GRAVITY_TEST_CHECK(ext.overflow_wrap == GRAVITY_OVERFLOW_WRAP_NORMAL);
    GRAVITY_TEST_CHECK(ext.hyphens == GRAVITY_HYPHENS_MANUAL);
    GRAVITY_TEST_CHECK(ext.text_align_last == GRAVITY_TEXT_ALIGN_LAST_AUTO);
    GRAVITY_TEST_CHECK(!ext.has_tab_size && !ext.text_indent_hanging && !ext.text_indent_each_line);
    GRAVITY_TEST_CHECK(ext.hanging_punctuation_flags == GRAVITY_HANGING_PUNCT_NONE);
    GRAVITY_TEST_CHECK(!ext.has_overflow_clip_margin);

    GravityPageConfig cfg = gravity_page_default_config();
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());
    constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><body><p style='writing-mode:horizontal-tb'>Gravity W1B</p></body></html>";
    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://w1b.test/") == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_layout_box_count(gravity_page_layout(page.handle())) > 0U);
    return 0;
}

int test_w1b_logical_properties_isomorphism() {
    /* Verify CSS Logical Properties 1 across horizontal-tb, vertical-rl, vertical-lr, sideways-lr x ltr/rtl. */
    constexpr float kInlineSizePx = 120.0F;
    constexpr float kBlockSizePx = 60.0F;
    constexpr float kMarInlineStartPx = 10.0F;
    constexpr float kMarInlineEndPx = 20.0F;
    constexpr float kMarBlockStartPx = 30.0F;
    constexpr float kMarBlockEndPx = 40.0F;
    constexpr float kPadInlineStartPx = 5.0F;
    constexpr float kPadBlockEndPx = 7.0F;
    constexpr float kInsetInlineStartPx = 12.0F;
    constexpr float kInsetBlockStartPx = 18.0F;
    constexpr float kRadStartStartPx = 9.0F;

    constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><head><style>"
        "body { margin: 0; }"
        ".cb { position: relative; width: 300px; height: 300px; }"
        ".box {"
        "  inline-size: 120px; block-size: 60px;"
        "  margin-inline-start: 10px; margin-inline-end: 20px;"
        "  margin-block-start: 30px; margin-block-end: 40px;"
        "  padding-inline-start: 5px; padding-block-end: 7px;"
        "  border-start-start-radius: 9px;"
        "  overflow-inline: clip; overflow-block: hidden;"
        "}"
        ".abs { position: absolute; inline-size: 20px; block-size: 20px;"
        "       inset-inline-start: 12px; inset-block-start: 18px; }"
        ".fl { float: inline-start; width: 20px; height: 20px; }"
        "</style></head><body>"
        "<div class='cb' style='writing-mode:horizontal-tb;direction:ltr'><div id='htb_ltr' class='box'></div><div id='a_htb_ltr' class='abs'></div></div>"
        "<div class='cb' style='writing-mode:horizontal-tb;direction:rtl'><div id='htb_rtl' class='box'></div><div id='a_htb_rtl' class='abs'></div><div id='fl_rtl' class='fl'></div></div>"
        "<div class='cb' style='writing-mode:vertical-rl;direction:ltr'><div id='vrl_ltr' class='box'></div><div id='a_vrl_ltr' class='abs'></div></div>"
        "<div class='cb' style='writing-mode:vertical-lr;direction:rtl'><div id='vlr_rtl' class='box'></div><div id='a_vlr_rtl' class='abs'></div></div>"
        "<div class='cb' style='writing-mode:sideways-lr;direction:ltr'><div id='slr_ltr' class='box'></div><div id='a_slr_ltr' class='abs'></div></div>"
        "</body></html>";

    LayoutFixture fx;
    GRAVITY_TEST_CHECK(fx.load(kHtml));

    GravityLayoutBoxView v{};
    /* horizontal-tb + ltr: inline=X(L->R), block=Y(T->B) */
    GRAVITY_TEST_CHECK(fx.query_box("#htb_ltr", v));
    GRAVITY_TEST_CHECK(approx_px(v.content_box.width, kInlineSizePx));
    GRAVITY_TEST_CHECK(approx_px(v.content_box.height, kBlockSizePx));
    GRAVITY_TEST_CHECK(approx_px(v.margin.left, kMarInlineStartPx));
    GRAVITY_TEST_CHECK(approx_px(v.margin.right, kMarInlineEndPx));
    GRAVITY_TEST_CHECK(approx_px(v.margin.top, kMarBlockStartPx));
    GRAVITY_TEST_CHECK(approx_px(v.margin.bottom, kMarBlockEndPx));
    GRAVITY_TEST_CHECK(approx_px(v.padding.left, kPadInlineStartPx));
    GRAVITY_TEST_CHECK(approx_px(v.padding.bottom, kPadBlockEndPx));
    GRAVITY_TEST_CHECK(approx_px(v.style.border_radius.top_left, kRadStartStartPx));
    const GravityComputedStyleExt* htb_ex = fx.query_ext("#htb_ltr");
    GRAVITY_TEST_CHECK(htb_ex != nullptr);
    GRAVITY_TEST_CHECK(htb_ex->overflow_x == GRAVITY_OVERFLOW_CLIP);
    GRAVITY_TEST_CHECK(htb_ex->overflow_y == GRAVITY_OVERFLOW_HIDDEN);

    /* horizontal-tb + rtl: inline=X(R->L), block=Y(T->B).
     * Computed margin-left equals margin-inline-end (20px); per CSS 2.2 §10.3.3 over-constrained
     * RTL block flow expands used margin-left to 300 - 120 - 10 - 5 = 165px. */
    constexpr float kOverconstrainedRtlUsedMarginLeftPx = 165.0F;
    GRAVITY_TEST_CHECK(fx.query_box("#htb_rtl", v));
    GRAVITY_TEST_CHECK(approx_px(v.margin.right, kMarInlineStartPx));
    GRAVITY_TEST_CHECK(approx_px(v.style.margin.left.value, kMarInlineEndPx));
    GRAVITY_TEST_CHECK(approx_px(v.margin.left, kOverconstrainedRtlUsedMarginLeftPx));
    GRAVITY_TEST_CHECK(approx_px(v.padding.right, kPadInlineStartPx));
    GRAVITY_TEST_CHECK(approx_px(v.style.border_radius.top_right, kRadStartStartPx));
    GRAVITY_TEST_CHECK(fx.query_box("#fl_rtl", v));
    GRAVITY_TEST_CHECK(v.style.float_mode == GRAVITY_FLOAT_RIGHT);

    /* vertical-rl + ltr: inline=Y(T->B), block=X(R->L) */
    GRAVITY_TEST_CHECK(fx.query_box("#vrl_ltr", v));
    GRAVITY_TEST_CHECK(approx_px(v.content_box.width, kBlockSizePx));
    GRAVITY_TEST_CHECK(approx_px(v.content_box.height, kInlineSizePx));
    GRAVITY_TEST_CHECK(approx_px(v.margin.top, kMarInlineStartPx));
    GRAVITY_TEST_CHECK(approx_px(v.margin.bottom, kMarInlineEndPx));
    GRAVITY_TEST_CHECK(approx_px(v.margin.right, kMarBlockStartPx));
    GRAVITY_TEST_CHECK(approx_px(v.margin.left, kMarBlockEndPx));
    GRAVITY_TEST_CHECK(approx_px(v.style.border_radius.top_right, kRadStartStartPx));
    const GravityComputedStyleExt* vrl_ex = fx.query_ext("#vrl_ltr");
    GRAVITY_TEST_CHECK(vrl_ex != nullptr);
    GRAVITY_TEST_CHECK(vrl_ex->overflow_y == GRAVITY_OVERFLOW_CLIP);
    GRAVITY_TEST_CHECK(vrl_ex->overflow_x == GRAVITY_OVERFLOW_HIDDEN);

    /* vertical-lr + rtl: inline=Y(B->T), block=X(L->R) */
    GRAVITY_TEST_CHECK(fx.query_box("#vlr_rtl", v));
    GRAVITY_TEST_CHECK(approx_px(v.margin.bottom, kMarInlineStartPx));
    GRAVITY_TEST_CHECK(approx_px(v.margin.top, kMarInlineEndPx));
    GRAVITY_TEST_CHECK(approx_px(v.margin.left, kMarBlockStartPx));
    GRAVITY_TEST_CHECK(approx_px(v.margin.right, kMarBlockEndPx));
    GRAVITY_TEST_CHECK(approx_px(v.style.border_radius.bottom_left, kRadStartStartPx));

    /* sideways-lr + ltr: inline=Y(B->T), block=X(L->R) */
    GRAVITY_TEST_CHECK(fx.query_box("#slr_ltr", v));
    GRAVITY_TEST_CHECK(approx_px(v.margin.bottom, kMarInlineStartPx));
    GRAVITY_TEST_CHECK(approx_px(v.margin.left, kMarBlockStartPx));
    GRAVITY_TEST_CHECK(approx_px(v.style.border_radius.bottom_left, kRadStartStartPx));

    /* Logical inset verification (relative to positioned .cb containing block) */
    GravityLayoutBoxView cb_v{};
    GRAVITY_TEST_CHECK(fx.query_box("#a_htb_ltr", v));
    GRAVITY_TEST_CHECK(gravity_layout_get_box(fx.layout.handle(), v.parent, &cb_v));
    GRAVITY_TEST_CHECK(approx_px(v.border_box.x - cb_v.content_box.x, kInsetInlineStartPx));
    GRAVITY_TEST_CHECK(approx_px(v.border_box.y - cb_v.content_box.y, kInsetBlockStartPx));
    GRAVITY_TEST_CHECK(fx.query_box("#a_vrl_ltr", v));
    const GravityBoxId vrl_parent = v.parent;
    GRAVITY_TEST_CHECK(gravity_layout_get_box(fx.layout.handle(), vrl_parent, &cb_v));
    GRAVITY_TEST_CHECK(approx_px((cb_v.content_box.x + cb_v.content_box.width) -
                                     (v.border_box.x + v.border_box.width),
                                 kInsetBlockStartPx));
    GRAVITY_TEST_CHECK(approx_px(v.border_box.y - cb_v.content_box.y, kInsetInlineStartPx));
    return 0;
}

int test_w1b_writing_modes_axes_and_containment() {
    constexpr float kVertBlockW = 40.0F;
    constexpr float kVertGapCollapsed = 25.0F;

    /* 1. vertical-rl block progression right-to-left + vertical margin collapsing */
    constexpr std::string_view kVertHtml =
        "<!DOCTYPE html><html><head><style>"
        "body { margin: 0; }"
        ".vrl { writing-mode: vertical-rl; width: 200px; height: 100px; }"
        ".b1 { width: 40px; height: 100px; margin-left: 25px; }"
        ".b2 { width: 40px; height: 100px; margin-right: 15px; }"
        ".vlr { writing-mode: vertical-lr; width: 200px; height: 100px; }"
        ".l1 { width: 40px; height: 100px; margin-right: 25px; }"
        ".l2 { width: 40px; height: 100px; margin-left: 15px; }"
        ".orth { writing-mode: vertical-rl; height: 120px; }"
        "</style></head><body>"
        "<div class='vrl'><div id='b1' class='b1'></div><div id='b2' class='b2'></div></div>"
        "<div class='vlr'><div id='l1' class='l1'></div><div id='l2' class='l2'></div></div>"
        "<div style='width:300px'><div id='orth' class='orth'><div style='width:50px;height:120px'></div></div></div>"
        "</body></html>";

    LayoutFixture fx;
    GRAVITY_TEST_CHECK(fx.load(kVertHtml));
    GravityLayoutBoxView b1{}, b2{}, l1{}, l2{}, orth{};
    GRAVITY_TEST_CHECK(fx.query_box("#b1", b1));
    GRAVITY_TEST_CHECK(fx.query_box("#b2", b2));
    /* vertical-rl: b1 sits on the right, b2 sits left of b1 separated by max(25, 15) = 25px */
    GRAVITY_TEST_CHECK(b1.border_box.x > b2.border_box.x);
    GRAVITY_TEST_CHECK(approx_px(b1.border_box.x - (b2.border_box.x + kVertBlockW), kVertGapCollapsed));

    GRAVITY_TEST_CHECK(fx.query_box("#l1", l1));
    GRAVITY_TEST_CHECK(fx.query_box("#l2", l2));
    /* vertical-lr: l1 sits on the left, l2 sits right of l1 separated by max(25, 15) = 25px */
    GRAVITY_TEST_CHECK(l2.border_box.x > l1.border_box.x);
    GRAVITY_TEST_CHECK(approx_px(l2.border_box.x - (l1.border_box.x + kVertBlockW), kVertGapCollapsed));

    /* Orthogonal flow auto inline-size (height) & shrink-to-fit block-size (width) */
    GRAVITY_TEST_CHECK(fx.query_box("#orth", orth));
    constexpr float kOrthChildW = 50.0F;
    GRAVITY_TEST_CHECK(approx_px(orth.border_box.width, kOrthChildW));

    /* 2. CSS Containment 2 §2: contain: layout on <body> suppresses writing-mode propagation to <html> */
    constexpr std::string_view kPropHtml =
        "<!DOCTYPE html><html id='h'><body style='writing-mode:vertical-rl;direction:rtl'>ok</body></html>";
    LayoutFixture fx_prop;
    GRAVITY_TEST_CHECK(fx_prop.load(kPropHtml));
    const GravityComputedStyleExt* h_prop_ex = fx_prop.query_ext("#h");
    GRAVITY_TEST_CHECK(h_prop_ex != nullptr && h_prop_ex->writing_mode == GRAVITY_WM_VERTICAL_RL);

    constexpr std::string_view kContainHtml =
        "<!DOCTYPE html><html id='h'><body style='contain:layout;writing-mode:vertical-rl'>ok</body></html>";
    LayoutFixture fx_cont;
    GRAVITY_TEST_CHECK(fx_cont.load(kContainHtml));
    const GravityComputedStyleExt* h_cont_ex = fx_cont.query_ext("#h");
    GRAVITY_TEST_CHECK(h_cont_ex != nullptr && h_cont_ex->writing_mode == GRAVITY_WM_HORIZONTAL_TB);
    return 0;
}

int test_w1b_text3_breaking_whitespace_and_tabs() {
    constexpr float kFontPx = 20.0F;
    constexpr float kTwoLinesMinPx = 39.0F;
    constexpr float kOneLineMaxPx = 21.0F;

    constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><head><style>"
        "body { margin: 0; font: 20px/20px monospace; }"
        "#ba { width: 4ch; word-break: break-all; }"
        "#ba_nbsp { width: 4ch; word-break: break-all; }"
        "#ka { width: 2em; word-break: keep-all; }"
        "#ow_span { width: 8ch; }"
        "#ow_span span { overflow-wrap: anywhere; }"
        "#pre_in_norm { width: 1em; white-space: normal; }"
        "#pre_in_norm span { white-space: pre; }"
        "#norm_in_pre { width: 10ch; white-space: pre; }"
        "#norm_in_pre span { white-space: normal; }"
        "#shy { width: 5ch; }"
        "#tab_near, #tab_far { white-space: pre; tab-size: 80px; }"
        "</style></head><body>"
        "<div id='ba'>abcdefgh</div>"
        "<div id='ba_nbsp'>a\xC2\xA0""b</div>"
        "<div id='ka'>\xE5\xAD\x97\xE5\xAD\x97\xE5\xAD\x97</div>"
        "<div id='ow_span'>12345<span>67890</span></div>"
        "<div id='pre_in_norm'><span><span style='display:inline-block;width:20px;height:20px'></span></span>"
        "<span><span style='display:inline-block;width:20px;height:20px'></span></span></div>"
        "<div id='norm_in_pre'>12345 <span>67890 abcde</span></div>"
        "<div id='shy'>abcd\xC2\xAD""efgh</div>"
        "<div id='tab_far'><span style='display:inline-block;width:70px'></span>\tX</div>"
        "<div id='tab_near'><span style='display:inline-block;width:78px'></span>\tX</div>"
        "</body></html>";

    LayoutFixture fx;
    GRAVITY_TEST_CHECK(fx.load(kHtml));

    GravityLayoutBoxView v{};
    /* word-break: break-all wraps long ASCII word into >= 2 lines */
    GRAVITY_TEST_CHECK(fx.query_box("#ba", v));
    GRAVITY_TEST_CHECK(v.content_box.height >= kTwoLinesMinPx);

    /* UAX #14 NBSP glue stays intact on 1 line inside 4ch */
    GRAVITY_TEST_CHECK(fx.query_box("#ba_nbsp", v));
    GRAVITY_TEST_CHECK(v.content_box.height <= kOneLineMaxPx);

    /* word-break: keep-all suppresses CJK ideograph breaks -> stays 1 line */
    GRAVITY_TEST_CHECK(fx.query_box("#ka", v));
    GRAVITY_TEST_CHECK(v.content_box.height <= kOneLineMaxPx);

    /* overflow-wrap: anywhere inside <span> splits inside span (2 lines total: 12345678 / 90) */
    GRAVITY_TEST_CHECK(fx.query_box("#ow_span", v));
    GRAVITY_TEST_CHECK(v.content_box.height >= kTwoLinesMinPx);
    GRAVITY_TEST_CHECK(v.content_box.height <= kFontPx * 2.0F + kGeomEpsPx);

    /* CSS Text 3 §5.1 NCA boundary rule: two white-space:pre spans inside normal div wrap between spans */
    GRAVITY_TEST_CHECK(fx.query_box("#pre_in_norm", v));
    GRAVITY_TEST_CHECK(v.content_box.height >= kTwoLinesMinPx);

    /* white-space: normal span inside white-space: pre container wraps inside the span */
    GRAVITY_TEST_CHECK(fx.query_box("#norm_in_pre", v));
    GRAVITY_TEST_CHECK(v.content_box.height >= kTwoLinesMinPx);

    /* Soft hyphen U+00AD wraps and emits visible '-' */
    const GravityBoxId shy_bid = fx.query_box_id("#shy");
    GRAVITY_TEST_CHECK(shy_bid != GRAVITY_BOX_INVALID);
    GRAVITY_TEST_CHECK(fx.query_box("#shy", v));
    GRAVITY_TEST_CHECK(v.content_box.height >= kTwoLinesMinPx);
    std::string shy_rendered;
    GRAVITY_TEST_CHECK(fx.count_text_frags_under(shy_bid, &shy_rendered) >= 2U);
    GRAVITY_TEST_CHECK(shy_rendered.find('-') != std::string::npos);

    /* Tab-stop 0.5ch threshold (CSS Text 3 §4.2): with tab-size: 80px, 70px is 10px (> 0.5ch)
     * before stop 80px, while 78px is 2px (< 0.5ch) before stop 80px so the tab jumps +80px to 160px. */
    auto find_x_under = [&](GravityBoxId parent_bid, float& out_x) -> bool {
        const size_t nboxes = gravity_layout_box_count(fx.layout.handle());
        for (size_t bi = 1U; bi <= nboxes; ++bi) {
            GravityLayoutBoxView bv{};
            if (!gravity_layout_get_box(fx.layout.handle(), static_cast<GravityBoxId>(bi), &bv)) continue;
            if (bv.kind != GRAVITY_BOX_TEXT) continue;
            bool under = false;
            for (GravityBoxId a = bv.parent; a != GRAVITY_BOX_INVALID;) {
                if (a == parent_bid) { under = true; break; }
                GravityLayoutBoxView av{};
                if (!gravity_layout_get_box(fx.layout.handle(), a, &av)) break;
                a = av.parent;
            }
            if (!under) continue;
            const size_t fc = gravity_layout_box_text_fragment_count(
                fx.layout.handle(), static_cast<GravityBoxId>(bi));
            if (fc > 1U) {
                for (size_t fi = 0U; fi < fc; ++fi) {
                    GravityTextLineFragmentView fv{};
                    if (gravity_layout_box_text_fragment_at(
                            fx.layout.handle(), static_cast<GravityBoxId>(bi), fi, &fv) &&
                        fv.text.data != nullptr &&
                        std::string_view(fv.text.data, fv.text.length).find('X') != std::string_view::npos) {
                        out_x = fv.content_box.x;
                        return true;
                    }
                }
            } else if (bv.text.data != nullptr &&
                       std::string_view(bv.text.data, bv.text.length).find('X') != std::string_view::npos) {
                out_x = bv.content_box.x + bv.content_box.width;
                return true;
            }
        }
        return false;
    };
    const GravityBoxId tab_far_bid = fx.query_box_id("#tab_far");
    const GravityBoxId tab_near_bid = fx.query_box_id("#tab_near");
    GRAVITY_TEST_CHECK(tab_far_bid != GRAVITY_BOX_INVALID && tab_near_bid != GRAVITY_BOX_INVALID);
    float x_far = kZeroPx;
    float x_near = kZeroPx;
    GRAVITY_TEST_CHECK(find_x_under(tab_far_bid, x_far) && find_x_under(tab_near_bid, x_near));
    constexpr float kExpectedTabStopJumpPx = 80.0F;
    GRAVITY_TEST_CHECK(approx_px(x_near - x_far, kExpectedTabStopJumpPx));
    return 0;
}

int test_w1b_text3_4_alignment_bidi_spacing_and_transforms() {
    constexpr std::string_view kHtml =
        "<!DOCTYPE html><html id='root' style='text-align:match-parent'><head><style>"
        "body { margin: 0; font: 20px/20px monospace; }"
        "#just_ic { width: 200px; text-align-last: justify; text-justify: inter-character; }"
        "#just_none { width: 200px; text-align-last: justify; text-justify: none; }"
        "#indent { width: 300px; text-indent: 40px each-line; }"
        "#wst { word-space-transform: ideographic-space; }"
        "#wst_span { word-space-transform: ideographic-space; }"
        "#wst_span span { padding: 0 10px; }"
        "#as_on { text-autospace: ideograph-alpha; }"
        "#as_off { text-autospace: no-autospace; }"
        "#trim { white-space-trim: discard-inner; }"
        "#wrap_av { width: 7ch; }"
        "#wrap_av span { wrap-inside: avoid; }"
        "</style></head><body>"
        "<div id='dir_rtl' dir='auto'>\xD7\x90\xD7\x91</div>"
        "<div id='dir_ltr' dir='auto'>abc</div>"
        "<div id='just_ic'>AB</div>"
        "<div id='just_none'>AB</div>"
        "<div id='indent'>L1<br>L2</div>"
        "<div id='wst'>\xE3\x81\x82<wbr>\xE3\x81\x84\xE2\x80\x8B\xE3\x81\x86</div>"
        "<div id='wst_span'><span>\xE3\x81\x82<wbr>\xE3\x81\x84</span></div>"
        "<div id='as_on'><div style='display:contents'>A\xE6\xB0\xB4</div></div>"
        "<div id='as_off'>A\xE6\xB0\xB4</div>"
        "<div id='trim'>  hello  </div>"
        "<div id='wrap_av'>aa <span>bb cc</span></div>"
        "</body></html>";

    LayoutFixture fx;
    GRAVITY_TEST_CHECK(fx.load(kHtml));

    /* Root text-align: match-parent stays logical start (left in LTR) */
    GravityLayoutBoxView v{};
    GRAVITY_TEST_CHECK(fx.query_box("#root", v));
    GRAVITY_TEST_CHECK(v.style.text_align == GRAVITY_TEXT_ALIGN_LEFT);

    /* HTML dir="auto" resolves RTL for Hebrew and LTR for Latin */
    GRAVITY_TEST_CHECK(fx.query_box("#dir_rtl", v));
    GRAVITY_TEST_CHECK(v.style.direction == GRAVITY_DIRECTION_RTL);
    GRAVITY_TEST_CHECK(fx.query_box("#dir_ltr", v));
    GRAVITY_TEST_CHECK(v.style.direction == GRAVITY_DIRECTION_LTR);

    /* text-justify: inter-character splits 'A' and 'B' to opposite edges of 200px; none keeps them together */
    const GravityBoxId jic = fx.query_box_id("#just_ic");
    const GravityBoxId jno = fx.query_box_id("#just_none");
    GRAVITY_TEST_CHECK(jic != GRAVITY_BOX_INVALID && jno != GRAVITY_BOX_INVALID);
    GRAVITY_TEST_CHECK(fx.count_text_frags_under(jic) == 2U);
    GRAVITY_TEST_CHECK(fx.count_text_frags_under(jno) == 1U);

    /* text-indent: 40px each-line indents line 2 after <br> */
    const GravityBoxId ind = fx.query_box_id("#indent");
    GRAVITY_TEST_CHECK(ind != GRAVITY_BOX_INVALID);
    bool saw_indented_l2 = false;
    constexpr float kExpectedIndentPx = 40.0F;
    const size_t nboxes = gravity_layout_box_count(fx.layout.handle());
    for (size_t bi = 1U; bi <= nboxes; ++bi) {
        GravityLayoutBoxView bv{};
        if (!gravity_layout_get_box(fx.layout.handle(), static_cast<GravityBoxId>(bi), &bv)) continue;
        if (bv.kind == GRAVITY_BOX_TEXT && bv.parent == ind &&
            bv.text.data != nullptr && std::string_view(bv.text.data, bv.text.length) == "L2") {
            saw_indented_l2 = approx_px(bv.content_box.x, kExpectedIndentPx);
        }
    }
    GRAVITY_TEST_CHECK(saw_indented_l2);

    /* word-space-transform: ideographic-space expands both <wbr> and U+200B */
    const GravityBoxId wst_b = fx.query_box_id("#wst");
    GRAVITY_TEST_CHECK(wst_b != GRAVITY_BOX_INVALID);
    float wst_max_x = kZeroPx;
    for (size_t bi = 1U; bi <= nboxes; ++bi) {
        GravityLayoutBoxView bv{};
        if (!gravity_layout_get_box(fx.layout.handle(), static_cast<GravityBoxId>(bi), &bv)) continue;
        if (bv.kind == GRAVITY_BOX_TEXT && bv.parent == wst_b) {
            wst_max_x = std::max(wst_max_x, bv.content_box.x + bv.content_box.width);
        }
    }
    /* 3 CJK chars + 2 ideographic spaces > 3 chars alone */
    constexpr float kWstMinTotalPx = 70.0F;
    GRAVITY_TEST_CHECK(wst_max_x > kWstMinTotalPx);

    /* Inline <span> with horizontal padding + <wbr> under word-space-transform (regression for
     * box-vector reallocation during recursive tokenize_inline_pieces). */
    const GravityBoxId wst_span_b = fx.query_box_id("#wst_span");
    GRAVITY_TEST_CHECK(wst_span_b != GRAVITY_BOX_INVALID);
    float wst_span_max_x = kZeroPx;
    for (size_t bi = 1U; bi <= nboxes; ++bi) {
        GravityLayoutBoxView bv{};
        if (!gravity_layout_get_box(fx.layout.handle(), static_cast<GravityBoxId>(bi), &bv)) continue;
        if (bv.kind != GRAVITY_BOX_TEXT) continue;
        for (GravityBoxId a = bv.parent; a != GRAVITY_BOX_INVALID;) {
            if (a == wst_span_b) {
                wst_span_max_x = std::max(wst_span_max_x, bv.content_box.x + bv.content_box.width);
                break;
            }
            GravityLayoutBoxView av{};
            if (!gravity_layout_get_box(fx.layout.handle(), a, &av)) break;
            a = av.parent;
        }
    }
    /* 10px start padding + 2 CJK chars + 1 ideographic space + 10px end padding >= 60px */
    constexpr float kWstSpanMinPx = 60.0F;
    GRAVITY_TEST_CHECK(wst_span_max_x >= kWstSpanMinPx);

    /* white-space-trim: discard-inner strips leading/trailing spaces inside #trim */
    const GravityBoxId trim_b = fx.query_box_id("#trim");
    GRAVITY_TEST_CHECK(trim_b != GRAVITY_BOX_INVALID);
    std::string trim_txt;
    GRAVITY_TEST_CHECK(fx.count_text_frags_under(trim_b, &trim_txt) >= 1U);
    GRAVITY_TEST_CHECK(trim_txt == "hello");

    /* text-autospace: ideograph-alpha (even through display:contents) adds 0.125em (2.5px) gap */
    const GravityBoxId as_on = fx.query_box_id("#as_on");
    const GravityBoxId as_off = fx.query_box_id("#as_off");
    GRAVITY_TEST_CHECK(as_on != GRAVITY_BOX_INVALID && as_off != GRAVITY_BOX_INVALID);
    GRAVITY_TEST_CHECK(fx.count_text_frags_under(as_on) == 2U);
    GRAVITY_TEST_CHECK(fx.count_text_frags_under(as_off) == 1U);

    /* wrap-inside: avoid pushes entire 'bb cc' span onto line 2 instead of splitting 'bb' / 'cc' */
    GRAVITY_TEST_CHECK(fx.query_box("#wrap_av", v));
    constexpr float kTwoLinesExactPx = 40.0F;
    GRAVITY_TEST_CHECK(approx_px(v.content_box.height, kTwoLinesExactPx));
    return 0;
}

int test_w1b_overflow_clip_ellipsis_and_line_clamp() {
    constexpr float kTwoLinesH = 40.0F;
    constexpr float kClipMarginPx = 12.0F;

    constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><head><style>"
        "body { margin: 0; font: 16px/20px monospace; }"
        "#clip_box { width: 100px; height: 40px; overflow-x: clip; overflow-y: visible;"
        "            overflow-clip-margin: 12px; }"
        "#to_box { width: 6ch; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }"
        "#lc_n { width: 300px; white-space: pre; line-clamp: 2; background: yellow; }"
        "#lc_child { font: 24px/40px monospace; color: rgb(0, 0, 255); }"
        "#lc_ifc { width: 300px; white-space: pre; line-clamp: 1; }"
        "#lc_ifc .ifc { overflow: hidden; }"
        "#lc_abs { width: 300px; white-space: pre; line-clamp: 1; position: relative; }"
        "#lc_abs .rel { position: relative; }"
        "#lc_abs .abs_in_clamped { position: absolute; width: 20px; height: 20px; }"
        "#lc_abs .abs_in_outer { position: absolute; width: 20px; height: 20px; }"
        "#lc_auto { width: 300px; max-height: 40px; white-space: pre; line-clamp: auto; }"
        "#cont_disc { width: 300px; max-height: 40px; white-space: pre; continue: discard; }"
        "#lc_be_none { width: 300px; white-space: pre; line-clamp: 2; block-ellipsis: none; }"
        "#lc_wlc_wins { width: 300px; white-space: pre; display: -webkit-box;"
        "               -webkit-box-orient: vertical; line-clamp: 1; -webkit-line-clamp: 2; }"
        "</style></head><body>"
        "<div id='clip_box'>clipped</div>"
        "<div id='to_box'>abcdefghijkl</div>"
        "<div id='lc_n'>L1<div id='lc_child'>L2\nL3</div></div>"
        "<div id='lc_ifc'><div class='ifc'>I1\nI2</div>M1\nM2</div>"
        "<div id='lc_abs'>L1<div class='rel'><div id='a_hide' class='abs_in_clamped'></div>L2</div>"
        "<div><div id='a_keep' class='abs_in_outer'></div>L3</div></div>"
        "<div id='lc_auto'>A1\nA2\nA3\nA4</div>"
        "<div id='cont_disc'>D1\nD2\nD3</div>"
        "<div id='lc_be_none'>N1\nN2\nN3</div>"
        "<div id='lc_wlc_wins'>W1\nW2\nW3</div>"
        "</body></html>";

    LayoutFixture fx;
    GRAVITY_TEST_CHECK(fx.load(kHtml));

    /* CSS Overflow 3 §3.1: overflow-x: clip + overflow-y: visible do NOT promote to auto */
    const GravityComputedStyleExt* clip_ex = fx.query_ext("#clip_box");
    GRAVITY_TEST_CHECK(clip_ex != nullptr);
    GRAVITY_TEST_CHECK(clip_ex->overflow_x == GRAVITY_OVERFLOW_CLIP);
    GRAVITY_TEST_CHECK(clip_ex->overflow_y == GRAVITY_OVERFLOW_VISIBLE);
    GRAVITY_TEST_CHECK(clip_ex->has_overflow_clip_margin);
    GRAVITY_TEST_CHECK(approx_px(clip_ex->overflow_clip_margin_px, kClipMarginPx, kTightEpsPx));

    /* text-overflow: ellipsis emits synthetic ellipsis fragment with transparent background */
    const GravityBoxId to_bid = fx.query_box_id("#to_box");
    GRAVITY_TEST_CHECK(to_bid != GRAVITY_BOX_INVALID);
    std::string to_text;
    GRAVITY_TEST_CHECK(fx.count_text_frags_under(to_bid, &to_text) >= 2U);
    GRAVITY_TEST_CHECK(to_text.find("\xE2\x80\xA6") != std::string::npos);

    /* line-clamp: 2 clamps inside #lc_child and styles block-ellipsis from #lc_child (blue, 24px, transparent bg) */
    GravityLayoutBoxView v{};
    GRAVITY_TEST_CHECK(fx.query_box("#lc_n", v));
    constexpr float kLcChildTotalH = 60.0F; /* L1 (20px) + L2 (40px) */
    GRAVITY_TEST_CHECK(approx_px(v.content_box.height, kLcChildTotalH));
    const GravityBoxId lc_child_bid = fx.query_box_id("#lc_child");
    GRAVITY_TEST_CHECK(lc_child_bid != GRAVITY_BOX_INVALID);
    bool found_styled_be = false;
    const size_t nboxes = gravity_layout_box_count(fx.layout.handle());
    for (size_t bi = 1U; bi <= nboxes; ++bi) {
        GravityLayoutBoxView bv{};
        if (!gravity_layout_get_box(fx.layout.handle(), static_cast<GravityBoxId>(bi), &bv)) continue;
        if (bv.kind == GRAVITY_BOX_TEXT && bv.parent == lc_child_bid &&
            bv.text.data != nullptr && std::string_view(bv.text.data, bv.text.length) == "\xE2\x80\xA6") {
            constexpr float kChildFontPx = 24.0F;
            constexpr uint8_t kBlueMax = 255U;
            found_styled_be =
                approx_px(bv.style.font_size_px, kChildFontPx, kTightEpsPx) &&
                bv.style.color.b == kBlueMax && bv.style.background_color.a == 0U;
        }
    }
    GRAVITY_TEST_CHECK(found_styled_be);

    /* line-clamp skips IFC lines (.ifc has 2 lines, then M1 is line 1, M2 is clamped) */
    GRAVITY_TEST_CHECK(fx.query_box("#lc_ifc", v));
    constexpr float kIfcTotalH = 60.0F; /* I1+I2 (40px) + M1 (20px) */
    GRAVITY_TEST_CHECK(approx_px(v.content_box.height, kIfcTotalH));

    /* line-clamp abspos CB rule: #a_hide (CB=.rel past clamp) is hidden; #a_keep (CB=#lc_abs) stays visible */
    GravityLayoutBoxView a_hide{}, a_keep{};
    GRAVITY_TEST_CHECK(fx.query_box("#a_hide", a_hide));
    GRAVITY_TEST_CHECK(fx.query_box("#a_keep", a_keep));
    GRAVITY_TEST_CHECK(a_hide.border_box.width <= kZeroPx || a_hide.style.visibility == GRAVITY_VISIBILITY_HIDDEN);
    GRAVITY_TEST_CHECK(a_keep.border_box.width > kZeroPx && a_keep.style.visibility == GRAVITY_VISIBILITY_VISIBLE);

    /* line-clamp: auto clamps at max-height (40px = 2 lines) with ellipsis */
    const GravityComputedStyleExt* lc_auto_ex = fx.query_ext("#lc_auto");
    GRAVITY_TEST_CHECK(lc_auto_ex != nullptr && lc_auto_ex->line_clamp == UINT32_MAX);
    GRAVITY_TEST_CHECK(fx.query_box("#lc_auto", v));
    GRAVITY_TEST_CHECK(approx_px(v.content_box.height, kTwoLinesH));
    std::string auto_txt;
    GRAVITY_TEST_CHECK(fx.count_text_frags_under(fx.query_box_id("#lc_auto"), &auto_txt) >= 2U);
    GRAVITY_TEST_CHECK(auto_txt.find("\xE2\x80\xA6") != std::string::npos);

    /* continue: discard without block-ellipsis clamps to 40px with NO ellipsis */
    GRAVITY_TEST_CHECK(fx.query_box("#cont_disc", v));
    GRAVITY_TEST_CHECK(approx_px(v.content_box.height, kTwoLinesH));
    std::string disc_txt;
    (void)fx.count_text_frags_under(fx.query_box_id("#cont_disc"), &disc_txt);
    GRAVITY_TEST_CHECK(disc_txt.find("\xE2\x80\xA6") == std::string::npos);

    /* Later block-ellipsis: none beats earlier line-clamp: 2 shorthand and suppresses ellipsis */
    GRAVITY_TEST_CHECK(fx.query_box("#lc_be_none", v));
    GRAVITY_TEST_CHECK(approx_px(v.content_box.height, kTwoLinesH));
    std::string be_none_txt;
    GRAVITY_TEST_CHECK(fx.count_text_frags_under(fx.query_box_id("#lc_be_none"), &be_none_txt) == 2U);
    GRAVITY_TEST_CHECK(be_none_txt.find("\xE2\x80\xA6") == std::string::npos);

    /* Later -webkit-line-clamp: 2 beats earlier line-clamp: 1 in cascade order */
    const GravityComputedStyleExt* wlc_ex = fx.query_ext("#lc_wlc_wins");
    constexpr uint32_t kTwoClampedLines = 2U;
    GRAVITY_TEST_CHECK(wlc_ex != nullptr && wlc_ex->line_clamp == kTwoClampedLines);
    GRAVITY_TEST_CHECK(fx.query_box("#lc_wlc_wins", v));
    GRAVITY_TEST_CHECK(approx_px(v.content_box.height, kTwoLinesH));
    return 0;
}

int test_w1b_multicol_balance_spanners_and_margin_trim() {
    constexpr uint32_t kThreeCols = 3U;
    constexpr uint32_t kTwoCols = 2U;
    constexpr float kColRuleZeroPx = 0.0F;
    constexpr float kColRuleValidPx = 4.0F;
    constexpr float kColGapValidPx = 10.0F;

    constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><head><style>"
        "body { margin: 0; font: 20px/20px monospace; }"
        "#mc_bal { width: 320px; column-count: 3; column-gap: 10px; column-gap: -5px;"
        "          column-rule: 4px solid green; column-rule: invalid bogus; }"
        "#mc_calc_rule { width: 200px; column-count: 2; column-rule-style: solid;"
        "                column-rule-width: calc(10px - 20px); }"
        "#mc_span { width: 300px; height: 200px; column-count: 2; column-gap: 20px;"
        "           column-rule: 2px solid black; }"
        "#mc_span .sp { column-span: all; height: 40px; }"
        "#mc_span .fl_sp { column-span: all; float: left; width: 30px; height: 20px; }"
        "#mc_bfc_wrap { margin-top: 10px; }"
        "#mc_bfc { width: 200px; column-count: 2; margin-top: 10px; }"
        "#mc_bfc .ch { margin-top: 30px; height: 20px; }"
        "#mc_cell { display: table-cell; column-count: 4; column-gap: 0; }"
        "#mc_disc { width: 300px; height: 40px; column-count: 2; column-fill: auto; continue: discard; }"
        "#mtrim { margin-trim: block; }"
        "#mtrim .f { margin-top: 25px; height: 20px; }"
        "#mtrim .l { margin-bottom: 35px; height: 20px; }"
        "</style></head><body>"
        "<div id='mc_bal'><div style='height:40px'></div><div style='height:40px'></div><div style='height:40px'></div></div>"
        "<div id='mc_calc_rule'>A<br>B</div>"
        "<div id='mc_span'><div style='height:60px'></div><div id='sp_el' class='sp'></div><div id='fl_el' class='fl_sp'></div><div style='height:40px'></div></div>"
        "<div id='mc_bfc_wrap'><div id='mc_bfc'><div id='mc_ch' class='ch'></div></div></div>"
        "<div><div id='mc_cell'>A<br>B<br>C<br>D</div></div>"
        "<div id='mc_disc'><div style='height:40px'></div><div style='height:40px'></div><div style='height:40px'></div></div>"
        "<div id='mtrim'><div id='mt_f' class='f'></div><div id='mt_l' class='l'></div></div>"
        "</body></html>";

    LayoutFixture fx;
    GRAVITY_TEST_CHECK(fx.load(kHtml));

    /* 1. Balanced 3-column layout with invalid negative column-gap & invalid column-rule shorthand rejected */
    GravityLayoutBoxView v{};
    const GravityBoxId mc_bal = fx.query_box_id("#mc_bal");
    GRAVITY_TEST_CHECK(mc_bal != GRAVITY_BOX_INVALID);
    GRAVITY_TEST_CHECK(fx.query_box("#mc_bal", v));
    constexpr float kBalancedRowH = 40.0F;
    GRAVITY_TEST_CHECK(approx_px(v.content_box.height, kBalancedRowH));
    uint32_t g_cols = kZeroCols;
    float g_col_w = kZeroPx;
    float g_gap = kZeroPx;
    GRAVITY_TEST_CHECK(gravity_layout_box_multicol_geometry(fx.layout.handle(), mc_bal, &g_cols, &g_col_w, &g_gap));
    GRAVITY_TEST_CHECK(g_cols == kThreeCols);
    GRAVITY_TEST_CHECK(approx_px(g_gap, kColGapValidPx));
    constexpr float kExpectedColW = 100.0F; /* (320 - 2*10) / 3 */
    GRAVITY_TEST_CHECK(approx_px(g_col_w, kExpectedColW));
    const GravityComputedStyleExt* mc_ex = fx.query_ext("#mc_bal");
    GRAVITY_TEST_CHECK(mc_ex != nullptr && approx_px(mc_ex->column_rule_width_px, kColRuleValidPx, kTightEpsPx));

    /* 2. calc(10px - 20px) on column-rule-width clamps to 0px per CSS Values 4 */
    const GravityComputedStyleExt* calc_ex = fx.query_ext("#mc_calc_rule");
    GRAVITY_TEST_CHECK(calc_ex != nullptr && approx_px(calc_ex->column_rule_width_px, kColRuleZeroPx, kTightEpsPx));

    /* 3. column-span: all spans full container width (300px) & floats cannot span */
    GravityLayoutBoxView sp_v{}, fl_v{};
    GRAVITY_TEST_CHECK(fx.query_box("#sp_el", sp_v));
    GRAVITY_TEST_CHECK(fx.query_box("#fl_el", fl_v));
    constexpr float kMcSpanW = 300.0F;
    constexpr float kMcSpanBeforeH = 30.0F; /* empty 60px block balanced cleanly across 2 cols -> 30px! */
    GRAVITY_TEST_CHECK(approx_px(sp_v.border_box.width, kMcSpanW));
    GravityLayoutBoxView mc_sp_v{};
    GRAVITY_TEST_CHECK(fx.query_box("#mc_span", mc_sp_v));
    GRAVITY_TEST_CHECK(approx_px(sp_v.border_box.y - mc_sp_v.content_box.y, kMcSpanBeforeH));
    constexpr float kFloatW = 30.0F;
    GRAVITY_TEST_CHECK(approx_px(fl_v.border_box.width, kFloatW));

    /* 4. CSS Multicol 1 §2: multicol establishes BFC so child's 30px margin-top does NOT collapse out */
    GravityLayoutBoxView mc_bfc_v{}, mc_ch_v{};
    GRAVITY_TEST_CHECK(fx.query_box("#mc_bfc", mc_bfc_v));
    GRAVITY_TEST_CHECK(fx.query_box("#mc_ch", mc_ch_v));
    constexpr float kChildTopMarginPx = 30.0F;
    GRAVITY_TEST_CHECK(approx_px(mc_ch_v.border_box.y - mc_bfc_v.content_box.y, kChildTopMarginPx));

    /* 5. CSS Multicol 1 §3.4: multicol intrinsic width on table-cell scales with column-count */
    GravityLayoutBoxView cell_v{};
    GRAVITY_TEST_CHECK(fx.query_box("#mc_cell", cell_v));
    constexpr float kMinFourColCellW = 30.0F;
    GRAVITY_TEST_CHECK(cell_v.content_box.width >= kMinFourColCellW);

    /* 6. continue: discard on constrained multicol caps projected pages to column-count (2) */
    GravityMulticolProjectionView mp{};
    const GravityBoxId mc_disc = fx.query_box_id("#mc_disc");
    GRAVITY_TEST_CHECK(mc_disc != GRAVITY_BOX_INVALID);
    GRAVITY_TEST_CHECK(gravity_layout_box_multicol_projection(fx.layout.handle(), mc_disc, &mp));
    GRAVITY_TEST_CHECK(mp.active && mp.page_count == kTwoCols);

    /* 7. CSS Box Model 4: margin-trim: block trims first child margin-top and last child margin-bottom */
    GravityLayoutBoxView mtrim_v{}, mt_f_v{}, mt_l_v{};
    GRAVITY_TEST_CHECK(fx.query_box("#mtrim", mtrim_v));
    GRAVITY_TEST_CHECK(fx.query_box("#mt_f", mt_f_v));
    GRAVITY_TEST_CHECK(fx.query_box("#mt_l", mt_l_v));
    constexpr float kTwoBlockChildrenH = 40.0F;
    GRAVITY_TEST_CHECK(approx_px(mt_f_v.border_box.y - mtrim_v.content_box.y, kZeroPx));
    GRAVITY_TEST_CHECK(approx_px(mtrim_v.content_box.height, kTwoBlockChildrenH));
    return 0;
}

int test_w2_align_pseudo_wm_valign_line_clamp_and_hanging() {
    LayoutFixture fx;

    /* 1. CSS Align 3: block align-content center/safe and justify-items/justify-self. */
    {
        constexpr std::string_view kAlignHtml =
            "<!DOCTYPE html><html><body style='margin:0'>"
            "<div id='ac_c' style='width:200px;height:100px;align-content:center;justify-items:end'>"
            "  <div id='ac_ch' style='width:60px;height:20px'></div>"
            "</div>"
            "<div id='ac_safe' style='width:200px;height:40px;align-content:safe center'>"
            "  <div id='ac_ovf' style='width:50px;height:80px'></div>"
            "</div>"
            "</body></html>";
        GRAVITY_TEST_CHECK(fx.load(kAlignHtml));
        GravityLayoutBoxView v_ac{}, v_ch{}, v_safe{}, v_ovf{};
        GRAVITY_TEST_CHECK(fx.query_box("#ac_c", v_ac));
        GRAVITY_TEST_CHECK(fx.query_box("#ac_ch", v_ch));
        GRAVITY_TEST_CHECK(fx.query_box("#ac_safe", v_safe));
        GRAVITY_TEST_CHECK(fx.query_box("#ac_ovf", v_ovf));
        constexpr float kCenteredY = 40.0F;     /* (100 - 20) / 2 */
        constexpr float kEndJustifiedX = 140.0F; /* 200 - 60 */
        GRAVITY_TEST_CHECK(approx_px(v_ch.border_box.y - v_ac.content_box.y, kCenteredY));
        GRAVITY_TEST_CHECK(approx_px(v_ch.border_box.x - v_ac.content_box.x, kEndJustifiedX));
        GRAVITY_TEST_CHECK(approx_px(v_ovf.border_box.y - v_safe.content_box.y, kZeroPx));
    }

    /* 2. CSS Writing Modes 3/4: vertical-align text-top / text-bottom / middle (central &
     *    alphabetic baselines), negative inline-start margin in vertical-rl, and over-constrained
     *    position: relative in vertical-rl / vertical-lr (LTR & RTL). */
    {
        constexpr std::string_view kVertHtml =
            "<!DOCTYPE html><html><body style='margin:0'>"
            "<div id='v_top' style='writing-mode:vertical-rl;font-size:60px;line-height:180px'>"
            "A<span id='v_neg' style='font-size:30px;line-height:90px;vertical-align:top;margin-top:-30px'>O</span>"
            "</div>"
            "<div id='v_tt' style='writing-mode:vertical-rl;font-size:60px;line-height:180px'>"
            "A<span id='s_tt' style='font-size:30px;line-height:90px;vertical-align:text-top'>O</span>"
            "</div>"
            "<div id='v_mid' style='writing-mode:vertical-lr;font-size:100px;line-height:300px'>"
            "X<span id='s_mid' style='font-size:20px;line-height:60px;vertical-align:middle'>X</span>"
            "</div>"
            "<div id='v_rel_cb' style='writing-mode:vertical-rl;direction:ltr;width:300px;height:200px'>"
            "  <div id='v_rel_lr' style='position:relative;left:80px;right:80px;width:40px;height:40px'></div>"
            "</div>"
            "<div id='v_rel_rtl' style='writing-mode:vertical-rl;direction:rtl;width:300px;height:200px'>"
            "  <div id='v_rel_tb' style='position:relative;top:50px;bottom:50px;width:40px;height:40px'></div>"
            "</div>"
            "</body></html>";
        GRAVITY_TEST_CHECK(fx.load(kVertHtml));
        GravityLayoutBoxView v_top{}, v_neg{}, v_tt{}, s_tt{}, v_mid{}, s_mid{};
        GRAVITY_TEST_CHECK(fx.query_box("#v_top", v_top));
        GRAVITY_TEST_CHECK(fx.query_box("#v_neg", v_neg));
        GRAVITY_TEST_CHECK(fx.query_box("#v_tt", v_tt));
        GRAVITY_TEST_CHECK(fx.query_box("#s_tt", s_tt));
        GRAVITY_TEST_CHECK(fx.query_box("#v_mid", v_mid));
        GRAVITY_TEST_CHECK(fx.query_box("#s_mid", s_mid));
        constexpr float kVertTopSpanWidthPx = 90.0F;
        constexpr float kVertTextTopOffsetX = 30.0F; /* parent content right 120 - 90 = 30 */
        constexpr float kVertMidCenterMinX = 155.0F; /* central base 150 + half x-height > 150 */
        constexpr float kHalfFactor = 0.5F;
        GRAVITY_TEST_CHECK(approx_px(v_neg.border_box.width, kVertTopSpanWidthPx));
        GRAVITY_TEST_CHECK(v_neg.border_box.y < v_top.content_box.y + kVertTopSpanWidthPx);
        GRAVITY_TEST_CHECK(approx_px(s_tt.border_box.x - v_tt.content_box.x, kVertTextTopOffsetX));
        GRAVITY_TEST_CHECK(s_mid.border_box.x + s_mid.border_box.width * kHalfFactor >
                           v_mid.content_box.x + kVertMidCenterMinX);

        GravityLayoutBoxView v_cb{}, v_rlr{}, v_rtl_cb{}, v_rtb{};
        GRAVITY_TEST_CHECK(fx.query_box("#v_rel_cb", v_cb));
        GRAVITY_TEST_CHECK(fx.query_box("#v_rel_lr", v_rlr));
        GRAVITY_TEST_CHECK(fx.query_box("#v_rel_rtl", v_rtl_cb));
        GRAVITY_TEST_CHECK(fx.query_box("#v_rel_tb", v_rtb));
        constexpr float kVrlRightWinsX = 180.0F;    /* 300 - 40 - 80 (right wins over left in vrl) */
        constexpr float kVrlRtlBotWinsY = 110.0F;   /* 200 - 40 - 50 (bottom wins over top in vrl rtl) */
        GRAVITY_TEST_CHECK(approx_px(v_rlr.border_box.x - v_cb.content_box.x, kVrlRightWinsX));
        GRAVITY_TEST_CHECK(approx_px(v_rtb.border_box.y - v_rtl_cb.content_box.y, kVrlRtlBotWinsY));
    }

    /* 3. CSS Overflow 4 line-clamp: float exclusion, definite child height preservation,
     *    max-height enforcement, -webkit-box blockification, line-clamp: auto IFC & margin sizing,
     *    and block-ellipsis with white-space: pre (no soft-wrap opportunities). */
    {
        constexpr std::string_view kClampHtml =
            "<!DOCTYPE html><html><body style='margin:0;font:16px/32px serif'>"
            "<div id='lc_fl' style='line-clamp:2;white-space:pre'>"
            "  <div style='float:left;width:40px;height:40px'></div>L1\nL2\nL3\nL4"
            "</div>"
            "<div id='lc_dh' style='line-clamp:2;white-space:pre'>"
            "  <div id='lc_dh_in' style='height:96px'>A\nB\nC\nD</div>"
            "</div>"
            "<div id='lc_mh' style='line-clamp:4;max-height:64px;white-space:pre'>"
            "  1\n2\n3\n4\n5"
            "</div>"
            "<div id='lc_wb' style='display:-webkit-box;-webkit-box-orient:vertical;"
            "     line-clamp:2;align-items:center;justify-content:center;white-space:pre'>"
            "  <div id='lc_wb_ch' style='width:100px'>W1\nW2\nW3</div>"
            "</div>"
            "<div id='lc_auto_ifc' style='line-clamp:auto;max-height:96px;white-space:pre'>"
            "  P1\n<div id='kept_ifc' style='display:flow-root'>P2\nP3</div>"
            "  <div id='cut_ifc' style='display:flow-root'>P4\nP5</div>"
            "</div>"
            "<div id='lc_pre' style='line-clamp:1;width:120px;white-space:pre'>"
            "  Very long single line that exceeds container width without wrap\nSecond"
            "</div>"
            "</body></html>";
        GRAVITY_TEST_CHECK(fx.load(kClampHtml));
        GravityLayoutBoxView v_fl{}, v_dhin{}, v_mh{}, v_wb{}, v_wbch{}, v_kifc{}, v_cifc{};
        GRAVITY_TEST_CHECK(fx.query_box("#lc_fl", v_fl));
        GRAVITY_TEST_CHECK(fx.query_box("#lc_dh_in", v_dhin));
        GRAVITY_TEST_CHECK(fx.query_box("#lc_mh", v_mh));
        GRAVITY_TEST_CHECK(fx.query_box("#lc_wb", v_wb));
        GRAVITY_TEST_CHECK(fx.query_box("#lc_wb_ch", v_wbch));
        GRAVITY_TEST_CHECK(fx.query_box("#kept_ifc", v_kifc));
        GRAVITY_TEST_CHECK(fx.query_box("#cut_ifc", v_cifc));

        constexpr float kTwoLinesPx = 64.0F;
        constexpr float kThreeLinesPx = 96.0F;
        GRAVITY_TEST_CHECK(approx_px(v_fl.content_box.height, kTwoLinesPx));
        GRAVITY_TEST_CHECK(approx_px(v_dhin.content_box.height, kThreeLinesPx));
        GRAVITY_TEST_CHECK(approx_px(v_mh.content_box.height, kTwoLinesPx));
        GRAVITY_TEST_CHECK(v_wb.style.display == GRAVITY_DISPLAY_BLOCK);
        GRAVITY_TEST_CHECK(approx_px(v_wbch.border_box.x - v_wb.content_box.x, kZeroPx));
        GRAVITY_TEST_CHECK(v_kifc.border_box.height >= kTwoLinesPx - kGeomEpsPx);
        GRAVITY_TEST_CHECK(approx_px(v_cifc.border_box.height, kZeroPx));

        std::string pre_txt;
        (void)fx.count_text_frags_under(fx.query_box_id("#lc_pre"), &pre_txt);
        GRAVITY_TEST_CHECK(pre_txt.find("Very") == std::string::npos);
    }

    /* 4. CSS Overflow 3 text-overflow leading empty-inline + collapsible whitespace & CSS Text 3
     *    hanging-punctuation: first/last border inhibition. */
    {
        constexpr std::string_view kToHangHtml =
            "<!DOCTYPE html><html><body style='margin:0;font-size:16px;line-height:16px'>"
            "<div id='to_box' style='width:80px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis'>"
            "  <span style='margin-left:5px'></span> "
            "  <span id='to_ib' style='display:inline-block;width:200px;height:16px'>PASS</span>"
            "</div>"
            "<div id='hp_brd' style='width:200px;margin-left:20px;hanging-punctuation:first'>"
            "  <span id='hp_sp' style='border-left:16px solid blue'>(</span>NoHang"
            "</div>"
            "</body></html>";
        GRAVITY_TEST_CHECK(fx.load(kToHangHtml));
        GravityLayoutBoxView v_to{}, v_ib{}, v_hp{}, v_sp{};
        GRAVITY_TEST_CHECK(fx.query_box("#to_box", v_to));
        GRAVITY_TEST_CHECK(fx.query_box("#to_ib", v_ib));
        GRAVITY_TEST_CHECK(fx.query_box("#hp_brd", v_hp));
        GRAVITY_TEST_CHECK(fx.query_box("#hp_sp", v_sp));
        constexpr float kInlineBlockW = 200.0F;
        GRAVITY_TEST_CHECK(approx_px(v_ib.border_box.width, kInlineBlockW));
        GRAVITY_TEST_CHECK(v_ib.border_box.x >= v_to.content_box.x);
        /* Border-left inhibits hanging-punctuation: first so span does not shift left of container. */
        GRAVITY_TEST_CHECK(v_sp.border_box.x >= v_hp.content_box.x - kGeomEpsPx);
    }

    /* 5. Audit regression guards: vertical block align-content positive free space,
     *    ::first-line border-left restore on wrap, empty inline box geometry preservation,
     *    0-height float clearance, and saturating counter-increment near INT32_MAX. */
    {
        constexpr std::string_view kAuditGuardsHtml =
            "<!DOCTYPE html><html><head><style>"
            "body{margin:0;font-size:16px;line-height:20px;}"
            "#fl_wrap::first-line{font-size:40px;}"
            ".ctr_sat{counter-reset:c 2147483640;}"
            ".ctr_sat_inc{counter-increment:c 100;}"
            ".ctr_sat_inc::before{content:counter(c);}"
            "</style></head><body>"
            "<div id='vac_lr' style='writing-mode:vertical-lr;width:200px;height:80px;align-content:center'>"
            "  <div id='vac_lr_ch' style='width:40px;height:40px'></div>"
            "</div>"
            "<div id='vac_rl' style='writing-mode:vertical-rl;width:200px;height:80px;align-content:center'>"
            "  <div id='vac_rl_ch' style='width:40px;height:40px'></div>"
            "</div>"
            "<div id='fl_wrap' style='width:120px'>"
            "  <span style='display:inline-block;width:100px;height:10px'></span>"
            "  <span id='fl_wrap_sp' style='border-left:1em solid green'>WORD</span>"
            "</div>"
            "<div id='ep_box' style='width:200px'>"
            "  <span style='display:inline-block;width:30px;height:20px'></span>"
            "  <span id='ep_sp' style='padding-left:10px;padding-right:6px'></span>"
            "</div>"
            "<div id='zf_box' style='width:100px;display:flow-root'>"
            "  <div style='float:left;width:60px;height:50px'></div>"
            "  <div id='zf_zero' style='float:left;width:60px;height:0px'></div>"
            "</div>"
            "<div style='contain:style'><div class='ctr_sat'><div id='ctr_node' class='ctr_sat_inc'></div></div></div>"
            "</body></html>";
        GRAVITY_TEST_CHECK(fx.load(kAuditGuardsHtml));
        GravityLayoutBoxView v_lr{}, v_lr_ch{}, v_rl{}, v_rl_ch{};
        GravityLayoutBoxView v_fl_sp{}, v_ep_box{}, v_ep_sp{}, v_zf_box{}, v_zf_zero{}, v_ctr{};
        GRAVITY_TEST_CHECK(fx.query_box("#vac_lr", v_lr));
        GRAVITY_TEST_CHECK(fx.query_box("#vac_lr_ch", v_lr_ch));
        GRAVITY_TEST_CHECK(fx.query_box("#vac_rl", v_rl));
        GRAVITY_TEST_CHECK(fx.query_box("#vac_rl_ch", v_rl_ch));
        GRAVITY_TEST_CHECK(fx.query_box("#fl_wrap_sp", v_fl_sp));
        GRAVITY_TEST_CHECK(fx.query_box("#ep_box", v_ep_box));
        GRAVITY_TEST_CHECK(fx.query_box("#ep_sp", v_ep_sp));
        GRAVITY_TEST_CHECK(fx.query_box("#zf_box", v_zf_box));
        GRAVITY_TEST_CHECK(fx.query_box("#zf_zero", v_zf_zero));
        GRAVITY_TEST_CHECK(fx.query_box("#ctr_node", v_ctr));

        /* Vertical block align-content: center shifts 40px child by (200 - 40) / 2 = 80px. */
        constexpr float kVertCenterOffsetPx = 80.0F;
        GRAVITY_TEST_CHECK(approx_px(v_lr_ch.border_box.x - v_lr.content_box.x, kVertCenterOffsetPx));
        GRAVITY_TEST_CHECK(approx_px(v_rl_ch.border_box.x - v_rl.content_box.x, kVertCenterOffsetPx));

        /* Wrapped ::first-line inline span restores its 1em (= 16px) border-left on line 1. */
        constexpr float kRestoredBorderLeftPx = 16.0F;
        GRAVITY_TEST_CHECK(approx_px(v_fl_sp.border.left, kRestoredBorderLeftPx));

        /* Empty inline span retains its committed inline x (>= 30px) and line-height (20px). */
        constexpr float kEmptyInlineMinX = 30.0F;
        constexpr float kEmptyInlineLineH = 20.0F;
        constexpr float kEmptyInlineBorderW = 16.0F;
        GRAVITY_TEST_CHECK(v_ep_sp.border_box.x - v_ep_box.content_box.x >= kEmptyInlineMinX - kGeomEpsPx);
        GRAVITY_TEST_CHECK(approx_px(v_ep_sp.content_box.height, kEmptyInlineLineH));
        GRAVITY_TEST_CHECK(approx_px(v_ep_sp.border_box.width, kEmptyInlineBorderW));

        /* 0-height float clears the 50px-tall preceding float instead of overlapping at y=0. */
        constexpr float kZeroFloatClearY = 50.0F;
        GRAVITY_TEST_CHECK(approx_px(v_zf_zero.border_box.y - v_zf_box.content_box.y, kZeroFloatClearY));

        /* Counter saturation near INT32_MAX produces INT32_MAX without signed-integer-overflow. */
        std::string ctr_txt;
        (void)fx.count_text_frags_under(fx.query_box_id("#ctr_node"), &ctr_txt);
        GRAVITY_TEST_CHECK(ctr_txt.find("2147483647") != std::string::npos);
    }

    return 0;
}

int test_sprint3_flow_text_wm_overflow_multicol_and_deep_nesting() {
    LayoutFixture fx;

    /* 1. CSS Text 3 §4.1.2 / §8.2 & UAX #9: NCA letter-spacing across inline spans,
     *    zero-width Cf controls contributing 0 spacing, U+3000 segment-break discard,
     *    and RTL trailing neutral punctuation reordering. */
    {
        constexpr std::string_view kText3Html =
            "<!DOCTYPE html><html><head><style>"
            "body{margin:0;font-size:10px;line-height:10px;}"
            ".nca{display:inline-block;letter-spacing:10px;}"
            ".nca span{letter-spacing:0px;}"
            ".cf{display:inline-block;letter-spacing:10px;}"
            ".ideo{display:inline-block;}"
            ".rtl{width:200px;direction:rtl;}"
            "</style></head><body>"
            "<div id='nca_ref' class='nca'>a<span>b</span></div>"
            "<div id='nca_zero' style='display:inline-block;letter-spacing:0px'>ab</div>"
            "<div id='cf_box' class='cf'>a&#x200B;&#x2060;&#xFEFF;b</div>"
            "<div id='cf_plain' class='cf'>ab</div>"
            "<div id='ideo_brk' class='ideo'>&#x3000;\n&#x3000;</div>"
            "<div id='ideo_adj' class='ideo'>&#x3000;&#x3000;</div>"
            "<div id='rtl_box' class='rtl'>nine ten.</div>"
            "</body></html>";
        GRAVITY_TEST_CHECK(fx.load(kText3Html));
        GravityLayoutBoxView v_nca_ref{}, v_nca_zero{}, v_cf{}, v_cf_plain{};
        GravityLayoutBoxView v_ideo_brk{}, v_ideo_adj{};
        GRAVITY_TEST_CHECK(fx.query_box("#nca_ref", v_nca_ref));
        GRAVITY_TEST_CHECK(fx.query_box("#nca_zero", v_nca_zero));
        GRAVITY_TEST_CHECK(fx.query_box("#cf_box", v_cf));
        GRAVITY_TEST_CHECK(fx.query_box("#cf_plain", v_cf_plain));
        GRAVITY_TEST_CHECK(fx.query_box("#ideo_brk", v_ideo_brk));
        GRAVITY_TEST_CHECK(fx.query_box("#ideo_adj", v_ideo_adj));

        /* Inter-glyph spacing between 'a' and '<span>b</span>' uses NCA (.nca) 10px spacing. */
        constexpr float kExpectedNcaDeltaPx = 10.0F;
        GRAVITY_TEST_CHECK(approx_px(v_nca_ref.border_box.width - v_nca_zero.border_box.width,
                                     kExpectedNcaDeltaPx));
        /* Zero-width Cf format controls (ZWSP, WJ, BOM) add 0 advance and 0 letter-spacing. */
        GRAVITY_TEST_CHECK(approx_px(v_cf.border_box.width, v_cf_plain.border_box.width));
        /* Segment break adjacent to U+3000 ideographic space is discarded (CSS Text 3 §4.1.2). */
        GRAVITY_TEST_CHECK(approx_px(v_ideo_brk.border_box.width, v_ideo_adj.border_box.width));

        /* In dir=rtl, trailing neutral '.' reorders visually before 'nine' -> ".nine ten". */
        const GravityBoxId rtl_bid = fx.query_box_id("#rtl_box");
        GRAVITY_TEST_CHECK(rtl_bid != GRAVITY_BOX_INVALID);
        std::string rtl_txt;
        GRAVITY_TEST_CHECK(fx.count_text_frags_under(rtl_bid, &rtl_txt) > 0U);
        GRAVITY_TEST_CHECK(rtl_txt == ".nine ten");
    }

    /* 2. CSS Writing Modes 3 §7.3.1: orthogonal vertical-in-horizontal available size
     *    (parent max-height, nearest ancestor scroll container stopping at nearest scroller,
     *    abspos percentage-height column count, and vertical inline baseline alignment). */
    {
        constexpr std::string_view kOrthWmHtml =
            "<!DOCTYPE html><html><head><style>"
            "body{margin:0;font-size:20px;line-height:20px;}"
            ".vrl{writing-mode:vertical-rl;}"
            ".vblk{display:inline-block;width:20px;height:60px;}"
            "</style></head><body>"
            "<div style='max-height:100px'>"
            "  <div id='orth_maxh' class='vrl'><span class='vblk'></span><span class='vblk'></span></div>"
            "</div>"
            "<div style='overflow:hidden;height:300px'>"
            "  <div style='overflow:hidden;height:120px'>"
            "    <div>"
            "      <div id='orth_scroll' class='vrl'><span class='vblk'></span><span class='vblk'></span><span class='vblk'></span></div>"
            "    </div>"
            "  </div>"
            "</div>"
            "<div style='position:relative;width:200px;height:200px'>"
            "  <div id='orth_abs' class='vrl' style='position:absolute;height:50%'>"
            "    AAAAAA BBBBBB"
            "  </div>"
            "</div>"
            "<div class='vrl' style='height:120px'>"
            "  <span id='vbl_ib' style='display:inline-block;width:40px;height:20px'></span>"
            "  <span id='vbl_txt'>A</span>"
            "</div>"
            "</body></html>";
        GRAVITY_TEST_CHECK(fx.load(kOrthWmHtml));
        GravityLayoutBoxView v_maxh{}, v_scroll{}, v_abs{}, v_ib{}, v_txt{};
        GRAVITY_TEST_CHECK(fx.query_box("#orth_maxh", v_maxh));
        GRAVITY_TEST_CHECK(fx.query_box("#orth_scroll", v_scroll));
        GRAVITY_TEST_CHECK(fx.query_box("#orth_abs", v_abs));
        GRAVITY_TEST_CHECK(fx.query_box("#vbl_ib", v_ib));
        GRAVITY_TEST_CHECK(fx.query_box("#vbl_txt", v_txt));

        /* Parent max-height: 100px wraps two 60px inline-blocks into 2 vertical columns (40px wide). */
        constexpr float kMaxHLimitPx = 100.0F;
        constexpr float kTwoColWidthPx = 40.0F;
        GRAVITY_TEST_CHECK(v_maxh.border_box.height <= kMaxHLimitPx + kGeomEpsPx);
        GRAVITY_TEST_CHECK(approx_px(v_maxh.border_box.width, kTwoColWidthPx));

        /* Nearest scroll container (120px, not outer 300px) wraps three 60px items into 2 columns. */
        constexpr float kScrollLimitPx = 120.0F;
        GRAVITY_TEST_CHECK(v_scroll.border_box.height <= kScrollLimitPx + kGeomEpsPx);
        GRAVITY_TEST_CHECK(approx_px(v_scroll.border_box.width, kTwoColWidthPx));

        /* Abspos vertical-rl height: 50% of 200px = 100px -> wraps two 60px items into 40px width. */
        GRAVITY_TEST_CHECK(approx_px(v_abs.border_box.height, kMaxHLimitPx));
        GRAVITY_TEST_CHECK(approx_px(v_abs.border_box.width, kTwoColWidthPx));

        /* Vertical baseline centers 20px text inside 40px inline-block column (not top-pinned). */
        GRAVITY_TEST_CHECK(v_txt.border_box.x > v_ib.border_box.x + kTightEpsPx);
    }

    /* 3. CSS Overflow 3 & 4: line-clamp BFC containment, multicol no-op, combined
     *    `line-clamp: <N> auto`, overflowing height: 0 child, outside ::marker preservation,
     *    pre-clamp float preservation, and UAX #29 grapheme stepping in text-overflow: ellipsis. */
    {
        constexpr std::string_view kOverflowHtml =
            "<!DOCTYPE html><html><head><style>"
            "body{margin:0;font-size:16px;line-height:20px;}"
            "</style></head><body>"
            "<div id='lc_bfc' style='line-clamp:auto;max-height:100px'>"
            "  <div style='margin-top:24px'>BFC</div>"
            "</div>"
            "<div id='lc_mc' style='columns:2;width:200px;line-clamp:1'>"
            "  <div>L1</div><div>L2</div><div>L3</div><div>L4</div>"
            "</div>"
            "<div id='lc_n_auto_h' style='line-clamp:4 auto;max-height:40px;width:200px'>"
            "  L1<br>L2<br>L3<br>L4<br>L5"
            "</div>"
            "<div id='lc_n_auto_n' style='line-clamp:2 auto;max-height:120px;width:200px'>"
            "  L1<br>L2<br>L3<br>L4"
            "</div>"
            "<div id='lc_zero' style='line-clamp:auto;max-height:40px;width:200px'>"
            "  L1<br>L2<div style='height:0'>Z3<br>Z4</div><div id='lc_zero_after'>AFTER</div>"
            "</div>"
            "<ul style='margin:0;padding-left:40px'>"
            "  <li id='lc_li' style='list-style-position:outside;line-clamp:1;width:200px'>"
            "    <div id='lc_li_l1'>KEEP</div><div id='lc_li_l2'>DROP</div>"
            "  </li>"
            "</ul>"
            "<div id='lc_flt_wrap' style='line-clamp:2;white-space:pre;width:200px'>"
            "F1\nF2<div id='lc_flt' style='float:left;width:30px;height:30px'></div>\nF3</div>"
            "<div id='to_thai' style='width:24px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis'>"
            "&#x0E01;&#x0E33;&#x0E01;&#x0E33;&#x0E01;&#x0E33;"
            "</div>"
            "</body></html>";
        GRAVITY_TEST_CHECK(fx.load(kOverflowHtml));
        GravityLayoutBoxView v_bfc{}, v_mc{}, v_na_h{}, v_na_n{}, v_z_after{};
        GravityLayoutBoxView v_li_l1{}, v_li_l2{}, v_flt{};
        GRAVITY_TEST_CHECK(fx.query_box("#lc_bfc", v_bfc));
        GRAVITY_TEST_CHECK(fx.query_box("#lc_mc", v_mc));
        GRAVITY_TEST_CHECK(fx.query_box("#lc_n_auto_h", v_na_h));
        GRAVITY_TEST_CHECK(fx.query_box("#lc_n_auto_n", v_na_n));
        GRAVITY_TEST_CHECK(fx.query_box("#lc_zero_after", v_z_after));
        GRAVITY_TEST_CHECK(fx.query_box("#lc_li_l1", v_li_l1));
        GRAVITY_TEST_CHECK(fx.query_box("#lc_li_l2", v_li_l2));
        GRAVITY_TEST_CHECK(fx.query_box("#lc_flt", v_flt));

        /* line-clamp: auto establishes BFC so 24px child margin-top stays inside container (24 + 20 = 44px). */
        constexpr float kBfcExpectedH = 44.0F;
        GRAVITY_TEST_CHECK(approx_px(v_bfc.border_box.height, kBfcExpectedH));

        /* line-clamp on multicol is a no-op: 4 lines in 2 columns stay 40px tall (not clamped to 20px). */
        constexpr float kTwoLinesPx = 40.0F;
        GRAVITY_TEST_CHECK(approx_px(v_mc.border_box.height, kTwoLinesPx));

        /* line-clamp: 4 auto + max-height: 40px clamps at 2 lines (40px); 2 auto + 120px clamps at 2 lines. */
        GRAVITY_TEST_CHECK(approx_px(v_na_h.border_box.height, kTwoLinesPx));
        GRAVITY_TEST_CHECK(approx_px(v_na_n.border_box.height, kTwoLinesPx));

        /* Overflowing height: 0 child keeps Z3/Z4 and hides sibling #lc_zero_after. */
        GRAVITY_TEST_CHECK(approx_px(v_z_after.border_box.height, kZeroPx));

        /* Outside ::marker does not consume line 1 of line-clamp: 1 (KEEP survives, DROP collapses). */
        constexpr float kOneLinePx = 20.0F;
        GRAVITY_TEST_CHECK(approx_px(v_li_l1.border_box.height, kOneLinePx));
        GRAVITY_TEST_CHECK(approx_px(v_li_l2.border_box.height, kZeroPx));

        /* Pre-clamp float on line 2 survives line-clamp: 2. */
        constexpr float kFloatSizePx = 30.0F;
        GRAVITY_TEST_CHECK(approx_px(v_flt.border_box.height, kFloatSizePx));

        /* Thai U+0E01 U+0E33 grapheme cluster is never split mid-cluster by text-overflow: ellipsis. */
        std::string thai_txt;
        (void)fx.count_text_frags_under(fx.query_box_id("#to_thai"), &thai_txt);
        constexpr size_t kUtf8ThreeByteLen = 3U;
        const std::string kThaiLeadOnly("\xE0\xB8\x81", kUtf8ThreeByteLen);
        const std::string kThaiSaraAm("\xE0\xB8\xB3", kUtf8ThreeByteLen);
        const size_t lead_pos = thai_txt.find(kThaiLeadOnly);
        if (lead_pos != std::string::npos) {
            GRAVITY_TEST_CHECK(thai_txt.compare(lead_pos + kThaiLeadOnly.size(),
                                                kThaiSaraAm.size(), kThaiSaraAm) == 0);
        }
    }

    /* 4. CSS Multicol 1 §6.1: nested non-BFC spanner splitting, fixed-pos CB (transform)
     *    spanner inhibition, and column-count: 1 list-item outside ::marker preservation. */
    {
        constexpr std::string_view kMulticolHtml =
            "<!DOCTYPE html><html><head><style>"
            "body{margin:0;font-size:16px;line-height:20px;}"
            "</style></head><body>"
            "<div id='mc_nest' style='column-count:2;column-gap:20px;width:220px'>"
            "  <div>"
            "    <div style='height:40px'></div>"
            "    <div id='mc_sp_ok' style='column-span:all;height:20px'></div>"
            "    <div style='height:40px'></div>"
            "  </div>"
            "</div>"
            "<div id='mc_xf' style='column-count:2;column-gap:20px;width:220px'>"
            "  <div style='transform:scale(1)'>"
            "    <div id='mc_sp_blk' style='column-span:all;height:20px'></div>"
            "  </div>"
            "</div>"
            "<ul style='margin:0;padding-left:40px'>"
            "  <li id='mc_li' style='column-count:1;width:200px;list-style-position:outside'>"
            "    Item<h3 style='column-span:all;margin:0'>Spanner</h3>"
            "  </li>"
            "</ul>"
            "</body></html>";
        GRAVITY_TEST_CHECK(fx.load(kMulticolHtml));
        GravityLayoutBoxView v_sp_ok{}, v_sp_blk{}, v_mc_li{};
        GRAVITY_TEST_CHECK(fx.query_box("#mc_sp_ok", v_sp_ok));
        GRAVITY_TEST_CHECK(fx.query_box("#mc_sp_blk", v_sp_blk));
        GRAVITY_TEST_CHECK(fx.query_box("#mc_li", v_mc_li));

        /* Nested spanner inside plain non-BFC wrapper spans full 220px container width. */
        constexpr float kFullMcWidthPx = 220.0F;
        constexpr float kSingleColWidthPx = 100.0F;
        GRAVITY_TEST_CHECK(approx_px(v_sp_ok.border_box.width, kFullMcWidthPx));
        /* Spanner inside transform: scale(1) (fixed-pos CB) stays constrained to 100px column width. */
        GRAVITY_TEST_CHECK(approx_px(v_sp_blk.border_box.width, kSingleColWidthPx));

        /* column-count: 1 list-item with spanner retains outside ::marker outside li border box. */
        const GravityBoxId mc_li_bid = fx.query_box_id("#mc_li");
        GRAVITY_TEST_CHECK(mc_li_bid != GRAVITY_BOX_INVALID);
        bool found_outside_marker = false;
        const size_t total_mc_boxes = gravity_layout_box_count(fx.layout.handle());
        for (size_t bi = 1U; bi <= total_mc_boxes; ++bi) {
            const GravityBoxId bid = static_cast<GravityBoxId>(bi);
            GravityLayoutBoxView bv{};
            if (!gravity_layout_get_box(fx.layout.handle(), bid, &bv)) continue;
            if (bv.parent == mc_li_bid &&
                bv.border_box.x + bv.border_box.width <= v_mc_li.border_box.x + kGeomEpsPx) {
                found_outside_marker = true;
                break;
            }
        }
        GRAVITY_TEST_CHECK(found_outside_marker);
    }

    /* 5. Bounded recursion & iterative traversal stress test: 260-deep nested blocks & inlines
     *    complete cleanly without stack overflow and yield finite layout geometry. */
    {
        constexpr size_t kDeepNestLevels = 260U;
        constexpr size_t kSafeNestLevels = 64U;
        constexpr size_t kAltTagMod = 2U;
        auto build_nested = [&](size_t levels, std::string_view suffix) -> std::string {
            std::string html =
                "<!DOCTYPE html><html><body style='margin:0;font-size:16px;line-height:20px'>";
            for (size_t i = 0U; i < levels; ++i) {
                html += ((i % kAltTagMod) == 0U) ? "<div>" : "<span>";
            }
            html += "DEEP_LEAF";
            for (size_t i = levels; i > 0U; --i) {
                html += (((i - 1U) % kAltTagMod) == 0U) ? "</div>" : "</span>";
            }
            html += suffix;
            html += "</body></html>";
            return html;
        };
        GRAVITY_TEST_CHECK(fx.load(build_nested(kDeepNestLevels, "<p>SHALLOW_OK</p>")));
        GravityLayoutBoxView v_body{};
        GRAVITY_TEST_CHECK(fx.query_box("body", v_body));
        GRAVITY_TEST_CHECK(std::isfinite(v_body.border_box.width) &&
                           std::isfinite(v_body.border_box.height));
        GRAVITY_TEST_CHECK(v_body.border_box.height > kZeroPx);

        GRAVITY_TEST_CHECK(fx.load(build_nested(kSafeNestLevels, "")));
        GravityLayoutBoxView v_body_safe{};
        GRAVITY_TEST_CHECK(fx.query_box("body", v_body_safe));
        GRAVITY_TEST_CHECK(std::isfinite(v_body_safe.border_box.width) &&
                           std::isfinite(v_body_safe.border_box.height));
        GRAVITY_TEST_CHECK(v_body_safe.border_box.height > kZeroPx);
    }

    return 0;
}

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_w1b_abi_and_constants);
    GRAVITY_RUN_TEST(test_w1b_logical_properties_isomorphism);
    GRAVITY_RUN_TEST(test_w1b_writing_modes_axes_and_containment);
    GRAVITY_RUN_TEST(test_w1b_text3_breaking_whitespace_and_tabs);
    GRAVITY_RUN_TEST(test_w1b_text3_4_alignment_bidi_spacing_and_transforms);
    GRAVITY_RUN_TEST(test_w1b_overflow_clip_ellipsis_and_line_clamp);
    GRAVITY_RUN_TEST(test_w1b_multicol_balance_spanners_and_margin_trim);
    GRAVITY_RUN_TEST(test_w2_align_pseudo_wm_valign_line_clamp_and_hanging);
    GRAVITY_RUN_TEST(test_sprint3_flow_text_wm_overflow_multicol_and_deep_nesting);
    GRAVITY_TEST_SUMMARY();
}
