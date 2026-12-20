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

int test_shadow_range_selection_and_opaque_range_api() {
    gravity::QuickJsRuntime qjs;
    GRAVITY_TEST_CHECK(qjs.valid());

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.script_port = qjs.port();
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    constexpr std::string_view kHtml =
        "<!doctype html><html><body>"
        "<input id='inp' type='text' value='alpha beta'>"
        "<div id='host'></div>"
        "<div id='outer'>hello world</div>"
        "<script>"
        "const out = [];"
        "const inp = document.getElementById('inp');"
        "const orng = inp.createValueRange(2, 6);"
        "out.push(orng instanceof AbstractRange && orng instanceof OpaqueRange);"
        "out.push(orng.startContainer === undefined && orng.endContainer === undefined);"
        "inp.value = 'alpha beta';"
        "out.push(orng.startOffset + ':' + orng.endOffset + ':' + orng.collapsed);"
        "inp.setRangeText('XYZ', 0, 1, 'preserve');\n"
        "out.push(orng.startOffset + ':' + orng.endOffset);\n"
        "inp.type = 'checkbox';\n"
        "out.push(orng.startOffset + ':' + orng.endOffset + ':' + orng.collapsed);\n"
        "const host = document.getElementById('host');\n"
        "const sr = host.attachShadow({ mode: 'open', clonable: true });\n"
        "sr.innerHTML = '<span>shadow word</span>';\n"
        "const srClone = host.cloneNode(true);\n"
        "out.push(!!(srClone.shadowRoot && srClone.shadowRoot.firstChild && srClone.shadowRoot.firstChild.textContent === 'shadow word'));\n"
        "const erng = document.createRange();\n"
        "erng.setStart(sr.firstChild.firstChild, 2);\n"
        "erng.collapse(true);\n"
        "erng.expand('word');\n"
        "out.push(erng.toString());\n"
        "const hl = new Highlight(document.createRange());\n"
        "CSS.highlights.set('h1', hl);\n"
        "out.push(Array.isArray(CSS.highlights.highlightsFromPoint(0, 0)));\n"
        "console.log(out.join('|'));\n"
        "</script></body></html>";

    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://js.local/opaque.html") == GRAVITY_OK);
    GRAVITY_TEST_CHECK(qjs.last_error().empty());
    const std::string clog(qjs.console_log());
    if (clog.find("true|true|2:6:false|4:8|0:0:true|true|shadow|true") == std::string::npos) {
        std::printf("Opaque log: [%s]\n", clog.c_str());
    }
    GRAVITY_TEST_CHECK(clog.find("true|true|2:6:false|4:8|0:0:true|true|shadow|true") !=
                       std::string::npos);
    return 0;
}

int test_observable_navigation_and_incumbent_abort() {
    gravity::QuickJsRuntime qjs;
    GRAVITY_TEST_CHECK(qjs.valid());

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.script_port = qjs.port();
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    constexpr std::string_view kHtml =
        "<!doctype html><html><body>"
        "<button id='btn'>Click</button>"
        "<script>"
        "(async () => {"
        "  const piped = await Observable.from([1, 2, 3, 4]).filter(x => x % 2 === 0).map(x => x * 10).toArray();"
        "  let returnedSync = false;"
        "  const syncIt = { [Symbol.iterator](){ return { next(){ return { value: 7, done: false }; }, return(){ returnedSync = true; return { done: true }; } }; } };"
        "  const ac = new AbortController();"
        "  Observable.from(syncIt).subscribe(() => ac.abort(), { signal: ac.signal });"
        "  const evP = document.getElementById('btn').when('ping').map(e => e.type).first();"
        "  document.getElementById('btn').dispatchEvent(new Event('ping'));"
        "  const firstEv = await evP;"
        "  let navSig = null;"
        "  navigation.addEventListener('navigate', e => { e.intercept({ handler: () => new Promise(() => {}) }); navSig = e.signal; });"
        "  navigation.navigate('#step1');"
        "  const sig1 = navSig;"
        "  const wasActive = sig1 && !sig1.aborted;"
        "  navigation.navigate('#step2');"
        "  console.log([piped.join(','), returnedSync, firstEv, wasActive, sig1 && sig1.aborted].join('|'));"
        "})();"
        "</script></body></html>";

    constexpr uint32_t kTickCount = 4U;
    constexpr uint64_t kTickMs = 10U;
    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://js.local/obs.html") == GRAVITY_OK);
    for (uint32_t i = 0U; i < kTickCount; ++i) GRAVITY_TEST_CHECK(page.tick(kTickMs) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(qjs.last_error().empty());
    const std::string clog(qjs.console_log());
    if (clog.find("20,40|true|ping|true|true") == std::string::npos) {
        std::printf("Obs log: [%s]\n", clog.c_str());
    }
    GRAVITY_TEST_CHECK(clog.find("20,40|true|ping|true|true") != std::string::npos);
    return 0;
}

int test_computed_style_map_select_size_abspos_and_inf_calc() {
    gravity::QuickJsRuntime qjs;
    GRAVITY_TEST_CHECK(qjs.valid());

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.script_port = qjs.port();
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    constexpr std::string_view kHtml =
        "<!doctype html><html><head><style>"
        "#cb { position: relative; width: 200px; height: 100px; padding: 10px; }"
        "#ab { position: absolute; left: 20px; right: 30px; top: 10px; bottom: 10px; }"
        "#om { width: calc-size(auto, size * 2); }"
        "#inf { width: calc(infinity * 1px); }"
        "</style></head><body>"
        "<div id='cb'><div id='ab'></div></div>"
        "<div style='width:200px'><div id='om'></div></div>"
        "<div id='inf'></div>"
        "<select id='sel' multiple size='3'><option>a</option><option>b</option></select>"
        "<script>"
        "const sel = document.getElementById('sel');"
        "const sz1 = sel.size;"
        "sel.size = 5;"
        "const sz2 = sel.size + ':' + sel.getAttribute('size');"
        "const om = document.getElementById('om').computedStyleMap().get('width').toString();"
        "const infW = getComputedStyle(document.getElementById('inf')).width;"
        "const abCs = getComputedStyle(document.getElementById('ab'));"
        "const abPos = abCs.left + ',' + abCs.right;"
        "console.log([sz1, sz2, om, parseFloat(infW) > 1e6, abPos].join('|'));"
        "</script></body></html>";

    constexpr uint32_t kTickCount = 2U;
    constexpr uint64_t kTickMs = 10U;
    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://js.local/typed_om.html") == GRAVITY_OK);
    for (uint32_t i = 0U; i < kTickCount; ++i) GRAVITY_TEST_CHECK(page.tick(kTickMs) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(qjs.last_error().empty());
    const std::string clog(qjs.console_log());
    if (clog.find("3|5:5|400px|true|20px,30px") == std::string::npos) {
        std::printf("TypedOM log: [%s]\n", clog.c_str());
    }
    GRAVITY_TEST_CHECK(clog.find("3|5:5|400px|true|20px,30px") !=
                       std::string::npos);
    return 0;
}

int test_keyframes_style_text_version_cache_invalidation() {
    gravity::QuickJsRuntime qjs;
    GRAVITY_TEST_CHECK(qjs.valid());
    GravityPageConfig cfg = gravity_page_default_config();
    cfg.script_port = qjs.port();
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    constexpr std::string_view kHtml =
        "<!doctype html><html><head><style id='st'>"
        "@keyframes a0 { from { width: 10px; } to { width: 30px; } }"
        "</style></head><body><div id='t'></div><script>"
        "const st = document.getElementById('st');"
        "const t = document.getElementById('t');"
        "t.style.animationName = 'a0';"
        "t.style.animationDuration = '100s';"
        "t.style.animationDelay = '-50s';"
        "t.style.animationTimingFunction = 'linear';"
        "const w0 = getComputedStyle(t).width;"
        "const w0b = getComputedStyle(t).width;"
        "st.textContent += '@keyframes a1 { from { width: 40px; } to { width: 60px; } }';"
        "t.style.animationName = 'a1';"
        "const w1 = getComputedStyle(t).width;"
        "const tn = st.firstChild;"
        "if (tn && tn.appendData) tn.appendData('@keyframes a2 { from { width: 80px; } to { width: 100px; } }');"
        "t.style.animationName = 'a2';"
        "const w2 = getComputedStyle(t).width;"
        "console.log([w0, w0b, w1, w2].join('|'));"
        "</script></body></html>";

    constexpr uint32_t kTickCount = 2U;
    constexpr uint64_t kTickMs = 10U;
    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://js.local/kf_ver.html") == GRAVITY_OK);
    for (uint32_t i = 0U; i < kTickCount; ++i) GRAVITY_TEST_CHECK(page.tick(kTickMs) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(qjs.last_error().empty());
    const std::string clog(qjs.console_log());
    if (clog.find("20px|20px|50px|90px") == std::string::npos) {
        std::printf("KFVer log: [%s]\n", clog.c_str());
    }
    GRAVITY_TEST_CHECK(clog.find("20px|20px|50px|90px") != std::string::npos);
    return 0;
}

int test_quickjs_at_rule_descriptor_filtering() {
    gravity::QuickJsRuntime qjs;
    GRAVITY_TEST_CHECK(qjs.valid());

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.script_port = qjs.port();
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    static constexpr std::string_view kHtml =
        "<!doctype html><html><head><style id='s'>"
        "@page { margin: 100px; margin: calc(0px * sibling-index()); }"
        "@font-face { font-family: mf; font-weight: 300; font-weight: random(500, 900); }"
        "@font-palette-values --p { font-family: mf; base-palette: 3; base-palette: random(10, 30); }"
        "@counter-style --c { negative: --pass; negative: linear-gradient(green, green); negative: linear-gradient(red calc(20px * sibling-count()), pink); }"
        "@font-feature-values mf { @swash { a: 1; } @swash { a: random(1, 3); } }"
        "</style></head><body><script>"
        "const r = document.getElementById('s').sheet.cssRules;"
        "console.log([r[0].style.margin, r[1].style.fontWeight, r[2].basePalette, r[3].negative, r[4].swash.get('a')[0]].join('|'));"
        "</script></body></html>";

    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://js.local/desc.html") == GRAVITY_OK);
    GRAVITY_TEST_CHECK(qjs.last_error().empty());
    GRAVITY_TEST_CHECK(qjs.console_log().find("100px|300|3|--pass|1") != std::string::npos);
    return 0;
}

int test_quickjs_web_animations_object_keyframes_and_font_weight_clamp() {
    gravity::QuickJsRuntime qjs;
    GRAVITY_TEST_CHECK(qjs.valid());

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.script_port = qjs.port();
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    static constexpr std::string_view kHtml =
        "<!doctype html><html><head><style>"
        "@property --num { syntax: '<number>'; inherits: true; initial-value: 0; }"
        "</style></head><body><div id='t'></div><script>"
        "const t = document.getElementById('t');"
        "const a1 = t.animate({ '--num': ['random(0, 100, 1)', '300'] }, { duration: 1000 });"
        "const cnt = document.getAnimations().length;"
        "document.getAnimations().forEach(a => { a.pause(); a.currentTime = 0; });"
        "const v0 = parseFloat(getComputedStyle(t).getPropertyValue('--num'));"
        "a1.currentTime = 500;"
        "const v5 = parseFloat(getComputedStyle(t).getPropertyValue('--num'));"
        "a1.cancel();"
        "const a2 = t.animate([{ offset: 0, fontWeight: '100' }, { offset: 1, fontWeight: '300' }], { duration: 1000, easing: 'cubic-bezier(0, -1, 1, -1)' });"
        "a2.pause(); a2.currentTime = 500;"
        "const fw = getComputedStyle(t).getPropertyValue('font-weight');"
        "console.log([cnt, v5 === v0 + (300 - v0) / 2, parseFloat(fw) >= 1].join('|'));"
        "</script></body></html>";

    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://js.local/wa_obj.html") == GRAVITY_OK);
    GRAVITY_TEST_CHECK(qjs.last_error().empty());
    GRAVITY_TEST_CHECK(qjs.console_log().find("1|true|true") != std::string::npos);
    return 0;
}

int test_interaction_states_focus_visible_modality_and_top_layer() {
    gravity::QuickJsRuntime qjs;
    GRAVITY_TEST_CHECK(qjs.valid());

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.script_port = qjs.port();
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    static constexpr std::string_view kHtml =
        "<!doctype html><html><body>"
        "<div id='outer'><div id='inner' tabindex='0'></div></div>"
        "<div id='p1'></div><div id='p2'></div>"
        "<input id='em' type='email' value='bad'>"
        "<dialog id='dlg'></dialog>"
        "<select id='sel'><option>A</option></select>"
        "<div id='fs'></div>"
        "<script>"
        "const inner = document.getElementById('inner');"
        "const outer = document.getElementById('outer');"
        "const em = document.getElementById('em');"
        "const dlg = document.getElementById('dlg');"
        "const sel = document.getElementById('sel');"
        "const fs = document.getElementById('fs');"
        "const p1 = document.getElementById('p1');"
        "const p2 = document.getElementById('p2');"
        /* 1. Interaction state live matches */
        "globalThis._gravitySetInteractionState(inner, 0, true);"
        "globalThis._gravitySetInteractionState(inner, 1, true);"
        "const ha = inner.matches(':hover:active') && outer.matches(':hover');"
        "globalThis._gravitySetInteractionState(null, 4, false);"
        /* 2. focus-visible modality: pointer mode -> div.focus() not focus-visible; input.focus() is */
        "globalThis._gravitySetInteractionState(null, 5, false);"
        "inner.focus();"
        "const fv_div_ptr = inner.matches(':focus-visible');"
        "em.focus();"
        "const fv_inp_ptr = em.matches(':focus-visible');"
        "globalThis._gravitySetInteractionState(null, 5, true);"
        "inner.focus();"
        "const fv_div_kb = inner.matches(':focus-visible');"
        /* 3. Listener deduplication & non-passive check */
        "let cnt = 0; const fn = () => { cnt++; };"
        "inner.addEventListener('wheel', fn, { passive: false });"
        "inner.addEventListener('wheel', fn, { passive: false });"
        "inner.dispatchEvent(new Event('wheel'));"
        "const non_pass = globalThis._gravityHasNonPassiveListener(inner, 'wheel');"
        /* 4. email validity.typeMismatch */
        "const email_tm = em.validity.typeMismatch && !em.validity.valid;"
        /* 5. dialog.requestClose & select.showPicker */
        "dlg.showModal();"
        "const dlg_m1 = dlg.matches(':modal') && dlg.matches(':open');"
        "dlg.requestClose();"
        "const dlg_m2 = !dlg.matches(':modal') && !dlg.matches(':open');"
        "sel.showPicker();"
        "const sel_open = sel.matches(':open');"
        /* 6. setPointerCapture survives moveBefore, cleared on insertBefore */
        "p1.appendChild(fs);"
        "fs.setPointerCapture(7);"
        "const pc1 = fs.hasPointerCapture(7);"
        "p2.moveBefore(fs, null);"
        "const pc2 = fs.hasPointerCapture(7);"
        "p1.insertBefore(fs, null);"
        "const pc3 = fs.hasPointerCapture(7);"
        /* 7. requestFullscreen / exitFullscreen */
        "fs.requestFullscreen();"
        "const fs1 = (document.fullscreenElement === fs) && fs.matches(':fullscreen') && fs.matches(':modal');"
        "document.exitFullscreen();"
        "const fs2 = (document.fullscreenElement === null) && !fs.matches(':fullscreen');"
        "console.log([ha, !fv_div_ptr, fv_inp_ptr, fv_div_kb, cnt === 1, non_pass, email_tm, dlg_m1, dlg_m2, sel_open, pc1, pc2, !pc3, fs1, fs2].join('|'));"
        "</script></body></html>";

    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://js.local/td_states.html") == GRAVITY_OK);
    GRAVITY_TEST_CHECK(qjs.last_error().empty());
    GRAVITY_TEST_CHECK(
        qjs.console_log().find("true|true|true|true|true|true|true|true|true|true|true|true|true|true|true") !=
        std::string::npos);
    return 0;
}

int test_svg_wave_remove_rule_iframe_location_and_anim_current_time() {
    GravityQuickJsConfig qcfg = gravity_script_quickjs_default_config();
    gravity::QuickJsRuntime qjs(&qcfg);
    GRAVITY_TEST_CHECK(qjs.valid());

    GravityPageConfig pcfg = gravity_page_default_config();
    pcfg.viewport_width = 200U;
    pcfg.viewport_height = 200U;
    pcfg.script_port = qjs.port();
    auto page = gravity::Page::create(&pcfg);
    GRAVITY_TEST_CHECK(page.valid());

    static constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><head><style id='s'>#a { color: red; }</style></head><body>"
        "<div id='a'></div>"
        "<iframe id='fr' srcdoc='<p>init</p>'></iframe>"
        "<svg width='40' height='40'><rect id='r' width='40' height='40'/>"
        "<text id='tx' x='0' y='16' font-size='16'>ABCDE</text></svg>"
        "<script>"
        "const sh = document.styleSheets[0];"
        "const before = sh.cssRules.length;"
        "sh.removeRule(0);"
        "const after = sh.cssRules.length;"
        "const fr = document.getElementById('fr');"
        "fr.contentWindow.location.href = 'https://other.test/page.html';"
        "const no_sd = !fr.hasAttribute('srcdoc');"
        "const src_ok = fr.getAttribute('src') === 'https://other.test/page.html';"
        "const r = document.getElementById('r');"
        "const anim = r.animate([{ strokeDashoffset: '0px' }, { strokeDashoffset: '20px' }], { duration: 100 });"
        "anim.currentTime = 50;"
        "const dash_ok = r.style.strokeDashoffset === '10px';"
        "const t = document.getElementById('tx');"
        "const bh = t.getBBox();"
        "t.style.writingMode = 'vertical-rl';"
        "const bv = t.getBBox();"
        "const bbox_ok = (bh.width > bh.height) && (bv.height > bv.width);"
        "console.log([before === 1, after === 0, no_sd, src_ok, dash_ok, bbox_ok].join('|'));"
        "</script></body></html>";

    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://js.local/svg_wave.html") == GRAVITY_OK);
    GRAVITY_TEST_CHECK(qjs.last_error().empty());
    GRAVITY_TEST_CHECK(qjs.console_log().find("true|true|true|true|true|true") != std::string::npos);
    return 0;
}

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_quickjs_live_dom_write_events_and_fetch);
    GRAVITY_RUN_TEST(test_quickjs_syntax_error_isolation);
    GRAVITY_RUN_TEST(test_phase23_shadow_dom_custom_elements_and_parser);
    GRAVITY_RUN_TEST(test_faz_b_slice1_cssom_scope_style_and_computed_shorthands);
    GRAVITY_RUN_TEST(test_shadow_range_selection_and_opaque_range_api);
    GRAVITY_RUN_TEST(test_observable_navigation_and_incumbent_abort);
    GRAVITY_RUN_TEST(test_computed_style_map_select_size_abspos_and_inf_calc);
    GRAVITY_RUN_TEST(test_keyframes_style_text_version_cache_invalidation);
    GRAVITY_RUN_TEST(test_quickjs_at_rule_descriptor_filtering);
    GRAVITY_RUN_TEST(test_quickjs_web_animations_object_keyframes_and_font_weight_clamp);
    GRAVITY_RUN_TEST(test_interaction_states_focus_visible_modality_and_top_layer);
    GRAVITY_RUN_TEST(test_svg_wave_remove_rule_iframe_location_and_anim_current_time);
    GRAVITY_TEST_SUMMARY();
}
