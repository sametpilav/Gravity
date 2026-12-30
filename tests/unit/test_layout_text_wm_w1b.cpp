#include "gravity/gravity.hpp"
#include "test_harness.h"

#include <string_view>

namespace {

int test_w1b_abi_and_text_wm_smoke() {
    /* CSS Text 3 / Multicol 1 / Unicode named constants */
    GRAVITY_TEST_CHECK(GRAVITY_UNICODE_SOFT_HYPHEN == 0x00AD);
    GRAVITY_TEST_CHECK(GRAVITY_UNICODE_IDEOGRAPHIC_SPACE == 0x3000);
    GRAVITY_TEST_CHECK(GRAVITY_CSS_TAB_SIZE_DEFAULT == 8);
    GRAVITY_TEST_CHECK(GRAVITY_CSS_MULTICOL_GAP_DEFAULT_EM == 1);
    GRAVITY_TEST_CHECK(GRAVITY_LAYOUT_MAX_COLUMNS == 64);
    GRAVITY_TEST_CHECK(GRAVITY_CSS_MULTICOL_BALANCE_MAX_ITER > 0);

    /* Zero-initialized ABI slots for Track 1B (text breaking, tab-size, hanging punctuation, clip-margin) */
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

    /* Smoke-test basic layout page load */
    GravityPageConfig cfg = gravity_page_default_config();
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());
    constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><body><p style='writing-mode:horizontal-tb'>Gravity W1B</p></body></html>";
    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://w1b.test/") == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_layout_box_count(gravity_page_layout(page.handle())) > 0U);
    return 0;
}

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_w1b_abi_and_text_wm_smoke);
    GRAVITY_TEST_SUMMARY();
}
