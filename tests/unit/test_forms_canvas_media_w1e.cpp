#include "gravity/gravity.hpp"
#ifdef GRAVITY_HAVE_QUICKJS
#include "gravity/adapters/script_quickjs.h"
#endif
#include "test_harness.h"

#include <string_view>

namespace {

int test_w1e_forms_canvas_media_smoke() {
    /* WHATWG HTML §4.12.5 Canvas 2D, §4.8.11 Media & §4.10 Form named constants */
    GRAVITY_TEST_CHECK(GRAVITY_CANVAS2D_DEFAULT_WIDTH == 300);
    GRAVITY_TEST_CHECK(GRAVITY_CANVAS2D_DEFAULT_HEIGHT == 150);
    GRAVITY_TEST_CHECK(GRAVITY_CANVAS2D_MAX_SAVE_DEPTH == 64);
    GRAVITY_TEST_CHECK(GRAVITY_CANVAS2D_DEFAULT_FONT_PX == 10);
    GRAVITY_TEST_CHECK(GRAVITY_CANVAS2D_DEFAULT_MITER_LIMIT == 10);
    GRAVITY_TEST_CHECK(GRAVITY_HTML_MEDIA_HAVE_NOTHING == 0 && GRAVITY_HTML_MEDIA_HAVE_ENOUGH_DATA == 4);
    GRAVITY_TEST_CHECK(GRAVITY_HTML_MEDIA_NETWORK_EMPTY == 0 && GRAVITY_HTML_MEDIA_NETWORK_NO_SOURCE == 3);
    GRAVITY_TEST_CHECK(GRAVITY_HTML_FORM_DEFAULT_INPUT_SIZE == 20);
    GRAVITY_TEST_CHECK(GRAVITY_HTML_FORM_DEFAULT_TEXTAREA_COLS == 20);
    GRAVITY_TEST_CHECK(GRAVITY_HTML_FORM_DEFAULT_TEXTAREA_ROWS == 2);

    /* Smoke-test form & canvas DOM parsing */
    GravityPageConfig cfg = gravity_page_default_config();
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());
    constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><body><form id='f'><input name='q' required></form><canvas id='c'></canvas></body></html>";
    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://w1e.test/") == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_page_query_selector(page.handle(), "#f", 2U) != GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(gravity_page_query_selector(page.handle(), "#c", 2U) != GRAVITY_NODE_INVALID);

#ifdef GRAVITY_HAVE_QUICKJS
    const GravityQuickJsConfig qcfg = gravity_script_quickjs_default_config();
    GRAVITY_TEST_CHECK(qcfg.eval_timeout_ms == GRAVITY_QUICKJS_DEFAULT_EVAL_TIMEOUT_MS);
#endif
    return 0;
}

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_w1e_forms_canvas_media_smoke);
    GRAVITY_TEST_SUMMARY();
}
