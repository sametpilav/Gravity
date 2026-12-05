#include "gravity/gravity.hpp"
#include "test_harness.h"

#include <array>
#include <cstring>
#include <string>
#include <string_view>

namespace {

int test_quickjs_live_dom_write_events_and_fetch() {
    auto mt = gravity::MemoryTransport::create();
    GRAVITY_TEST_CHECK(mt.valid());

    constexpr std::string_view kApiJson = R"({"color":"#00ff00","label":"fetched-ok"})";
    const std::array<GravityHttpHeaderView, 1> json_hdrs = {{
        {GravityStrSpan{"Content-Type", 12U}, GravityStrSpan{"application/json", 16U}},
    }};
    GRAVITY_TEST_CHECK(mt.add_route(
                           "https://js.local/api/badge.json", GRAVITY_HTTP_STATUS_OK, json_hdrs,
                           {reinterpret_cast<const uint8_t*>(kApiJson.data()), kApiJson.size()}) ==
                       GRAVITY_OK);

    gravity::QuickJsRuntime qjs;
    GRAVITY_TEST_CHECK(qjs.valid());

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = 160U;
    cfg.viewport_height = 100U;
    cfg.transport = mt.port();
    cfg.script_port = qjs.port();

    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><body style='margin:0'>"
        "<div id='box' style='width:60px;height:40px;background:#ff0000'>init</div>"
        "<script>"
        "  document.write(\"<span id='streamed' style='display:block;width:40px;height:20px;background:#0000ff'>mid</span>\");"
        "  const b = document.querySelector('#box');"
        "  b.addEventListener('click', (ev) => {"
        "    b.setAttribute('data-clicked', ev.type);"
        "    b.textContent = 'clicked';"
        "  });"
        "  document.addEventListener('DOMContentLoaded', () => {"
        "    console.log('dom-ready');"
        "    b.dispatchEvent('click');"
        "  });"
        "</script>"
        "<script defer>"
        "  fetch('/api/badge.json')"
        "    .then(r => r.json())"
        "    .then(data => {"
        "      const box = document.querySelector('#box');"
        "      box.setAttribute('style', 'width:60px;height:40px;background:' + data.color);"
        "      const badge = document.createElement('p');"
        "      badge.id = 'api-badge';"
        "      badge.textContent = data.label;"
        "      document.querySelector('body').appendChild(badge);"
        "    });"
        "</script>"
        "<div id='tail'>end</div>"
        "</body></html>";

    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://js.local/index.html") == GRAVITY_OK);

    /* 1. Verify document.write injected #streamed strictly BEFORE #tail */
    const GravityNodeId body = page.query_selector("body");
    GRAVITY_TEST_CHECK(body != GRAVITY_NODE_INVALID);
    GravityNodeId ch = gravity_dom_node_first_child(page.document(), body);
    std::string order;
    while (ch != GRAVITY_NODE_INVALID) {
        if (gravity_dom_node_kind(page.document(), ch) == GRAVITY_NODE_ELEMENT) {
            GravityStrSpan id_sp{};
            if (gravity_dom_element_get_attr(page.document(), ch, GRAVITY_ATOM_ATTR_ID, &id_sp) &&
                id_sp.length > 0U) {
                if (!order.empty()) order.push_back(',');
                order.append(id_sp.data, id_sp.length);
            }
        }
        ch = gravity_dom_node_next_sibling(page.document(), ch);
    }
    GRAVITY_TEST_CHECK(order == "box,streamed,tail,api-badge");

    /* 2. Verify live addEventListener/dispatchEvent fired on #box */
    const GravityNodeId box = page.query_selector("#box");
    GRAVITY_TEST_CHECK(box != GRAVITY_NODE_INVALID);
    GravityAtom clicked_atom = gravity_atom_lookup(
        gravity_document_atoms_const(page.document()), "data-clicked", 12U);
    GravityStrSpan clicked_val{};
    GRAVITY_TEST_CHECK(clicked_atom != GRAVITY_ATOM_INVALID &&
                       gravity_dom_element_get_attr(page.document(), box, clicked_atom, &clicked_val) &&
                       std::string_view(clicked_val.data, clicked_val.length) == "click");

    /* 3. Verify console.log capture & fetched JSON updated style background to #00ff00 */
    GRAVITY_TEST_CHECK(qjs.console_log() == "dom-ready");
    GRAVITY_TEST_CHECK(page.query_selector("#api-badge") != GRAVITY_NODE_INVALID);
    size_t fb_bytes = 0U;
    const uint8_t* px = gravity_framebuffer_pixels(page.framebuffer(), &fb_bytes);
    GRAVITY_TEST_CHECK(px != nullptr && fb_bytes == 160U * 100U * 4U);
    const size_t p_box = (35U * 160U + 55U) * 4U;
    GRAVITY_TEST_CHECK(px[p_box + 0U] == 0x00U && px[p_box + 1U] == 0xFFU && px[p_box + 2U] == 0x00U);
    return 0;
}

int test_quickjs_syntax_error_isolation() {
    gravity::QuickJsRuntime qjs;
    GRAVITY_TEST_CHECK(qjs.valid());

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.script_port = qjs.port();
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    constexpr std::string_view kBadHtml =
        "<!DOCTYPE html><body><script>this is not valid syntax {{{</script><p>still alive</p></body>";
    GRAVITY_TEST_CHECK(page.load_html(kBadHtml, "https://js.local/bad.html") == GRAVITY_OK);
    GRAVITY_TEST_CHECK(!qjs.last_error().empty());
    GRAVITY_TEST_CHECK(page.query_selector("p") != GRAVITY_NODE_INVALID);
    return 0;
}

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_quickjs_live_dom_write_events_and_fetch);
    GRAVITY_RUN_TEST(test_quickjs_syntax_error_isolation);
    GRAVITY_TEST_SUMMARY();
}
