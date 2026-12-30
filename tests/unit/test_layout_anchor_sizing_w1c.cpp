#include "gravity/gravity.hpp"
#include "test_harness.h"

#include <string_view>

namespace {

int test_w1c_abi_and_anchor_sizing_smoke() {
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

    /* Smoke-test basic layout page load */
    GravityPageConfig cfg = gravity_page_default_config();
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());
    constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><body><div style='display:flex;width:100px;height:50px'></div></body></html>";
    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://w1c.test/") == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_layout_box_count(gravity_page_layout(page.handle())) > 0U);
    return 0;
}

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_w1c_abi_and_anchor_sizing_smoke);
    GRAVITY_TEST_SUMMARY();
}
