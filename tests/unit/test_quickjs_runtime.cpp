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

int test_wave11_12_clone_template_uaf_and_transform_math() {
    GravityQuickJsConfig cfg = gravity_script_quickjs_default_config();
    gravity::QuickJsRuntime qjs(&cfg);
    GRAVITY_TEST_CHECK(qjs.valid());

    GravityPageConfig pcfg = gravity_page_default_config();
    pcfg.viewport_width = 400U;
    pcfg.viewport_height = 300U;
    pcfg.script_port = qjs.port();
    auto page = gravity::Page::create(&pcfg);
    GRAVITY_TEST_CHECK(page.valid());

    static constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><head><style>"
        "@keyframes k_rot_zero { from { rotate: 1 0 0 0deg; } to { rotate: 0 1 0 10deg; } }"
        "@keyframes k_tr_none { from { translate: none; } to { translate: 8px 80% 800px; } }"
        "@keyframes k_tr_mix { from { translate: 480px 400px 320px; } to { translate: 240% 160%; } }"
        "@keyframes k_sc { from { scale: 1; } to { scale: 3 5 3; } }"
        "@keyframes k_m2d { from { transform: matrix(1, 0, 0, 7, 0, 0); } to { transform: matrix(7, 0, 1, 1, 0, 0); } }"
        "@keyframes k_persp { from { transform: perspective(400px); } to { transform: perspective(500px); } }"
        "@keyframes k_rot_comp { from { transform: rotateX(40deg); } to { transform: rotateX(60deg); } }"
        "</style></head><body>"
        "<div id='wrap'><template id='tpl'><div class='inner'><span>x</span></div></template></div>"
        "<div id='rz'></div><div id='tn'></div><div id='tm'></div><div id='sc'></div>"
        "<div id='m2'></div><div id='ps'></div><div id='rc' style='transform:rotateX(20deg)'></div>"
        "<script>"
        "const w = document.getElementById('wrap');"
        "let cloneOk = true;"
        "for (let i = 0; i < 40; i++) {"
        "  const c = w.cloneNode(true);"
        "  if (!c || !c.querySelector('template')) { cloneOk = false; break; }"
        "  document.body.appendChild(c);"
        "}"
        "const mkA = (id, name, delay) => {"
        "  const e = document.getElementById(id);"
        "  e.style.animationName = name;"
        "  e.style.animationDuration = '100s';"
        "  e.style.animationDelay = delay;"
        "  e.style.animationTimingFunction = 'linear';"
        "  return e;"
        "};"
        "const rzOk = getComputedStyle(mkA('rz', 'k_rot_zero', '-50s')).rotate === '0 1 0 5deg';"
        "const tn0 = getComputedStyle(mkA('tn', 'k_tr_none', '0s')).translate;"
        "const tn0Ok = tn0 === '0px 0%';"
        "const tm1 = getComputedStyle(mkA('tm', 'k_tr_mix', '-100s')).translate;"
        "const tm1Ok = tm1 === '240% 160%';"
        "const scOk = getComputedStyle(mkA('sc', 'k_sc', '-50s')).scale === '2 3 2';"
        "const m2 = document.getElementById('m2');"
        "m2.style.animationName = 'k_m2d';"
        "m2.style.animationDuration = '100s';"
        "m2.style.animationDelay = '-50s';"
        "m2.style.animationTimingFunction = 'cubic-bezier(0, -1.5, 1, -1.5)';"
        "const m2Ok = getComputedStyle(m2).transform === 'matrix(-5, 0, -13, 13, 0, 0)';"
        "const ps = getComputedStyle(mkA('ps', 'k_persp', '-50s')).transform;"
        "const psMatch = ps.match(/^matrix3d\\(([^)]+)\\)$/);"
        "const psOk = !!psMatch && Math.abs(Number(psMatch[1].split(',')[11]) + 0.00225) < 1e-6;"
        "const rc = mkA('rc', 'k_rot_comp', '-50s');"
        "rc.style.animationComposition = 'add';"
        "const rcStr = getComputedStyle(rc).transform;"
        "const rcMatch = rcStr.match(/^matrix3d\\(([^)]+)\\)$/);"
        "const rcOk = !!rcMatch && Math.abs(Number(rcMatch[1].split(',')[5]) - Math.cos(70 * Math.PI / 180)) < 1e-5;"
        "console.log([cloneOk, rzOk, tn0Ok, tm1Ok, scOk, m2Ok, psOk, rcOk].join('|'));"
        "</script></body></html>";

    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://js.local/tf_wave12.html") == GRAVITY_OK);
    GRAVITY_TEST_CHECK(qjs.last_error().empty());
    GRAVITY_TEST_CHECK(qjs.console_log().find("true|true|true|true|true|true|true|true") != std::string::npos);
    return 0;
}

int test_wave17_18_shadow_mask_position_fsa_and_aspect_ratio() {
    GravityQuickJsConfig cfg = gravity_script_quickjs_default_config();
    gravity::QuickJsRuntime qjs(&cfg);
    GRAVITY_TEST_CHECK(qjs.valid());

    GravityPageConfig pcfg = gravity_page_default_config();
    pcfg.viewport_width = 400U;
    pcfg.viewport_height = 300U;
    pcfg.script_port = qjs.port();
    auto page = gravity::Page::create(&pcfg);
    GRAVITY_TEST_CHECK(page.valid());
    static constexpr std::string_view kHtml =
        "<!doctype html><html><head><style>"
        ".box { width: 100px; height: 100px; background-position: top 20% left 40%; "
        "box-shadow: rgb(10, 20, 30) 1px 2px 3px 4px, rgb(20, 40, 60) 2px 4px 6px 8px; }"
        ".ar { aspect-ratio: 0.5; }"
        "</style></head><body>"
        "<div id='b' class='box'></div>"
        "<div id='m'></div>"
        "<div id='s'></div>"
        "<div id='f'></div>"
        "<div id='p'></div>"
        "<div id='a' class='ar'></div>"
        "<div id='ms'></div>"
        "<script>"
        "const b = document.getElementById('b');"
        "const bsCs = getComputedStyle(b).boxShadow;"
        "const bsCsOk = bsCs === 'rgb(10, 20, 30) 1px 2px 3px 4px, rgb(20, 40, 60) 2px 4px 6px 8px';"
        "const bpCs = getComputedStyle(b).backgroundPosition;"
        "const bpCsOk = bpCs === '40% 20%';"
        "const bsAnim = b.animate([{ boxShadow: 'rgb(100, 100, 100) 10px 20px 30px 40px', composite: 'add' }, "
        "{ boxShadow: 'rgb(200, 200, 200) 20px 40px 60px 80px', composite: 'replace' }], 1000);"
        "bsAnim.pause(); bsAnim.currentTime = 500;"
        "const bsAnimOk = getComputedStyle(b).boxShadow === 'rgb(105, 110, 115) 10.5px 21px 31.5px 42px, rgba(20, 40, 60, 0.5) 1px 2px 3px 4px, rgba(100, 100, 100, 0.5) 5px 10px 15px 20px';"
        "const m = document.getElementById('m');"
        "m.style.mask = 'url(\"https://example.com/\") repeat-y 50% 50%';"
        "const maskOk = m.style.maskRepeat === 'repeat-y' && m.style.maskPosition === '50% 50%' && CSS.supports('mask', 'url(\"https://example.com/\") repeat-y 50% 50%');"
        "const s = document.getElementById('s');"
        "s.style.maskBorderSlice = '1 2 3 4';"
        "const mbsA = s.animate([{ maskBorderSlice: '1 2 3 4', composite: 'add' }, { maskBorderSlice: '101 102 103 104', composite: 'add' }], 1000);"
        "mbsA.pause(); mbsA.currentTime = 500;"
        "const mbsOk = getComputedStyle(s).maskBorderSlice === '52 54 56 58';"
        "const f = document.getElementById('f');"
        "f.style.fontSizeAdjust = '0.5';"
        "const fA = f.animate([{ fontSizeAdjust: 'none', composite: 'replace' }, { fontSizeAdjust: '2.0', composite: 'add' }], 1000);"
        "fA.pause(); fA.currentTime = 500;"
        "const fsaOk = getComputedStyle(f).fontSizeAdjust === '2.5';"
        "const p = document.getElementById('p');"
        "p.style.backgroundPosition = '0px 0px, 80px 0px';"
        "const pA = p.animate([{ backgroundPosition: '0px 0px, 80px 0px' }, { backgroundPosition: '40px 40px, 80px 80px, 0px 80px' }], 1000);"
        "pA.pause(); pA.currentTime = 500;"
        "const bpLcmOk = getComputedStyle(p).backgroundPosition === '20px 20px, 80px 40px, 0px 40px, 60px 20px, 40px 40px, 40px 40px';"
        "const a = document.getElementById('a');"
        "const aA = a.animate([{ aspectRatio: '0.5' }, { aspectRatio: '2' }], 1000);"
        "aA.pause(); aA.currentTime = 500;"
        "const arOk = getComputedStyle(a).aspectRatio === '1 / 1';"
        "const ms = document.getElementById('ms');"
        "ms.style.padding = '10px 20px 30px 40px';"
        "const padOk = getComputedStyle(ms).paddingTop === '10px' && getComputedStyle(ms).paddingLeft === '40px';"
        "ms.style.color = 'color(srgb calc(0.5 + 1) calc(0.5 - 1) calc(0.5) / calc(-0.5 + 1))';"
        "const cfnOk = ms.style.color === 'color(srgb calc(1.5) calc(-0.5) calc(0.5) / calc(0.5))';"
        "ms.style.color = 'lab(200 calc(50%) 0.5)';"
        "const labOk = ms.style.color === 'lab(100 calc(50%) 0.5)';"
        "ms.style.boxShadow = 'inset 1px 2px red';"
        "const bsCanOk = ms.style.boxShadow === 'red 1px 2px inset';"
        "const bsInv = document.createElement('div'); bsInv.style.boxShadow = 'auto';"
        "const bsInvOk = bsInv.style.boxShadow === '';"
        "ms.style.display = 'run-in';"
        "const dspOk = getComputedStyle(ms).display === 'run-in';"
        "const tc = document.createElement('div'); document.body.appendChild(tc); tc.style.translate = '100px 200px 300px';"
        "const tcA = tc.animate([{ translate: '-50px 50%', composite: 'add' }, { translate: '100%', composite: 'add' }], 1000);"
        "tcA.pause(); tcA.currentTime = 500;"
        "const tcOk = getComputedStyle(tc).translate === 'calc(50% + 75px) calc(25% + 200px) 300px' || getComputedStyle(tc).translate === 'calc(75px + 50%) calc(200px + 25%) 300px';"
        "const bz = document.createElement('div'); document.body.appendChild(bz); bz.style.backgroundSize = '40px 40px';"
        "const bzA = bz.animate([{ backgroundSize: '60px 60px, 260px 260px', composite: 'add' }, { backgroundSize: '160px 160px', composite: 'add' }], 1000);"
        "bzA.pause(); bzA.currentTime = 500;"
        "const bzOk = getComputedStyle(bz).backgroundSize === '150px 150px, 250px 250px';"
        "const mx = document.createElement('div'); document.body.appendChild(mx); mx.style.transform = 'matrix(0, 1, -1, 0, 100, 0)';"
        "const mxA = mx.animate([{ transform: 'matrix(1, 0, 0, 1, 100, 0)', composite: 'accumulate' }, { transform: 'matrix(1, 0, 0, 1, 200, 0)', composite: 'accumulate' }], 1000);"
        "mxA.pause(); mxA.currentTime = 500;"
        "const mxOk = getComputedStyle(mx).transform === 'matrix(0, 1, -1, 0, 250, 0)';"
        "const mni = document.createElement('div'); document.body.appendChild(mni); mni.style.transform = 'matrix(1, 1, 0, 0, 0, 100)';"
        "const mniA = mni.animate([{ transform: 'matrix(1, 0, 0, 1, 100, 0)', composite: 'add' }, { transform: 'matrix(1, 0, 0, 1, 200, 0)', composite: 'add' }], 1000);"
        "mniA.pause(); mniA.currentTime = 0;"
        "const mniOk = getComputedStyle(mni).transform === 'matrix(1, 1, 0, 0, 100, 200)';"
        /* Wave 25 checks */
        "const pst = document.createElement('style'); document.head.appendChild(pst);"
        "const pi1 = pst.sheet.insertRule('@position-try --foo  { top: 1px; }', 0);"
        "const pi2 = pst.sheet.insertRule('@position-try --bar { font-size: 1px; }', 1);"
        "const ptOk = pst.sheet.cssRules[pi1].cssText === '@position-try --foo { top: 1px; }' && pst.sheet.cssRules[pi2].cssText === '@position-try --bar { }';"
        "const okc = document.createElement('div'); document.body.appendChild(okc);"
        "const okcA = okc.animate([{ color: 'rgb(0 0 0)' }, { color: 'color(srgb 1 1 1)' }], { duration: 1000, fill: 'both' });"
        "okcA.pause(); okcA.currentTime = 300;"
        "const okcOk = getComputedStyle(okc).color === 'oklab(0.3 0 0)';"
        "const hlc = document.createElement('div'); document.body.appendChild(hlc);"
        "const hlcA = hlc.animate([{ hyphenateLimitChars: '5 1 2' }, { hyphenateLimitChars: '17 5 10' }], { duration: 1000, fill: 'both' });"
        "hlcA.pause(); hlcA.currentTime = 250;"
        "const hlcOk = getComputedStyle(hlc).hyphenateLimitChars === '8 2 4';"
        "const bpx = document.createElement('div'); document.body.appendChild(bpx);"
        "const bpxA = bpx.animate([{ backgroundPositionX: 'initial' }, { backgroundPositionX: 'right' }], { duration: 1000, fill: 'both' });"
        "bpxA.pause(); bpxA.currentTime = 250;"
        "const bpxOk = getComputedStyle(bpx).backgroundPositionX === '25%';"
        "const crw = document.createElement('div'); document.body.appendChild(crw);"
        "const crwA = crw.animate([{ columnRuleWidth: '15px' }, { columnRuleWidth: 'thick' }], { duration: 1000, fill: 'both' });"
        "crwA.pause(); crwA.currentTime = 500;"
        "const crwOk = getComputedStyle(crw).columnRuleWidth === '10px';"
        "const to3 = document.createElement('div'); to3.style.width = '200px'; to3.style.height = '200px'; to3.style.transformOrigin = '40px 60px'; document.body.appendChild(to3);"
        "const to3A = to3.animate([{ transformOrigin: '60px 40px', composite: 'add' }, { transformOrigin: '160px 140px 40px', composite: 'add' }], { duration: 1000, fill: 'both' });"
        "to3A.pause(); to3A.currentTime = 500;"
        "const to3Ok = getComputedStyle(to3).transformOrigin === '150px 150px 20px';"
        /* Wave 27 checks */
        "const arN = document.createElement('div'); arN.style.aspectRatio = '0.5'; document.body.appendChild(arN);"
        "const arNA = arN.animate([{ aspectRatio: '' }, { aspectRatio: '2 / 1' }], { duration: 1000, fill: 'both' });"
        "arNA.pause(); arNA.currentTime = 500;"
        "const arNOk = getComputedStyle(arN).aspectRatio === '1 / 1';"
        "const tiH = document.createElement('div'); document.body.appendChild(tiH);"
        "const tiHA = tiH.animate([{ textIndent: '0px hanging' }, { textIndent: '50px hanging' }], { duration: 1000, fill: 'both' });"
        "tiHA.pause(); tiHA.currentTime = 500;"
        "const tiHOk = getComputedStyle(tiH).textIndent === '25px hanging';"
        /* Wave 29 checks */
        "const bgs = document.createElement('div'); document.body.appendChild(bgs);"
        "bgs.style.background = 'purple url(\"https://example.com/\") repeat-x top left';"
        "const bgsOk = bgs.style.getPropertyValue('background-attachment') === 'scroll' && bgs.style.getPropertyValue('background-position') === 'left top' && bgs.style.getPropertyValue('background-size') === 'auto' && bgs.style.getPropertyValue('background-origin') === 'padding-box' && bgs.style.getPropertyValue('background-clip') === 'border-box' && bgs.style.getPropertyValue('background-color') === 'purple';"
        "const cpG = document.createElement('div'); document.body.appendChild(cpG);"
        "const cpGA = cpG.animate([{ clipPath: 'circle(10px) margin-box' }, { clipPath: 'circle(30px) margin-box' }], { duration: 1000, fill: 'both' });"
        "cpGA.pause(); cpGA.currentTime = 500;"
        "const cpGOk = getComputedStyle(cpG).clipPath === 'circle(20px) margin-box';"
        "const bgr = document.createElement('div'); bgr.style.cssText = 'background: red; color: blue;';"
        "const bgrOk = bgr.style.cssText === 'background: red; color: blue;' && bgr.style.background === 'red';"
        "const fsk = document.createElement('span'); fsk.style.textTransform = 'full-size-kana'; fsk.textContent = '\\u3041'; document.body.appendChild(fsk);"
        "window.getSelection().setBaseAndExtent(fsk.firstChild, 0, fsk.firstChild, 1);"
        "const fskOk = window.getSelection().toString() === '\\u3042';"
        /* Wave 33 checks: scale multiply composition + logical computed property mapping */
        "const scC = document.createElement('div'); scC.style.scale = '2 1'; document.body.appendChild(scC);"
        "const scCA = scC.animate([{ scale: '3 1', composite: 'add' }, { scale: '4 1', composite: 'add' }], { duration: 1000, fill: 'both' });"
        "scCA.pause(); scCA.currentTime = 500;"
        "const scCOk = getComputedStyle(scC).scale === '7 1';"
        "const lgC = document.createElement('div'); lgC.style.borderTopColor = 'rgb(0, 128, 0)'; lgC.style.borderTopStyle = 'solid'; document.body.appendChild(lgC);"
        "const lgCOk = ('border-block-start-color' in getComputedStyle(lgC)) && getComputedStyle(lgC).getPropertyValue('border-block-start-color') === 'rgb(0, 128, 0)';"
        /* Wave 34 checks: font-size keyword composition + @font-face descriptor validation */
        "const fsC = document.createElement('div'); fsC.style.fontSize = '100px'; document.body.appendChild(fsC);"
        "const fsCA = fsC.animate([{ fontSize: '10px', composite: 'add' }, { fontSize: 'large', composite: 'add' }], { duration: 1000, fill: 'both' });"
        "fsCA.pause(); fsCA.currentTime = 500;"
        "const fsCOk = getComputedStyle(fsC).fontSize === '114px';"
        "const ffd = document.createElement('style'); document.head.appendChild(ffd);"
        "ffd.sheet.insertRule('@font-face { font-family: T; }', 0);"
        "const ffr = ffd.sheet.cssRules[0]; ffr.style.fontWeight = 'lighter'; const ffBad = ffr.style.fontWeight === '';"
        "ffr.style.fontWeight = '500 500'; const ffEq = ffr.style.fontWeight === '500';"
        "const ffdOk = ffBad && ffEq;"
        "const cpD = document.createElement('div'); document.body.appendChild(cpD);"
        "const cpDA = cpD.animate([{ clipPath: 'circle(10px) border-box' }, { clipPath: 'circle(30px) content-box' }], { duration: 1000, fill: 'both' });"
        "cpDA.pause(); cpDA.currentTime = 400; const cpD0 = getComputedStyle(cpD).clipPath;"
        "cpDA.currentTime = 500; const cpD1 = getComputedStyle(cpD).clipPath;"
        "const cpDOk = cpD0 === 'circle(10px)' && cpD1 === 'circle(30px) content-box';"
        "const ffs = document.createElement('style'); document.head.appendChild(ffs);"
        "let ffErr = false; try { ffs.sheet.insertRule('@font-feature-value {;}', 0); } catch (e) { ffErr = e.name === 'SyntaxError'; }"
        "const ffi = ffs.sheet.insertRule('@font-feature-values bongo { @blah @styleset { abc: 1 2 3; } }', 0);"
        "const ffOk = ffErr && ffs.sheet.cssRules[ffi].type === 14 && ffs.sheet.cssRules[ffi].cssText === '@font-feature-values bongo { }';"
        "console.log([bsCsOk, bpCsOk, bsAnimOk, maskOk, mbsOk, fsaOk, bpLcmOk, arOk, padOk, cfnOk, labOk, bsCanOk, bsInvOk, dspOk, tcOk, bzOk, mxOk, mniOk, ptOk, okcOk, hlcOk, bpxOk, crwOk, to3Ok, arNOk, tiHOk, bgsOk, cpGOk, bgrOk, fskOk, scCOk, lgCOk, fsCOk, ffdOk, cpDOk, ffOk].join('|'));"
        "</script></body></html>";

    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://js.local/wave18.html") == GRAVITY_OK);
    GRAVITY_TEST_CHECK(qjs.last_error().empty());
    const std::string_view w18_log = qjs.console_log();
    constexpr std::string_view kExpected = "true|true|true|true|true|true|true|true|true|true|true|true|true|true|true|true|true|true|true|true|true|true|true|true|true|true|true|true|true|true|true|true|true|true|true|true";
    if (w18_log.find(kExpected) == std::string_view::npos) {
        std::fprintf(stderr, "wave18 console: %.*s\n", static_cast<int>(w18_log.size()), w18_log.data());
    }
    GRAVITY_TEST_CHECK(w18_log.find(kExpected) != std::string_view::npos);
    return 0;
}

int test_faz_c_animations_url_clip_transform_om_and_commit_styles() {
    gravity::QuickJsRuntime qjs;
    GRAVITY_TEST_CHECK(qjs.valid());

    constexpr uint32_t kVpW = 400U;
    constexpr uint32_t kVpH = 300U;
    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kVpW;
    cfg.viewport_height = kVpH;
    cfg.script_port = qjs.port();
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    static constexpr std::string_view kHtml =
        "<!doctype html><html><head><style>"
        "body { margin: 0; }"
        "#sc_pos { width: 100px; height: 100px; overflow: auto; }"
        "#sc_pos > div { width: 50px; height: 50px; transform: translateX(150px); }"
        "#sc_neg { width: 100px; height: 100px; overflow: auto; }"
        "#sc_neg > div { width: 50px; height: 50px; transform: translateX(-200px); }"
        "#sc_clip { width: 100px; height: 100px; overflow: auto; }"
        "#sc_inner { width: 80px; height: 80px; overflow: hidden; }"
        "#sc_inner > div { width: 50px; height: 50px; transform: translateX(300px); }"
        "</style></head><body>"
        "<div id='sc_pos'><div></div></div>"
        "<div id='sc_neg'><div></div></div>"
        "<div id='sc_clip'><div id='sc_inner'><div></div></div></div>"
        "<script>"
        /* 1. clip: rect(...) comma canonicalization & interpolation */
        "const cl = document.createElement('div'); document.body.appendChild(cl);"
        "const clA = cl.animate([{ clip: 'rect(10px 20px 30px 40px)' }, { clip: 'rect(30px 40px 50px 60px)' }], { duration: 1000, fill: 'both' });"
        "clA.pause(); clA.currentTime = 500;"
        "const clipOk = getComputedStyle(cl).clip === 'rect(20px, 30px, 40px, 50px)';"
        /* 2. Relative url(...) resolution in background-image discrete animation */
        "const bg = document.createElement('div'); document.body.appendChild(bg);"
        "const bgA = bg.animate([{ backgroundImage: 'url(\"a.png\")' }, { backgroundImage: 'url(\"b.png\")' }], { duration: 1000, fill: 'both' });"
        "bgA.pause(); bgA.currentTime = 250; const bg0 = getComputedStyle(bg).backgroundImage;"
        "bgA.currentTime = 750; const bg1 = getComputedStyle(bg).backgroundImage;"
        "const urlOk = bg0 === 'url(\"https://js.local/a.png\")' && bg1 === 'url(\"https://js.local/b.png\")';"
        /* 3. font-variation-settings interpolation + quote canonicalization */
        "const fv = document.createElement('div'); document.body.appendChild(fv);"
        "const fvA = fv.animate([{ fontVariationSettings: \"'wght' 300\" }, { fontVariationSettings: \"'wght' 700\" }], { duration: 1000, fill: 'both' });"
        "fvA.pause(); fvA.currentTime = 500;"
        "const fvOk = getComputedStyle(fv).fontVariationSettings === '\"wght\" 500';"
        /* 4. box-shadow omitted color defaults to currentColor */
        "const sh = document.createElement('div'); sh.style.color = 'rgb(0, 128, 0)'; document.body.appendChild(sh);"
        "const shA = sh.animate([{ boxShadow: '0px 0px 0px 0px' }, { boxShadow: '10px 20px 0px 0px rgb(0, 128, 0)' }], { duration: 1000, fill: 'both' });"
        "shA.pause(); shA.currentTime = 500;"
        "const shOk = getComputedStyle(sh).boxShadow === 'rgb(0, 128, 0) 5px 10px 0px 0px';"
        /* 5. computedStyleMap().get('transform') + anim.commitStyles() */
        "const tr = document.createElement('div'); tr.style.width = '100px'; tr.style.height = '100px'; document.body.appendChild(tr);"
        "const trA = tr.animate([{ transform: 'translateX(0px)' }, { transform: 'translateX(50px)' }], { duration: 1000, fill: 'both' });"
        "trA.pause(); trA.currentTime = 500;"
        "const omStr = tr.computedStyleMap().get('transform').toString();"
        "trA.commitStyles(); const committed = tr.style.getPropertyValue('transform');"
        "const trOk = omStr === 'translate(25px, 0px)' && committed.toLowerCase() === 'translatex(25px)';"
        /* 6. margin/padding/inset shorthand expansion + overflow-clip-margin discrete + columns interpolation */
        "const mp = document.createElement('div'); mp.style.margin = '1px 2px 3px 4px'; mp.style.inset = '5px 6px';"
        "const mpOk = mp.style.marginTop === '1px' && mp.style.marginLeft === '4px' && mp.style.top === '5px' && mp.style.right === '6px';"
        "const ocm = document.createElement('div'); document.body.appendChild(ocm);"
        "const ocmA = ocm.animate([{ overflowClipMargin: '10px' }, { overflowClipMargin: '30px' }], { duration: 1000, fill: 'both' });"
        "ocmA.pause(); ocmA.currentTime = 400; const ocm0 = getComputedStyle(ocm).overflowClipMargin;"
        "ocmA.currentTime = 600; const ocm1 = getComputedStyle(ocm).overflowClipMargin;"
        "const ocmOk = ocm0 === '10px' && ocm1 === '30px';"
        "const col = document.createElement('div'); document.body.appendChild(col);"
        "const colA = col.animate([{ columns: '100px 2' }, { columns: '200px 6' }], { duration: 1000, fill: 'both' });"
        "colA.pause(); colA.currentTime = 500;"
        "const colOk = getComputedStyle(col).columns === '150px 4';"
        /* 7. CSS Overflow 3 §2.2 transformed scrollable overflow + unreachable exclusion + nested clip */
        "const swPos = document.getElementById('sc_pos').scrollWidth;"
        "const swNeg = document.getElementById('sc_neg').scrollWidth;"
        "const swClip = document.getElementById('sc_clip').scrollWidth;"
        "const ovOk = swPos === 200 && swNeg === 100 && swClip === 100;"
        "console.log([clipOk, urlOk, fvOk, shOk, trOk, mpOk, ocmOk, colOk, ovOk].join('|'));"
        "</script></body></html>";

    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://js.local/fazc.html") == GRAVITY_OK);
    GRAVITY_TEST_CHECK(qjs.last_error().empty());
    const std::string_view log = qjs.console_log();
    constexpr std::string_view kExpected = "true|true|true|true|true|true|true|true|true";
    if (log.find(kExpected) == std::string_view::npos) {
        std::fprintf(stderr, "faz_c console: %.*s\n", static_cast<int>(log.size()), log.data());
    }
    GRAVITY_TEST_CHECK(log.find(kExpected) != std::string_view::npos);
    return 0;
}

int test_visual_parity_url_ready_state_matchmedia_svg_fonts_and_date() {
    gravity::QuickJsRuntime qjs;
    GRAVITY_TEST_CHECK(qjs.valid());

    struct MockSubresState {
        bool saw_custom_fetch_header = false;
    } mock_state;

    static GravityHttpHeaderView kCssHdrs[1] = {
        {{"Content-Type", 12U}, {"text/css", 8U}}
    };
    static GravityHttpHeaderView kJsHdrs[1] = {
        {{"Content-Type", 12U}, {"application/javascript", 22U}}
    };
    static GravityHttpHeaderView kTxtHdrs[1] = {
        {{"Content-Type", 12U}, {"text/plain", 10U}}
    };
    static constexpr std::string_view kExtCss =
        "@font-face { font-family: 'ExtSheetFont'; src: url('ext.woff2') format('woff2'); }";
    static constexpr std::string_view kDynJs =
        "window.__dynRuns = (window.__dynRuns || 0) + 1;"
        "window.__dynCurOk = !!(document.currentScript && document.currentScript.src.indexOf('dyn.js') >= 0);";
    static constexpr std::string_view kApiResp = "hdr-ok";

    GravityTransportPort transport{};
    transport.user_ctx = &mock_state;
    transport.execute = [](const GravityTransportRequest* req,
                           GravityTransportResponse* out_resp,
                           void* ctx) -> GravityStatus {
        auto* st = static_cast<MockSubresState*>(ctx);
        if (req == nullptr || req->url == nullptr || out_resp == nullptr) return GRAVITY_ERR_INVALID_ARG;
        const GravityStrSpan href = gravity_url_href(req->url);
        const std::string_view url(href.data ? href.data : "", href.length);
        std::string_view body;
        GravityHttpHeaderView* hdrs = kTxtHdrs;
        if (url.find("ext.css") != std::string_view::npos) {
            body = kExtCss;
            hdrs = kCssHdrs;
        } else if (url.find("dyn.js") != std::string_view::npos) {
            body = kDynJs;
            hdrs = kJsHdrs;
        } else if (url.find("/api/ping") != std::string_view::npos) {
            for (size_t i = 0U; i < req->header_count; ++i) {
                const std::string_view hn(req->headers[i].name.data ? req->headers[i].name.data : "",
                                          req->headers[i].name.length);
                const std::string_view hv(req->headers[i].value.data ? req->headers[i].value.data : "",
                                          req->headers[i].value.length);
                if ((hn == "X-Gravity-Test" || hn == "x-gravity-test") && hv == "42") {
                    st->saw_custom_fetch_header = true;
                }
            }
            body = kApiResp;
            hdrs = kTxtHdrs;
        } else {
            out_resp->status_code = GRAVITY_HTTP_STATUS_NOT_FOUND;
            return GRAVITY_OK;
        }
        out_resp->status_code = GRAVITY_HTTP_STATUS_OK;
        out_resp->headers = hdrs;
        out_resp->header_count = 1U;
        out_resp->body = reinterpret_cast<uint8_t*>(const_cast<char*>(body.data()));
        out_resp->body_len = body.size();
        out_resp->release = nullptr;
        out_resp->release_ctx = nullptr;
        return GRAVITY_OK;
    };

    static constexpr uint32_t kVpW = 400U;
    static constexpr uint32_t kVpH = 300U;
    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kVpW;
    cfg.viewport_height = kVpH;
    cfg.script_port = qjs.port();
    cfg.transport = transport;
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    static constexpr std::string_view kHtml =
        "<!doctype html><html><head>"
        "<link id='ext_lnk' rel='stylesheet' media='screen' href='https://js.local/ext.css'>"
        "</head><body>"
        "<svg id='s_el' xmlns='http://www.w3.org/2000/svg'></svg>"
        "<script>"
        "const rsStates = [document.readyState];"
        "document.addEventListener('readystatechange', () => rsStates.push(document.readyState));"
        "let dclFired = false, loadFired = false;"
        "document.addEventListener('DOMContentLoaded', () => { dclFired = true; });"
        "window.addEventListener('load', () => { loadFired = true; });"
        /* 1. Live WHATWG URL + URLSearchParams mutation sync + URL.canParse */
        "const u = new URL('https://example.org/p?a=1&b=2#h');"
        "u.searchParams.set('a', '9'); u.searchParams.append('c', '3');"
        "const urlSync1 = u.search === '?a=9&b=2&c=3' && u.href.indexOf('?a=9&b=2&c=3#h') >= 0;"
        "u.search = '?x=7';"
        "const urlSync2 = u.searchParams.get('x') === '7' && u.searchParams.get('a') === null;"
        "const urlCanParse = URL.canParse('https://a.test/') === true && URL.canParse('::bad::') === false;"
        /* 2. Real window.matchMedia on 400x300 viewport */
        "const mmOk = window.matchMedia('(min-width: 300px)').matches === true && "
        "             window.matchMedia('(min-width: 900px)').matches === false;"
        /* 3. SVG 2 §5.1.2 geometry factory methods */
        "const svg = document.getElementById('s_el');"
        "const sr = svg.createSVGRect(), sp = svg.createSVGPoint(), sm = svg.createSVGMatrix();"
        "const svgOk = sr && typeof sr.width === 'number' && sp && typeof sp.x === 'number' && sm && sm.a === 1 && sm.d === 1;"
        /* 4. HTMLLinkElement.media, HTMLScriptElement.src, dynamic <script> single-execution guard */
        "const lnkOk = document.getElementById('ext_lnk').media === 'screen';"
        "const ds = document.createElement('script');"
        "ds.src = 'https://js.local/dyn.js';"
        "document.head.appendChild(ds);"
        "document.body.appendChild(ds);" /* re-insertion must NOT re-execute */
        "const ff = new FontFace('FmtFont', \"url('x.woff2') format('woff2')\");"
        /* 5. ECMA-402 Date.prototype.toLocaleDateString options */
        "const dStr = new Date(2026, 11, 31).toLocaleDateString('en-US', { month: 'long', day: 'numeric' });"
        "const dateOk = dStr === 'December 31';"
        /* 6. fetch() request headers forwarding */
        "let fetchText = '';"
        "fetch('https://js.local/api/ping', { headers: { 'X-Gravity-Test': '42' } })"
        "  .then(r => r.text()).then(t => { fetchText = t; });"
        "window.addEventListener('load', () => {"
        "  const dynOk = window.__dynRuns === 1 && window.__dynCurOk === true && ds.src === 'https://js.local/dyn.js';"
        "  let extFontFound = false;"
        "  document.fonts.forEach(f => { if (f.family === 'ExtSheetFont') extFontFound = true; });"
        "  const fontOk = extFontFound && ff.family === 'FmtFont';"
        "  const rsOk = rsStates[0] === 'loading' && document.readyState === 'complete' && dclFired && loadFired;"
        "  console.log([urlSync1, urlSync2, urlCanParse, mmOk, svgOk, lnkOk, dynOk, fontOk, dateOk, rsOk, fetchText === 'hdr-ok'].join('|'));"
        "});"
        "</script></body></html>";

    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://js.local/parity.html") == GRAVITY_OK);
    (void)gravity_page_tick(page.handle(), 16U);
    GRAVITY_TEST_CHECK(qjs.last_error().empty());
    GRAVITY_TEST_CHECK(mock_state.saw_custom_fetch_header);
    const std::string_view log = qjs.console_log();
    constexpr std::string_view kExpected =
        "true|true|true|true|true|true|true|true|true|true|true";
    if (log.find(kExpected) == std::string_view::npos) {
        std::fprintf(stderr, "visual_parity console: %.*s\n", static_cast<int>(log.size()), log.data());
    }
    GRAVITY_TEST_CHECK(log.find(kExpected) != std::string_view::npos);
    return 0;
}

int test_visual_parity_90_esm_import_meta_tla_console_ce_and_xhr() {
    static constexpr uint32_t kVpW = 200U;
    static constexpr uint32_t kVpH = 120U;
    static constexpr uint32_t kTickMs = 16U;
    static constexpr uint16_t kHttpOk = 200U;
    static constexpr uint32_t kMockImgDim = 2U;
    static constexpr size_t kRgbaStride = 4U;
    static constexpr uint8_t kGreenMin = 180U;
    static constexpr uint8_t kOtherMax = 40U;

    gravity::QuickJsRuntime qjs;
    GRAVITY_TEST_CHECK(qjs.valid());

    struct MockState {
        std::string main_js;
        std::string dep_js;
        std::string chunk_js;
        std::string api_a;
        std::string api_b;
        std::string fail_js;
        std::string img_payload;
        bool saw_svg_current_color_attr = false;
        bool saw_shadow_dynamic_img = false;
    } ms;
    ms.dep_js = "export const depUrl = import.meta.url; export const val = 21;";
    ms.chunk_js = "export const mult = 2;";
    ms.main_js =
        "import { depUrl, val } from './dep.js';\n"
        "console.debug('dbg-ok'); console.trace('tr-ok'); console.assert(true, 'no');\n"
        "const dyn = await import('./chunk.js');\n"
        "const resolved = import.meta.resolve('./dep.js');\n"
        "window.__esmRes = [import.meta.url.endsWith('/app/main.js'), depUrl.endsWith('/app/dep.js'), resolved === depUrl, val * dyn.mult === 42].join(',');\n";
    ms.api_a = "{\"k\":\"A\"}";
    ms.api_b = "{\"k\":\"B\"}";
    ms.fail_js = "await Promise.resolve(); throw new Error('esm-tla-boom');";
    ms.img_payload = "MOCK_GREEN_IMG";

    GravityImageDecoderPort mock_img{};
    mock_img.user_ctx = &ms;
    mock_img.decode_image = [](const uint8_t* bytes,
                               size_t len,
                               uint32_t* out_w,
                               uint32_t* out_h,
                               uint8_t** out_rgba,
                               size_t* out_rgba_len,
                               void* uctx) -> GravityStatus {
        auto* st = static_cast<MockState*>(uctx);
        const std::string_view sv(reinterpret_cast<const char*>(bytes), len);
        if (sv == st->img_payload) {
            st->saw_shadow_dynamic_img = true;
        } else if (sv.find("<svg") != std::string_view::npos &&
                   sv.find("color=\"rgb(0,220,0)\"") != std::string_view::npos) {
            st->saw_svg_current_color_attr = true;
        } else {
            return GRAVITY_ERR_SYNTAX;
        }
        const size_t nbytes = static_cast<size_t>(kMockImgDim) * kMockImgDim * kRgbaStride;
        auto* buf = new uint8_t[nbytes];
        for (size_t i = 0U; i < nbytes; i += kRgbaStride) {
            buf[i] = 0U;
            buf[i + 1U] = 220U;
            buf[i + 2U] = 0U;
            buf[i + 3U] = 255U;
        }
        *out_w = kMockImgDim;
        *out_h = kMockImgDim;
        *out_rgba = buf;
        *out_rgba_len = nbytes;
        return GRAVITY_OK;
    };
    mock_img.free_image = [](uint8_t* rgba, size_t, void*) { delete[] rgba; };

    GravityTransportPort tr{};
    tr.user_ctx = &ms;
    tr.execute = [](const GravityTransportRequest* req, GravityTransportResponse* out_resp, void* uctx) -> GravityStatus {
        const auto* st = static_cast<const MockState*>(uctx);
        const GravityStrSpan hsp = gravity_url_href(req->url);
        const std::string_view u(hsp.data != nullptr ? hsp.data : "", hsp.length);
        std::memset(out_resp, 0, sizeof(*out_resp));
        out_resp->status_code = kHttpOk;
        static const GravityHttpHeaderView kJsHdrs[] = {
            {{"Content-Type", 12U}, {"application/javascript", 22U}},
            {{"Access-Control-Allow-Origin", 27U}, {"*", 1U}},
        };
        static const GravityHttpHeaderView kJsonHdrs[] = {
            {{"Content-Type", 12U}, {"application/json", 16U}},
            {{"Access-Control-Allow-Origin", 27U}, {"*", 1U}},
        };
        static const GravityHttpHeaderView kPngHdrs[] = {
            {{"Content-Type", 12U}, {"image/png", 9U}},
            {{"Access-Control-Allow-Origin", 27U}, {"*", 1U}},
        };
        if (u.find("/app/main.js") != std::string_view::npos) {
            out_resp->headers = const_cast<GravityHttpHeaderView*>(kJsHdrs);
            out_resp->header_count = 2U;
            out_resp->body = reinterpret_cast<uint8_t*>(const_cast<char*>(st->main_js.data()));
            out_resp->body_len = st->main_js.size();
        } else if (u.find("/app/dep.js") != std::string_view::npos) {
            out_resp->headers = const_cast<GravityHttpHeaderView*>(kJsHdrs);
            out_resp->header_count = 2U;
            out_resp->body = reinterpret_cast<uint8_t*>(const_cast<char*>(st->dep_js.data()));
            out_resp->body_len = st->dep_js.size();
        } else if (u.find("/app/chunk.js") != std::string_view::npos) {
            out_resp->headers = const_cast<GravityHttpHeaderView*>(kJsHdrs);
            out_resp->header_count = 2U;
            out_resp->body = reinterpret_cast<uint8_t*>(const_cast<char*>(st->chunk_js.data()));
            out_resp->body_len = st->chunk_js.size();
        } else if (u.find("/app/fail.js") != std::string_view::npos) {
            out_resp->headers = const_cast<GravityHttpHeaderView*>(kJsHdrs);
            out_resp->header_count = 2U;
            out_resp->body = reinterpret_cast<uint8_t*>(const_cast<char*>(st->fail_js.data()));
            out_resp->body_len = st->fail_js.size();
        } else if (u.find("/api/a") != std::string_view::npos) {
            out_resp->headers = const_cast<GravityHttpHeaderView*>(kJsonHdrs);
            out_resp->header_count = 2U;
            out_resp->body = reinterpret_cast<uint8_t*>(const_cast<char*>(st->api_a.data()));
            out_resp->body_len = st->api_a.size();
        } else if (u.find("/api/b") != std::string_view::npos) {
            out_resp->headers = const_cast<GravityHttpHeaderView*>(kJsonHdrs);
            out_resp->header_count = 2U;
            out_resp->body = reinterpret_cast<uint8_t*>(const_cast<char*>(st->api_b.data()));
            out_resp->body_len = st->api_b.size();
        } else if (u.find("/pimg/green") != std::string_view::npos) {
            out_resp->headers = const_cast<GravityHttpHeaderView*>(kPngHdrs);
            out_resp->header_count = 2U;
            out_resp->body = reinterpret_cast<uint8_t*>(const_cast<char*>(st->img_payload.data()));
            out_resp->body_len = st->img_payload.size();
        } else {
            out_resp->status_code = 404U;
        }
        return GRAVITY_OK;
    };

    /* 1. ES module import.meta + TLA + dynamic import + non-reentrant customElements.define +
          XHR withCredentials & parallel async fetch + Shadow DOM dynamic <img> & currentColor <svg> */
    {
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = kVpW;
        cfg.viewport_height = kVpH;
        cfg.script_port = qjs.port();
        cfg.transport = tr;
        cfg.image_port = mock_img;
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());

        static constexpr std::string_view kHtml =
            "<!doctype html><html><body style='margin:0;background:#000000;'>"
            "<x-card id='card' style='display:block;color:rgb(0,220,0);'></x-card>"
            "<script type='module' src='https://app.local/app/main.js'></script>"
            "<script>"
            "const order = [];"
            "customElements.whenDefined('x-card').then(() => order.push('whenDefined'));"
            "class XCard extends HTMLElement {"
            "  connectedCallback() {"
            "    const sr = this.attachShadow({ mode: 'open' });"
            "    sr.innerHTML = \"<img src='/pimg/green' width='40' height='40' style='position:absolute;left:0;top:0;width:40px;height:40px;'>\" +"
            "      \"<svg xmlns='http://www.w3.org/2000/svg' width='40' height='40' viewBox='0 0 40 40' style='position:absolute;left:60px;top:0;width:40px;height:40px;'><rect x='0' y='0' width='40' height='40' fill='currentColor'/></svg>\";"
            "  }"
            "}"
            "customElements.define('x-card', XCard);"
            "order.push('after-define');"
            "const xhrA = new XMLHttpRequest(), xhrB = new XMLHttpRequest();"
            "const xhrMetaOk = ('withCredentials' in xhrA) && XMLHttpRequest.DONE === 4 && xhrA.DONE === 4;"
            "let gotA = '', gotB = '', logged = false;"
            "function maybeLog() {"
            "  if (!logged && gotA && gotB && window.__esmRes) {"
            "    logged = true;"
            "    console.log([window.__esmRes, order.join('>'), xhrMetaOk, gotA + gotB].join('|'));"
            "  }"
            "}"
            "xhrA.onload = () => { gotA = JSON.parse(xhrA.responseText).k; maybeLog(); };"
            "xhrB.onload = () => { gotB = JSON.parse(xhrB.responseText).k; maybeLog(); };"
            "xhrA.open('GET', 'https://app.local/api/a'); xhrA.send();"
            "xhrB.open('GET', 'https://app.local/api/b'); xhrB.send();"
            "setTimeout(maybeLog, 40);"
            "</script></body></html>";

        GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://app.local/index.html") == GRAVITY_OK);
        for (int i = 0; i < 6; ++i) {
            (void)gravity_page_tick(page.handle(), kTickMs);
        }
        GRAVITY_TEST_CHECK(qjs.last_error().empty());
        const std::string_view log = qjs.console_log();
        constexpr std::string_view kExpected = "true,true,true,true|after-define>whenDefined|true|AB";
        if (log.find(kExpected) == std::string_view::npos) {
            std::fprintf(stderr, "visual_parity_90 console: %.*s\n", static_cast<int>(log.size()), log.data());
        }
        GRAVITY_TEST_CHECK(log.find(kExpected) != std::string_view::npos);

        /* Verify both Shadow DOM dynamic <img> (20,20) and <svg fill='currentColor'> (80,20) painted green */
        GRAVITY_TEST_CHECK(gravity_page_render(page.handle()) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(ms.saw_shadow_dynamic_img);
        GRAVITY_TEST_CHECK(ms.saw_svg_current_color_attr);
        size_t fb_len = 0U;
        const uint8_t* px = gravity_framebuffer_pixels(page.framebuffer(), &fb_len);
        GRAVITY_TEST_CHECK(px != nullptr && fb_len == static_cast<size_t>(kVpW) * kVpH * kRgbaStride);
        const size_t img_i = (static_cast<size_t>(20U) * kVpW + 20U) * kRgbaStride;
        const size_t svg_i = (static_cast<size_t>(20U) * kVpW + 80U) * kRgbaStride;
        GRAVITY_TEST_CHECK(px[img_i + 1U] >= kGreenMin && px[img_i] <= kOtherMax && px[img_i + 2U] <= kOtherMax);
        GRAVITY_TEST_CHECK(px[svg_i + 1U] >= kGreenMin && px[svg_i] <= kOtherMax && px[svg_i + 2U] <= kOtherMax);
    }

    /* 2. Rejected top-level-await ES module surfaces its error in last_error() */
    {
        gravity::QuickJsRuntime qjs_err;
        GRAVITY_TEST_CHECK(qjs_err.valid());
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = kVpW;
        cfg.viewport_height = kVpH;
        cfg.script_port = qjs_err.port();
        cfg.transport = tr;
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());
        static constexpr std::string_view kFailHtml =
            "<!doctype html><html><body><script type='module' src='https://app.local/app/fail.js'></script></body></html>";
        GRAVITY_TEST_CHECK(page.load_html(kFailHtml, "https://app.local/fail.html") == GRAVITY_OK);
        GRAVITY_TEST_CHECK(qjs_err.last_error().find("esm-tla-boom") != std::string_view::npos);
    }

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
    GRAVITY_RUN_TEST(test_wave11_12_clone_template_uaf_and_transform_math);
    GRAVITY_RUN_TEST(test_wave17_18_shadow_mask_position_fsa_and_aspect_ratio);
    GRAVITY_RUN_TEST(test_faz_c_animations_url_clip_transform_om_and_commit_styles);
    GRAVITY_RUN_TEST(test_visual_parity_url_ready_state_matchmedia_svg_fonts_and_date);
    GRAVITY_RUN_TEST(test_visual_parity_90_esm_import_meta_tla_console_ce_and_xhr);
    GRAVITY_TEST_SUMMARY();
}
