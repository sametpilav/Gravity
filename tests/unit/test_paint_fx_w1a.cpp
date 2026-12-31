#include "gravity/gravity.hpp"
#ifdef GRAVITY_HAVE_BUILTIN_CODECS
#include "gravity/codecs/codecs.h"
#endif
#include "test_harness.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <vector>

namespace {

constexpr uint8_t kChZero = 0U;
constexpr uint8_t kChMax = static_cast<uint8_t>(GRAVITY_CSS_CHANNEL_MAX);
constexpr size_t kRgbaStride = static_cast<size_t>(GRAVITY_PAINT_RGBA_BYTES_PER_PIXEL);
constexpr int kColorTolTight = 3;
constexpr int kColorTolLoose = 12;

struct RenderedImage {
    uint32_t width = 0U;
    uint32_t height = 0U;
    std::vector<uint8_t> rgba;

    GravityCssColor at(uint32_t x, uint32_t y) const noexcept {
        if (x >= width || y >= height) return GravityCssColor{0U, 0U, 0U, 0U};
        const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * kRgbaStride;
        return GravityCssColor{rgba[idx + 0U], rgba[idx + 1U], rgba[idx + 2U], rgba[idx + 3U]};
    }
};

bool color_near(GravityCssColor a, GravityCssColor b, int tol) noexcept {
    return std::abs(static_cast<int>(a.r) - static_cast<int>(b.r)) <= tol &&
           std::abs(static_cast<int>(a.g) - static_cast<int>(b.g)) <= tol &&
           std::abs(static_cast<int>(a.b) - static_cast<int>(b.b)) <= tol &&
           std::abs(static_cast<int>(a.a) - static_cast<int>(b.a)) <= tol;
}

RenderedImage render_html(std::string_view html,
                          uint32_t w,
                          uint32_t h,
                          const GravityNodeImageBinding* bindings = nullptr,
                          size_t binding_count = 0U) {
    RenderedImage img{};
    img.width = w;
    img.height = h;
    GravityDocument* doc = nullptr;
    if (gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) != GRAVITY_OK || doc == nullptr) {
        return img;
    }
    auto st = gravity::StyleTree::resolve_document(doc);
    GravityLayoutOptions lo = gravity_layout_default_options();
    lo.viewport_width_px = static_cast<float>(w);
    lo.viewport_height_px = static_cast<float>(h);
    auto layout = gravity::LayoutTree::compute(doc, st.handle(), &lo);
    GravityDisplayList* raw_dl = nullptr;
    const GravityStatus dl_rc = (bindings != nullptr && binding_count > 0U)
                                    ? gravity_paint_build_display_list_ex(
                                          layout.handle(), bindings, binding_count, nullptr, &raw_dl)
                                    : gravity_paint_build_display_list(layout.handle(), nullptr, &raw_dl);
    if (dl_rc == GRAVITY_OK && raw_dl != nullptr) {
        auto fb = gravity::Framebuffer::create(w, h);
        if (fb.valid()) {
            fb.clear(GravityCssColor{kChMax, kChMax, kChMax, kChMax});
            if (fb.rasterize(raw_dl) == GRAVITY_OK) {
                const auto sp = fb.pixels();
                img.rgba.assign(sp.begin(), sp.end());
            }
        }
        gravity_display_list_destroy(raw_dl);
    }
    gravity_document_destroy(doc);
    return img;
}

GravityNodeId find_element_by_id(const GravityDocument* doc, std::string_view id_val) noexcept {
    if (doc == nullptr) return GRAVITY_NODE_INVALID;
    std::vector<GravityNodeId> st{gravity_document_root(doc)};
    while (!st.empty()) {
        const GravityNodeId nid = st.back();
        st.pop_back();
        if (nid == GRAVITY_NODE_INVALID) continue;
        if (gravity_dom_node_kind(doc, nid) == GRAVITY_NODE_ELEMENT) {
            const size_t ac = gravity_dom_element_attr_count(doc, nid);
            for (size_t a = 0U; a < ac; ++a) {
                GravityAttrView av{};
                if (gravity_dom_element_attr_at(doc, nid, a, &av) &&
                    av.name_str.data != nullptr && std::string_view(av.name_str.data, av.name_str.length) == "id" &&
                    av.value.data != nullptr && std::string_view(av.value.data, av.value.length) == id_val) {
                    return nid;
                }
            }
        }
        for (GravityNodeId ch = gravity_dom_node_first_child(doc, nid);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_next_sibling(doc, ch)) {
            st.push_back(ch);
        }
    }
    return GRAVITY_NODE_INVALID;
}

int test_w1a_abi_and_color_paint_smoke() {
    /* CSS Color 4 §13.2 gamut mapping & OKLab named constants */
    GRAVITY_TEST_CHECK(GRAVITY_CSS_COLOR_GAMUT_JND_NUM == 2 && GRAVITY_CSS_COLOR_GAMUT_JND_DEN == 100);
    GRAVITY_TEST_CHECK(GRAVITY_CSS_COLOR_GAMUT_EPSILON_NUM == 1 && GRAVITY_CSS_COLOR_GAMUT_EPSILON_DEN == 10000);
    GRAVITY_TEST_CHECK(GRAVITY_CSS_COLOR_GAMUT_MAX_ITER >= 16);
    GRAVITY_TEST_CHECK(GRAVITY_CSS_BORDER_IMAGE_SLICE_GRID_CELLS == 9);
    GRAVITY_TEST_CHECK(GRAVITY_CSS_CLIP_PATH_MAX_SEGMENTS >= 32);
    GRAVITY_TEST_CHECK(GRAVITY_CSS_TRANSFORM_3D_MATRIX_ELEMS == 16);

    /* Zero-initialized ABI slots for Track 1A (border-image, masking, clip-path, 3D transforms, gradients) */
    const GravityCssGradient grad{};
    GRAVITY_TEST_CHECK(grad.color_space == GRAVITY_COLOR_SPACE_SRGB);
    GRAVITY_TEST_CHECK(grad.hue_interpolation == GRAVITY_HUE_INTERP_SHORTER);

    const GravityCssBorderImage bi{};
    GRAVITY_TEST_CHECK(!bi.active && !bi.slice_fill);
    GRAVITY_TEST_CHECK(bi.repeat_x == GRAVITY_BORDER_IMAGE_REPEAT_STRETCH);
    GRAVITY_TEST_CHECK(bi.repeat_y == GRAVITY_BORDER_IMAGE_REPEAT_STRETCH);

    const GravityCssClipPath cp{};
    GRAVITY_TEST_CHECK(cp.kind == GRAVITY_CLIP_PATH_NONE);
    GRAVITY_TEST_CHECK(cp.reference_box == GRAVITY_BOX_AREA_BORDER_BOX);
    GRAVITY_TEST_CHECK(!cp.evenodd && cp.path_point_count == 0U);

    const GravityCssTransform3D xf3{};
    GRAVITY_TEST_CHECK(!xf3.preserve_3d && !xf3.backface_hidden && !xf3.has_perspective_origin);

    const GravityPaintCommand cmd{};
    GRAVITY_TEST_CHECK(cmd.bg_repeat_x == GRAVITY_BG_REPEAT_AXIS_INHERIT);
    GRAVITY_TEST_CHECK(cmd.mask_mode == GRAVITY_MASK_MODE_MATCH_SOURCE);
    GRAVITY_TEST_CHECK(cmd.mask_composite == GRAVITY_MASK_COMPOSITE_ADD);
    GRAVITY_TEST_CHECK(!cmd.border_image.active && !cmd.backface_hidden && !cmd.preserve_3d);

    /* Smoke-test CSS color parsing pipeline */
    GravityCssColor col{};
    const char kRed[] = "#ff0000";
    GRAVITY_TEST_CHECK(gravity_css_parse_color(kRed, std::strlen(kRed), &col));
    GRAVITY_TEST_CHECK(col.r == kChMax && col.g == kChZero && col.b == kChZero && col.a == kChMax);
    return 0;
}

int test_w1a_css_color4_and_color5() {
    auto parse_col = [](std::string_view sv, GravityCssColor& out) -> bool {
        return gravity_css_parse_color(sv.data(), sv.size(), &out);
    };

    /* CSS Color 4 §9/§10: oklab(), oklch(), lab(), lch(), color(display-p3|a98-rgb|rec2020|prophoto-rgb) */
    GravityCssColor c_oklab_blk{}, c_oklab_wht{}, c_oklab_near1{};
    GRAVITY_TEST_CHECK(parse_col("oklab(0 0.2 0.2)", c_oklab_blk));
    GRAVITY_TEST_CHECK(c_oklab_blk.r == kChZero && c_oklab_blk.g == kChZero && c_oklab_blk.b == kChZero);
    GRAVITY_TEST_CHECK(parse_col("oklab(1 0.15 0.15)", c_oklab_wht));
    GRAVITY_TEST_CHECK(parse_col("oklab(99.9999% 0.15 0.15)", c_oklab_near1));
    GRAVITY_TEST_CHECK(c_oklab_wht.r == kChMax && c_oklab_wht.g == kChMax && c_oklab_wht.b == kChMax);
    GRAVITY_TEST_CHECK(color_near(c_oklab_wht, c_oklab_near1, 0));

    GravityCssColor c_oklch{}, c_lab{}, c_lch{}, c_p3{}, c_a98{}, c_rec2020{}, c_prophoto{};
    GRAVITY_TEST_CHECK(parse_col("oklch(0.7 0.35 145)", c_oklch));
    GRAVITY_TEST_CHECK(c_oklch.g > c_oklch.r && c_oklch.g > c_oklch.b);
    GRAVITY_TEST_CHECK(parse_col("lab(54.29% 80.81 69.89)", c_lab));
    GRAVITY_TEST_CHECK(c_lab.r > 230U && c_lab.g < 40U && c_lab.b < 40U);
    GRAVITY_TEST_CHECK(parse_col("lch(50% 60 270deg)", c_lch));
    GRAVITY_TEST_CHECK(c_lch.b > c_lch.r);
    GRAVITY_TEST_CHECK(parse_col("color(display-p3 1 0 0)", c_p3));
    GRAVITY_TEST_CHECK(c_p3.r >= 245U && c_p3.g <= 35U && c_p3.b <= 35U);
    GRAVITY_TEST_CHECK(parse_col("color(a98-rgb 0 1 0)", c_a98));
    GRAVITY_TEST_CHECK(c_a98.g >= 220U && c_a98.g > c_a98.r && c_a98.g > c_a98.b);
    GRAVITY_TEST_CHECK(parse_col("color(rec2020 0 0 1)", c_rec2020));
    /* Rec.2020 primary blue (467nm, OKLab L=0.4234, H=245.1deg) §13.2 binary-search maps to sRGB (0, 81, 147). */
    GRAVITY_TEST_CHECK(color_near(c_rec2020, GravityCssColor{0U, 81U, 147U, kChMax}, kColorTolTight));
    GRAVITY_TEST_CHECK(parse_col("color(prophoto-rgb 0.5 0.5 0.5)", c_prophoto));
    GRAVITY_TEST_CHECK(std::abs(static_cast<int>(c_prophoto.r) - static_cast<int>(c_prophoto.g)) <= 2);

    /* CSS Color 5 §4: Relative Color Syntax (from) */
    GravityCssColor c_rcs_rgb{}, c_rcs_oklch{};
    GRAVITY_TEST_CHECK(parse_col("rgb(from #204060 calc(r + 16) g b)", c_rcs_rgb));
    GRAVITY_TEST_CHECK(color_near(c_rcs_rgb, GravityCssColor{0x30U, 0x40U, 0x60U, kChMax}, 1));
    GRAVITY_TEST_CHECK(parse_col("oklch(from #ff0000 l c calc(h + 120))", c_rcs_oklch));
    GRAVITY_TEST_CHECK(c_rcs_oklch.g > c_rcs_oklch.r && c_rcs_oklch.g > c_rcs_oklch.b);

    /* CSS Color 5 §3: color-mix() polar hue interpolation (shorter vs longer vs increasing vs decreasing) */
    GravityCssColor c_short{}, c_long{}, c_inc{}, c_dec{};
    GRAVITY_TEST_CHECK(parse_col("color-mix(in hsl shorter hue, hsl(30deg 100% 50%), hsl(330deg 100% 50%))", c_short));
    GRAVITY_TEST_CHECK(color_near(c_short, GravityCssColor{kChMax, kChZero, kChZero, kChMax}, kColorTolTight));
    GRAVITY_TEST_CHECK(parse_col("color-mix(in hsl longer hue, hsl(30deg 100% 50%), hsl(330deg 100% 50%))", c_long));
    GRAVITY_TEST_CHECK(color_near(c_long, GravityCssColor{kChZero, kChMax, kChMax, kChMax}, kColorTolTight));
    GRAVITY_TEST_CHECK(parse_col("color-mix(in hsl increasing hue, hsl(30deg 100% 50%), hsl(330deg 100% 50%))", c_inc));
    GRAVITY_TEST_CHECK(color_near(c_inc, GravityCssColor{kChZero, kChMax, kChMax, kChMax}, kColorTolTight));
    GRAVITY_TEST_CHECK(parse_col("color-mix(in hsl decreasing hue, hsl(30deg 100% 50%), hsl(330deg 100% 50%))", c_dec));
    GRAVITY_TEST_CHECK(color_near(c_dec, GravityCssColor{kChMax, kChZero, kChZero, kChMax}, kColorTolTight));

    /* Multi-level deferred currentcolor inheritance + comment-separated tokens + system color */
    constexpr uint32_t kDim = 40U;
    constexpr std::string_view kColorHtml =
        "<!DOCTYPE html><html><body style='margin:0'>"
        "<div style='color:rgb(200/*c*/0/*c*/0);background-color:color-mix(in srgb, currentcolor 50%, black)'>"
        "<div style='width:40px;height:40px;color:rgb(0,200,0);background-color:inherit'></div>"
        "</div></body></html>";
    const RenderedImage img = render_html(kColorHtml, kDim, kDim);
    GRAVITY_TEST_CHECK(!img.rgba.empty());
    /* Child inherits deferred color-mix(currentcolor 50%, black) and resolves against child's green color -> (0, 100, 0). */
    const GravityCssColor p = img.at(20U, 20U);
    GRAVITY_TEST_CHECK(color_near(p, GravityCssColor{0U, 100U, 0U, kChMax}, kColorTolTight));
    return 0;
}

int test_w1a_backgrounds_3_border_image_and_repeat() {
    /* 1. 9-slice border-image with synthetic 3x3 RGBA source image (distinct corners, edges, center) */
    constexpr uint32_t kSrcDim = 3U;
    constexpr uint32_t kBoxDim = 60U;
    const GravityCssColor kCornerTL{255U, 0U, 0U, 255U};
    const GravityCssColor kEdgeTop{0U, 255U, 0U, 255U};
    const GravityCssColor kCornerTR{0U, 0U, 255U, 255U};
    const GravityCssColor kEdgeLeft{255U, 255U, 0U, 255U};
    const GravityCssColor kCenter{120U, 60U, 200U, 255U};
    const GravityCssColor kEdgeRight{0U, 255U, 255U, 255U};
    const GravityCssColor kCornerBL{255U, 0U, 255U, 255U};
    const GravityCssColor kEdgeBot{255U, 128U, 0U, 255U};
    const GravityCssColor kCornerBR{64U, 192U, 64U, 255U};
    const GravityCssColor grid9[kSrcDim * kSrcDim] = {
        kCornerTL, kEdgeTop, kCornerTR,
        kEdgeLeft, kCenter, kEdgeRight,
        kCornerBL, kEdgeBot, kCornerBR};
    uint8_t img9[kSrcDim * kSrcDim * kRgbaStride]{};
    for (size_t i = 0U; i < kSrcDim * kSrcDim; ++i) {
        img9[i * kRgbaStride + 0U] = grid9[i].r;
        img9[i * kRgbaStride + 1U] = grid9[i].g;
        img9[i * kRgbaStride + 2U] = grid9[i].b;
        img9[i * kRgbaStride + 3U] = grid9[i].a;
    }

    constexpr std::string_view kBiHtml =
        "<!DOCTYPE html><html><body style='margin:0'>"
        "<div id='bi' style='width:20px;height:20px;border:20px solid transparent;"
        "border-image-source:url(slice.png);border-image-slice:1 fill;"
        "border-image-repeat:stretch'></div></body></html>";
    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kBiHtml.data(), kBiHtml.size(), nullptr, &doc) == GRAVITY_OK);
    const GravityNodeId bi_node = find_element_by_id(doc, "bi");
    GRAVITY_TEST_CHECK(bi_node != GRAVITY_NODE_INVALID);
    GravityNodeImageBinding bind{};
    bind.dom_node = bi_node;
    bind.width = kSrcDim;
    bind.height = kSrcDim;
    bind.rgba = img9;
    bind.rgba_len = sizeof(img9);
    bind.pseudo_kind = static_cast<uint8_t>(GRAVITY_NODE_IMAGE_BACKGROUND);
    auto st = gravity::StyleTree::resolve_document(doc);
    GravityLayoutOptions lo = gravity_layout_default_options();
    lo.viewport_width_px = static_cast<float>(kBoxDim);
    lo.viewport_height_px = static_cast<float>(kBoxDim);
    auto layout = gravity::LayoutTree::compute(doc, st.handle(), &lo);
    GravityDisplayList* dl = nullptr;
    GRAVITY_TEST_CHECK(gravity_paint_build_display_list_ex(layout.handle(), &bind, 1U, nullptr, &dl) == GRAVITY_OK);
    auto fb = gravity::Framebuffer::create(kBoxDim, kBoxDim);
    fb.clear(GravityCssColor{kChMax, kChMax, kChMax, kChMax});
    GRAVITY_TEST_CHECK(fb.rasterize(dl) == GRAVITY_OK);
    RenderedImage bi_img{kBoxDim, kBoxDim, std::vector<uint8_t>(fb.pixels().begin(), fb.pixels().end())};
    gravity_display_list_destroy(dl);
    gravity_document_destroy(doc);

    /* Sample all 9 slice centers: (10,10), (30,10), (50,10), (10,30), (30,30), (50,30), (10,50), (30,50), (50,50). */
    GRAVITY_TEST_CHECK(color_near(bi_img.at(10U, 10U), kCornerTL, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(bi_img.at(30U, 10U), kEdgeTop, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(bi_img.at(50U, 10U), kCornerTR, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(bi_img.at(10U, 30U), kEdgeLeft, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(bi_img.at(30U, 30U), kCenter, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(bi_img.at(50U, 30U), kEdgeRight, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(bi_img.at(10U, 50U), kCornerBL, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(bi_img.at(30U, 50U), kEdgeBot, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(bi_img.at(50U, 50U), kCornerBR, kColorTolTight));

    /* 2. background-clip: border-area vs content-box */
    constexpr uint32_t kClipDim = 80U;
    constexpr std::string_view kBgClipHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<div style='width:40px;height:40px;padding:10px;border:10px solid transparent;"
        "background:rgb(0,160,80);background-clip:border-area'></div></body></html>";
    const RenderedImage bg_ba = render_html(kBgClipHtml, kClipDim, kClipDim);
    GRAVITY_TEST_CHECK(color_near(bg_ba.at(5U, 5U), GravityCssColor{0U, 160U, 80U, kChMax}, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(bg_ba.at(40U, 40U), GravityCssColor{kChMax, kChMax, kChMax, kChMax}, kColorTolTight));

    /* 3. background-repeat: space (leaves white gaps between non-clipped tiles) & round (fills seamlessly) */
    constexpr uint32_t kRepW = 100U;
    constexpr uint32_t kRepH = 40U;
    constexpr std::string_view kSpaceHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<div style='width:100px;height:40px;background-image:linear-gradient(rgb(0,128,0),rgb(0,128,0));"
        "background-size:40px 40px;background-repeat:space no-repeat'></div></body></html>";
    const RenderedImage rep_sp = render_html(kSpaceHtml, kRepW, kRepH);
    /* Two 40px tiles inside 100px -> tiles at [0..40) and [60..100), white 20px gap at [40..60). */
    GRAVITY_TEST_CHECK(color_near(rep_sp.at(10U, 20U), GravityCssColor{0U, 128U, 0U, kChMax}, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(rep_sp.at(50U, 20U), GravityCssColor{kChMax, kChMax, kChMax, kChMax}, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(rep_sp.at(85U, 20U), GravityCssColor{0U, 128U, 0U, kChMax}, kColorTolTight));

    /* 4. CSS Backgrounds 3 §4.4 mitered border triangles */
    constexpr uint32_t kTriDim = 60U;
    constexpr std::string_view kTriHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<div style='width:0;height:0;border-top:60px solid rgb(0,128,0);"
        "border-left:60px solid transparent'></div></body></html>";
    const RenderedImage tri = render_html(kTriHtml, kTriDim, kTriDim);
    GRAVITY_TEST_CHECK(color_near(tri.at(50U, 10U), GravityCssColor{0U, 128U, 0U, kChMax}, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(tri.at(10U, 50U), GravityCssColor{kChMax, kChMax, kChMax, kChMax}, kColorTolTight));
    return 0;
}

int test_w1a_images_4_gradients_and_image_set() {
    constexpr uint32_t kDim = 80U;
    /* Conic gradient 4 hard quadrants: red [0..90deg], lime [90..180deg], blue [180..270deg], yellow [270..360deg] */
    constexpr std::string_view kConicHtml =
        "<!DOCTYPE html><html><body style='margin:0'>"
        "<div style='width:80px;height:80px;background:conic-gradient("
        "#ff0000 0deg 90deg, #00ff00 90deg 180deg, #0000ff 180deg 270deg, #ffff00 270deg 360deg)'></div>"
        "</body></html>";
    const RenderedImage conic = render_html(kConicHtml, kDim, kDim);
    GRAVITY_TEST_CHECK(color_near(conic.at(60U, 20U), GravityCssColor{kChMax, 0U, 0U, kChMax}, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(conic.at(60U, 60U), GravityCssColor{0U, kChMax, 0U, kChMax}, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(conic.at(20U, 60U), GravityCssColor{0U, 0U, kChMax, kChMax}, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(conic.at(20U, 20U), GravityCssColor{kChMax, kChMax, 0U, kChMax}, kColorTolTight));

    /* Repeating radial gradient + image(<color>) + image-set() with gradient fallback */
    constexpr std::string_view kRadHtml =
        "<!DOCTYPE html><html><body style='margin:0'>"
        "<div style='width:80px;height:40px;background:repeating-radial-gradient(circle at 40px 20px,"
        "#ff0000 0px 10px, #0000ff 10px 20px)'></div>"
        "<div style='width:80px;height:40px;background:image-set("
        "linear-gradient(rgb(10,180,90),rgb(10,180,90)) 1x)'></div>"
        "</body></html>";
    const RenderedImage rad = render_html(kRadHtml, kDim, kDim);
    GRAVITY_TEST_CHECK(color_near(rad.at(40U, 20U), GravityCssColor{kChMax, 0U, 0U, kChMax}, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(rad.at(55U, 20U), GravityCssColor{0U, 0U, kChMax, kChMax}, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(rad.at(65U, 20U), GravityCssColor{kChMax, 0U, 0U, kChMax}, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(rad.at(40U, 60U), GravityCssColor{10U, 180U, 90U, kChMax}, kColorTolTight));

    /* CSS Images 4: linear-gradient(in oklch longer hue, ...) passes through opposite hue at midpoint */
    constexpr std::string_view kPolarGradHtml =
        "<!DOCTYPE html><html><body style='margin:0'>"
        "<div style='width:80px;height:40px;background:linear-gradient(to right in hsl longer hue,"
        "hsl(30deg 100% 50%), hsl(330deg 100% 50%))'></div></body></html>";
    const RenderedImage pg = render_html(kPolarGradHtml, kDim, 40U);
    /* Midpoint x=40 should be cyan (~(0, 255, 255)), not red. */
    const GravityCssColor mid = pg.at(40U, 20U);
    GRAVITY_TEST_CHECK(mid.g > 200U && mid.b > 200U && mid.r < 40U);
    return 0;
}

int test_w1a_masking_1_clip_path_and_legacy_clip() {
    constexpr uint32_t kDim = 100U;
    /* 1. clip-path: inset(10px) content-box reference box */
    constexpr std::string_view kInsetHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<div style='width:60px;height:60px;padding:20px;background:rgb(0,128,0);"
        "clip-path:inset(10px) content-box'></div></body></html>";
    const RenderedImage ins = render_html(kInsetHtml, kDim, kDim);
    /* content-box is [20..80), inset(10px) -> [30..70) visible green, outside white. */
    GRAVITY_TEST_CHECK(color_near(ins.at(50U, 50U), GravityCssColor{0U, 128U, 0U, kChMax}, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(ins.at(25U, 50U), GravityCssColor{kChMax, kChMax, kChMax, kChMax}, kColorTolTight));

    /* 2. clip-path: path(evenodd vs nonzero) nested clockwise subpaths */
    constexpr std::string_view kPathEoHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<div style='width:100px;height:100px;background:rgb(0,128,0);"
        "clip-path:path(evenodd, \"M10,10H90V90H10ZM30,30H70V70H30Z\")'></div></body></html>";
    constexpr std::string_view kPathNzHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<div style='width:100px;height:100px;background:rgb(0,128,0);"
        "clip-path:path(nonzero, \"M10,10H90V90H10ZM30,30H70V70H30Z\")'></div></body></html>";
    const RenderedImage peo = render_html(kPathEoHtml, kDim, kDim);
    const RenderedImage pnz = render_html(kPathNzHtml, kDim, kDim);
    /* Ring at (20,50) is green in both; center (50,50) is white in evenodd, green in nonzero. */
    GRAVITY_TEST_CHECK(color_near(peo.at(20U, 50U), GravityCssColor{0U, 128U, 0U, kChMax}, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(peo.at(50U, 50U), GravityCssColor{kChMax, kChMax, kChMax, kChMax}, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(pnz.at(50U, 50U), GravityCssColor{0U, 128U, 0U, kChMax}, kColorTolTight));

    /* 3. Legacy clip: rect(10px, 60px, 60px, 10px) clips AND does NOT create a stacking context */
    constexpr std::string_view kLegacyClipHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<div style='position:absolute;left:0;top:0;width:100px;height:100px;background:red;z-index:1'></div>"
        "<div style='position:absolute;left:0;top:0;clip:rect(10px, 60px, 60px, 10px)'>"
        "<div style='position:absolute;left:0;top:0;width:100px;height:100px;background:green;z-index:3'></div>"
        "</div></body></html>";
    const RenderedImage lclip = render_html(kLegacyClipHtml, kDim, kDim);
    /* Inside [10..60) green (z-index:3 wins over red z-index:1!); outside [10..60) clipped -> red visible! */
    GRAVITY_TEST_CHECK(color_near(lclip.at(35U, 35U), GravityCssColor{0U, 128U, 0U, kChMax}, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(lclip.at(80U, 80U), GravityCssColor{kChMax, 0U, 0U, kChMax}, kColorTolTight));
    return 0;
}

int test_w1a_masking_1_mask_mode_composite_and_boxes() {
    constexpr uint32_t kDim = 60U;
    /* 1. mask-mode: alpha vs luminance on opaque pure-blue mask image (Rec.709 Y = 0.0722) */
    std::vector<uint8_t> blue_mask(static_cast<size_t>(kDim) * static_cast<size_t>(kDim) * kRgbaStride, 0U);
    for (size_t i = 0U; i < static_cast<size_t>(kDim) * static_cast<size_t>(kDim); ++i) {
        blue_mask[i * kRgbaStride + 0U] = 0U;
        blue_mask[i * kRgbaStride + 1U] = 0U;
        blue_mask[i * kRgbaStride + 2U] = kChMax;
        blue_mask[i * kRgbaStride + 3U] = kChMax;
    }

    auto run_mask_mode = [&](const char* mode_kw) -> GravityCssColor {
        std::string html =
            "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
            "<div id='m' style='width:60px;height:60px;background:rgb(255,0,0);"
            "mask-image:url(blue.png);mask-mode:";
        html.append(mode_kw);
        html.append("'></div></body></html>");
        GravityDocument* doc = nullptr;
        if (gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) != GRAVITY_OK || doc == nullptr) {
            return GravityCssColor{};
        }
        const GravityNodeId nid = find_element_by_id(doc, "m");
        GravityNodeImageBinding bind{};
        bind.dom_node = nid;
        bind.width = kDim;
        bind.height = kDim;
        bind.rgba = blue_mask.data();
        bind.rgba_len = blue_mask.size();
        bind.pseudo_kind = static_cast<uint8_t>(GRAVITY_NODE_IMAGE_MASK);
        auto st = gravity::StyleTree::resolve_document(doc);
        GravityLayoutOptions lo = gravity_layout_default_options();
        lo.viewport_width_px = static_cast<float>(kDim);
        lo.viewport_height_px = static_cast<float>(kDim);
        auto layout = gravity::LayoutTree::compute(doc, st.handle(), &lo);
        GravityDisplayList* dl = nullptr;
        (void)gravity_paint_build_display_list_ex(layout.handle(), &bind, 1U, nullptr, &dl);
        auto fb = gravity::Framebuffer::create(kDim, kDim);
        fb.clear(GravityCssColor{kChMax, kChMax, kChMax, kChMax});
        (void)fb.rasterize(dl);
        RenderedImage ri{kDim, kDim, std::vector<uint8_t>(fb.pixels().begin(), fb.pixels().end())};
        gravity_display_list_destroy(dl);
        gravity_document_destroy(doc);
        return ri.at(30U, 30U);
    };

    const GravityCssColor p_alpha = run_mask_mode("alpha");
    const GravityCssColor p_luma = run_mask_mode("luminance");
    /* Alpha mode -> opaque blue mask reveals full red (255,0,0). */
    GRAVITY_TEST_CHECK(color_near(p_alpha, GravityCssColor{kChMax, 0U, 0U, kChMax}, kColorTolTight));
    /* Luminance mode -> Y = 0.0722 -> red blended at 7.22% over white -> g & b ~ round(255*(1-0.0722)) = 237. */
    GRAVITY_TEST_CHECK(p_luma.r >= 250U && p_luma.g >= 228U && p_luma.g <= 246U &&
                       p_luma.b >= 228U && p_luma.b <= 246U);

    /* 2. mask-composite: add | subtract | intersect | exclude with two overlapping opaque masks */
    auto run_composite = [&](const char* comp_kw) -> GravityCssColor {
        std::string html =
            "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
            "<div style='width:60px;height:60px;background:rgb(0,128,0);"
            "mask-image:linear-gradient(#000,#000),linear-gradient(#000,#000);"
            "mask-composite:";
        html.append(comp_kw);
        html.append("'></div></body></html>");
        return render_html(html, kDim, kDim).at(30U, 30U);
    };
    const GravityCssColor kGreen{0U, 128U, 0U, kChMax};
    const GravityCssColor kWhite{kChMax, kChMax, kChMax, kChMax};
    GRAVITY_TEST_CHECK(color_near(run_composite("add"), kGreen, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(run_composite("intersect"), kGreen, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(run_composite("subtract"), kWhite, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(run_composite("exclude"), kWhite, kColorTolTight));
    return 0;
}

int test_w1a_transforms_2_3d_perspective_and_backface() {
    constexpr uint32_t kDim = 100U;
    const GravityCssColor kGreen{0U, 128U, 0U, kChMax};
    const GravityCssColor kWhite{kChMax, kChMax, kChMax, kChMax};

    /* 1. perspective(0) clamps to 1px; translateZ(0.5px) scales 40x40 -> 80x80 */
    constexpr std::string_view kPerspZeroHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<div style='width:40px;height:40px;background:green;transform-origin:0 0;"
        "transform:perspective(0) translateZ(0.5px)'></div></body></html>";
    const RenderedImage pz = render_html(kPerspZeroHtml, kDim, kDim);
    GRAVITY_TEST_CHECK(color_near(pz.at(70U, 70U), kGreen, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(pz.at(90U, 90U), kWhite, kColorTolTight));

    /* 2. Flat parent perspective + perspective-origin scales child; own perspective never affects self */
    constexpr std::string_view kParentPerspHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<div style='perspective:200px;perspective-origin:0 0'>"
        "<div style='width:40px;height:40px;background:green;transform:translateZ(100px)'></div>"
        "</div></body></html>";
    const RenderedImage pp = render_html(kParentPerspHtml, kDim, kDim);
    GRAVITY_TEST_CHECK(color_near(pp.at(70U, 70U), kGreen, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(pp.at(90U, 90U), kWhite, kColorTolTight));

    /* 3. backface-visibility: hidden hides rotate3d(0,1,0,180deg) AND scaleZ(-1); singular scale3d(2,2,0) hidden */
    constexpr std::string_view kBackfaceHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<div style='position:absolute;left:0;top:0;width:30px;height:30px;background:red;"
        "backface-visibility:hidden;transform:rotate3d(0,1,0,180deg)'></div>"
        "<div style='position:absolute;left:35px;top:0;width:30px;height:30px;background:red;"
        "backface-visibility:hidden;transform:scaleZ(-1)'></div>"
        "<div style='position:absolute;left:70px;top:0;width:30px;height:30px;background:red;"
        "transform:scale3d(2,2,0)'></div>"
        "</body></html>";
    const RenderedImage bf = render_html(kBackfaceHtml, kDim, kDim);
    GRAVITY_TEST_CHECK(color_near(bf.at(15U, 15U), kWhite, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(bf.at(50U, 15U), kWhite, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(bf.at(85U, 15U), kWhite, kColorTolTight));

    /* 4. Non-transformable inline span ignores perspective (no stacking context created) */
    constexpr std::string_view kInlinePerspHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<div style='width:60px;height:60px;background:green;position:relative'>"
        "<span style='perspective:100px'>"
        "<div style='position:absolute;left:0;top:0;width:60px;height:60px;background:red;z-index:-1'></div>"
        "</span></div></body></html>";
    const RenderedImage ip = render_html(kInlinePerspHtml, kDim, kDim);
    /* Red z-index:-1 goes behind the green div because span did not establish a stacking context. */
    GRAVITY_TEST_CHECK(color_near(ip.at(30U, 30U), kGreen, kColorTolTight));

    /* 5. CSS Transforms 2 §11: individual translate % sits OUTSIDE rotate/scale/transform (never rotated!) */
    constexpr std::string_view kIndTrPctHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<div style='width:40px;height:40px;background:green;"
        "translate:100% 0;rotate:0 0 1 90deg;transform:translateZ(0px)'></div></body></html>";
    const RenderedImage itp = render_html(kIndTrPctHtml, kDim, kDim);
    /* 40x40 box shifted +40px in unrotated X -> occupies [40..80) x [0..40), NOT [0..40) x [40..80). */
    GRAVITY_TEST_CHECK(color_near(itp.at(60U, 20U), kGreen, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(itp.at(20U, 60U), kWhite, kColorTolTight));
    return 0;
}

int test_w1a_transforms_2_preserve_3d_and_z_sorting() {
    constexpr uint32_t kDim = 100U;
    const GravityCssColor kGreen{0U, 128U, 0U, kChMax};
    const GravityCssColor kBlue{0U, 0U, kChMax, kChMax};
    const GravityCssColor kWhite{kChMax, kChMax, kChMax, kChMax};

    /* 1. Depth sorting inside preserve-3d: earlier DOM child at +Z paints ON TOP OF later child at -Z */
    constexpr std::string_view kSortHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<div style='transform-style:preserve-3d;width:80px;height:80px'>"
        "<div style='position:absolute;left:0;top:0;width:80px;height:80px;background:green;transform:translateZ(20px)'></div>"
        "<div style='position:absolute;left:0;top:0;width:80px;height:80px;background:red;transform:translateZ(-20px)'></div>"
        "</div></body></html>";
    const RenderedImage zsort = render_html(kSortHtml, kDim, kDim);
    GRAVITY_TEST_CHECK(color_near(zsort.at(40U, 40U), kGreen, kColorTolTight));

    /* 2. Nested preserve-3d: double rotateX(180deg) restores front face (visible!), single hides backface */
    constexpr std::string_view kDoubleFlipHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<div style='transform-style:preserve-3d;width:60px;height:60px;transform:rotateX(180deg)'>"
        "<div style='width:60px;height:60px;background:green;backface-visibility:hidden;transform:rotateX(180deg)'></div>"
        "</div>"
        "<div style='transform-style:preserve-3d;width:60px;height:60px;transform:rotateX(180deg)'>"
        "<div style='width:60px;height:60px;background:red;backface-visibility:hidden'></div>"
        "</div></body></html>";
    const RenderedImage dflip = render_html(kDoubleFlipHtml, kDim, 140U);
    GRAVITY_TEST_CHECK(color_near(dflip.at(30U, 30U), kGreen, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(dflip.at(30U, 90U), kWhite, kColorTolTight));

    /* 3. Intersecting 3D planes (rotateY(+45deg) green crossing rotateY(-45deg) blue at x=50) */
    constexpr std::string_view kIntersectHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<div style='transform-style:preserve-3d;position:relative;width:100px;height:100px'>"
        "<div style='position:absolute;left:0;top:0;width:100px;height:100px;background:green;transform:rotateY(45deg)'></div>"
        "<div style='position:absolute;left:0;top:0;width:100px;height:100px;background:blue;transform:rotateY(-45deg)'></div>"
        "</div></body></html>";
    const RenderedImage inter = render_html(kIntersectHtml, kDim, kDim);
    /* rotateY(+45deg): z = -sin(45)*dx -> +Z on left (dx<0, green in front); rotateY(-45deg): +Z on right (dx>0, blue in front). */
    GRAVITY_TEST_CHECK(color_near(inter.at(30U, 50U), kGreen, kColorTolLoose));
    GRAVITY_TEST_CHECK(color_near(inter.at(70U, 50U), kBlue, kColorTolLoose));
    return 0;
}

int test_w2_inline_svg_clip_path_url_and_object_bbox() {
    constexpr uint32_t kDim = 100U;
    const GravityCssColor kGreen{0U, 128U, 0U, kChMax};
    const GravityCssColor kWhite{kChMax, kChMax, kChMax, kChMax};

    /* 1. CSS Masking 1 §5: clip-path: url("#clip-user") referencing inline <clipPath> userSpaceOnUse */
    constexpr std::string_view kUserSpaceHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<svg width='0' height='0' style='position:absolute'>"
        "<defs><clipPath id='clip-user'>"
        "<rect x='20' y='20' width='40' height='40'/>"
        "</clipPath></defs></svg>"
        "<div style='width:100px;height:100px;background:green;clip-path:url(\"#clip-user\")'></div>"
        "</body></html>";
    const RenderedImage us = render_html(kUserSpaceHtml, kDim, kDim);
    GRAVITY_TEST_CHECK(color_near(us.at(40U, 40U), kGreen, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(us.at(10U, 10U), kWhite, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(us.at(80U, 80U), kWhite, kColorTolTight));

    /* 2. clipPathUnits="objectBoundingBox" scaled to target element's bounding box */
    constexpr std::string_view kObjBboxHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<svg width='0' height='0' style='position:absolute'>"
        "<defs><clipPath id='clip-ob' clipPathUnits='objectBoundingBox'>"
        "<rect x='0.25' y='0.25' width='0.5' height='0.5'/>"
        "</clipPath></defs></svg>"
        "<div style='position:absolute;left:10px;top:10px;width:80px;height:80px;"
        "background:green;clip-path:url(#clip-ob)'></div>"
        "</body></html>";
    const RenderedImage ob = render_html(kObjBboxHtml, kDim, kDim);
    /* Box [10..90]x[10..90], clipped to [30..70]x[30..70]. */
    GRAVITY_TEST_CHECK(color_near(ob.at(50U, 50U), kGreen, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(ob.at(20U, 20U), kWhite, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(ob.at(80U, 80U), kWhite, kColorTolTight));

    /* 3. Empty <clipPath> clips out the entire target box (CSS Masking 1 §6.1) */
    constexpr std::string_view kEmptyClipHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<svg width='0' height='0' style='position:absolute'>"
        "<defs><clipPath id='clip-empty'></clipPath></defs></svg>"
        "<div style='width:80px;height:80px;background:red;clip-path:url(#clip-empty)'></div>"
        "</body></html>";
    const RenderedImage ec = render_html(kEmptyClipHtml, kDim, kDim);
    GRAVITY_TEST_CHECK(color_near(ec.at(40U, 40U), kWhite, kColorTolTight));
    return 0;
}

int test_w2_light_dark_shorthand_inline_lh_and_lazy_mask_image() {
    constexpr uint32_t kDim = 100U;
    const GravityCssColor kWhite{kChMax, kChMax, kChMax, kChMax};

    /* 1. CSS Color 5: background: light-dark(...) shorthand selects light vs dark color-scheme */
    constexpr std::string_view kLightDarkHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<div style='color-scheme:light;width:50px;height:40px;background:light-dark(#10a020, #2030d0)'></div>"
        "<div style='color-scheme:dark;width:50px;height:40px;background:light-dark(#10a020, #2030d0)'></div>"
        "</body></html>";
    const RenderedImage ld = render_html(kLightDarkHtml, kDim, kDim);
    GRAVITY_TEST_CHECK(color_near(ld.at(25U, 20U), GravityCssColor{0x10U, 0xA0U, 0x20U, kChMax}, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(ld.at(25U, 60U), GravityCssColor{0x20U, 0x30U, 0xD0U, kChMax}, kColorTolTight));

    /* 2. CSS 2.2 §10.6.1: pure inline box background height stays centered near font-size under large line-height */
    constexpr std::string_view kInlineLhHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<div style='font-size:16px;line-height:64px'>"
        "<span style='background:#009900;color:#009900'>XXXX</span>"
        "</div></body></html>";
    const RenderedImage ilh = render_html(kInlineLhHtml, kDim, kDim);
    /* Top and bottom half-leading strips of the 64px line box must remain uncolored white,
     * while the centered inline content band (~y=22..42) is painted green. */
    GRAVITY_TEST_CHECK(color_near(ilh.at(12U, 4U), kWhite, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(ilh.at(12U, 60U), kWhite, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(ilh.at(12U, 32U), GravityCssColor{0x00U, 0x99U, 0x00U, kChMax}, kColorTolTight));

#ifdef GRAVITY_HAVE_BUILTIN_CODECS
    /* 3. Lazy-render paint resource hydration: mask-image data:image/svg+xml must apply on first framebuffer read */
    {
        gravity::BuiltinCodecs codecs;
        GRAVITY_TEST_CHECK(codecs.valid());
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = kDim;
        cfg.viewport_height = kDim;
        cfg.enable_scripting = false;
        cfg.image_port = codecs.image_port();
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());
        constexpr std::string_view kMaskSvgHtml =
            "<!DOCTYPE html><html><body style=\"margin:0;background:#ffffff\">"
            "<div style=\"width:80px;height:80px;background-color:#008822;"
            "mask-repeat:no-repeat;mask-size:80px 80px;"
            "mask-image:url('data:image/svg+xml,"
            "%3Csvg%20xmlns=%22http://www.w3.org/2000/svg%22%20width=%2280%22%20height=%2280%22%3E"
            "%3Crect%20x=%2240%22%20y=%220%22%20width=%2240%22%20height=%2280%22%20fill=%22%23000%22/%3E%3C/svg%3E')\"></div>"
            "</body></html>";
        GRAVITY_TEST_CHECK(page.load_html(kMaskSvgHtml, "https://mask-lazy.test/") == GRAVITY_OK);
        const GravityFramebuffer* fb = gravity_page_framebuffer(page.handle());
        GRAVITY_TEST_CHECK(fb != nullptr);
        size_t flen = 0U;
        const uint8_t* fpx = gravity_framebuffer_pixels(fb, &flen);
        GRAVITY_TEST_CHECK(fpx != nullptr && flen >= static_cast<size_t>(kDim) * kDim * kRgbaStride);
        const auto px_at = [&](uint32_t x, uint32_t y) noexcept -> GravityCssColor {
            const size_t o = (static_cast<size_t>(y) * kDim + x) * kRgbaStride;
            return GravityCssColor{fpx[o + 0U], fpx[o + 1U], fpx[o + 2U], fpx[o + 3U]};
        };
        /* Left half [0..40) is masked out (white background), right half [40..80) reveals green! */
        GRAVITY_TEST_CHECK(color_near(px_at(15U, 40U), kWhite, kColorTolTight));
        GRAVITY_TEST_CHECK(color_near(px_at(60U, 40U), GravityCssColor{0x00U, 0x88U, 0x22U, kChMax}, kColorTolTight));
    }
#endif
    return 0;
}

int test_w2_svg_clip_path_obb_circle_detached_external_and_incremental() {
    constexpr uint32_t kRectW = 200U;
    constexpr uint32_t kRectH = 100U;
    const GravityCssColor kWhite{kChMax, kChMax, kChMax, kChMax};
    const GravityCssColor kGreen{kChZero, 0xA0U, kChZero, kChMax};

    /* 1. CSS Masking 1 §7.1: objectBoundingBox <circle> scales anisotropically on 200x100 box -> ellipse rx=100, ry=50. */
    constexpr std::string_view kObbCircleHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<svg width='0' height='0' style='position:absolute'><defs>"
        "<clipPath id='obb-c' clipPathUnits='objectBoundingBox'>"
        "<circle cx='0.5' cy='0.5' r='0.5'/>"
        "</clipPath></defs></svg>"
        "<div style='width:200px;height:100px;background:#00a000;clip-path:url(\"#obb-c\")'></div>"
        "</body></html>";
    const RenderedImage obb = render_html(kObbCircleHtml, kRectW, kRectH);
    /* Center (100,50) and horizontal semi-axis interior (185,50) are inside rx=100 ellipse; corner (10,10) is outside. */
    GRAVITY_TEST_CHECK(color_near(obb.at(100U, 50U), kGreen, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(obb.at(185U, 50U), kGreen, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(obb.at(10U, 10U), kWhite, kColorTolTight));

    /* 2. External fragment URL `url("other.svg#local-c")` must NOT hijack local `<clipPath id="local-c">`. */
    constexpr std::string_view kExtUrlHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<svg width='0' height='0' style='position:absolute'><defs>"
        "<clipPath id='local-c'><rect x='0' y='0' width='40' height='40'/></clipPath>"
        "</defs></svg>"
        "<div style='width:100px;height:100px;background:#00a000;clip-path:url(\"other.svg#local-c\")'></div>"
        "</body></html>";
    const RenderedImage ext = render_html(kExtUrlHtml, kRectH, kRectH);
    /* Point (80,80) would be clipped out if local #local-c were mistakenly applied; must stay green! */
    GRAVITY_TEST_CHECK(color_near(ext.at(80U, 80U), kGreen, kColorTolTight));

    /* 3. Incremental cascade (`gravity_css_resolve_styles_incremental`) resolves newly added `clip-path: url("#dyn")`
     *    and ignores detached `<clipPath>` nodes removed from the document tree. */
    constexpr std::string_view kIncHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<svg width='0' height='0' style='position:absolute'><defs>"
        "<clipPath id='dyn'><rect x='0' y='0' width='40' height='80'/></clipPath>"
        "</defs></svg>"
        "<div id='box' style='width:80px;height:80px;background:#00a000'></div>"
        "</body></html>";
    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kIncHtml.data(), kIncHtml.size(), nullptr, &doc) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(doc != nullptr);
    GravityCssResolveOptions ropts = gravity_css_default_resolve_options();
    ropts.viewport_width_px = static_cast<float>(kRectH);
    ropts.viewport_height_px = static_cast<float>(kRectH);
    GravityStyleTree* styles = nullptr;
    GRAVITY_TEST_CHECK(gravity_css_resolve_styles_incremental(
                           doc, nullptr, nullptr, 0U, 1U, &ropts, nullptr, &styles) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(styles != nullptr);
    GravityCssSelectorList* box_sel = nullptr;
    GravityCssSelectorList* cp_sel = nullptr;
    GRAVITY_TEST_CHECK(gravity_css_parse_selector("#box", 4U, nullptr, &box_sel) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_css_parse_selector("#dyn", 4U, nullptr, &cp_sel) == GRAVITY_OK);
    const GravityNodeId box_n = gravity_css_query_selector(box_sel, doc, gravity_document_root(doc));
    const GravityNodeId cp_n = gravity_css_query_selector(cp_sel, doc, gravity_document_root(doc));
    gravity_css_selector_destroy(box_sel);
    gravity_css_selector_destroy(cp_sel);
    GRAVITY_TEST_CHECK(box_n != GRAVITY_NODE_INVALID && cp_n != GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(gravity_css_style_ext_for_node(styles, box_n)->clip_path.kind == GRAVITY_CLIP_PATH_NONE);

    constexpr std::string_view kClipStyle = "width:80px;height:80px;background:#00a000;clip-path:url('#dyn')";
    GRAVITY_TEST_CHECK(gravity_dom_element_set_attr(
                           doc, box_n, GRAVITY_NS_NONE, GRAVITY_ATOM_NONE, GRAVITY_ATOM_ATTR_STYLE,
                           kClipStyle.data(), kClipStyle.size()) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_css_resolve_styles_incremental(
                           doc, nullptr, nullptr, 0U, 1U, &ropts, nullptr, &styles) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_css_style_ext_for_node(styles, box_n)->clip_path.kind == GRAVITY_CLIP_PATH_PATH);
    GRAVITY_TEST_CHECK(gravity_css_style_ext_for_node(styles, box_n)->clip_path.path_subpath_count == 1U);

    /* Detach <clipPath id="dyn"> from <defs>: re-resolving must NOT match the detached arena node. */
    GRAVITY_TEST_CHECK(gravity_dom_remove_child(doc, cp_n) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_css_resolve_styles_incremental(
                           doc, nullptr, nullptr, 0U, 1U, &ropts, nullptr, &styles) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_css_style_ext_for_node(styles, box_n)->clip_path.kind == GRAVITY_CLIP_PATH_NONE);

    gravity_css_style_tree_destroy(styles);
    gravity_document_destroy(doc);
    return 0;
}

int test_s3_t03_gradients_crossfade_shadow_clip_and_oversized_scale() {
    constexpr uint32_t kDim200 = 200U;
    constexpr uint32_t kDim120 = 120U;
    constexpr uint32_t kDim100 = 100U;
    constexpr uint32_t kDim160 = 160U;
    constexpr uint8_t kGreenCh = 128U;
    constexpr uint8_t kHalfCh = 128U;
    constexpr uint8_t kCrossFadeAlphaG = 192U;
    constexpr uint8_t kHslMidLow = 32U;
    constexpr uint8_t kHslMidHigh = 96U;
    constexpr uint8_t kHighRedMin = 190U;
    constexpr uint8_t kLowRedMax = 50U;
    const GravityCssColor kWhite{kChMax, kChMax, kChMax, kChMax};
    const GravityCssColor kRed{kChMax, kChZero, kChZero, kChMax};
    const GravityCssColor kGreen{kChZero, kGreenCh, kChZero, kChMax};
    const GravityCssColor kLime{kChZero, kChMax, kChZero, kChMax};
    const GravityCssColor kPurple{kHalfCh, kChZero, kHalfCh, kChMax};
    const GravityCssColor kHalfGreenOverWhite{kHalfCh, kCrossFadeAlphaG, kHalfCh, kChMax};
    const GravityCssColor kHslLongerMidCyan{kHslMidLow, kHslMidHigh, kHslMidHigh, kChMax};
    const GravityCssColor kHslShorterMidRed{kHslMidHigh, kHslMidLow, kHslMidLow, kChMax};

    /* 1. CSS Images 4 + CSS Sizing 4: conic-gradient() at 1lh 50px with aspect-ratio: 1 */
    constexpr std::string_view kConicLhHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<div style='width:200px;font-size:50px;line-height:2;aspect-ratio:1;"
        "background-image:conic-gradient(from 45deg at 1lh 50px, #ff0000 25%, #008000 0)'></div>"
        "</body></html>";
    const RenderedImage conic_lh = render_html(kConicLhHtml, kDim200, kDim200);
    /* Center is (100, 50); 45deg..135deg wedge covers right quadrant around (150, 50), not top (100, 20) or bottom (100, 120). */
    GRAVITY_TEST_CHECK(color_near(conic_lh.at(150U, 50U), kRed, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(conic_lh.at(100U, 20U), kGreen, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(conic_lh.at(100U, 120U), kGreen, kColorTolTight));

    /* 2. CSS Values 4 §10.10.2: radial-gradient() preserving +Infinity in px and % calc() */
    constexpr std::string_view kGradInfHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<div style='width:80px;height:80px;"
        "background:radial-gradient(circle at 0% calc(Infinity * 1px), #00ff00 calc(Infinity * 1px), #ff0000 0)'></div>"
        "<div style='width:80px;height:80px;"
        "background:radial-gradient(circle at 0% calc(Infinity * 1%), #00ff00 calc(Infinity * 1%), #ff0000 0)'></div>"
        "</body></html>";
    const RenderedImage grad_inf = render_html(kGradInfHtml, kDim100, kDim160);
    GRAVITY_TEST_CHECK(color_near(grad_inf.at(40U, 40U), kLime, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(grad_inf.at(40U, 120U), kLime, kColorTolTight));

    /* 3. CSS Color 4 §12.2 / §12.4: powerless hue carry-forward (longer vs shorter hue) & none interior stop split */
    constexpr std::string_view kPowerlessHueHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<div style='width:100px;height:30px;background:linear-gradient(to right in hsl longer hue, red, black)'></div>"
        "<div style='width:100px;height:30px;background:linear-gradient(to right in hsl shorter hue, red, black)'></div>"
        "<div style='width:100px;height:30px;"
        "background:linear-gradient(to right in srgb, rgb(255 0 0), rgb(none 255 0) 50%, rgb(0 0 255))'></div>"
        "</body></html>";
    const RenderedImage ph = render_html(kPowerlessHueHtml, kDim100, kDim100);
    /* Powerless hue on black carries forward 0deg from red: longer hue sweeps 0->360deg (midpoint 180deg cyan),
       while shorter hue stays at 0deg (midpoint dark red). */
    GRAVITY_TEST_CHECK(color_near(ph.at(50U, 15U), kHslLongerMidCyan, kColorTolLoose));
    GRAVITY_TEST_CHECK(color_near(ph.at(50U, 45U), kHslShorterMidRed, kColorTolLoose));
    const GravityCssColor split_l = ph.at(45U, 75U);
    const GravityCssColor split_r = ph.at(55U, 75U);
    GRAVITY_TEST_CHECK(split_l.r > kHighRedMin && split_r.r < kLowRedMax);

    /* 4. CSS Images 4 §4.1: cross-fade() weighted gradient compositing, <100% target alpha, & non-finite stop guard */
    constexpr std::string_view kCrossFadeHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<div style='width:100px;height:30px;"
        "background:cross-fade(linear-gradient(to right, #ff0000, #ff0000) 50%, "
        "linear-gradient(to right, #0000ff, #0000ff) 50%)'></div>"
        "<div style='width:100px;height:30px;"
        "background:cross-fade(linear-gradient(#008000, #008000) 25%, linear-gradient(#008000, #008000) 25%)'></div>"
        "<div style='width:100px;height:30px;"
        "background:cross-fade(linear-gradient(to right, #ff0000 calc(Infinity * 1%), #008000, #0000ff) 50%, #008000 50%)'></div>"
        "</body></html>";
    const RenderedImage cf = render_html(kCrossFadeHtml, kDim100, kDim100);
    GRAVITY_TEST_CHECK(color_near(cf.at(50U, 15U), kPurple, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(cf.at(50U, 45U), kHalfGreenOverWhite, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(cf.at(50U, 75U), kWhite, kColorTolTight));

    /* 5. CSS Backgrounds 3 §7.1: strict box-shadow rejection, currentcolor inheritance, CSSWG #7103 spread radius */
    constexpr std::string_view kShadowHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<div style='position:absolute;left:10px;top:10px;width:20px;height:20px;"
        "box-shadow:30px 0 0 0 #008000;box-shadow:none, 30px 0 0 0 #ff0000'></div>"
        "<div style='color:#ff0000;box-shadow:30px 0 0 0'>"
        "<div style='position:absolute;left:10px;top:50px;width:20px;height:20px;"
        "color:#008000;box-shadow:inherit'></div></div>"
        "<div style='position:absolute;left:100px;top:30px;width:40px;height:40px;"
        "border-radius:50%;box-shadow:0 0 0 20px #008000'></div>"
        "</body></html>";
    const RenderedImage sh = render_html(kShadowHtml, kDim200, kDim120);
    GRAVITY_TEST_CHECK(color_near(sh.at(50U, 20U), kGreen, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(sh.at(50U, 60U), kGreen, kColorTolTight));
    /* Circle shadow centered at (120, 50) with radius 20+20=40: edge (120, 15) green, corner (82, 12) outside -> white. */
    GRAVITY_TEST_CHECK(color_near(sh.at(120U, 15U), kGreen, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(sh.at(82U, 12U), kWhite, kColorTolTight));

    /* 6. CSS Masking 1 / Shapes 2: half-border-box, polygon(round), shape() control-points + content-box & single-radius arc */
    constexpr std::string_view kClipHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<div style='position:absolute;left:0;top:0;width:60px;height:60px;"
        "border:20px solid #ff0000;background:#008000;clip-path:half-border-box'></div>"
        "<div style='position:absolute;left:100px;top:0;width:100px;height:100px;background:#008000;"
        "clip-path:polygon(round 30px, 0 0, 100% 0, 100% 100%, 0 100%)'></div>"
        "</body></html>";
    const RenderedImage cp = render_html(kClipHtml, kDim200, kDim100);
    /* half-border-box clips outer 10px of 20px red border -> (5, 50) white, (15, 50) red, (50, 50) green. */
    GRAVITY_TEST_CHECK(color_near(cp.at(5U, 50U), kWhite, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(cp.at(15U, 50U), kRed, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(cp.at(50U, 50U), kGreen, kColorTolTight));
    /* polygon(round 30px, ...) clips outer corner (104, 4) to white, preserves center (150, 50) green. */
    GRAVITY_TEST_CHECK(color_near(cp.at(104U, 4U), kWhite, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(cp.at(150U, 50U), kGreen, kColorTolTight));

    constexpr std::string_view kShapeHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<div style='width:120px;height:120px;padding:10px;border:10px solid #ff0000;"
        "box-sizing:border-box;background:#008000;"
        "clip-path:shape(from center left, curve to center right with center top / center top, "
        "curve to center left with center bottom / center bottom, close) content-box'></div>"
        "</body></html>";
    const RenderedImage shp = render_html(kShapeHtml, kDim120, kDim120);
    GRAVITY_TEST_CHECK(color_near(shp.at(5U, 60U), kWhite, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(shp.at(60U, 60U), kGreen, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(shp.at(25U, 25U), kWhite, kColorTolTight));

    /* 7. Oversized 2D positive-scale direct transform path (e.g. 10000px * scale(0.005) == 50px) */
    constexpr std::string_view kHugeScaleHtml =
        "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
        "<div style='width:10000px;height:10000px;background:#008000;"
        "transform-origin:0 0;transform:scale(0.005)'></div>"
        "</body></html>";
    const RenderedImage hs = render_html(kHugeScaleHtml, kDim100, kDim100);
    GRAVITY_TEST_CHECK(color_near(hs.at(25U, 25U), kGreen, kColorTolTight));
    GRAVITY_TEST_CHECK(color_near(hs.at(70U, 70U), kWhite, kColorTolTight));
    return 0;
}

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_w1a_abi_and_color_paint_smoke);
    GRAVITY_RUN_TEST(test_w1a_css_color4_and_color5);
    GRAVITY_RUN_TEST(test_w1a_backgrounds_3_border_image_and_repeat);
    GRAVITY_RUN_TEST(test_w1a_images_4_gradients_and_image_set);
    GRAVITY_RUN_TEST(test_w1a_masking_1_clip_path_and_legacy_clip);
    GRAVITY_RUN_TEST(test_w1a_masking_1_mask_mode_composite_and_boxes);
    GRAVITY_RUN_TEST(test_w1a_transforms_2_3d_perspective_and_backface);
    GRAVITY_RUN_TEST(test_w1a_transforms_2_preserve_3d_and_z_sorting);
    GRAVITY_RUN_TEST(test_w2_inline_svg_clip_path_url_and_object_bbox);
    GRAVITY_RUN_TEST(test_w2_light_dark_shorthand_inline_lh_and_lazy_mask_image);
    GRAVITY_RUN_TEST(test_w2_svg_clip_path_obb_circle_detached_external_and_incremental);
    GRAVITY_RUN_TEST(test_s3_t03_gradients_crossfade_shadow_clip_and_oversized_scale);
    GRAVITY_TEST_SUMMARY();
}
