#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "gravity/adapters/reference_ports.h"
#include "gravity/adapters/script_quickjs.h"
#include "gravity/gravity.hpp"
#ifdef GRAVITY_HAVE_BUILTIN_CODECS
#include "gravity/codecs/codecs.h"
#endif
#include "../unit/test_harness.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;

constexpr uint32_t kViewportW = 800U;
constexpr uint32_t kViewportH = 600U;
constexpr uint32_t kSelfTestViewportW = 400U;
constexpr uint32_t kSelfTestViewportH = 300U;
constexpr uint64_t kTickAdvanceMs = 16ULL;
constexpr size_t kMaxTicksPerTest = 64U;
constexpr size_t kExtraMaxTicksPerTest = 32U;
constexpr int kSelfTestTickCount = 6;
constexpr uint32_t kWorkerThreadCount = 1U;
constexpr size_t kDefaultSamplePerSuite = 25U;
constexpr size_t kMaxWorkersCap = 64U;
constexpr size_t kQuickJsTestMemLimitBytes = 32U * 1024U * 1024U;
constexpr size_t kQuickJsLongTestMemLimitBytes = 128U * 1024U * 1024U;
/* WPT harness defaults: 45 s for normal tests (28-way QuickJS interpreter contention on
   3000+ subtest files), 60 s for `<meta name=timeout content=long>`. */
constexpr uint32_t kWptEvalTimeoutMs = 45000U;
constexpr uint32_t kWptLongEvalTimeoutMs = 60000U;
constexpr uint32_t kWptExtraEvalTimeoutMs = 10000U;
constexpr size_t kExtraWorkerShardSize = 16U;
constexpr uint64_t kExtraPerTestWatchdogMs = 18000ULL;
constexpr uint64_t kSupervisorPollSleepMs = 15ULL;
constexpr size_t kThManifestColCount = 5U;
constexpr size_t kWalLinePrefixLen = 2U;
constexpr size_t kMinWalLineLen = 3U;
constexpr int kDecimalRadix = 10;
#ifdef _WIN32
constexpr DWORD kWin32MaxPathBuf = 32768U;
constexpr DWORD kWin32WatchdogExitCode = 124U;
constexpr DWORD kWin32KillJoinMs = 2000U;
#else
constexpr size_t kPosixExePathBufLen = 4096U;
constexpr int kPosixExecFailExitCode = 127;
#endif
constexpr size_t kHeaderPeekBytes = 8192U;
constexpr size_t kMaxWptDocBytes = 2U * 1024U * 1024U;
constexpr size_t kUtf8BomBytes = 3U;
constexpr uint8_t kUtf8Bom0 = 0xEFU;
constexpr uint8_t kUtf8Bom1 = 0xBBU;
constexpr uint8_t kUtf8Bom2 = 0xBFU;
constexpr size_t kActionPrefixLen = 19U;
constexpr size_t kHrefAttrPrefixLen = 6U;
constexpr size_t kXlinkHrefAttrPrefixLen = 12U;
constexpr size_t kCloseScriptTagLen = 9U;
constexpr size_t kCdataOpenLen = 9U;
constexpr size_t kCdataCloseLen = 3U;
constexpr size_t kSvgWrapReserveExtraBytes = 512U;
constexpr size_t kJsGenReserveExtraBytes = 512U;
constexpr size_t kJsGenReserveDivisor = 4U;
constexpr size_t kMetaMarkerLen = 5U;
constexpr size_t kMetaTimeoutPrefixLen = 8U;
constexpr size_t kMetaScriptPrefixLen = 7U;
constexpr size_t kXmlDeclEndLen = 2U;
constexpr size_t kHtmlCommentOpenLen = 4U;
constexpr size_t kHtmlCommentCloseLen = 3U;
constexpr size_t kScriptTagLocalNameLen = 6U;
constexpr std::string_view kWptResMarker = "__WPT_RES__:";
constexpr std::string_view kActionPrefix = "__GRAVITY_ACTION__:";
constexpr float kTestDefaultTextAdvanceEm = 0.5F;
constexpr float kTestDefaultTextAscentEm = 0.8F;
constexpr float kTestDefaultTextDescentEm = 0.2F;
constexpr std::string_view kAhemFontCss =
    "@font-face { font-family: Ahem; src: local('Ahem'); }\n";
constexpr std::string_view kTestDriverRealShimJs =
    "(function(g){\n"
    "  if (g.__gravityTestDriverInstalled) return;\n"
    "  g.__gravityTestDriverInstalled = true;\n"
    "  function elemCenter(el){\n"
    "    if (el && typeof el.getBoundingClientRect === 'function'){\n"
    "      const r = el.getBoundingClientRect();\n"
    "      return { x: (r.left || 0) + (r.width || 0) * 0.5, y: (r.top || 0) + (r.height || 0) * 0.5 };\n"
    "    }\n"
    "    return { x: 1, y: 1 };\n"
    "  }\n"
    "  function _GravityActions(){\n"
    "    this._ops = [];\n"
    "    this._curX = 0;\n"
    "    this._curY = 0;\n"
    "  }\n"
    "  _GravityActions.prototype.addPointer = function(){ return this; };\n"
    "  _GravityActions.prototype.addKeyboard = function(){ return this; };\n"
    "  _GravityActions.prototype.addWheel = function(){ return this; };\n"
    "  _GravityActions.prototype.addTick = function(){ return this; };\n"
    "  _GravityActions.prototype.pause = function(){ return this; };\n"
    "  _GravityActions.prototype.pointerMove = function(x, y, opts){\n"
    "    let ox = 0, oy = 0;\n"
    "    if (opts && opts.origin && typeof opts.origin === 'object'){\n"
    "      const c = elemCenter(opts.origin); ox = c.x; oy = c.y;\n"
    "    } else if (opts && opts.origin === 'pointer'){\n"
    "      ox = this._curX; oy = this._curY;\n"
    "    }\n"
    "    this._curX = (Number(x) || 0) + ox;\n"
    "    this._curY = (Number(y) || 0) + oy;\n"
    "    this._ops.push(['pointerMove', this._curX, this._curY]);\n"
    "    return this;\n"
    "  };\n"
    "  _GravityActions.prototype.pointerDown = function(opts){\n"
    "    const btn = (opts && typeof opts.button === 'number') ? opts.button : 0;\n"
    "    this._ops.push(['pointerDown', btn, 0]);\n"
    "    return this;\n"
    "  };\n"
    "  _GravityActions.prototype.pointerUp = function(opts){\n"
    "    const btn = (opts && typeof opts.button === 'number') ? opts.button : 0;\n"
    "    this._ops.push(['pointerUp', btn, 0]);\n"
    "    return this;\n"
    "  };\n"
    "  _GravityActions.prototype.keyDown = function(k){\n"
    "    this._ops.push(['keyDown', String(k || ''), '']);\n"
    "    return this;\n"
    "  };\n"
    "  _GravityActions.prototype.keyUp = function(k){\n"
    "    this._ops.push(['keyUp', String(k || ''), '']);\n"
    "    return this;\n"
    "  };\n"
    "  _GravityActions.prototype.scroll = function(x, y, dx, dy){\n"
    "    this._ops.push(['scroll', (Number(dx) || 0), (Number(dy) || 0), (Number(x) || 0), (Number(y) || 0)]);\n"
    "    return this;\n"
    "  };\n"
    "  _GravityActions.prototype.send = function(){\n"
    "    for (const op of this._ops){\n"
    "      console.log('__GRAVITY_ACTION__:' + op.join(':'));\n"
    "    }\n"
    "    this._ops = [];\n"
    "    return Promise.resolve();\n"
    "  };\n"
    "  const td = g.test_driver || {};\n"
    "  td.Actions = _GravityActions;\n"
    "  td.click = function(el){\n"
    "    const c = elemCenter(el);\n"
    "    if (el && typeof el.focus === 'function'){ try { el.focus(); } catch(_){} }\n"
    "    console.log('__GRAVITY_ACTION__:pointerMove:' + c.x + ':' + c.y);\n"
    "    console.log('__GRAVITY_ACTION__:pointerDown:0:0');\n"
    "    console.log('__GRAVITY_ACTION__:pointerUp:0:0');\n"
    "    if (el && typeof el.click === 'function'){ try { el.click(); } catch(_){} }\n"
    "    return Promise.resolve();\n"
    "  };\n"
    "  td.send_keys = function(el, keys){\n"
    "    if (el && typeof el.focus === 'function'){ try { el.focus(); } catch(_){} }\n"
    "    const s = String(keys || '');\n"
    "    for (let i = 0; i < s.length; ++i){\n"
    "      const ch = s[i];\n"
    "      console.log('__GRAVITY_ACTION__:keyDown:' + ch + ':');\n"
    "      console.log('__GRAVITY_ACTION__:keyUp:' + ch + ':');\n"
    "    }\n"
    "    return Promise.resolve();\n"
    "  };\n"
    "  td.bless = function(_intent, action){\n"
    "    try { return Promise.resolve(typeof action === 'function' ? action() : undefined); }\n"
    "    catch(e){ return Promise.reject(e); }\n"
    "  };\n"
    "  td.action_sequence = function(actions){\n"
    "    const a = new _GravityActions();\n"
    "    for (const src of (actions || [])){\n"
    "      if (!src || !src.actions) continue;\n"
    "      for (const op of src.actions){\n"
    "        if (op.type === 'pointerMove') a.pointerMove(op.x, op.y, op);\n"
    "        else if (op.type === 'pointerDown') a.pointerDown(op);\n"
    "        else if (op.type === 'pointerUp') a.pointerUp(op);\n"
    "        else if (op.type === 'keyDown') a.keyDown(op.value);\n"
    "        else if (op.type === 'keyUp') a.keyUp(op.value);\n"
    "        else if (op.type === 'scroll') a.scroll(op.x, op.y, op.deltaX, op.deltaY);\n"
    "      }\n"
    "    }\n"
    "    return a.send();\n"
    "  };\n"
    "  td.set_permission = function(){ return Promise.resolve(); };\n"
    "  td.delete_all_cookies = function(){ return Promise.resolve(); };\n"
    "  td.freeze = function(){ return Promise.resolve(); };\n"
    "  td.minimize_window = function(){ return Promise.resolve({ x:0, y:0, width:800, height:600 }); };\n"
    "  td.set_window_rect = function(r){ return Promise.resolve(Object.assign({ x:0, y:0, width:800, height:600 }, r || {})); };\n"
    "  td.get_window_rect = function(){ return Promise.resolve({ x:0, y:0, width:800, height:600 }); };\n"
    "  g.test_driver = td;\n"
    "  g.test_driver_internal = Object.assign(g.test_driver_internal || {}, {\n"
    "    in_automation: true,\n"
    "    click: td.click,\n"
    "    send_keys: td.send_keys,\n"
    "    action_sequence: td.action_sequence,\n"
    "    set_permission: td.set_permission,\n"
    "    delete_all_cookies: td.delete_all_cookies,\n"
    "    set_window_rect: td.set_window_rect,\n"
    "    get_window_rect: td.get_window_rect\n"
    "  });\n"
    "})(globalThis);\n";

struct WptSuiteDef {
    const char* name;
    const char* rel_dir;
    bool is_core;
};

constexpr WptSuiteDef kSuites[] = {
    {"dom", "dom", true},
    {"html", "html/syntax/parsing", true},
    {"fetch", "fetch", true},
    {"css", "css", true},
    {"url", "url", false},
    {"compat", "compat", false},
    {"html-embedded", "html/semantics/embedded-content", false},
    {"html-forms", "html/semantics/forms", false},
    {"svg", "svg", false},
};

bool read_file_bytes(const fs::path& p, std::string& out) {
    std::ifstream ifs(p, std::ios::binary);
    if (!ifs.is_open()) return false;
    std::ostringstream oss;
    oss << ifs.rdbuf();
    out = oss.str();
    return true;
}

struct VirtualWptTransportCtx {
    fs::path wpt_root;
    std::string shim_js;
    std::string current_dir_rel;
    bool enable_real_testdriver = false;
};

std::string path_to_utf8(const fs::path& p) {
    const std::u8string u8 = p.generic_u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

fs::path utf8_to_path(std::string_view sv) {
    std::u8string u8;
    u8.resize(sv.size());
    if (!sv.empty()) std::memcpy(u8.data(), sv.data(), sv.size());
    return fs::path(u8);
}

struct StoredVfsResp {
    std::string body;
    std::string ct;
    std::vector<std::string> hdr_names;
    std::vector<std::string> hdr_vals;
    std::vector<GravityHttpHeaderView> hdr_views;
};

constexpr std::string_view kCheckLayoutShimJs =
    "(function(g){\n"
    "  function numAttr(el, a){ const v=el.getAttribute(a); return v!==null ? Number(v) : null; }\n"
    "  function offsetRel(el){ return { x: el.offsetLeft || 0, y: el.offsetTop || 0 }; }\n"
    "  function totalPos(el){ let x=0, y=0, cur=el; while(cur && cur.nodeType===1){ x += (cur.offsetLeft||0); y += (cur.offsetTop||0); cur = cur.offsetParent; } return {x, y}; }\n"
    "  function checkEl(el){\n"
    "    const checks = [\n"
    "      ['data-expected-width', () => el.offsetWidth],\n"
    "      ['data-expected-height', () => el.offsetHeight],\n"
    "      ['data-expected-client-width', () => el.clientWidth],\n"
    "      ['data-expected-client-height', () => el.clientHeight],\n"
    "      ['data-expected-scroll-width', () => el.scrollWidth],\n"
    "      ['data-expected-scroll-height', () => el.scrollHeight],\n"
    "      ['data-total-x', () => totalPos(el).x],\n"
    "      ['data-total-y', () => totalPos(el).y],\n"
    "      ['data-offset-x', () => offsetRel(el).x],\n"
    "      ['data-offset-y', () => offsetRel(el).y]\n"
    "    ];\n"
    "    for(const [attr, fn] of checks){\n"
    "      const exp = numAttr(el, attr);\n"
    "      if(exp !== null){\n"
    "        const act = fn();\n"
    "        assert_approx_equals(act, exp, 1, el.tagName + ' ' + attr);\n"
    "      }\n"
    "    }\n"
    "    const disp = el.getAttribute('data-expected-display');\n"
    "    if(disp !== null && g.getComputedStyle){\n"
    "      assert_equals(g.getComputedStyle(el).display, disp, el.tagName + ' display');\n"
    "    }\n"
    "  }\n"
    "  g.checkLayout = function(selectorList, callDone){\n"
    "    const list = Array.isArray(selectorList) ? selectorList : [selectorList];\n"
    "    for(const sel of list){\n"
    "      const nodes = document.querySelectorAll(String(sel));\n"
    "      for(let i=0;i<nodes.length;i++){\n"
    "        const root = nodes[i];\n"
    "        test(() => {\n"
    "          checkEl(root);\n"
    "          const desc = root.querySelectorAll('[data-expected-width],[data-expected-height],[data-expected-client-width],[data-expected-client-height],[data-expected-scroll-width],[data-expected-scroll-height],[data-offset-x],[data-offset-y],[data-total-x],[data-total-y],[data-expected-display]');\n"
    "          for(let j=0;j<desc.length;j++) checkEl(desc[j]);\n"
    "        }, String(sel) + ' ' + (i+1));\n"
    "      }\n"
    "    }\n"
    "    if (callDone && typeof g.done === 'function') g.done();\n"
    "  };\n"
    "})(globalThis);\n";

constexpr std::string_view kHtmlCommonShimJs =
    "function newHTMLDocument(){ return document.implementation.createHTMLDocument(''); }\n"
    "function inDocument(doc, tag){ return !!(doc && doc.querySelector && doc.querySelector(tag)); }\n"
    "function newContext(){ return { iframes: [] }; }\n"
    "function newRenderedHTMLDocument(ctx){ const f=document.createElement('iframe'); f.style.display='none'; (document.body||document.documentElement).appendChild(f); if(ctx&&ctx.iframes) ctx.iframes.push(f); return f.contentDocument; }\n"
    "function cleanContext(ctx){ if(ctx&&ctx.iframes) for(const f of ctx.iframes) if(f.parentNode) f.parentNode.removeChild(f); }\n"
    "function testInIFrame(pageUrl, testFn, title){\n"
    "  async_test(t => {\n"
    "    const f = document.createElement('iframe');\n"
    "    f.src = pageUrl;\n"
    "    f.onload = t.step_func_done(() => { if(testFn) testFn({ iframes: [f], document: document }, f); });\n"
    "    (document.body || document.documentElement).appendChild(f);\n"
    "  }, title || pageUrl);\n"
    "}\n"
    "var HTML5_INPUT_TYPES = ['hidden','text','search','tel','url','email','password','date','month','week','time','datetime-local','number','range','color','checkbox','radio','file','submit','image','reset','button'];\n"
    "var HTML5_ELEMENTS = ['html','head','title','base','link','meta','style','body','article','section','nav','aside','h1','h2','h3','h4','h5','h6','header','footer','address','p','hr','pre','blockquote','ol','ul','li','dl','dt','dd','figure','figcaption','main','div','a','em','strong','small','s','cite','q','dfn','abbr','data','time','code','var','samp','kbd','sub','sup','i','b','u','mark','ruby','rb','rt','rtc','rp','bdi','bdo','span','br','wbr','ins','del','img','iframe','embed','object','param','video','audio','source','track','canvas','map','area','svg','math','table','caption','colgroup','col','tbody','thead','tfoot','tr','td','th','form','label','input','button','select','datalist','optgroup','option','textarea','output','progress','meter','fieldset','legend','details','summary','dialog','script','noscript','template','slot'];\n"
    "var HTML5_VOID_ELEMENTS = ['area','base','br','col','embed','hr','img','input','link','meta','param','source','track','wbr'];\n"
    "function isVoidElement(name){ return HTML5_VOID_ELEMENTS.indexOf(String(name||'').toLowerCase()) >= 0; }\n"
    "function isTemplateElement(el){ return !!(el && el.tagName && el.tagName.toLowerCase()==='template'); }\n";

constexpr std::string_view kRenderingUtilsShimJs =
    "function waitForAtLeastOneFrame(){ return new Promise(r => requestAnimationFrame(() => requestAnimationFrame(r))); }\n";

constexpr std::string_view kGcShimJs =
    "function garbageCollect(){ return Promise.resolve(); }\n";

constexpr std::string_view kAutofocusUtilsShimJs =
    "function waitUntilStableAutofocusState(){ return new Promise(r => requestAnimationFrame(() => requestAnimationFrame(() => setTimeout(r, 0)))); }\n";

constexpr std::string_view kUtilsShimJs =
    "function token(){ return 'xxxxxxxx-xxxx-4xxx-yxxx-xxxxxxxxxxxx'.replace(/[xy]/g, c => { const r=(Math.random()*16)|0; return (c==='x'?r:(r&3|8)).toString(16); }); }\n";

constexpr std::string_view kHostInfoShimJs =
    "function get_host_info(){ return { ORIGIN:'https://wpt.test', HTTP_ORIGIN:'http://wpt.test', HTTPS_ORIGIN:'https://wpt.test', REMOTE_ORIGIN:'https://www1.wpt.test', HTTP_REMOTE_ORIGIN:'http://www1.wpt.test', HTTPS_REMOTE_ORIGIN:'https://www1.wpt.test', UNAUTHENTICATED_ORIGIN:'http://wpt.test' }; }\n";

constexpr std::string_view kWebIdlParserShimJs =
    "globalThis.WebIDL2 = {\n"
    "  parse(str){\n"
    "    const defs = [];\n"
    "    const re = /(interface|dictionary|callback\\s+interface|namespace)\\s+([A-Za-z_][A-Za-z0-9_]*)\\s*(?::\\s*([A-Za-z_][A-Za-z0-9_]*))?\\s*\\{([^}]*)\\}/g;\n"
    "    let m;\n"
    "    while ((m = re.exec(String(str || ''))) !== null) {\n"
    "      const kind = m[1].replace(/\\s+/g, ' '), name = m[2], inheritance = m[3] || null, body = m[4] || '';\n"
    "      const members = [];\n"
    "      for (const line of body.split(';')) {\n"
    "        const s = line.trim(); if (!s || s.startsWith('//')) continue;\n"
    "        const attrM = s.match(/(?:readonly\\s+)?attribute\\s+\\S+\\s+([A-Za-z_][A-Za-z0-9_]*)$/);\n"
    "        if (attrM) { members.push({ type: 'attribute', name: attrM[1] }); continue; }\n"
    "        const opM = s.match(/(static\\s+)?\\S+\\s+([A-Za-z_][A-Za-z0-9_]*)\\s*\\(/);\n"
    "        if (opM) { members.push({ type: 'operation', name: opM[2], special: opM[1] ? 'static' : '' }); }\n"
    "      }\n"
    "      defs.push({ type: kind, name, inheritance, members });\n"
    "    }\n"
    "    return defs;\n"
    "  }\n"
    "};\n";

constexpr std::string_view kSvgAnimationTestCaseShimJs =
    "(function(g){\n"
    "  g.SVGNS = 'http://www.w3.org/2000/svg';\n"
    "  g.XLINKNS = 'http://www.w3.org/1999/xlink';\n"
    "  g.createSVGElement = function(name){ return document.createElementNS(g.SVGNS, String(name)); };\n"
    "  g.createSVGTestCase = function(){\n"
    "    if (!g.rootSVGElement) g.rootSVGElement = document.querySelector('svg');\n"
    "    return g.rootSVGElement;\n"
    "  };\n"
    "  function parseRgb(str){\n"
    "    const s = String(str || '').trim().toLowerCase();\n"
    "    const m = s.match(/rgba?\\(\\s*([0-9.]+)\\s*,\\s*([0-9.]+)\\s*,\\s*([0-9.]+)/);\n"
    "    if (m) return [Number(m[1]), Number(m[2]), Number(m[3])];\n"
    "    if (s.startsWith('#') && (s.length === 7 || s.length === 4)){\n"
    "      if (s.length === 4) return [parseInt(s[1]+s[1],16), parseInt(s[2]+s[2],16), parseInt(s[3]+s[3],16)];\n"
    "      return [parseInt(s.slice(1,3),16), parseInt(s.slice(3,5),16), parseInt(s.slice(5,7),16)];\n"
    "    }\n"
    "    return null;\n"
    "  }\n"
    "  g.expectColor = function(el, r, gr, b, prop){\n"
    "    const p = prop || 'color';\n"
    "    const cs = g.getComputedStyle ? g.getComputedStyle(el) : null;\n"
    "    const val = cs ? (cs.getPropertyValue ? cs.getPropertyValue(p) : cs[p]) : '';\n"
    "    const rgb = parseRgb(val);\n"
    "    assert_true(rgb !== null, p + ' should parse as rgb, got ' + val);\n"
    "    const eps = typeof g.epsilon === 'number' ? g.epsilon : 2;\n"
    "    assert_approx_equals(rgb[0], r, eps, p + '.r');\n"
    "    assert_approx_equals(rgb[1], gr, eps, p + '.g');\n"
    "    assert_approx_equals(rgb[2], b, eps, p + '.b');\n"
    "  };\n"
    "  g.expectFillColor = function(el, r, gr, b){ g.expectColor(el, r, gr, b, 'fill'); };\n"
    "  g.expectStrokeColor = function(el, r, gr, b){ g.expectColor(el, r, gr, b, 'stroke'); };\n"
    "  g.smil_async_test = function(fn, name){\n"
    "    return async_test(function(t){\n"
    "      const run = t.step_func(function(){\n"
    "        const svg = g.rootSVGElement || document.querySelector('svg');\n"
    "        if (svg) {\n"
    "          g.rootSVGElement = svg;\n"
    "          if (typeof svg.pauseAnimations === 'function') svg.pauseAnimations();\n"
    "        }\n"
    "        fn(t);\n"
    "      });\n"
    "      if (document.readyState === 'complete') queueMicrotask(run);\n"
    "      else window.addEventListener('load', run);\n"
    "    }, name || document.title || 'SMIL animation test');\n"
    "  };\n"
    "  g.runAnimationTest = function(t, expectedValues){\n"
    "    const svg = g.rootSVGElement || document.querySelector('svg');\n"
    "    if (svg && typeof svg.pauseAnimations === 'function') svg.pauseAnimations();\n"
    "    if (!g.animationStartsImmediately && typeof g.executeTest === 'function'){\n"
    "      t.step(g.executeTest);\n"
    "    }\n"
    "    const list = Array.isArray(expectedValues) ? expectedValues : [];\n"
    "    for (let i = 0; i < list.length; ++i){\n"
    "      const entry = list[i];\n"
    "      if (!Array.isArray(entry) || entry.length < 3) continue;\n"
    "      const timeSec = Number(entry[1]) || 0;\n"
    "      const sampleCb = entry[2];\n"
    "      if (svg && typeof svg.setCurrentTime === 'function') svg.setCurrentTime(timeSec);\n"
    "      if (typeof sampleCb === 'function') t.step(sampleCb);\n"
    "    }\n"
    "    t.done();\n"
    "  };\n"
    "})(globalThis);\n";

constexpr std::string_view kCanvasTestsShimJs =
    "(function(g){\n"
    "  let deferred = false;\n"
    "  g.deferTest = function(){ deferred = true; };\n"
    "  g._assert = function(cond, msg){ assert_true(!!cond, msg); };\n"
    "  g._assertSame = function(a, b, da, db){ assert_equals(a, b, (da || '') + ' === ' + (db || '')); };\n"
    "  g._assertDifferent = function(a, b, da, db){ assert_not_equals(a, b, (da || '') + ' !== ' + (db || '')); };\n"
    "  g._getPixel = function(canvas, x, y){\n"
    "    const ctx = canvas && canvas.getContext ? canvas.getContext('2d') : null;\n"
    "    if (!ctx || !ctx.getImageData) return [0, 0, 0, 0];\n"
    "    return ctx.getImageData(x, y, 1, 1).data;\n"
    "  };\n"
    "  g._assertPixel = function(canvas, x, y, r, gr, b, a){\n"
    "    const d = g._getPixel(canvas, x, y);\n"
    "    assert_equals(d[0], r, 'pixel R');\n"
    "    assert_equals(d[1], gr, 'pixel G');\n"
    "    assert_equals(d[2], b, 'pixel B');\n"
    "    assert_equals(d[3], a, 'pixel A');\n"
    "  };\n"
    "  g._assertPixelApprox = function(canvas, x, y, r, gr, b, a, tol){\n"
    "    const d = g._getPixel(canvas, x, y);\n"
    "    const e = Number(tol) || 0;\n"
    "    assert_approx_equals(d[0], r, e, 'pixel R');\n"
    "    assert_approx_equals(d[1], gr, e, 'pixel G');\n"
    "    assert_approx_equals(d[2], b, e, 'pixel B');\n"
    "    assert_approx_equals(d[3], a, e, 'pixel A');\n"
    "  };\n"
    "  g._addTest = function(fn, opts){\n"
    "    const run = function(){\n"
    "      const testObj = g.t;\n"
    "      const body = function(){\n"
    "        const canvas = document.getElementById('c');\n"
    "        const ctx = (canvas && canvas.getContext) ? canvas.getContext('2d', opts) : null;\n"
    "        fn(canvas, ctx);\n"
    "        if (!deferred && testObj && typeof testObj.done === 'function') testObj.done();\n"
    "      };\n"
    "      if (testObj && typeof testObj.step === 'function') testObj.step(body);\n"
    "      else body();\n"
    "    };\n"
    "    if (document.readyState === 'complete') queueMicrotask(run);\n"
    "    else window.addEventListener('load', run);\n"
    "  };\n"
    "  function appendCrossOriginImg(src){\n"
    "    const img = document.createElement('img');\n"
    "    img.id = 'yellow.png';\n"
    "    img.className = 'resource';\n"
    "    img.src = src;\n"
    "    (document.body || document.documentElement).appendChild(img);\n"
    "  }\n"
    "  g.addCrossOriginYellowImage = function(){\n"
    "    const hi = (typeof g.get_host_info === 'function') ? g.get_host_info() : { HTTP_REMOTE_ORIGIN: 'http://www1.wpt.test' };\n"
    "    appendCrossOriginImg(hi.HTTP_REMOTE_ORIGIN + '/images/yellow.png');\n"
    "  };\n"
    "  g.addCrossOriginRedirectYellowImage = function(){\n"
    "    const hi = (typeof g.get_host_info === 'function') ? g.get_host_info() : { HTTP_REMOTE_ORIGIN: 'http://www1.wpt.test' };\n"
    "    appendCrossOriginImg('/common/redirect.py?location=' + encodeURIComponent(hi.HTTP_REMOTE_ORIGIN + '/images/yellow.png'));\n"
    "  };\n"
    "})(globalThis);\n";

constexpr std::string_view kIdlHarnessShimJs =
    "const _builtinIdlMembers = {\n"
    "  Observable: { ops:['subscribe','takeUntil','map','filter','take','drop','flatMap','switchMap','catch','finally','inspect','toArray','forEach','every','some','find','first','last','reduce'], statics:['from'], attrs:[] },\n"
    "  Subscriber: { ops:['next','error','complete','addTeardown'], statics:[], attrs:['active','signal'] },\n"
    "  CSSLayerBlockRule: { ops:['insertRule','deleteRule'], statics:[], attrs:['name','cssRules'] },\n"
    "  CSSLayerStatementRule: { ops:[], statics:[], attrs:['nameList'] },\n"
    "  CSSImportRule: { ops:[], statics:[], attrs:['href','media','layerName'] },\n"
    "  CSSScopeRule: { ops:['insertRule','deleteRule'], statics:[], attrs:['start','end','cssRules'] }\n"
    "};\n"
    "class IdlArray {\n"
    "  constructor(){ this._parsed = new Map(); this._deps = new Map(); this._objs = new Map(); }\n"
    "  _ingest(idlStr, dst){\n"
    "    if (!globalThis.WebIDL2 || !idlStr) return;\n"
    "    for (const d of globalThis.WebIDL2.parse(idlStr)) {\n"
    "      if (d && d.name) dst.set(d.name, d);\n"
    "    }\n"
    "  }\n"
    "  add_idls(s){ this._ingest(s, this._parsed); }\n"
    "  add_dependency_idls(s){ this._ingest(s, this._deps); }\n"
    "  add_untested_idls(s){ this._ingest(s, this._deps); }\n"
    "  add_objects(map){ if (!map) return; for (const [k, v] of Object.entries(map)) { this._objs.set(k, Array.isArray(v) ? v : []); } }\n"
    "  test(){\n"
    "    const targets = new Set([...this._parsed.keys(), ...this._objs.keys()]);\n"
    "    for (const iface of targets) {\n"
    "      const exprs = this._objs.get(iface) || [];\n"
    "      const def = this._parsed.get(iface);\n"
    "      const meta = _builtinIdlMembers[iface];\n"
    "      test(() => {\n"
    "        assert_true(iface in globalThis, iface + ' interface must exist on globalThis');\n"
    "        const ctor = globalThis[iface];\n"
    "        assert_equals(typeof ctor, 'function', iface + ' must be callable constructor');\n"
    "        assert_true(typeof ctor.prototype === 'object' && ctor.prototype !== null, iface + '.prototype must exist');\n"
    "        if (meta) {\n"
    "          for (const op of meta.ops) assert_equals(typeof ctor.prototype[op], 'function', iface + '.prototype.' + op);\n"
    "          for (const st of meta.statics) assert_equals(typeof ctor[st], 'function', iface + '.' + st);\n"
    "          for (const at of meta.attrs) assert_true(at in ctor.prototype, iface + '.prototype.' + at);\n"
    "        }\n"
    "        if (def && def.members) {\n"
    "          for (const m of def.members) {\n"
    "            const host = (m.special === 'static') ? ctor : ctor.prototype;\n"
    "            if (m.type === 'operation') assert_equals(typeof host[m.name], 'function', iface + '.' + m.name);\n"
    "            else assert_true(m.name in host, iface + '.' + m.name);\n"
    "          }\n"
    "        }\n"
    "      }, iface + ' interface: existence and properties of interface object');\n"
    "      for (let i = 0; i < exprs.length; i++) {\n"
    "        const expr = exprs[i];\n"
    "        test(() => {\n"
    "          const inst = (0, eval)(expr);\n"
    "          assert_true(inst instanceof globalThis[iface], 'Instance must be instanceof ' + iface);\n"
    "          assert_equals(Object.prototype.toString.call(inst), '[object ' + iface + ']');\n"
    "        }, iface + ' interface object [' + i + ']: ' + expr);\n"
    "      }\n"
    "    }\n"
    "  }\n"
    "}\n"
    "function idl_test(srcs, deps, cb){\n"
    "  return promise_test(async () => {\n"
    "    const arr = new IdlArray();\n"
    "    if (Array.isArray(srcs) && globalThis.fetch) {\n"
    "      for (const s of srcs) {\n"
    "        try { const r = await fetch('/interfaces/' + s + '.idl'); if (r && r.ok) arr.add_idls(await r.text()); } catch(_){}\n"
    "      }\n"
    "    }\n"
    "    if (typeof cb === 'function') await cb(arr, {});\n"
    "    arr.test();\n"
    "  }, 'idl_test setup');\n"
    "}\n";

void vfs_release_resp(GravityTransportResponse* resp, void* ctx) {
    (void)ctx;
    delete static_cast<StoredVfsResp*>(resp != nullptr ? resp->release_ctx : nullptr);
    if (resp != nullptr) {
        resp->body = nullptr;
        resp->body_len = 0U;
        resp->headers = nullptr;
        resp->header_count = 0U;
    }
}

std::string trim_ascii_copy(std::string_view sv) {
    size_t b = 0U, e = sv.size();
    while (b < e && (sv[b] == ' ' || sv[b] == '\t' || sv[b] == '\r' || sv[b] == '\n')) ++b;
    while (e > b && (sv[e - 1U] == ' ' || sv[e - 1U] == '\t' || sv[e - 1U] == '\r' || sv[e - 1U] == '\n')) --e;
    return std::string(sv.substr(b, e - b));
}

static std::string pct_decode_pipe_component(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    constexpr int kHexShift = 4;
    auto hex_nibble = [](char ch) -> int {
        if (ch >= '0' && ch <= '9') return ch - '0';
        if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
        if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
        return -1;
    };
    for (size_t i = 0U; i < raw.size(); ++i) {
        if (raw[i] == '%' && i + 2U < raw.size()) {
            const int hi = hex_nibble(raw[i + 1U]);
            const int lo = hex_nibble(raw[i + 2U]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << kHexShift) | lo));
                i += 2U;
                continue;
            }
        }
        out.push_back(raw[i]);
    }
    return out;
}

void parse_wpt_pipe_headers(std::string_view query, StoredVfsResp& holder) {
    const size_t ppos = query.find("pipe=");
    if (ppos == std::string_view::npos) return;
    std::string_view pval = query.substr(ppos + 5U);
    const size_t amp = pval.find('&');
    if (amp != std::string_view::npos) pval = pval.substr(0U, amp);
    size_t pos = 0U;
    while (pos < pval.size()) {
        const size_t bar = pval.find('|', pos);
        const std::string_view tok = (bar == std::string_view::npos)
                                         ? pval.substr(pos)
                                         : pval.substr(pos, bar - pos);
        pos = (bar == std::string_view::npos) ? pval.size() : (bar + 1U);
        if (tok.starts_with("header(") && tok.ends_with(")")) {
            const std::string_view inner = tok.substr(7U, tok.size() - 8U);
            const size_t comma = inner.find(',');
            if (comma != std::string_view::npos) {
                holder.hdr_names.push_back(trim_ascii_copy(pct_decode_pipe_component(inner.substr(0U, comma))));
                holder.hdr_vals.push_back(trim_ascii_copy(pct_decode_pipe_component(inner.substr(comma + 1U))));
            }
        }
    }
    holder.hdr_views.reserve(holder.hdr_names.size());
    for (size_t i = 0U; i < holder.hdr_names.size(); ++i) {
        holder.hdr_views.push_back(GravityHttpHeaderView{
            GravityStrSpan{holder.hdr_names[i].data(), holder.hdr_names[i].size()},
            GravityStrSpan{holder.hdr_vals[i].data(), holder.hdr_vals[i].size()}});
    }
}

void substitute_wpt_sub_tokens(std::string& s) {
    struct SubRepl {
        std::string_view pat;
        std::string_view val;
    };
    static constexpr std::array<SubRepl, 8U> kRepls = {{
        {"{{hosts[][]}}", "wpt.test"},
        {"{{hosts[alt][]}}", "alt.wpt.test"},
        {"{{hosts[][www]}}", "www.wpt.test"},
        {"{{hosts[][www1]}}", "www1.wpt.test"},
        {"{{ports[http][0]}}", "80"},
        {"{{ports[http][1]}}", "8081"},
        {"{{ports[https][0]}}", "443"},
        {"{{ports[https][1]}}", "8443"},
    }};
    for (const auto& r : kRepls) {
        size_t pos = 0U;
        while ((pos = s.find(r.pat, pos)) != std::string::npos) {
            s.replace(pos, r.pat.size(), r.val);
            pos += r.val.size();
        }
    }
}

std::vector<uint8_t> build_minimal_truetype_font(uint16_t units_per_em,
                                                 int16_t ascender,
                                                 int16_t descender,
                                                 uint16_t advance_0) {
    static constexpr size_t kSfntHdrBytes = 12U;
    static constexpr size_t kTblRecBytes = 16U;
    static constexpr size_t kNumTables = 5U;
    static constexpr size_t kHeadLen = 54U;
    static constexpr size_t kHheaLen = 36U;
    static constexpr size_t kHmtxLen = 4U;
    static constexpr size_t kMaxpLen = 6U;
    static constexpr size_t kCmapLen = 44U;
    auto push16 = [](std::vector<uint8_t>& buf, uint16_t v) {
        buf.push_back(static_cast<uint8_t>((v >> 8U) & 0xFFU));
        buf.push_back(static_cast<uint8_t>(v & 0xFFU));
    };
    auto push32 = [](std::vector<uint8_t>& buf, uint32_t v) {
        buf.push_back(static_cast<uint8_t>((v >> 24U) & 0xFFU));
        buf.push_back(static_cast<uint8_t>((v >> 16U) & 0xFFU));
        buf.push_back(static_cast<uint8_t>((v >> 8U) & 0xFFU));
        buf.push_back(static_cast<uint8_t>(v & 0xFFU));
    };
    const auto pad4 = [](size_t n) -> size_t { return (n + 3U) & ~size_t{3U}; };
    const size_t cmap_off = kSfntHdrBytes + kNumTables * kTblRecBytes;
    const size_t head_off = cmap_off + pad4(kCmapLen);
    const size_t hhea_off = head_off + pad4(kHeadLen);
    const size_t hmtx_off = hhea_off + pad4(kHheaLen);
    const size_t maxp_off = hmtx_off + pad4(kHmtxLen);
    const size_t total_len = maxp_off + pad4(kMaxpLen);

    std::vector<uint8_t> out;
    out.reserve(total_len);
    push32(out, 0x00010000U);
    push16(out, static_cast<uint16_t>(kNumTables));
    push16(out, 64U);
    push16(out, 2U);
    push16(out, 16U);

    struct TblDir { const char tag[4]; size_t off; size_t len; };
    const std::array<TblDir, kNumTables> dirs = {{
        {{'c', 'm', 'a', 'p'}, cmap_off, kCmapLen},
        {{'h', 'e', 'a', 'd'}, head_off, kHeadLen},
        {{'h', 'h', 'e', 'a'}, hhea_off, kHheaLen},
        {{'h', 'm', 't', 'x'}, hmtx_off, kHmtxLen},
        {{'m', 'a', 'x', 'p'}, maxp_off, kMaxpLen},
    }};
    for (const auto& d : dirs) {
        out.insert(out.end(), d.tag, d.tag + 4);
        push32(out, 0U);
        push32(out, static_cast<uint32_t>(d.off));
        push32(out, static_cast<uint32_t>(d.len));
    }
    out.resize(total_len, 0U);

    auto wr16 = [&](size_t off, uint16_t v) {
        out[off] = static_cast<uint8_t>((v >> 8U) & 0xFFU);
        out[off + 1U] = static_cast<uint8_t>(v & 0xFFU);
    };
    auto wr32 = [&](size_t off, uint32_t v) {
        out[off] = static_cast<uint8_t>((v >> 24U) & 0xFFU);
        out[off + 1U] = static_cast<uint8_t>((v >> 16U) & 0xFFU);
        out[off + 2U] = static_cast<uint8_t>((v >> 8U) & 0xFFU);
        out[off + 3U] = static_cast<uint8_t>(v & 0xFFU);
    };

    /* cmap: Platform 3 Encoding 1 Format 4 mapping U+0030 ('0') -> glyph 0 */
    wr16(cmap_off + 2U, 1U);
    wr16(cmap_off + 4U, 3U);
    wr16(cmap_off + 6U, 1U);
    wr32(cmap_off + 8U, 12U);
    const size_t c4 = cmap_off + 12U;
    wr16(c4 + 0U, 4U);
    wr16(c4 + 2U, 32U);
    wr16(c4 + 6U, 4U);
    wr16(c4 + 8U, 4U);
    wr16(c4 + 10U, 1U);
    wr16(c4 + 14U, 0x0030U);
    wr16(c4 + 16U, 0xFFFFU);
    wr16(c4 + 20U, 0x0030U);
    wr16(c4 + 22U, 0xFFFFU);
    wr16(c4 + 24U, static_cast<uint16_t>(-48));
    wr16(c4 + 26U, 1U);

    /* head */
    wr32(head_off + 0U, 0x00010000U);
    wr32(head_off + 12U, 0x5F0F3CF5U);
    wr16(head_off + 18U, units_per_em);

    /* hhea */
    wr32(hhea_off + 0U, 0x00010000U);
    wr16(hhea_off + 4U, static_cast<uint16_t>(ascender));
    wr16(hhea_off + 6U, static_cast<uint16_t>(descender));
    wr16(hhea_off + 34U, 1U);

    /* hmtx */
    wr16(hmtx_off + 0U, advance_0);

    /* maxp */
    wr32(maxp_off + 0U, 0x00010000U);
    wr16(maxp_off + 4U, 1U);
    return out;
}

GravityStatus vfs_transport_execute(const GravityTransportRequest* req,
                                    GravityTransportResponse* out_resp,
                                    void* user_ctx) {
    const auto* ctx = static_cast<const VirtualWptTransportCtx*>(user_ctx);
    if (ctx == nullptr || req == nullptr || req->url == nullptr || out_resp == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    std::memset(out_resp, 0, sizeof(*out_resp));

    const GravityStrSpan path_sp = gravity_url_pathname(req->url);
    std::string url_path(path_sp.data != nullptr ? path_sp.data : "/",
                         path_sp.length > 0U ? path_sp.length : 1U);
    const GravityStrSpan query_sp = gravity_url_search(req->url);
    const std::string_view query_sv(query_sp.data != nullptr ? query_sp.data : "", query_sp.length);

    auto* holder = new StoredVfsResp();
    parse_wpt_pipe_headers(query_sv, *holder);
    if (url_path == "/resources/testharness.js") {
        holder->body = ctx->shim_js;
        holder->ct = "application/javascript";
        out_resp->status_code = GRAVITY_REF_HTTP_OK;
    } else if (url_path == "/resources/testdriver.js" ||
               url_path == "/resources/testdriver-actions.js" ||
               url_path == "/resources/testdriver-vendor.js") {
        holder->body = ctx->enable_real_testdriver ? std::string(kTestDriverRealShimJs)
                                                   : std::string("/* shim */");
        holder->ct = "application/javascript";
        out_resp->status_code = GRAVITY_REF_HTTP_OK;
    } else if (url_path == "/resources/testharnessreport.js" ||
               url_path == "/common/subset-tests-by-key.js") {
        holder->body = "/* shim */";
        holder->ct = "application/javascript";
        out_resp->status_code = GRAVITY_REF_HTTP_OK;
    } else if (url_path.ends_with("/echo-referrer-text.py")) {
        std::string ref_val;
        for (size_t hi = 0U; hi < req->header_count && req->headers != nullptr; ++hi) {
            const GravityStrSpan kn = req->headers[hi].name;
            if (kn.data != nullptr && kn.length == 7U &&
                gravity_str_eq_ascii_ci(kn, {"Referer", 7U}) &&
                req->headers[hi].value.data != nullptr) {
                ref_val.assign(req->headers[hi].value.data, req->headers[hi].value.length);
                break;
            }
        }
        holder->body = std::move(ref_val);
        holder->ct = "text/plain";
        out_resp->status_code = GRAVITY_REF_HTTP_OK;
    } else {
        std::string rel = url_path;
        while (!rel.empty() && rel.front() == '/') rel.erase(rel.begin());
        const fs::path candidate = ctx->wpt_root / utf8_to_path(rel);
        std::error_code ec;
        if (fs::is_regular_file(candidate, ec) && read_file_bytes(candidate, holder->body)) {
            out_resp->status_code = GRAVITY_REF_HTTP_OK;
            if (rel.ends_with(".js")) holder->ct = "application/javascript";
            else if (rel.ends_with(".css")) holder->ct = "text/css";
            else if (rel.ends_with(".html") || rel.ends_with(".htm")) holder->ct = "text/html";
            else if (rel.ends_with(".xhtml")) holder->ct = "application/xhtml+xml";
            else if (rel.ends_with(".xml")) holder->ct = "application/xml";
            else if (rel.ends_with(".svg")) holder->ct = "image/svg+xml";
            else if (rel.ends_with(".ico")) holder->ct = "image/x-icon";
            else if (rel.ends_with(".json")) holder->ct = "application/json";
            else if (rel.ends_with(".txt")) holder->ct = "text/plain";
            else holder->ct = "application/octet-stream";
        } else if (url_path == "/common/dummy.xml") {
            holder->body = "<dummy>Dummy XML document</dummy>";
            holder->ct = "application/xml";
            out_resp->status_code = GRAVITY_REF_HTTP_OK;
        } else if (url_path == "/common/dummy.xhtml") {
            holder->body = "<html xmlns=\"http://www.w3.org/1999/xhtml\"><head><title>Dummy XHTML document</title></head></html>";
            holder->ct = "application/xhtml+xml";
            out_resp->status_code = GRAVITY_REF_HTTP_OK;
        } else if (url_path == "/common/blank.html") {
            holder->body = "<!DOCTYPE html><meta charset=utf-8><title></title><body></body>";
            holder->ct = "text/html";
            out_resp->status_code = GRAVITY_REF_HTTP_OK;
        } else if (url_path == "/resources/check-layout-th.js") {
            holder->body = std::string(kCheckLayoutShimJs);
            holder->ct = "application/javascript";
            out_resp->status_code = GRAVITY_REF_HTTP_OK;
        } else if (url_path == "/html/resources/common.js") {
            holder->body = std::string(kHtmlCommonShimJs);
            holder->ct = "application/javascript";
            out_resp->status_code = GRAVITY_REF_HTTP_OK;
        } else if (url_path == "/common/rendering-utils.js") {
            holder->body = std::string(kRenderingUtilsShimJs);
            holder->ct = "application/javascript";
            out_resp->status_code = GRAVITY_REF_HTTP_OK;
        } else if (url_path == "/common/gc.js") {
            holder->body = std::string(kGcShimJs);
            holder->ct = "application/javascript";
            out_resp->status_code = GRAVITY_REF_HTTP_OK;
        } else if (url_path == "/html/interaction/focus/the-autofocus-attribute/resources/utils.js") {
            holder->body = std::string(kAutofocusUtilsShimJs);
            holder->ct = "application/javascript";
            out_resp->status_code = GRAVITY_REF_HTTP_OK;
        } else if (url_path == "/common/utils.js") {
            holder->body = std::string(kUtilsShimJs);
            holder->ct = "application/javascript";
            out_resp->status_code = GRAVITY_REF_HTTP_OK;
        } else if (url_path == "/common/get-host-info.sub.js") {
            holder->body = std::string(kHostInfoShimJs);
            holder->ct = "application/javascript";
            out_resp->status_code = GRAVITY_REF_HTTP_OK;
        } else if (url_path == "/resources/WebIDLParser.js") {
            holder->body = std::string(kWebIdlParserShimJs);
            holder->ct = "application/javascript";
            out_resp->status_code = GRAVITY_REF_HTTP_OK;
        } else if (url_path == "/resources/idlharness.js") {
            holder->body = std::string(kIdlHarnessShimJs);
            holder->ct = "application/javascript";
            out_resp->status_code = GRAVITY_REF_HTTP_OK;
        } else if (url_path == "/resources/SVGAnimationTestCase-testharness.js") {
            holder->body = std::string(kSvgAnimationTestCaseShimJs);
            holder->ct = "application/javascript";
            out_resp->status_code = GRAVITY_REF_HTTP_OK;
        } else if (url_path == "/html/canvas/resources/canvas-tests.js") {
            holder->body = std::string(kCanvasTestsShimJs);
            holder->ct = "application/javascript";
            out_resp->status_code = GRAVITY_REF_HTTP_OK;
        } else if (url_path == "/html/canvas/resources/canvas-tests.css") {
            holder->body = "";
            holder->ct = "text/css";
            out_resp->status_code = GRAVITY_REF_HTTP_OK;
        } else if (url_path == "/common/slow.py") {
            holder->body = "/* slow */";
            holder->ct = "text/plain";
            out_resp->status_code = GRAVITY_REF_HTTP_OK;
        } else if (url_path == "/fonts/ahem.css") {
            holder->body = std::string(kAhemFontCss);
            holder->ct = "text/css";
            out_resp->status_code = GRAVITY_REF_HTTP_OK;
        } else if (url_path == "/common/media.js") {
            holder->body =
                "function getVideoURI(name){ return String(name || '/media/counting') + '.mp4'; }\n"
                "function getAudioURI(name){ return String(name || '/media/sound_5') + '.mp3'; }\n";
            holder->ct = "application/javascript";
            out_resp->status_code = GRAVITY_REF_HTTP_OK;
        } else if (url_path.starts_with("/media/") ||
                   url_path.find("stall-resume.py") != std::string::npos) {
            holder->body = "GRAVITY_MEDIA_STUB";
            holder->ct = "video/mp4";
            out_resp->status_code = GRAVITY_REF_HTTP_OK;
        } else if (url_path == "/fonts/Ahem.ttf" || url_path.ends_with(".ttf") ||
                   url_path.ends_with(".otf") || url_path.ends_with(".woff") ||
                   url_path.ends_with(".woff2")) {
            static constexpr uint16_t kSyntheticUpem = 1000U;
            static constexpr int16_t kAhemAsc = 800;
            static constexpr int16_t kAhemDesc = -200;
            static constexpr uint16_t kAhemAdv = 1000U;
            static constexpr int16_t kDefaultFontAsc = 950;
            static constexpr int16_t kDefaultFontDesc = -450;
            static constexpr uint16_t kDefaultFontAdv = 550U;
            const bool is_ahem = (url_path == "/fonts/Ahem.ttf" || url_path.find("Ahem") != std::string::npos);
            const auto ttf_bytes = build_minimal_truetype_font(
                kSyntheticUpem,
                is_ahem ? kAhemAsc : kDefaultFontAsc,
                is_ahem ? kAhemDesc : kDefaultFontDesc,
                is_ahem ? kAhemAdv : kDefaultFontAdv);
            holder->body.assign(reinterpret_cast<const char*>(ttf_bytes.data()), ttf_bytes.size());
            holder->ct = "font/ttf";
            out_resp->status_code = GRAVITY_REF_HTTP_OK;
        } else {
            out_resp->status_code = GRAVITY_REF_HTTP_NOT_FOUND;
        }
    }
    if (!holder->ct.empty()) {
        holder->hdr_names.push_back("Content-Type");
        holder->hdr_vals.push_back(holder->ct);
        holder->hdr_views.clear();
        for (size_t i = 0U; i < holder->hdr_names.size(); ++i) {
            holder->hdr_views.push_back(GravityHttpHeaderView{
                GravityStrSpan{holder->hdr_names[i].data(), holder->hdr_names[i].size()},
                GravityStrSpan{holder->hdr_vals[i].data(), holder->hdr_vals[i].size()}});
        }
    }
    out_resp->body = reinterpret_cast<uint8_t*>(holder->body.data());
    out_resp->body_len = holder->body.size();
    out_resp->headers = holder->hdr_views.empty() ? nullptr : holder->hdr_views.data();
    out_resp->header_count = holder->hdr_views.size();
    out_resp->release = &vfs_release_resp;
    out_resp->release_ctx = holder;
    return GRAVITY_OK;
}

struct SingleWptOutcome {
    std::string rel_path;
    std::string suite;
    bool uses_testdriver = false;
    bool is_tentative = false;
    bool file_passed = false;
    int subtests_total = 0;
    int subtests_passed = 0;
    int subtests_failed = 0;
    std::string js_error;
};

struct DiscoveredWptTarget {
    std::string suite;
    std::string rel_path;
    bool uses_testdriver = false;
    bool is_tentative = false;
    bool is_js_generated = false;
};

std::string ascii_lower_copy(std::string_view sv) {
    std::string out(sv);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return out;
}

bool contains_ci_sv(std::string_view hay, std::string_view needle) noexcept {
    if (needle.empty() || hay.size() < needle.size()) return false;
    for (size_t i = 0U; i + needle.size() <= hay.size(); ++i) {
        bool ok = true;
        for (size_t j = 0U; j < needle.size(); ++j) {
            char a = hay[i + j];
            char b = needle[j];
            if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
            if (a != b) {
                ok = false;
                break;
            }
        }
        if (ok) return true;
    }
    return false;
}

std::string strip_bom_and_xml_decl(std::string_view src) {
    size_t pos = 0U;
    if (src.size() >= kUtf8BomBytes &&
        static_cast<uint8_t>(src[0]) == kUtf8Bom0 &&
        static_cast<uint8_t>(src[1]) == kUtf8Bom1 &&
        static_cast<uint8_t>(src[2]) == kUtf8Bom2) {
        pos = kUtf8BomBytes;
    }
    while (pos < src.size() && std::isspace(static_cast<unsigned char>(src[pos]))) ++pos;
    if (src.substr(pos).starts_with("<?xml")) {
        const size_t end = src.find("?>", pos);
        if (end != std::string_view::npos) pos = end + kXmlDeclEndLen;
    }
    return std::string(src.substr(pos));
}

std::string normalize_xml_scripts_for_html(std::string src, bool is_svg_doc) {
    src = strip_bom_and_xml_decl(src);
    /* Normalize namespaced script tags (<html:script>, <h:script>, <xhtml:script>) and SVG href/self-closing scripts. */
    for (const std::string_view stag : {"<xhtml:script", "<html:script", "<h:script", "<script"}) {
        size_t pos = 0U;
        while (pos < src.size()) {
            const size_t st = src.find(stag, pos);
            if (st == std::string::npos) break;
            const size_t gt = src.find('>', st);
            if (gt == std::string::npos) break;
            std::string open = src.substr(st, gt - st + 1U);
            if (stag != "<script") {
                open.replace(0U, stag.size(), "<script");
            }
            if (open.find(" src=") == std::string::npos) {
                const size_t hf = open.find(" href=");
                if (hf != std::string::npos) open.replace(hf, kHrefAttrPrefixLen, " src=");
                const size_t xhf = open.find(" xlink:href=");
                if (xhf != std::string::npos) open.replace(xhf, kXlinkHrefAttrPrefixLen, " src=");
            }
            if (open.size() >= kXmlDeclEndLen && open[open.size() - kXmlDeclEndLen] == '/') {
                open.replace(open.size() - kXmlDeclEndLen, kXmlDeclEndLen, "></script>");
            }
            src.replace(st, gt - st + 1U, open);
            pos = st + open.size();
        }
    }
    for (const std::string_view ctag : {"</xhtml:script>", "</html:script>", "</h:script>"}) {
        size_t pos = 0U;
        while ((pos = src.find(ctag, pos)) != std::string::npos) {
            src.replace(pos, ctag.size(), "</script>");
            pos += kCloseScriptTagLen;
        }
    }
    /* Strip <![CDATA[ and ]]> markers inside <script>...</script> blocks so HTML5 script parsing executes cleanly. */
    {
        size_t pos = 0U;
        while (pos < src.size()) {
            const size_t st = src.find("<script", pos);
            if (st == std::string::npos) break;
            const size_t open_gt = src.find('>', st);
            if (open_gt == std::string::npos) break;
            const size_t en = src.find("</script>", open_gt + 1U);
            if (en == std::string::npos) break;
            std::string body = src.substr(open_gt + 1U, en - (open_gt + 1U));
            size_t cd = 0U;
            while ((cd = body.find("<![CDATA[", cd)) != std::string::npos) {
                body.erase(cd, kCdataOpenLen);
            }
            cd = 0U;
            while ((cd = body.find("]]>", cd)) != std::string::npos) {
                body.erase(cd, kCdataCloseLen);
            }
            src.replace(open_gt + 1U, en - (open_gt + 1U), body);
            pos = open_gt + 1U + body.size() + kCloseScriptTagLen;
        }
    }
    if (is_svg_doc && !contains_ci_sv(src, "<html")) {
        std::string wrapped;
        wrapped.reserve(src.size() + kSvgWrapReserveExtraBytes);
        wrapped.append(
            "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
            "<script>try{const _ode=Object.getOwnPropertyDescriptor(document,'documentElement');"
            "if(!_ode||_ode.configurable){Object.defineProperty(document,'documentElement',{configurable:true,"
            "get(){return document.querySelector('svg')||(_ode&&_ode.get?_ode.get.call(this):null);}});}}catch(_e){}</script>"
            "</head><body>");
        wrapped.append(src);
        wrapped.append("</body></html>");
        return wrapped;
    }
    return src;
}

std::string build_js_generated_html(std::string_view rel_path, std::string_view js_src) {
    std::string html;
    html.reserve(js_src.size() / kJsGenReserveDivisor + kJsGenReserveExtraBytes);
    html.append("<!DOCTYPE html><meta charset=\"utf-8\">");
    std::vector<std::string> extra_scripts;
    size_t pos = 0U;
    while (pos < js_src.size()) {
        const size_t eol = js_src.find('\n', pos);
        const std::string_view line =
            (eol == std::string_view::npos) ? js_src.substr(pos) : js_src.substr(pos, eol - pos);
        pos = (eol == std::string_view::npos) ? js_src.size() : (eol + 1U);
        const std::string trimmed = trim_ascii_copy(line);
        if (trimmed.empty()) continue;
        if (!trimmed.starts_with("//")) break;
        const size_t mpos = trimmed.find("META:");
        if (mpos == std::string::npos) continue;
        const std::string meta =
            trim_ascii_copy(std::string_view(trimmed).substr(mpos + kMetaMarkerLen));
        if (meta.starts_with("timeout=")) {
            const std::string val =
                trim_ascii_copy(std::string_view(meta).substr(kMetaTimeoutPrefixLen));
            if (val == "long") {
                html.append("<meta name=\"timeout\" content=\"long\">");
            }
        } else if (meta.starts_with("script=")) {
            const std::string s =
                trim_ascii_copy(std::string_view(meta).substr(kMetaScriptPrefixLen));
            if (!s.empty()) extra_scripts.push_back(s);
        }
    }
    html.append("<script src=\"/resources/testharness.js\"></script>");
    html.append("<script src=\"/resources/testharnessreport.js\"></script>");
    for (const std::string& sc : extra_scripts) {
        html.append("<script src=\"");
        html.append(sc);
        html.append("\"></script>");
    }
    html.append("<script src=\"/");
    html.append(rel_path);
    html.append("\"></script>");
    return html;
}

void dispatch_console_testdriver_actions(GravityPage* page,
                                         std::string_view clog,
                                         size_t& dispatched_actions,
                                         float& last_x,
                                         float& last_y,
                                         bool& pointer_down,
                                         bool& any_dispatched) {
    any_dispatched = false;
    size_t scan = 0U;
    size_t seen = 0U;
    while ((scan = clog.find(kActionPrefix, scan)) != std::string_view::npos) {
        const size_t ls = scan + kActionPrefixLen;
        const size_t le = clog.find('\n', ls);
        const std::string_view line =
            (le == std::string_view::npos) ? clog.substr(ls) : clog.substr(ls, le - ls);
        scan = (le == std::string_view::npos) ? clog.size() : (le + 1U);
        if (seen++ < dispatched_actions) continue;
        const size_t c1 = line.find(':');
        if (c1 == std::string_view::npos) continue;
        const std::string_view kind = line.substr(0U, c1);
        const std::string_view rest = line.substr(c1 + 1U);
        if (kind == "pointerMove") {
            const size_t c2 = rest.find(':');
            if (c2 == std::string_view::npos) continue;
            last_x = std::strtof(std::string(rest.substr(0U, c2)).c_str(), nullptr);
            last_y = std::strtof(std::string(rest.substr(c2 + 1U)).c_str(), nullptr);
            GravityPointerEvent pev{};
            pev.kind = GRAVITY_POINTER_MOVE;
            pev.x_px = last_x;
            pev.y_px = last_y;
            (void)gravity_page_dispatch_pointer_event(page, &pev);
            any_dispatched = true;
        } else if (kind == "pointerDown") {
            pointer_down = true;
            GravityPointerEvent pev{};
            pev.kind = GRAVITY_POINTER_DOWN;
            pev.x_px = last_x;
            pev.y_px = last_y;
            (void)gravity_page_dispatch_pointer_event(page, &pev);
            any_dispatched = true;
        } else if (kind == "pointerUp") {
            GravityPointerEvent pev{};
            pev.kind = GRAVITY_POINTER_UP;
            pev.x_px = last_x;
            pev.y_px = last_y;
            (void)gravity_page_dispatch_pointer_event(page, &pev);
            if (pointer_down) {
                pev.kind = GRAVITY_POINTER_CLICK;
                (void)gravity_page_dispatch_pointer_event(page, &pev);
                pointer_down = false;
            }
            any_dispatched = true;
        } else if (kind == "keyDown" || kind == "keyUp") {
            const size_t c2 = rest.find(':');
            const std::string_view kval = (c2 == std::string_view::npos) ? rest : rest.substr(0U, c2);
            GravityKeyEvent kev{};
            kev.kind = (kind == "keyDown") ? GRAVITY_KEY_DOWN : GRAVITY_KEY_UP;
            const size_t copy_n = std::min(kval.size(), sizeof(kev.key) - 1U);
            if (copy_n > 0U) {
                std::memcpy(kev.key, kval.data(), copy_n);
                kev.codepoint = static_cast<uint32_t>(static_cast<unsigned char>(kval[0]));
            }
            (void)gravity_page_dispatch_key_event(page, &kev);
            if (kind == "keyDown") {
                kev.kind = GRAVITY_KEY_PRESS;
                (void)gravity_page_dispatch_key_event(page, &kev);
            }
            any_dispatched = true;
        } else if (kind == "scroll") {
            const size_t c2 = rest.find(':');
            if (c2 == std::string_view::npos) continue;
            const float dx = std::strtof(std::string(rest.substr(0U, c2)).c_str(), nullptr);
            const std::string_view r2 = rest.substr(c2 + 1U);
            const size_t c3 = r2.find(':');
            const float dy = std::strtof(
                std::string((c3 == std::string_view::npos) ? r2 : r2.substr(0U, c3)).c_str(), nullptr);
            (void)gravity_page_dispatch_scroll_event(page, dx, dy, last_x, last_y);
            any_dispatched = true;
        }
    }
    dispatched_actions = seen;
}

int extract_json_int_field(std::string_view json, std::string_view key, int fallback) noexcept {
    const std::string pat = "\"" + std::string(key) + "\":";
    const size_t pos = json.find(pat);
    if (pos == std::string_view::npos) return fallback;
    size_t i = pos + pat.size();
    while (i < json.size() && (json[i] == ' ' || json[i] == '\t')) ++i;
    int val = 0;
    bool any = false;
    while (i < json.size() && json[i] >= '0' && json[i] <= '9') {
        val = val * 10 + (json[i] - '0');
        any = true;
        ++i;
    }
    return any ? val : fallback;
}

SingleWptOutcome run_single_wpt_js_file(const fs::path& wpt_root,
                                         const std::string& shim_js,
                                         const std::string& suite_name,
                                         const std::string& rel_path,
                                         bool uses_testdriver,
                                         bool is_tentative,
                                         bool is_js_generated = false,
                                         bool extra_mode = false) {
    SingleWptOutcome out{};
    out.rel_path = rel_path;
    out.suite = suite_name;
    out.uses_testdriver = uses_testdriver;
    out.is_tentative = is_tentative;

    std::string html;
    if (!read_file_bytes(wpt_root / utf8_to_path(rel_path), html)) {
        out.js_error = "read failed";
        return out;
    }

    if (is_js_generated) {
        html = build_js_generated_html(rel_path, html);
    } else {
        const std::string ext_low = ascii_lower_copy(utf8_to_path(rel_path).extension().string());
        if (ext_low == ".svg") {
            html = normalize_xml_scripts_for_html(std::move(html), true);
        } else if (ext_low == ".xhtml") {
            html = normalize_xml_scripts_for_html(std::move(html), false);
        }
    }

    if (rel_path.find(".sub.") != std::string::npos) {
        substitute_wpt_sub_tokens(html);
    }

    VirtualWptTransportCtx vfs{
        wpt_root, shim_js, path_to_utf8(utf8_to_path(rel_path).parent_path()),
        extra_mode && uses_testdriver};
    GravityTransportPort tr_port{};
    tr_port.execute = &vfs_transport_execute;
    tr_port.user_ctx = &vfs;

    auto ci_find = [](std::string_view hay, std::string_view needle) {
        return std::search(hay.begin(), hay.end(), needle.begin(), needle.end(),
                           [](char a, char b) {
                               return std::tolower(static_cast<unsigned char>(a)) ==
                                      std::tolower(static_cast<unsigned char>(b));
                           }) != hay.end();
    };
    const bool is_long = ci_find(html, "name=timeout content=long") ||
                         ci_find(html, "name=\"timeout\" content=\"long\"") ||
                         ci_find(html, "name='timeout' content='long'") ||
                         ci_find(html, "content=\"long\" name=\"timeout\"") ||
                         ci_find(html, "content=long name=timeout") ||
                         rel_path.find("Range-mutations-") != std::string::npos;

    GravityQuickJsConfig qcfg = gravity_script_quickjs_default_config();
    qcfg.memory_limit_bytes = is_long ? kQuickJsLongTestMemLimitBytes : kQuickJsTestMemLimitBytes;
    qcfg.eval_timeout_ms = extra_mode
                               ? kWptExtraEvalTimeoutMs
                               : (is_long ? kWptLongEvalTimeoutMs : kWptEvalTimeoutMs);
    gravity::QuickJsRuntime qjs(&qcfg);
    if (!qjs.valid()) {
        out.js_error = "QuickJS init failed";
        return out;
    }

    GravityThreadPool* worker_pool = nullptr;
    GravityRefWorkerPoolPortState* worker_port_state = nullptr;
    const GravityScriptRuntimePort qjs_port = qjs.port();
    (void)gravity_ref_thread_pool_create(kWorkerThreadCount, nullptr, &worker_pool);
    if (worker_pool != nullptr) {
        (void)gravity_ref_worker_port_create(worker_pool, &qjs_port, nullptr, &worker_port_state);
    }

    GravityManualClockState clk{};
    (void)gravity_ref_manual_clock_init(&clk, 1000ULL, 1700000000LL);

    GravityFixedTextPortState fixed_text{};
    GravityAhemFontState ahem_font{};
#ifdef GRAVITY_HAVE_BUILTIN_CODECS
    GravityCodecs* codecs = gravity_codecs_create(nullptr);
#endif
    const auto ci_contains = [](std::string_view hay, std::string_view needle) {
        auto it = std::search(
            hay.begin(), hay.end(), needle.begin(), needle.end(),
            [](char a, char b) {
                return std::tolower(static_cast<unsigned char>(a)) ==
                       std::tolower(static_cast<unsigned char>(b));
            });
        return it != hay.end();
    };
    const bool use_ahem =
        ci_contains(html, "/fonts/ahem.css") ||
        ci_contains(html, "font-family: ahem") ||
        ci_contains(html, "font-family:ahem") ||
        ci_contains(html, "font-family: 'ahem'") ||
        ci_contains(html, "font-family: \"ahem\"") ||
        ci_contains(html, "/1 ahem") ||
        ci_contains(html, "px ahem");

    GravityPageConfig pcfg = gravity_page_default_config();
    pcfg.viewport_width = kViewportW;
    pcfg.viewport_height = kViewportH;
    pcfg.script_port = qjs.port();
    pcfg.transport = tr_port;
    pcfg.clock_port = clk.port;
    if (use_ahem) {
        (void)gravity_ref_ahem_font_port_init(&ahem_font, nullptr);
        pcfg.text_port = ahem_font.text_port;
        pcfg.glyph_port = ahem_font.glyph_port;
    } else {
        (void)gravity_ref_fixed_text_port_init(
            &fixed_text, kTestDefaultTextAdvanceEm, kTestDefaultTextAscentEm,
            kTestDefaultTextDescentEm);
        pcfg.text_port = fixed_text.port;
    }
#ifdef GRAVITY_HAVE_BUILTIN_CODECS
    if (codecs != nullptr) pcfg.image_port = gravity_codecs_image_port(codecs);
    pcfg.font_loader_port = gravity_codecs_font_loader_port(nullptr);
#endif
    if (worker_port_state != nullptr) {
        pcfg.worker_port = gravity_ref_worker_port(worker_port_state);
    }

    {
        auto page = gravity::Page::create(&pcfg);
        if (!page.valid()) {
            out.js_error = "Page init failed";
        } else {
            std::string html_wrapped = html;
            html_wrapped.append(
                "<script>if(globalThis._gravityWptArm)globalThis._gravityWptArm();</script>");

            std::string url_rel = rel_path;
            std::replace(url_rel.begin(), url_rel.end(), '\\', '/');
            const bool use_http_sub =
                (url_rel.find(".sub.") != std::string::npos &&
                 url_rel.find(".https.") == std::string::npos);
            std::string base_url =
                std::string(use_http_sub ? "http://wpt.test/" : "https://wpt.test/") + url_rel;
            if (url_rel.find("html5lib_") != std::string::npos) {
                const size_t vpos = html.find("content=\"?file=");
                if (vpos != std::string::npos) {
                    const size_t q0 = vpos + 9U;
                    const size_t q1 = html.find('"', q0);
                    if (q1 != std::string::npos) base_url.append(html.substr(q0, q1 - q0));
                }
            } else {
                const size_t npos = html.find("name=\"variant\"");
                const size_t npos2 = (npos == std::string::npos) ? html.find("name=variant") : npos;
                if (npos2 != std::string::npos) {
                    const size_t cpos = html.find("content=", npos2);
                    if (cpos != std::string::npos && cpos < npos2 + 64U) {
                        size_t q0 = cpos + 8U;
                        char qch = '\0';
                        if (q0 < html.size() && (html[q0] == '"' || html[q0] == '\'')) {
                            qch = html[q0];
                            ++q0;
                        }
                        if (q0 < html.size() && html[q0] == '?') {
                            const size_t q1 = (qch != '\0') ? html.find(qch, q0)
                                                            : html.find_first_of(" \t\r\n>", q0);
                            if (q1 != std::string::npos) base_url.append(html.substr(q0, q1 - q0));
                        }
                    }
                }
            }

            (void)page.load_html(html_wrapped, base_url);
            const size_t max_ticks = extra_mode ? kExtraMaxTicksPerTest : kMaxTicksPerTest;
            size_t dispatched_actions = 0U;
            float last_x = 0.0F;
            float last_y = 0.0F;
            bool pointer_down = false;
            for (size_t ti = 0U; ti < max_ticks; ++ti) {
                if (extra_mode && uses_testdriver) {
                    bool any_act = false;
                    dispatch_console_testdriver_actions(
                        page.handle(), qjs.console_log(), dispatched_actions,
                        last_x, last_y, pointer_down, any_act);
                    if (any_act) {
                        clk.monotonic_ms += kTickAdvanceMs;
                        (void)page.tick(kTickAdvanceMs);
                    }
                }
                if (qjs.console_log().find(kWptResMarker) != std::string_view::npos) {
                    break;
                }
                clk.monotonic_ms += kTickAdvanceMs;
                (void)page.tick(kTickAdvanceMs);
            }
        }
    }
    if (worker_port_state != nullptr) gravity_ref_worker_port_destroy(worker_port_state);
    if (worker_pool != nullptr) gravity_ref_thread_pool_destroy(worker_pool);
#ifdef GRAVITY_HAVE_BUILTIN_CODECS
    if (codecs != nullptr) gravity_codecs_destroy(codecs);
#endif

    if (!qjs.last_error().empty()) out.js_error = std::string(qjs.last_error());
    const std::string_view clog = qjs.console_log();
    const size_t marker = clog.rfind(kWptResMarker);
    if (marker != std::string_view::npos) {
        const std::string_view json = clog.substr(marker + kWptResMarker.size());
        out.subtests_total = extract_json_int_field(json, "total", 0);
        out.subtests_passed = extract_json_int_field(json, "passed", 0);
        out.subtests_failed = extract_json_int_field(json, "failed", 0);
        out.file_passed = (out.subtests_total > 0 && out.subtests_failed == 0 && out.js_error.empty());
        if (out.subtests_failed > 0) {
            const size_t mpos = json.find("\"message\":\"");
            if (mpos != std::string_view::npos) {
                const size_t ms = mpos + 11U;
                size_t me = ms;
                while (me < json.size()) {
                    if (json[me] == '\\' && me + 1U < json.size()) { me += 2U; continue; }
                    if (json[me] == '"') break;
                    ++me;
                }
                if (me > ms) {
                    if (!out.js_error.empty()) out.js_error.append(" | ");
                    out.js_error.append("SUBTEST: ");
                    out.js_error.append(json.substr(ms, me - ms));
                }
            }
            const size_t fl = json.find("\"failures\":[");
            if (fl != std::string_view::npos && json.size() - fl < 2048U) {
                out.js_error.append(" | ");
                out.js_error.append(json.substr(fl));
            }
        }
    }
    return out;
}

int test_wpt_testharness_shim_self_test() {
    const fs::path src_dir(GRAVITY_SOURCE_DIR);
    std::string shim_js;
    GRAVITY_TEST_CHECK(read_file_bytes(src_dir / "tests" / "conformance" / "wpt_testharness_shim.js", shim_js));

    VirtualWptTransportCtx vfs{src_dir / "third_party" / "specs" / "wpt", shim_js, "", false};
    GravityTransportPort tr_port{};
    tr_port.execute = &vfs_transport_execute;
    tr_port.user_ctx = &vfs;

    gravity::QuickJsRuntime qjs;
    GRAVITY_TEST_CHECK(qjs.valid());

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kSelfTestViewportW;
    cfg.viewport_height = kSelfTestViewportH;
    cfg.script_port = qjs.port();
    cfg.transport = tr_port;
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    constexpr std::string_view kHtml =
        "<!DOCTYPE html><meta charset='utf-8'>"
        "<script src='/resources/testharness.js'></script>"
        "<script src='/resources/testharnessreport.js'></script>"
        "<script>"
        "test(() => { assert_equals(1 + 1, 2); assert_array_equals([1, 2], [1, 2]); }, 'sync pass');"
        "async_test(t => { queueMicrotask(t.step_func_done(() => { assert_true(true); })); }, 'async pass');"
        "promise_test(async () => { assert_throws_dom('SyntaxError', () => { throw new DOMException('bad', 'SyntaxError'); }); }, 'promise pass');"
        "queueMicrotask(() => queueMicrotask(() => console.log('__WPT_RES__:' + globalThis.GravityWptFinalize())));"
        "</script>";

    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://wpt.test/self.html") == GRAVITY_OK);
    for (int i = 0; i < kSelfTestTickCount; ++i) GRAVITY_TEST_CHECK(page.tick(kTickAdvanceMs) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(qjs.last_error().empty());

    const std::string_view clog = qjs.console_log();
    const size_t marker = clog.rfind(kWptResMarker);
    GRAVITY_TEST_CHECK(marker != std::string_view::npos);
    const std::string_view json = clog.substr(marker + kWptResMarker.size());
    GRAVITY_TEST_CHECK(extract_json_int_field(json, "total", 0) == 3);
    GRAVITY_TEST_CHECK(extract_json_int_field(json, "passed", 0) == 3);
    GRAVITY_TEST_CHECK(extract_json_int_field(json, "failed", -1) == 0);

    /* Verify XML/SVG normalization, .window.js wrapper generation, and real test_driver shim. */
    const std::string norm_svg = normalize_xml_scripts_for_html(
        "<?xml version=\"1.0\"?><svg><html:script src=\"/resources/testharness.js\"/><html:script><![CDATA[test(()=>{},'a');]]></html:script></svg>",
        true);
    GRAVITY_TEST_CHECK(norm_svg.find("<script src=\"/resources/testharness.js\"></script>") != std::string::npos);
    GRAVITY_TEST_CHECK(norm_svg.find("CDATA") == std::string::npos);
    GRAVITY_TEST_CHECK(norm_svg.find("documentElement") != std::string::npos);

    const std::string gen_html = build_js_generated_html(
        "dom/example.window.js",
        "// META: timeout=long\n// META: script=/common/utils.js\ntest(()=>{},'x');\n");
    GRAVITY_TEST_CHECK(gen_html.find("content=\"long\"") != std::string::npos);
    GRAVITY_TEST_CHECK(gen_html.find("src=\"/common/utils.js\"") != std::string::npos);
    GRAVITY_TEST_CHECK(gen_html.find("src=\"/dom/example.window.js\"") != std::string::npos);

    return 0;
}

bool has_testharness_script_tag_any(std::string_view sv, bool allow_ns_prefix = true) noexcept {
    size_t pos = 0U;
    while (pos < sv.size()) {
        const size_t lt = sv.find('<', pos);
        if (lt == std::string_view::npos) break;
        if (sv.substr(lt).starts_with("<!--")) {
            const size_t ce = sv.find("-->", lt + kHtmlCommentOpenLen);
            if (ce == std::string_view::npos) break;
            pos = ce + kHtmlCommentCloseLen;
            continue;
        }
        const size_t gt = sv.find('>', lt + 1U);
        if (gt == std::string_view::npos) break;
        const std::string_view tag = sv.substr(lt, gt - lt + 1U);
        size_t ns_end = 1U;
        while (ns_end < tag.size() && !std::isspace(static_cast<unsigned char>(tag[ns_end])) &&
               tag[ns_end] != '>' && tag[ns_end] != '/') {
            ++ns_end;
        }
        std::string_view local = tag.substr(1U, ns_end - 1U);
        if (allow_ns_prefix) {
            if (const size_t colon = local.find(':'); colon != std::string_view::npos) {
                local = local.substr(colon + 1U);
            }
        }
        if (local.size() == kScriptTagLocalNameLen &&
            (local[0] == 's' || local[0] == 'S') &&
            (local[1] == 'c' || local[1] == 'C') &&
            (local[2] == 'r' || local[2] == 'R') &&
            (local[3] == 'i' || local[3] == 'I') &&
            (local[4] == 'p' || local[4] == 'P') &&
            (local[5] == 't' || local[5] == 'T') &&
            tag.find("testharness.js") != std::string_view::npos) {
            return true;
        }
        pos = gt + 1U;
    }
    return false;
}

bool has_reftest_link_tag(std::string_view sv) noexcept {
    size_t pos = 0U;
    while (pos < sv.size()) {
        const size_t lt = sv.find('<', pos);
        if (lt == std::string_view::npos) break;
        if (sv.substr(lt).starts_with("<!--")) {
            const size_t ce = sv.find("-->", lt + kHtmlCommentOpenLen);
            if (ce == std::string_view::npos) break;
            pos = ce + kHtmlCommentCloseLen;
            continue;
        }
        const size_t gt = sv.find('>', lt + 1U);
        if (gt == std::string_view::npos) break;
        const std::string_view tag = sv.substr(lt, gt - lt + 1U);
        if (contains_ci_sv(tag, "link") &&
            (contains_ci_sv(tag, "rel=match") || contains_ci_sv(tag, "rel=\"match\"") ||
             contains_ci_sv(tag, "rel='match'") || contains_ci_sv(tag, "rel=mismatch") ||
             contains_ci_sv(tag, "rel=\"mismatch\"") || contains_ci_sv(tag, "rel='mismatch'"))) {
            return true;
        }
        pos = gt + 1U;
    }
    return false;
}

bool is_extra_skip_path(std::string_view rel_u8, std::string_view suite_name) noexcept {
    static constexpr std::string_view kSkipSegs[] = {
        "/support/", "/resources/", "/reference/", "/references/", "/ref/",
        "/tools/", "/metadata/", "/expected/", "/__pycache__/"
    };
    const std::string low_rel = "/" + ascii_lower_copy(rel_u8);
    for (const std::string_view seg : kSkipSegs) {
        if (low_rel.find(seg) != std::string::npos) return true;
    }
    if (suite_name == "css") {
        static constexpr std::string_view kCssSupportOnlyDirs[] = {
            "css/css-animations/",
            "css/css-conditional/",
            "css/css-scroll-snap/",
            "css/css-transitions/",
            "css/css-typed-om/",
            "css/mediaqueries/",
        };
        for (const std::string_view pfx : kCssSupportOnlyDirs) {
            if (rel_u8.starts_with(pfx)) return true;
        }
    }
    return false;
}

bool is_extra_ref_filename(std::string_view fname_low) noexcept {
    return fname_low.find("-ref.") != std::string_view::npos ||
           fname_low.find("-notref.") != std::string_view::npos ||
           fname_low.find("_ref.") != std::string_view::npos ||
           fname_low.find("_notref.") != std::string_view::npos;
}

std::vector<DiscoveredWptTarget> discover_wpt_extra_js_tests(
    const fs::path& wpt_root,
    std::string_view suite_filter,
    bool js_generated_mode,
    bool trace) {
    std::vector<DiscoveredWptTarget> items;
    for (const auto& s : kSuites) {
        if (!suite_filter.empty() && suite_filter != "all") {
            if (suite_filter == "core") {
                if (!s.is_core) continue;
            } else if (suite_filter != s.name) {
                continue;
            }
        }
        const fs::path dir = wpt_root / fs::path(s.rel_dir);
        std::error_code ec;
        if (!fs::exists(dir, ec)) continue;

        std::vector<DiscoveredWptTarget> dir_files;
        std::error_code dir_ec;
        fs::recursive_directory_iterator it(
            dir, fs::directory_options::skip_permission_denied, dir_ec);
        const fs::recursive_directory_iterator end_it;
        while (it != end_it) {
            const fs::directory_entry& ent = *it;
            std::error_code st_ec;
            if (ent.is_regular_file(st_ec)) {
                const std::string fname = path_to_utf8(ent.path().filename());
                const std::string fname_low = ascii_lower_copy(fname);
                const fs::path relp = ent.path().lexically_relative(wpt_root);
                const std::string rel_u8 = path_to_utf8(relp);
                if (rel_u8.empty() || rel_u8.starts_with("..") ||
                    is_extra_skip_path(rel_u8, s.name) ||
                    is_extra_ref_filename(fname_low)) {
                    it.increment(dir_ec);
                    if (dir_ec) dir_ec.clear();
                    continue;
                }
                const bool is_tent =
                    (fname_low.find(".tentative.") != std::string::npos ||
                     rel_u8.find("/tentative/") != std::string::npos);
                if (js_generated_mode) {
                    if (fname_low.ends_with(".window.js") || fname_low.ends_with(".any.js")) {
                        dir_files.push_back(
                            DiscoveredWptTarget{s.name, rel_u8, false, is_tent, true});
                    }
                } else {
                    const std::string ext = ascii_lower_copy(ent.path().extension().string());
                    if (ext == ".html" || ext == ".htm" || ext == ".xhtml" || ext == ".svg") {
                        const auto fsz = fs::file_size(ent.path(), st_ec);
                        std::string body;
                        if (!st_ec && fsz <= kMaxWptDocBytes && read_file_bytes(ent.path(), body)) {
                            if (has_testharness_script_tag_any(body) &&
                                !has_reftest_link_tag(body)) {
                                const bool uses_td =
                                    (body.find("testdriver.js") != std::string::npos);
                                const std::string_view head8k =
                                    std::string_view(body).substr(0U, std::min(body.size(), kHeaderPeekBytes));
                                /* Exact complement of baseline Pool 4 (--suite all --full-pool --exclude-testdriver): */
                                const bool covered_by_baseline =
                                    (ext == ".html") &&
                                    !fname_low.ends_with("-ref.html") &&
                                    !uses_td &&
                                    has_testharness_script_tag_any(head8k, false);
                                if (!covered_by_baseline) {
                                    dir_files.push_back(
                                        DiscoveredWptTarget{s.name, rel_u8, uses_td, is_tent, false});
                                }
                            }
                        }
                    }
                }
            }
            it.increment(dir_ec);
            if (dir_ec) dir_ec.clear();
        }
        if (trace) {
            std::printf("[wpt-testharness-%s] suite=%s matched=%zu\n",
                        js_generated_mode ? "generated" : "extra", s.name, dir_files.size());
        }
        std::sort(dir_files.begin(), dir_files.end(),
                  [](const DiscoveredWptTarget& a, const DiscoveredWptTarget& b) {
                      return a.rel_path < b.rel_path;
                  });
        for (auto& rf : dir_files) items.push_back(std::move(rf));
    }
    return items;
}

std::vector<DiscoveredWptTarget> discover_wpt_js_tests(
    const fs::path& wpt_root,
    std::string_view suite_filter,
    bool full_pool,
    bool exclude_testdriver,
    bool exclude_tentative,
    bool trace,
    size_t* out_excluded_testdriver,
    size_t* out_excluded_tentative) {
    std::vector<DiscoveredWptTarget> items;
    if (out_excluded_testdriver != nullptr) *out_excluded_testdriver = 0U;
    if (out_excluded_tentative != nullptr) *out_excluded_tentative = 0U;
    for (const auto& s : kSuites) {
        if (!suite_filter.empty() && suite_filter != "all") {
            if (suite_filter == "core") {
                if (!s.is_core) continue;
            } else if (suite_filter != s.name) {
                continue;
            }
        }
        const fs::path dir = wpt_root / fs::path(s.rel_dir);
        std::error_code ec;
        if (!fs::exists(dir, ec)) {
            if (trace) {
                std::printf("[wpt-testharness] missing suite dir %s (%s)\n",
                            path_to_utf8(dir).c_str(), ec.message().c_str());
            }
            continue;
        }

        std::vector<DiscoveredWptTarget> dir_files;
        std::error_code dir_ec;
        fs::recursive_directory_iterator it(
            dir, fs::directory_options::skip_permission_denied, dir_ec);
        const fs::recursive_directory_iterator end_it;
        if (dir_ec && trace) {
            std::printf("[wpt-testharness] iterator init error in %s: %s\n",
                        path_to_utf8(dir).c_str(), dir_ec.message().c_str());
        }
        size_t scanned_html = 0U;
        while (it != end_it) {
            const fs::directory_entry& ent = *it;
            std::error_code st_ec;
            if (ent.is_regular_file(st_ec)) {
                const std::string fname = path_to_utf8(ent.path().filename());
                if (fname.ends_with(".html") && !fname.ends_with("-ref.html")) {
                    ++scanned_html;
                    std::string body;
                    if (read_file_bytes(ent.path(), body)) {
                        const std::string_view head =
                            std::string_view(body).substr(0U, std::min(body.size(), kHeaderPeekBytes));
                        auto has_testharness_script = [](std::string_view sv) noexcept -> bool {
                            size_t pos = 0U;
                            while (pos < sv.size()) {
                                const size_t lt = sv.find('<', pos);
                                if (lt == std::string_view::npos) break;
                                if (sv.substr(lt).starts_with("<!--")) {
                                    const size_t ce = sv.find("-->", lt + 4U);
                                    if (ce == std::string_view::npos) break;
                                    pos = ce + 3U;
                                    continue;
                                }
                                const size_t gt = sv.find('>', lt + 1U);
                                if (gt == std::string_view::npos) break;
                                const std::string_view tag = sv.substr(lt, gt - lt + 1U);
                                if (tag.size() >= 7U &&
                                    (tag[1] == 's' || tag[1] == 'S') &&
                                    (tag[2] == 'c' || tag[2] == 'C') &&
                                    (tag[3] == 'r' || tag[3] == 'R') &&
                                    (tag[4] == 'i' || tag[4] == 'I') &&
                                    (tag[5] == 'p' || tag[5] == 'P') &&
                                    (tag[6] == 't' || tag[6] == 'T') &&
                                    tag.find("testharness.js") != std::string_view::npos) {
                                    return true;
                                }
                                pos = gt + 1U;
                            }
                            return false;
                        };
                        if (has_testharness_script(head)) {
                            const bool uses_td =
                                (body.find("testdriver.js") != std::string::npos);
                            const fs::path relp = ent.path().lexically_relative(wpt_root);
                            const std::string rel_u8 = path_to_utf8(relp);
                            if (!s.is_core) {
                                static constexpr std::string_view kSkipHelperSegs[] = {
                                    "/support/", "/resources/", "/reference/", "/references/", "/ref/"
                                };
                                bool is_helper_file = false;
                                for (const std::string_view seg : kSkipHelperSegs) {
                                    if (rel_u8.find(seg) != std::string::npos) {
                                        is_helper_file = true;
                                        break;
                                    }
                                }
                                if (is_helper_file) {
                                    it.increment(dir_ec);
                                    if (dir_ec) dir_ec.clear();
                                    continue;
                                }
                            }
                            /* Support-only sparse checkouts pulled root files from these parent dirs;
                               keep CSS suite apples-to-apples on the configured CSS test suites. */
                            if (std::string_view(s.name) == "css") {
                                static constexpr std::string_view kCssSupportOnlyDirs[] = {
                                    "css/css-animations/",
                                    "css/css-conditional/",
                                    "css/css-scroll-snap/",
                                    "css/css-transitions/",
                                    "css/css-typed-om/",
                                    "css/mediaqueries/",
                                };
                                bool skip_support_dir = false;
                                for (const std::string_view pfx : kCssSupportOnlyDirs) {
                                    if (rel_u8.starts_with(pfx)) {
                                        skip_support_dir = true;
                                        break;
                                    }
                                }
                                if (skip_support_dir) {
                                    it.increment(dir_ec);
                                    if (dir_ec) dir_ec.clear();
                                    continue;
                                }
                            }
                            const bool is_tent =
                                (fname.find(".tentative.") != std::string::npos ||
                                 rel_u8.find("/tentative/") != std::string::npos);
                            if (exclude_testdriver && uses_td) {
                                if (out_excluded_testdriver != nullptr) ++(*out_excluded_testdriver);
                            } else if (exclude_tentative && is_tent) {
                                if (out_excluded_tentative != nullptr) ++(*out_excluded_tentative);
                            } else {
                                if (!rel_u8.empty() && !rel_u8.starts_with("..")) {
                                    dir_files.push_back(
                                        DiscoveredWptTarget{s.name, rel_u8, uses_td, is_tent, false});
                                }
                            }
                        }
                    }
                }
            }
            it.increment(dir_ec);
            if (dir_ec) {
                if (trace) {
                    std::printf("[wpt-testharness] step error in %s: %s\n",
                                s.name, dir_ec.message().c_str());
                }
                dir_ec.clear();
            }
        }
        if (trace) {
            std::printf("[wpt-testharness] suite=%s scanned_html=%zu matched=%zu\n",
                        s.name, scanned_html, dir_files.size());
        }
        std::sort(dir_files.begin(), dir_files.end(),
                  [](const DiscoveredWptTarget& a, const DiscoveredWptTarget& b) {
                      return a.rel_path < b.rel_path;
                  });
        if (!full_pool && dir_files.size() > kDefaultSamplePerSuite) {
            dir_files.resize(kDefaultSamplePerSuite);
        }
        for (auto& rf : dir_files) items.push_back(std::move(rf));
    }
    return items;
}

std::string json_escape(std::string_view sv) {
    std::string out;
    out.reserve(sv.size() + 8U);
    for (char c : sv) {
        if (c == '"') out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (static_cast<unsigned char>(c) < 0x20U) out += ' ';
        else out += c;
    }
    return out;
}

void write_wpt_webplatform_reports(const fs::path& json_path,
                                   const std::vector<SingleWptOutcome>& outcomes) {
    std::error_code ec;
    if (json_path.has_parent_path()) fs::create_directories(json_path.parent_path(), ec);

    std::ofstream jout(json_path, std::ios::binary | std::ios::trunc);
    if (jout.is_open()) {
        jout << "{\n  \"suites\": {\n";
        for (size_t si = 0U; si < std::size(kSuites); ++si) {
            int f_tot = 0, f_pass = 0, s_tot = 0, s_pass = 0;
            int cf_tot = 0, cf_pass = 0, cs_tot = 0, cs_pass = 0, td_tot = 0;
            int nf_tot = 0, nf_pass = 0, ns_tot = 0, ns_pass = 0, tent_tot = 0;
            for (const auto& o : outcomes) {
                if (o.suite == kSuites[si].name) {
                    ++f_tot;
                    if (o.file_passed) ++f_pass;
                    s_tot += o.subtests_total;
                    s_pass += o.subtests_passed;
                    if (o.uses_testdriver) {
                        ++td_tot;
                    } else {
                        ++cf_tot;
                        if (o.file_passed) ++cf_pass;
                        cs_tot += o.subtests_total;
                        cs_pass += o.subtests_passed;
                    }
                    if (o.is_tentative) {
                        ++tent_tot;
                    } else if (!o.uses_testdriver) {
                        ++nf_tot;
                        if (o.file_passed) ++nf_pass;
                        ns_tot += o.subtests_total;
                        ns_pass += o.subtests_passed;
                    }
                }
            }
            jout << "    \"" << kSuites[si].name << "\": {\"files_passed\": " << f_pass
                 << ", \"files_total\": " << f_tot << ", \"subtests_passed\": " << s_pass
                 << ", \"subtests_total\": " << s_tot
                 << ", \"core_files_passed\": " << cf_pass
                 << ", \"core_files_total\": " << cf_tot
                 << ", \"core_subtests_passed\": " << cs_pass
                 << ", \"core_subtests_total\": " << cs_tot
                 << ", \"norm_files_passed\": " << nf_pass
                 << ", \"norm_files_total\": " << nf_tot
                 << ", \"norm_subtests_passed\": " << ns_pass
                 << ", \"norm_subtests_total\": " << ns_tot
                 << ", \"tentative_files_total\": " << tent_tot
                 << ", \"testdriver_files_total\": " << td_tot << "}";
            jout << (si + 1U < std::size(kSuites) ? ",\n" : "\n");
        }
        jout << "  },\n  \"failures\": [\n";
        bool first_fail = true;
        for (const auto& o : outcomes) {
            if (o.file_passed) continue;
            if (!first_fail) jout << ",\n";
            first_fail = false;
            jout << "    {\"suite\": \"" << json_escape(o.suite)
                 << "\", \"file\": \"" << json_escape(o.rel_path)
                 << "\", \"uses_testdriver\": " << (o.uses_testdriver ? "true" : "false")
                 << ", \"is_tentative\": " << (o.is_tentative ? "true" : "false")
                 << ", \"subtests_passed\": " << o.subtests_passed
                 << ", \"subtests_total\": " << o.subtests_total
                 << ", \"error\": \"" << json_escape(o.js_error) << "\"}";
        }
        jout << "\n  ]\n}\n";
    }
}

struct ThWalTempDirGuard {
    fs::path dir;
    ~ThWalTempDirGuard() {
        if (!dir.empty()) {
            std::error_code ec;
            fs::remove_all(dir, ec);
        }
    }
};

std::string resolve_th_exe_path(std::string_view argv0) {
#ifdef _WIN32
    std::vector<char> buf(static_cast<size_t>(kWin32MaxPathBuf), '\0');
    const DWORD len = GetModuleFileNameA(nullptr, buf.data(), kWin32MaxPathBuf);
    if (len > 0U && len < kWin32MaxPathBuf) {
        return std::string(buf.data(), static_cast<size_t>(len));
    }
    return std::string(argv0);
#else
    std::vector<char> buf(kPosixExePathBufLen, '\0');
    const ssize_t n = readlink("/proc/self/exe", buf.data(), buf.size() - 1U);
    if (n > 0) {
        return std::string(buf.data(), static_cast<size_t>(n));
    }
    std::error_code ec;
    const fs::path abs_p = fs::absolute(fs::path(argv0), ec);
    return ec ? std::string(argv0) : abs_p.string();
#endif
}

uint64_t current_th_pid_u64() noexcept {
#ifdef _WIN32
    return static_cast<uint64_t>(GetCurrentProcessId());
#else
    return static_cast<uint64_t>(getpid());
#endif
}

void suppress_th_worker_crash_dialogs() noexcept {
#ifdef _WIN32
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
#ifdef _MSC_VER
    _set_abort_behavior(0U, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
#endif
}

struct SpawnedThWorker {
    size_t start_idx = 0U;
    size_t end_idx = 0U;
    fs::path wal_path;
    uintmax_t last_wal_bytes = 0U;
    std::chrono::steady_clock::time_point last_progress{};
    bool active = false;
    bool timed_out = false;
#ifdef _WIN32
    HANDLE h_process = nullptr;
#else
    pid_t pid = -1;
#endif
};

bool spawn_th_worker(const std::string& exe_path,
                     const char* mode_flag,
                     const fs::path& manifest_path,
                     const fs::path& wal_path,
                     size_t start_idx,
                     size_t end_idx,
                     SpawnedThWorker& out) {
    out = SpawnedThWorker{};
    out.start_idx = start_idx;
    out.end_idx = end_idx;
    out.wal_path = wal_path;
    out.last_progress = std::chrono::steady_clock::now();
    const std::string s_start = std::to_string(start_idx);
    const std::string s_end = std::to_string(end_idx);
    const std::string s_man = manifest_path.string();
    const std::string s_wal = wal_path.string();
#ifdef _WIN32
    std::string cmd = "\"" + exe_path + "\" " + mode_flag + " --worker-range " + s_start + " " +
                      s_end + " --worker-manifest \"" + s_man + "\" --worker-wal \"" + s_wal + "\"";
    std::vector<char> cmd_buf(cmd.begin(), cmd.end());
    cmd_buf.push_back('\0');
    STARTUPINFOA si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessA(exe_path.c_str(), cmd_buf.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        return false;
    }
    CloseHandle(pi.hThread);
    out.h_process = pi.hProcess;
    out.active = true;
    return true;
#else
    std::vector<std::string> args = {
        exe_path, std::string(mode_flag), "--worker-range", s_start, s_end,
        "--worker-manifest", s_man, "--worker-wal", s_wal};
    std::vector<char*> argv_ptrs;
    argv_ptrs.reserve(args.size() + 1U);
    for (std::string& a : args) argv_ptrs.push_back(a.data());
    argv_ptrs.push_back(nullptr);
    const pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        execv(exe_path.c_str(), argv_ptrs.data());
        _exit(kPosixExecFailExitCode);
    }
    out.pid = pid;
    out.active = true;
    return true;
#endif
}

bool poll_th_worker_done(SpawnedThWorker& w) noexcept {
    if (!w.active) return true;
#ifdef _WIN32
    return WaitForSingleObject(w.h_process, 0U) == WAIT_OBJECT_0;
#else
    int status = 0;
    return waitpid(w.pid, &status, WNOHANG) > 0;
#endif
}

void kill_and_close_th_worker(SpawnedThWorker& w, bool force_kill) noexcept {
    if (!w.active) return;
#ifdef _WIN32
    if (force_kill) {
        (void)TerminateProcess(w.h_process, kWin32WatchdogExitCode);
        (void)WaitForSingleObject(w.h_process, kWin32KillJoinMs);
    }
    CloseHandle(w.h_process);
    w.h_process = nullptr;
#else
    if (force_kill) {
        (void)kill(w.pid, SIGKILL);
        int status = 0;
        (void)waitpid(w.pid, &status, 0);
    }
    w.pid = -1;
#endif
    w.active = false;
}

bool write_th_manifest(const fs::path& manifest_path,
                       const std::vector<DiscoveredWptTarget>& targets) {
    std::ofstream ofs(manifest_path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return false;
    for (const DiscoveredWptTarget& t : targets) {
        ofs << t.suite << '\t' << t.rel_path << '\t' << (t.uses_testdriver ? 1 : 0) << '\t'
            << (t.is_tentative ? 1 : 0) << '\t' << (t.is_js_generated ? 1 : 0) << '\n';
    }
    return ofs.good();
}

bool read_th_manifest(const fs::path& manifest_path, std::vector<DiscoveredWptTarget>& out) {
    std::ifstream ifs(manifest_path, std::ios::binary);
    if (!ifs.is_open()) return false;
    std::string line;
    while (std::getline(ifs, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        std::vector<std::string> cols;
        size_t pos = 0U;
        while (pos <= line.size()) {
            const size_t tab = line.find('\t', pos);
            if (tab == std::string::npos) {
                cols.push_back(line.substr(pos));
                break;
            }
            cols.push_back(line.substr(pos, tab - pos));
            pos = tab + 1U;
        }
        if (cols.size() < kThManifestColCount) continue;
        DiscoveredWptTarget dt{};
        dt.suite = std::move(cols[0]);
        dt.rel_path = std::move(cols[1]);
        dt.uses_testdriver = (cols[2] == "1");
        dt.is_tentative = (cols[3] == "1");
        dt.is_js_generated = (cols[4] == "1");
        out.push_back(std::move(dt));
    }
    return true;
}

} /* namespace */

int main(int argc, char** argv) {
    const std::string self_exe = resolve_th_exe_path(argc > 0 && argv[0] != nullptr ? argv[0] : "");
    bool full_pool = false;
    bool extra_pool = false;
    bool js_generated = false;
    bool strict = false;
    bool trace = false;
    bool exclude_testdriver = false;
    bool exclude_tentative = false;
    bool worker_mode = false;
    size_t worker_start = 0U;
    size_t worker_end = 0U;
    std::string worker_manifest_path;
    std::string worker_wal_path;
    size_t jobs_override = 0U;
    std::string suite_filter = "all";
    std::string path_filter;
    fs::path report_json;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--full-pool") full_pool = true;
        else if (arg == "--extra-pool") extra_pool = true;
        else if (arg == "--js-generated") js_generated = true;
        else if (arg == "--strict") strict = true;
        else if (arg == "--trace") trace = true;
        else if (arg == "--exclude-testdriver") exclude_testdriver = true;
        else if (arg == "--exclude-tentative") exclude_tentative = true;
        else if (arg == "--jobs" && i + 1 < argc) {
            const int parsed_jobs = std::atoi(argv[++i]);
            jobs_override = static_cast<size_t>(
                std::clamp(parsed_jobs, 1, static_cast<int>(kMaxWorkersCap)));
        }
        else if (arg == "--suite" && i + 1 < argc) suite_filter = argv[++i];
        else if (arg == "--filter" && i + 1 < argc) path_filter = argv[++i];
        else if (arg == "--report-json" && i + 1 < argc) report_json = argv[++i];
        else if (arg == "--worker-range" && i + 2 < argc) {
            worker_mode = true;
            worker_start = static_cast<size_t>(std::strtoull(argv[++i], nullptr, kDecimalRadix));
            worker_end = static_cast<size_t>(std::strtoull(argv[++i], nullptr, kDecimalRadix));
        }
        else if (arg == "--worker-manifest" && i + 1 < argc) worker_manifest_path = argv[++i];
        else if (arg == "--worker-wal" && i + 1 < argc) worker_wal_path = argv[++i];
    }

    const fs::path src_dir(GRAVITY_SOURCE_DIR);
    const fs::path wpt_root = src_dir / "third_party" / "specs" / "wpt";
    std::string shim_js;
    if (!read_file_bytes(src_dir / "tests" / "conformance" / "wpt_testharness_shim.js", shim_js)) {
        return 1;
    }

    if (worker_mode) {
        suppress_th_worker_crash_dialogs();
        std::vector<DiscoveredWptTarget> wtargets;
        if (!read_th_manifest(fs::path(worker_manifest_path), wtargets)) return 1;
        std::ofstream wal(worker_wal_path, std::ios::binary | std::ios::trunc);
        if (!wal.is_open()) return 1;
        const size_t lim = std::min(worker_end, wtargets.size());
        for (size_t idx = worker_start; idx < lim; ++idx) {
            wal << "B " << idx << '\n';
            wal.flush();
            const SingleWptOutcome oc = run_single_wpt_js_file(
                wpt_root, shim_js, wtargets[idx].suite, wtargets[idx].rel_path,
                wtargets[idx].uses_testdriver, wtargets[idx].is_tentative,
                wtargets[idx].is_js_generated, true);
            wal << "R " << idx << ' ' << (oc.file_passed ? 1 : 0) << ' ' << oc.subtests_total
                << ' ' << oc.subtests_passed << ' ' << oc.subtests_failed << '\n';
            wal.flush();
        }
        return 0;
    }

    GRAVITY_RUN_TEST(test_wpt_testharness_shim_self_test);

    const bool run_extra_mode = extra_pool || js_generated;
    size_t excluded_td = 0U;
    size_t excluded_tent = 0U;
    std::vector<DiscoveredWptTarget> targets =
        run_extra_mode
            ? discover_wpt_extra_js_tests(wpt_root, suite_filter, js_generated, trace)
            : discover_wpt_js_tests(wpt_root, suite_filter, full_pool, exclude_testdriver,
                                    exclude_tentative, trace, &excluded_td, &excluded_tent);
    if (!path_filter.empty()) {
        targets.erase(std::remove_if(targets.begin(), targets.end(),
                                     [&](const DiscoveredWptTarget& dt) {
                                         return dt.rel_path.find(path_filter) == std::string::npos;
                                     }),
                      targets.end());
    }
    const char* log_tag = js_generated
                              ? "[wpt-testharness-generated]"
                              : (extra_pool ? "[wpt-testharness-extra]" : "[wpt-testharness]");
    std::printf("%s discovered %zu targets (suite=%s, full_pool=%d, excluded_testdriver=%zu, excluded_tentative=%zu)\n",
                log_tag, targets.size(), suite_filter.c_str(), (full_pool || run_extra_mode) ? 1 : 0,
                excluded_td, excluded_tent);
    std::fflush(stdout);
    if (!targets.empty()) {
        const auto t0 = std::chrono::steady_clock::now();
        std::vector<SingleWptOutcome> outcomes(targets.size());
        const size_t hw =
            jobs_override > 0U
                ? std::min(jobs_override, targets.size())
                : std::clamp<size_t>(std::thread::hardware_concurrency(), 1U,
                                       std::min(kMaxWorkersCap, targets.size()));
        size_t crashes = 0U;
        size_t timeouts = 0U;

        if (run_extra_mode && !trace) {
            using Clock = std::chrono::steady_clock;
            const auto stamp = static_cast<uint64_t>(Clock::now().time_since_epoch().count());
            ThWalTempDirGuard tmp_guard{
                fs::temp_directory_path() /
                ("gravity_th_wal_" + std::to_string(current_th_pid_u64()) + "_" + std::to_string(stamp))};
            std::error_code mk_ec;
            fs::create_directories(tmp_guard.dir, mk_ec);
            const fs::path manifest_path = tmp_guard.dir / "manifest.tsv";
            if (!write_th_manifest(manifest_path, targets)) return 1;

            std::vector<std::pair<size_t, size_t>> queue;
            for (size_t s = 0U; s < targets.size(); s += kExtraWorkerShardSize) {
                queue.emplace_back(s, std::min(s + kExtraWorkerShardSize, targets.size()));
            }
            const char* mode_flag = js_generated ? "--js-generated" : "--extra-pool";
            const size_t max_slots = std::min(hw, queue.size());
            std::vector<SpawnedThWorker> slots(max_slots);
            std::vector<bool> completed(targets.size(), false);
            size_t next_wal_id = 0U;

            auto launch_next = [&](SpawnedThWorker& slot) {
                while (!queue.empty()) {
                    const auto [st, en] = queue.back();
                    queue.pop_back();
                    const fs::path wp = tmp_guard.dir / ("w_" + std::to_string(next_wal_id++) + ".wal");
                    if (spawn_th_worker(self_exe, mode_flag, manifest_path, wp, st, en, slot)) {
                        return;
                    }
                    for (size_t k = st; k < en; ++k) {
                        SingleWptOutcome fail_oc{};
                        fail_oc.suite = targets[k].suite;
                        fail_oc.rel_path = targets[k].rel_path;
                        fail_oc.uses_testdriver = targets[k].uses_testdriver;
                        fail_oc.is_tentative = targets[k].is_tentative;
                        fail_oc.file_passed = false;
                        fail_oc.js_error = "spawn_failed";
                        outcomes[k] = std::move(fail_oc);
                        completed[k] = true;
                    }
                    crashes += (en - st);
                }
            };
            for (SpawnedThWorker& slot : slots) launch_next(slot);

            for (;;) {
                size_t active_cnt = 0U;
                const auto now = Clock::now();
                for (SpawnedThWorker& slot : slots) {
                    if (!slot.active) continue;
                    bool finished = poll_th_worker_done(slot);
                    if (!finished) {
                        std::error_code sz_ec;
                        const uintmax_t cur_sz = fs::file_size(slot.wal_path, sz_ec);
                        if (!sz_ec && cur_sz > slot.last_wal_bytes) {
                            slot.last_wal_bytes = cur_sz;
                            slot.last_progress = now;
                        }
                        const auto idle_ms = static_cast<uint64_t>(
                            std::chrono::duration_cast<std::chrono::milliseconds>(
                                now - slot.last_progress)
                                .count());
                        if (idle_ms >= kExtraPerTestWatchdogMs) {
                            slot.timed_out = true;
                            kill_and_close_th_worker(slot, true);
                            finished = true;
                        }
                    } else {
                        kill_and_close_th_worker(slot, false);
                    }
                    if (finished) {
                        size_t last_started = 0U;
                        bool has_started = false;
                        std::ifstream wal_in(slot.wal_path, std::ios::binary);
                        std::string line;
                        while (std::getline(wal_in, line)) {
                            if (line.size() < kMinWalLineLen) continue;
                            if (line[0] == 'B' && line[1] == ' ') {
                                last_started = static_cast<size_t>(
                                    std::strtoull(line.c_str() + kWalLinePrefixLen, nullptr,
                                                  kDecimalRadix));
                                has_started = true;
                            } else if (line[0] == 'R' && line[1] == ' ') {
                                size_t r_idx = 0U;
                                int r_pass = 0, r_st = 0, r_sp = 0, r_sf = 0;
                                std::istringstream iss(line.substr(kWalLinePrefixLen));
                                if (iss >> r_idx >> r_pass >> r_st >> r_sp >> r_sf &&
                                    r_idx < targets.size()) {
                                    SingleWptOutcome oc{};
                                    oc.suite = targets[r_idx].suite;
                                    oc.rel_path = targets[r_idx].rel_path;
                                    oc.uses_testdriver = targets[r_idx].uses_testdriver;
                                    oc.is_tentative = targets[r_idx].is_tentative;
                                    oc.file_passed = (r_pass != 0);
                                    oc.subtests_total = r_st;
                                    oc.subtests_passed = r_sp;
                                    oc.subtests_failed = r_sf;
                                    outcomes[r_idx] = std::move(oc);
                                    completed[r_idx] = true;
                                }
                            }
                        }
                        wal_in.close();
                        std::error_code rm_ec;
                        fs::remove(slot.wal_path, rm_ec);

                        size_t first_missing = slot.end_idx;
                        for (size_t k = slot.start_idx; k < slot.end_idx; ++k) {
                            if (!completed[k]) { first_missing = k; break; }
                        }
                        if (first_missing < slot.end_idx) {
                            const size_t fault_idx =
                                (has_started && last_started >= slot.start_idx &&
                                 last_started < slot.end_idx && !completed[last_started])
                                    ? last_started
                                    : first_missing;
                            SingleWptOutcome fail_oc{};
                            fail_oc.suite = targets[fault_idx].suite;
                            fail_oc.rel_path = targets[fault_idx].rel_path;
                            fail_oc.uses_testdriver = targets[fault_idx].uses_testdriver;
                            fail_oc.is_tentative = targets[fault_idx].is_tentative;
                            fail_oc.file_passed = false;
                            fail_oc.js_error = slot.timed_out ? "watchdog_timeout" : "worker_crash";
                            outcomes[fault_idx] = std::move(fail_oc);
                            completed[fault_idx] = true;
                            if (slot.timed_out) ++timeouts;
                            else ++crashes;
                            if (fault_idx + 1U < slot.end_idx) {
                                queue.emplace_back(fault_idx + 1U, slot.end_idx);
                            }
                        }
                        launch_next(slot);
                    }
                    if (slot.active) ++active_cnt;
                }
                if (active_cnt == 0U && queue.empty()) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(kSupervisorPollSleepMs));
            }
        } else {
            std::atomic<size_t> next_idx{0U};
            std::vector<std::thread> workers;
            workers.reserve(hw);
            for (size_t wi = 0U; wi < hw; ++wi) {
                workers.emplace_back([&]() {
                    for (;;) {
                        const size_t idx = next_idx.fetch_add(1U, std::memory_order_relaxed);
                        if (idx >= targets.size()) break;
                        if (trace) {
                            std::printf("RUN [%zu]: %s\n", idx, targets[idx].rel_path.c_str());
                            std::fflush(stdout);
                        }
                        outcomes[idx] = run_single_wpt_js_file(
                            wpt_root, shim_js, targets[idx].suite, targets[idx].rel_path,
                            targets[idx].uses_testdriver, targets[idx].is_tentative,
                            targets[idx].is_js_generated, run_extra_mode);
                        if (trace) {
                            std::printf("DONE [%zu]: %s\n", idx, targets[idx].rel_path.c_str());
                            std::fflush(stdout);
                        }
                    }
                });
            }
            for (auto& w : workers) w.join();
        }
        const double elapsed_ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

        int grand_files = 0, grand_pass = 0, grand_sub_t = 0, grand_sub_p = 0;
        int core_files = 0, core_pass = 0, core_sub_t = 0, core_sub_p = 0;
        int norm_files = 0, norm_pass = 0, norm_sub_t = 0, norm_sub_p = 0;
        for (const auto& s : kSuites) {
            int f_tot = 0, f_pass = 0, s_tot = 0, s_pass = 0;
            int cf_tot = 0, cf_pass = 0, cs_tot = 0, cs_pass = 0;
            int nf_tot = 0, nf_pass = 0, ns_tot = 0, ns_pass = 0;
            for (const auto& o : outcomes) {
                if (o.suite == s.name) {
                    ++f_tot;
                    if (o.file_passed) ++f_pass;
                    s_tot += o.subtests_total;
                    s_pass += o.subtests_passed;
                    if (!o.uses_testdriver) {
                        ++cf_tot;
                        if (o.file_passed) ++cf_pass;
                        cs_tot += o.subtests_total;
                        cs_pass += o.subtests_passed;
                        if (!o.is_tentative) {
                            ++nf_tot;
                            if (o.file_passed) ++nf_pass;
                            ns_tot += o.subtests_total;
                            ns_pass += o.subtests_passed;
                        }
                    }
                }
            }
            if (f_tot > 0) {
                grand_files += f_tot;
                grand_pass += f_pass;
                grand_sub_t += s_tot;
                grand_sub_p += s_pass;
                core_files += cf_tot;
                core_pass += cf_pass;
                core_sub_t += cs_tot;
                core_sub_p += cs_pass;
                norm_files += nf_tot;
                norm_pass += nf_pass;
                norm_sub_t += ns_tot;
                norm_sub_p += ns_pass;
                const double cf_pct = cf_tot > 0 ? (100.0 * cf_pass / cf_tot) : 0.0;
                const double cs_pct = cs_tot > 0 ? (100.0 * cs_pass / cs_tot) : 0.0;
                const double nf_pct = nf_tot > 0 ? (100.0 * nf_pass / nf_tot) : 0.0;
                std::printf("%s %-13s %4d / %4d files  (%5d / %5d subtests) | core: %4d/%4d (%.2f%%) files, %5d/%5d (%.2f%%) subtests | norm: %4d/%4d (%.2f%%)\n",
                            log_tag, s.name, f_pass, f_tot, s_pass, s_tot,
                            cf_pass, cf_tot, cf_pct, cs_pass, cs_tot, cs_pct,
                            nf_pass, nf_tot, nf_pct);
            }
        }
        if (trace && targets.size() <= 4U) {
            for (const auto& o : outcomes) {
                if (!o.file_passed) {
                    std::printf("[trace-fail] %s (%d/%d): %s\n",
                                o.rel_path.c_str(), o.subtests_passed, o.subtests_total,
                                o.js_error.c_str());
                }
            }
        }
        if (run_extra_mode) {
            std::printf("%s TOTAL    %4d / %4d files  (%5d / %5d subtests) | core: %4d/%4d files, %5d/%5d subtests | norm: %4d/%4d files, %5d/%5d subtests in %.1f ms (%zu workers, crashes=%zu, timeouts=%zu)\n",
                        log_tag, grand_pass, grand_files, grand_sub_p, grand_sub_t,
                        core_pass, core_files, core_sub_p, core_sub_t,
                        norm_pass, norm_files, norm_sub_p, norm_sub_t, elapsed_ms, hw,
                        crashes, timeouts);
        } else {
            std::printf("%s TOTAL    %4d / %4d files  (%5d / %5d subtests) | core: %4d/%4d files, %5d/%5d subtests | norm: %4d/%4d files, %5d/%5d subtests in %.1f ms (%zu workers)\n",
                        log_tag, grand_pass, grand_files, grand_sub_p, grand_sub_t,
                        core_pass, core_files, core_sub_p, core_sub_t,
                        norm_pass, norm_files, norm_sub_p, norm_sub_t, elapsed_ms, hw);
        }

        if (!report_json.empty()) write_wpt_webplatform_reports(report_json, outcomes);
        if (strict && grand_pass != grand_files) return 1;
        if (grand_sub_p == 0 && grand_files > 0) return 1;
    }

    GRAVITY_TEST_SUMMARY();
}
