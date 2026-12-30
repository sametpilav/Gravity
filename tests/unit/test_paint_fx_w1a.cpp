#include "gravity/gravity.hpp"
#include "test_harness.h"

#include <cstring>

namespace {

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
    GRAVITY_TEST_CHECK(col.r == GRAVITY_CSS_CHANNEL_MAX && col.g == 0U && col.b == 0U &&
                       col.a == GRAVITY_CSS_CHANNEL_MAX);
    return 0;
}

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_w1a_abi_and_color_paint_smoke);
    GRAVITY_TEST_SUMMARY();
}
