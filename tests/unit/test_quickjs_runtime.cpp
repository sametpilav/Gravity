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

int test_phase23_shadow_dom_custom_elements_and_parser() {
    gravity::QuickJsRuntime qjs;
    GRAVITY_TEST_CHECK(qjs.valid());

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.script_port = qjs.port();
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    constexpr std::string_view kHtml =
        "<!DOCTYPE html><body>"
        "<div id='h1'></div>"
        "<div id='h2'><span id='s1' slot='x'>Light</span></div>"
        "<my-widget id='w1' label='init'></my-widget>"
        "<script>"
        "const log = [];"
        "const h1 = document.getElementById('h1');"
        "const sr1 = h1.attachShadow({ mode: 'open' });"
        "sr1.innerHTML = '<button id=\"btn\">Go</button>';"
        "log.push('sr:' + (h1.shadowRoot === sr1 && sr1.host === h1 && sr1.mode === 'open'));"
        "log.push('leak:' + (document.getElementById('btn') === null && sr1.getElementById('btn') !== null));"
        "let retargeted = '';"
        "let compLen = 0;"
        "h1.addEventListener('ping', e => { retargeted = e.target.id; compLen = e.composedPath().length; });"
        "sr1.getElementById('btn').dispatchEvent(new CustomEvent('ping', { bubbles: true, composed: true }));"
        "log.push('ev:' + retargeted + ':' + (compLen >= 3));"
        "const h2 = document.getElementById('h2');"
        "const sr2 = h2.attachShadow({ mode: 'closed' });"
        "sr2.innerHTML = '<slot name=\"x\"></slot>';"
        "log.push('closed:' + (h2.shadowRoot === null && sr2.querySelector('slot').assignedNodes().length === 1));"
        "const reactions = [];"
        "class MyWidget extends HTMLElement {"
        "  static get observedAttributes() { return ['label']; }"
        "  connectedCallback() { reactions.push('conn'); }"
        "  disconnectedCallback() { reactions.push('disc'); }"
        "  attributeChangedCallback(n, o, v) { reactions.push('attr:' + n + ':' + o + ':' + v); }"
        "}"
        "customElements.define('my-widget', MyWidget);"
        "const w1 = document.getElementById('w1');"
        "w1.setAttribute('label', 'next');"
        "w1.remove();"
        "log.push('ce:' + (customElements.get('my-widget') === MyWidget) + ':' + reactions.join(','));"
        "const dp = new DOMParser().parseFromString('<article id=\"a\">Hi</article>', 'text/html');"
        "const xs = new XMLSerializer().serializeToString(dp.querySelector('article'));"
        "log.push('dp:' + (dp.querySelector('article').textContent === 'Hi') + ':' + (xs.indexOf('<article') >= 0));"
        "console.log(log.join('|'));"
        "</script></body>";

    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://js.local/ce.html") == GRAVITY_OK);
    if (!qjs.last_error().empty()) {
        const std::string_view err = qjs.last_error();
        std::printf("Phase 23 JS err: %.*s\n", static_cast<int>(err.size()), err.data());
    }
    GRAVITY_TEST_CHECK(qjs.last_error().empty());
    const std::string clog(qjs.console_log());
    if (clog.find("sr:true|leak:true|ev:h1:true|closed:true|ce:true:") == std::string::npos) {
        std::printf("Phase 23 log: [%s]\n", clog.c_str());
    }
    GRAVITY_TEST_CHECK(
        clog.find("sr:true|leak:true|ev:h1:true|closed:true|ce:true:") != std::string::npos);
    GRAVITY_TEST_CHECK(qjs.console_log().find("conn") != std::string::npos);
    GRAVITY_TEST_CHECK(qjs.console_log().find("attr:label:null:init") != std::string::npos);
    GRAVITY_TEST_CHECK(qjs.console_log().find("attr:label:init:next") != std::string::npos);
    GRAVITY_TEST_CHECK(qjs.console_log().find("disc|dp:true:true") != std::string::npos);
    return 0;
}

int test_faz_b_slice1_cssom_scope_style_and_computed_shorthands() {
    gravity::QuickJsRuntime qjs;
    GRAVITY_TEST_CHECK(qjs.valid());

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.script_port = qjs.port();
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    constexpr std::string_view kHtml =
        "<!doctype html><html><head><style id='s'>"
        "@scope (.card) to (.stop) { .title { color: green; } }"
        "#target { animation: ident('--pa' 'ss') 2s; border-radius: 10px 20px / 5px 15px; transition: overlay 1s; overlay: auto; }"
        "#dlg { overlay: auto; }"
        "</style></head><body>"
        "<div class='card'><div class='title'>Hi</div></div>"
        "<div id='target'></div><dialog id='dlg'></dialog>"
        "<script>"
        "const st = document.getElementById('s').sheet;"
        "const sc = st.cssRules[0];"
        "const inner = sc.cssRules[0];"
        "const wasScope = (typeof CSSScopeRule !== 'undefined') && (sc instanceof CSSScopeRule);"
        "const condBase = (typeof CSSConditionRule !== 'undefined') && (sc instanceof CSSConditionRule || sc instanceof CSSGroupingRule);"
        "inner.style.setProperty('padding', '4px');"
        "const padOk = inner.style.getPropertyValue('padding') === '4px';"
        "inner.style.setProperty('padding', 'unset');"
        "const unsetOk = inner.style.getPropertyValue('padding') === 'unset' || inner.style.getPropertyValue('padding') === '';"
        "const tcs = getComputedStyle(document.getElementById('target'));"
        "const dlg = document.getElementById('dlg'); dlg.showModal();"
        "console.log([wasScope, condBase, padOk, unsetOk, tcs.animationName, tcs.transition, tcs.overlay, getComputedStyle(dlg).overlay].join('|'));"
        "</script></body></html>";

    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://js.local/cssom.html") == GRAVITY_OK);
    GRAVITY_TEST_CHECK(qjs.last_error().empty());
    const std::string clog(qjs.console_log());
    GRAVITY_TEST_CHECK(clog.find("true|true|true|true|--pass|overlay 1s|none|auto") != std::string::npos);
    return 0;
}

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_quickjs_live_dom_write_events_and_fetch);
    GRAVITY_RUN_TEST(test_quickjs_syntax_error_isolation);
    GRAVITY_RUN_TEST(test_phase23_shadow_dom_custom_elements_and_parser);
    GRAVITY_RUN_TEST(test_faz_b_slice1_cssom_scope_style_and_computed_shorthands);
    GRAVITY_TEST_SUMMARY();
}
