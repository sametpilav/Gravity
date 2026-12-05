#include "gravity/gravity.hpp"
#include "test_harness.h"

#include <array>
#include <cmath>
#include <string>
#include <vector>

namespace {

int test_speculative_html_scanner() {
    const std::string html =
        "<!DOCTYPE html><html><head>"
        "<!-- <script src='commented.js'></script> -->"
        "<link rel='stylesheet' href='/styles/main.css'>"
        "<script defer src='/js/app.js'></script>"
        "<script>var fake = \"<img src='fake.png'>\";</script>"
        "</head><body><img src='/img/hero.png'></body></html>";

    struct HintRec {
        GravityPreloadKind kind;
        std::string url;
        bool defer;
    };
    std::vector<HintRec> hints;
    GravityPreloadSink sink{};
    sink.user_ctx = &hints;
    sink.emit = [](const GravityPreloadHint* h, void* ctx) {
        auto* vec = static_cast<std::vector<HintRec>*>(ctx);
        vec->push_back(HintRec{h->kind, std::string(h->url.data, h->url.length), h->is_defer});
    };

    GRAVITY_TEST_CHECK(gravity_html_speculative_scan(html.data(), html.size(), &sink) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(hints.size() == 3U);
    GRAVITY_TEST_CHECK(hints[0].kind == GRAVITY_PRELOAD_STYLE && hints[0].url == "/styles/main.css");
    GRAVITY_TEST_CHECK(hints[1].kind == GRAVITY_PRELOAD_SCRIPT && hints[1].url == "/js/app.js" &&
                       hints[1].defer);
    GRAVITY_TEST_CHECK(hints[2].kind == GRAVITY_PRELOAD_IMAGE && hints[2].url == "/img/hero.png");
    return 0;
}

int test_unified_page_fetch_css_script_layout_paint() {
    auto mt = gravity::MemoryTransport::create();
    const std::string css = ".box { width: 120px; height: 60px; background: #102030; }";
    const std::array<GravityHttpHeaderView, 1> css_hdrs = {{
        {GravityStrSpan{"Content-Type", 12U}, GravityStrSpan{"text/css", 8U}},
    }};
    GRAVITY_TEST_CHECK(mt.add_route("https://app.test/theme.css", GRAVITY_HTTP_STATUS_OK, css_hdrs,
                                    {reinterpret_cast<const uint8_t*>(css.data()), css.size()}) ==
                       GRAVITY_OK);

    const std::string html =
        "<!DOCTYPE html><html><head>"
        "<link rel='stylesheet' href='/theme.css'>"
        "<script defer>write_injected</script>"
        "</head><body style='margin:0'>"
        "<div class='box'>Hello</div>"
        "</body></html>";
    const std::array<GravityHttpHeaderView, 2> html_hdrs = {{
        {GravityStrSpan{"Content-Type", 12U}, GravityStrSpan{"text/html", 9U}},
        {GravityStrSpan{"Content-Security-Policy", 23U},
         GravityStrSpan{"default-src 'self'", 18U}},
    }};
    GRAVITY_TEST_CHECK(mt.add_route("https://app.test/index.html", GRAVITY_HTTP_STATUS_OK, html_hdrs,
                                    {reinterpret_cast<const uint8_t*>(html.data()), html.size()}) ==
                       GRAVITY_OK);

    struct MockVm {
        const GravityScriptHostCallbacks* host = nullptr;
        bool saw_dom_ready = false;
    };
    std::vector<std::string> events;
    GravityScriptRuntimePort script_port{};
    script_port.port_ctx = &events;
    script_port.create_vm = [](const GravityScriptHostCallbacks* host, void* ctx) -> void* {
        (void)ctx;
        return new MockVm{host, false};
    };
    script_port.destroy_vm = [](void* vm, void* ctx) {
        (void)ctx;
        delete static_cast<MockVm*>(vm);
    };
    script_port.eval_script = [](void* vm, const char* src, size_t len, const char*,
                                 void* ctx) -> GravityStatus {
        auto* m = static_cast<MockVm*>(vm);
        auto* ev = static_cast<std::vector<std::string>*>(ctx);
        ev->emplace_back(src, len);
        const std::string injected = "<span id='dyn' style='display:block;width:50px;height:10px;background:#00ff00'></span>";
        if (m->host != nullptr && m->host->document_write != nullptr) {
            return m->host->document_write(injected.data(), injected.size(), m->host->host_ctx);
        }
        return GRAVITY_OK;
    };
    script_port.dispatch_event = [](void*, const char* name, GravityNodeId,
                                    void* ctx) -> GravityStatus {
        static_cast<std::vector<std::string>*>(ctx)->emplace_back(name);
        return GRAVITY_OK;
    };

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = 300U;
    cfg.viewport_height = 200U;
    cfg.transport = mt.port();
    cfg.script_port = script_port;

    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());
    GRAVITY_TEST_CHECK(page.navigate("https://app.test/index.html") == GRAVITY_OK);

    /* Deferred script executed before DOMContentLoaded, injected #dyn via document.write */
    GRAVITY_TEST_CHECK(events.size() == 2U);
    GRAVITY_TEST_CHECK(events[0] == "write_injected");
    GRAVITY_TEST_CHECK(events[1] == "DOMContentLoaded");

    const GravityNodeId box_node = page.query_selector(".box");
    const GravityNodeId dyn_node = page.query_selector("#dyn");
    GRAVITY_TEST_CHECK(box_node != GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(dyn_node != GRAVITY_NODE_INVALID);

    /* Stylesheet /theme.css resolved and applied to .box -> color (0x10, 0x20, 0x30) at (10,10) */
    const GravityLayoutTree* ltree = page.layout();
    GravityLayoutBoxView bv{};
    GRAVITY_TEST_CHECK(gravity_layout_get_box(ltree, gravity_layout_box_for_node(ltree, box_node), &bv));
    GRAVITY_TEST_CHECK(std::fabs(bv.border_box.width - 120.0F) < 0.2F);
    GRAVITY_TEST_CHECK(page.hit_test(10.0F, 10.0F) == box_node);

    size_t px_bytes = 0U;
    const uint8_t* fb_px = gravity_framebuffer_pixels(page.framebuffer(), &px_bytes);
    GRAVITY_TEST_CHECK(fb_px != nullptr && px_bytes == 300U * 200U * 4U);
    /* .box (120x60) clear area (100, 50) shows fetched stylesheet background #102030 */
    const size_t p_box = (50U * 300U + 100U) * 4U;
    GRAVITY_TEST_CHECK(fb_px[p_box + 0U] == 0x10U && fb_px[p_box + 1U] == 0x20U &&
                       fb_px[p_box + 2U] == 0x30U);
    /* document.write() injected #dyn at y=60..70 shows green #00ff00 */
    const size_t p_dyn = (65U * 300U + 25U) * 4U;
    GRAVITY_TEST_CHECK(fb_px[p_dyn + 0U] == 0x00U && fb_px[p_dyn + 1U] == 0xFFU &&
                       fb_px[p_dyn + 2U] == 0x00U);

    GRAVITY_TEST_CHECK(page.resize(400U, 250U) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_framebuffer_width(page.framebuffer()) == 400U);
    return 0;
}

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_speculative_html_scanner);
    GRAVITY_RUN_TEST(test_unified_page_fetch_css_script_layout_paint);
    GRAVITY_TEST_SUMMARY();
}
