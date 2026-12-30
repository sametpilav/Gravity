#include "gravity/gravity.hpp"
#include "gravity/core/spec_constants.h"
#ifdef GRAVITY_HAVE_QUICKJS
#include "gravity/adapters/script_quickjs.h"
#endif
#include "test_harness.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

namespace {

int test_w1d_native_url_and_params_abi() {
    constexpr std::string_view kHref = "https://user:pass@example.org:8443/a/b?k=2&a=1#frag";
    GravityUrl* url = nullptr;
    GRAVITY_TEST_CHECK(gravity_url_parse(kHref.data(), kHref.size(), nullptr, nullptr, &url) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(url != nullptr);
    const GravityStrSpan parsed = gravity_url_href(url);
    GRAVITY_TEST_CHECK(parsed.length == kHref.size());
    GRAVITY_TEST_CHECK(std::memcmp(parsed.data, kHref.data(), kHref.size()) == 0);
    gravity_url_destroy(url);

    constexpr std::string_view kQuery = "z=9&a=1&a=2&b=3";
    constexpr size_t kExpectedInitialCount = 4U;
    GravityUrlSearchParams* sp = gravity_url_search_params_create(kQuery.data(), kQuery.size(), nullptr);
    GRAVITY_TEST_CHECK(sp != nullptr);
    GRAVITY_TEST_CHECK(gravity_url_search_params_count(sp) == kExpectedInitialCount);
    gravity_url_search_params_sort(sp);
    const GravityStrSpan first_key = gravity_url_search_params_name_at(sp, 0U);
    GRAVITY_TEST_CHECK(std::string_view(first_key.data, first_key.length) == "a");
    gravity_url_search_params_destroy(sp);
    return 0;
}

int test_w1d_native_css_parser_security_and_regressions() {
    constexpr size_t kCanonBufCap = 512U;
    auto supports_prop = [](std::string_view prop, std::string_view val) -> bool {
        return gravity_css_supports_property_value(prop.data(), prop.size(), val.data(), val.size());
    };
    auto canon_prop = [&](std::string_view prop, std::string_view val, std::string& out) -> bool {
        char buf[kCanonBufCap]{};
        size_t out_len = 0U;
        if (!gravity_css_validate_inline_property(
                prop.data(), prop.size(), val.data(), val.size(), buf, sizeof(buf), &out_len)) {
            return false;
        }
        out.assign(buf, out_len);
        return true;
    };

    /* 1. Bounded recursion guard for nested light-dark() and cross-fade() (DoS protection). */
    constexpr size_t kExcessNestingDepth = static_cast<size_t>(GRAVITY_CSS_MAX_NESTING_DEPTH) + 8U;
    constexpr size_t kAdversarialNestingDepth = 256U;
    std::string deep_ld = "none";
    std::string deep_cf = "red";
    for (size_t i = 0U; i < kExcessNestingDepth; ++i) {
        deep_ld = "light-dark(" + deep_ld + ", none)";
        deep_cf = "cross-fade(" + deep_cf + " 50%, blue)";
    }
    GRAVITY_TEST_CHECK(!supports_prop("background-image", deep_ld));
    GRAVITY_TEST_CHECK(!supports_prop("background-image", deep_cf));
    for (size_t i = kExcessNestingDepth; i < kAdversarialNestingDepth; ++i) {
        deep_ld = "light-dark(" + deep_ld + ", none)";
        deep_cf = "cross-fade(" + deep_cf + " 50%, blue)";
    }
    GRAVITY_TEST_CHECK(!supports_prop("background-image", deep_ld));
    GRAVITY_TEST_CHECK(!supports_prop("background-image", deep_cf));
    GRAVITY_TEST_CHECK(supports_prop("background-image", "light-dark(none, linear-gradient(red, blue))"));
    GRAVITY_TEST_CHECK(supports_prop("background-image", "cross-fade(red 50%, linear-gradient(red, blue))"));

    /* 2. Non-finite / overflowing integer and float token guards (UBSan float-cast-overflow). */
    constexpr size_t kOverflowDigits = 350U;
    const std::string huge_int(kOverflowDigits, '9');
    GRAVITY_TEST_CHECK(!supports_prop("text-combine-upright", "digits " + huge_int));
    GRAVITY_TEST_CHECK(!supports_prop("hyphenate-limit-chars", huge_int));
    GRAVITY_TEST_CHECK(!supports_prop("hyphenate-limit-lines", huge_int));
    GRAVITY_TEST_CHECK(!supports_prop("line-clamp", huge_int));
    GRAVITY_TEST_CHECK(!supports_prop("-webkit-line-clamp", huge_int));
    GRAVITY_TEST_CHECK(!supports_prop("columns", huge_int));
    GRAVITY_TEST_CHECK(!supports_prop("reading-order", huge_int));
    GRAVITY_TEST_CHECK(!supports_prop("border-image-outset", huge_int));
    GRAVITY_TEST_CHECK(!supports_prop("text-autospace-size", huge_int));
    GRAVITY_TEST_CHECK(!supports_prop("background-image", "radial-gradient(1e999px, red, blue)"));
    GRAVITY_TEST_CHECK(!supports_prop("background-image", "cross-fade(red 1e999%, blue)"));

    std::string canon;
    GRAVITY_TEST_CHECK(canon_prop("text-combine-upright", "digits 2", canon) && canon == "digits");
    GRAVITY_TEST_CHECK(canon_prop("text-combine-upright", "digits 4", canon) && canon == "digits 4");

    /* 3. background shorthand slicing vs background-image single-layer strictness. */
    GRAVITY_TEST_CHECK(canon_prop("background", "red linear-gradient(to top left, red 0, blue 100%) no-repeat", canon));
    GRAVITY_TEST_CHECK(canon == "red linear-gradient(to left top, red 0px, blue 100%) no-repeat");
    GRAVITY_TEST_CHECK(supports_prop("background", "linear-gradient(red, blue) no-repeat"));
    GRAVITY_TEST_CHECK(supports_prop("background", "red cross-fade(red 50%, blue) center"));
    GRAVITY_TEST_CHECK(supports_prop("background", "red -webkit-radial-gradient(center, circle, red, blue) no-repeat"));
    GRAVITY_TEST_CHECK(supports_prop("background-image", "image(linear-gradient(red, blue))"));
    GRAVITY_TEST_CHECK(!supports_prop("background-image", "red linear-gradient(red, blue)"));
    GRAVITY_TEST_CHECK(!supports_prop("background-image", "linear-gradient(red, blue) no-repeat"));
    GRAVITY_TEST_CHECK(!supports_prop("background", "red linear-gradient(to bogus, red, blue)"));
    GRAVITY_TEST_CHECK(!supports_prop("background", "red radial-gradient(-10px, red, blue)"));

    /* 4. conic-gradient must NOT rewrite unitless 0 angle stops to 0px; linear/radial do. */
    GRAVITY_TEST_CHECK(canon_prop("background-image", "conic-gradient(from 0, red 0, blue 1turn)", canon));
    GRAVITY_TEST_CHECK(canon.find("0px") == std::string::npos);
    GRAVITY_TEST_CHECK(canon_prop("background-image", "radial-gradient(circle 10px, red 0, blue 100%)", canon));
    GRAVITY_TEST_CHECK(canon.find("radial-gradient(10px,") == 0U);
    GRAVITY_TEST_CHECK(canon.find("0px") != std::string::npos);

    /* 5. rotate: <angle> <x> <y> 0 ordering with unitless 0 vector component. */
    GRAVITY_TEST_CHECK(canon_prop("rotate", "45deg 1 0 0", canon) && canon == "x 45deg");
    GRAVITY_TEST_CHECK(canon_prop("rotate", "45deg 0 1 0", canon) && canon == "y 45deg");
    GRAVITY_TEST_CHECK(canon_prop("rotate", "45deg 1 2 0", canon) && canon == "1 2 0 45deg");
    GRAVITY_TEST_CHECK(canon_prop("rotate", "1 2 0 45deg", canon) && canon == "1 2 0 45deg");
    GRAVITY_TEST_CHECK(!supports_prop("rotate", "1 2 3 4"));

    /* 6. Minor cleanups: padded edge commas, transform camelCase/rotate3d(0), round calc(/), text-spacing. */
    GRAVITY_TEST_CHECK(!supports_prop("background-image", "-webkit-radial-gradient( , red, blue)"));
    GRAVITY_TEST_CHECK(!supports_prop("background-image", "-webkit-radial-gradient(red, blue, )"));
    GRAVITY_TEST_CHECK(canon_prop("transform", "scaleX(50%) skewY(0) rotate3d(1, 0, 0, 0)", canon));
    GRAVITY_TEST_CHECK(canon == "scalex(0.5) skewy(0deg) rotate3d(1, 0, 0, 0deg)");
    GRAVITY_TEST_CHECK(supports_prop("clip-path", "xywh(10px 20px 30px 40px round calc(10px / 2))"));
    GRAVITY_TEST_CHECK(supports_prop("text-spacing", "trim-start ideograph-alpha ideograph-numeric punctuation insert"));
    GRAVITY_TEST_CHECK(!supports_prop("text-spacing", "insert replace"));
    GRAVITY_TEST_CHECK(supports_prop("overflow-clip-margin", "-10px content-box"));
    return 0;
}

#ifdef GRAVITY_HAVE_QUICKJS

constexpr uint32_t kTestViewportW = 320U;
constexpr uint32_t kTestViewportH = 240U;
constexpr std::string_view kTestBaseUrl = "https://w1d.test/dir/page.html";
constexpr std::string_view kPassSentinel = "PASS";

bool run_w1d_js_page(std::string_view html, std::string& out_log) {
    gravity::QuickJsRuntime qjs;
    if (!qjs.valid()) return false;
    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kTestViewportW;
    cfg.viewport_height = kTestViewportH;
    cfg.script_port = qjs.port();
    auto page = gravity::Page::create(&cfg);
    if (!page.valid()) return false;
    if (page.load_html(html, kTestBaseUrl) != GRAVITY_OK) return false;
    out_log = std::string(qjs.console_log());
    if (out_log != kPassSentinel) {
        std::fprintf(stderr, "[w1d-js-log] %s\n", out_log.c_str());
    }
    return true;
}

int test_w1d_quickjs_whatwg_url_and_search_params() {
    const GravityQuickJsConfig qcfg = gravity_script_quickjs_default_config();
    GRAVITY_TEST_CHECK(qcfg.memory_limit_bytes == GRAVITY_QUICKJS_DEFAULT_MEMORY_LIMIT_BYTES);

    constexpr std::string_view kHtml = R"HTML(<!DOCTYPE html>
<html><head><base href="https://base.example/sub/doc.html"></head><body>
<a id="lnk" href="../rel?x=1#top">go</a>
<script>
(function(){
  const assert = (cond, msg) => { if (!cond) throw new Error(msg); };
  assert(URL.canParse('https://example.org/a') === true, 'canParse valid');
  assert(URL.canParse('not a url') === false, 'canParse invalid');
  assert(URL.canParse('/p', 'https://example.org/x') === true, 'canParse rel');
  assert(URL.parse('not a url') === null, 'URL.parse invalid');
  const p = URL.parse('/q?k=v', 'https://example.org:8080/base');
  assert(p && p.href === 'https://example.org:8080/q?k=v', 'URL.parse rel');
  let threw = false;
  try { new URL('http://[bad'); } catch (e) { threw = e instanceof TypeError; }
  assert(threw, 'invalid URL throws TypeError');

  const u = new URL('https://u:p@example.org:8443/path?b=2&a=1#h');
  assert(u.protocol === 'https:', 'protocol');
  assert(u.username === 'u' && u.password === 'p', 'creds');
  assert(u.host === 'example.org:8443' && u.hostname === 'example.org' && u.port === '8443', 'host');
  assert(u.origin === 'https://example.org:8443', 'origin');
  u.protocol = 'http:';
  u.username = 'neo';
  u.password = 'sec';
  u.hostname = 'sub.example.org';
  u.port = '9000';
  u.pathname = '/new/p';
  u.search = '?z=9&a=1&a=2';
  u.hash = '#sec';
  assert(u.href === 'http://neo:sec@sub.example.org:9000/new/p?z=9&a=1&a=2#sec', 'setters: ' + u.href);

  const zPort = new URL('https://example.org:0/');
  assert(zPort.port === '0' && zPort.origin === 'https://example.org:0', 'port 0');
  const blobU = new URL('blob:https://example.org/550e8400');
  assert(blobU.origin === 'https://example.org', 'blob origin');

  const sp = u.searchParams;
  assert(sp.size === 3, 'sp.size');
  assert(sp.has('a', '2') === true && sp.has('a', '99') === false, 'sp.has(k,v)');
  sp.delete('a', '1');
  assert(sp.size === 2 && sp.getAll('a').join(',') === '2', 'sp.delete(k,v)');
  sp.append('\uFF00', 'hi');
  sp.append('\uD83D\uDE00', 'surr');
  sp.sort();
  const keys = Array.from(sp.keys());
  assert(keys.indexOf('\uD83D\uDE00') < keys.indexOf('\uFF00'), 'UTF-16 code-unit sort');
  const seen = [];
  sp.forEach(function(v, k, self) { seen.push(this.tag + ':' + k + '=' + v + ':' + (self === sp)); }, { tag: 'T' });
  assert(seen.length === sp.size && seen[0].startsWith('T:'), 'forEach thisArg');

  const sp2 = new URLSearchParams([['k', '1'], ['k', '2']]);
  assert(sp2.toString() === 'k=1&k=2', 'iterable ctor');
  const sp3 = new URLSearchParams({ a: 'x', b: 'y' });
  assert(sp3.toString() === 'a=x&b=y', 'record ctor');

  const lnk = document.getElementById('lnk');
  assert(lnk.href === 'https://base.example/rel?x=1#top', 'anchor base href: ' + lnk.href);
  console.log('PASS');
})();
</script></body></html>)HTML";

    std::string log;
    GRAVITY_TEST_CHECK(run_w1d_js_page(kHtml, log));
    GRAVITY_TEST_CHECK(log == kPassSentinel);
    return 0;
}

int test_w1d_quickjs_svg2_dom_and_geometry() {
    constexpr std::string_view kHtml = R"HTML(<!DOCTYPE html>
<html><body>
<svg id="s" width="200" height="100" viewBox="0 0 200 100" xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink">
  <rect id="r" x="10" y="20" width="40" height="30" transform="translate(5, 10) scale(2)"/>
  <circle id="c" cx="50" cy="50" r="10"/>
  <path id="p" d="M 0 0 L 30 40"/>
  <text id="t" x="10" y="20" font-size="16">Hello</text>
  <a id="a1" href="#modern" xlink:href="#legacy"></a>
</svg>
<script>
(function(){
  const assert = (cond, msg) => { if (!cond) throw new Error(msg); };
  const near = (a, b, eps = 1e-3) => Math.abs(a - b) <= eps;

  const pt = new DOMPoint(3, 4);
  const rc = new DOMRect(10, 20, 30, 40);
  assert(pt.x === 3 && pt.y === 4 && rc.right === 40 && rc.bottom === 60, 'DOMPoint/DOMRect');
  const m2d = new DOMMatrix().translate(10, 20).scale(2, 3);
  assert(m2d.is2D === true && near(m2d.a, 2) && near(m2d.d, 3) && near(m2d.e, 10) && near(m2d.f, 20), 'DOMMatrix 2D');
  const inv = m2d.inverse();
  const id = m2d.multiply(inv);
  assert(near(id.a, 1) && near(id.d, 1) && near(id.e, 0) && near(id.f, 0), 'DOMMatrix 2D inverse');
  const m3d = new DOMMatrix().translate(1, 2, 3).rotateAxisAngle(0, 0, 1, 90);
  assert(m3d.is2D === false && near(m3d.m43, 3), 'DOMMatrix 3D');
  const tp = m2d.transformPoint(new DOMPoint(5, 5));
  assert(near(tp.x, 20) && near(tp.y, 35), 'transformPoint');

  const s = document.getElementById('s');
  const r = document.getElementById('r');
  const c = document.getElementById('c');
  const p = document.getElementById('p');
  const t = document.getElementById('t');
  const a1 = document.getElementById('a1');

  assert(s.viewBox.baseVal.width === 200 && s.viewBox.baseVal.height === 100, 'viewBox');
  s.currentScale = 2.5;
  assert(near(s.currentScale, 2.5) && s.currentTranslate && near(s.currentTranslate.x, 0), 'currentScale/Translate');
  s.setCurrentTime(4.25);
  assert(near(s.getCurrentTime(), 4.25), 'SMIL setCurrentTime');
  s.pauseAnimations();
  assert(s.animationsPaused() === true, 'pauseAnimations');
  s.unpauseAnimations();
  assert(s.animationsPaused() === false, 'unpauseAnimations');

  const len = s.createSVGLength();
  len.newValueSpecifiedUnits(SVGLength.SVG_LENGTHTYPE_IN, 1);
  len.convertToSpecifiedUnits(SVGLength.SVG_LENGTHTYPE_PX);
  assert(near(len.value, 96), 'SVGLength in->px: ' + len.value);
  assert(r.width.baseVal.value === 40 && r.height.baseVal.value === 30, 'SVGAnimatedLength');

  const tlist = r.transform.baseVal;
  assert(tlist.numberOfItems === 2, 'transformList count');
  const cons = tlist.consolidate();
  assert(cons && near(cons.matrix.a, 2) && near(cons.matrix.e, 5) && near(cons.matrix.f, 10), 'consolidate');
  const rotT = s.createSVGTransform();
  rotT.setRotate(90, 10, 20);
  assert(rotT.type === SVGTransform.SVG_TRANSFORM_ROTATE && near(rotT.angle, 90), 'setRotate');
  const matT = tlist.createSVGTransformFromMatrix(s.createSVGMatrix().translate(7, 8));
  assert(matT && near(matT.matrix.e, 7) && near(matT.matrix.f, 8), 'createSVGTransformFromMatrix');

  assert(near(p.getTotalLength(), 50), 'path getTotalLength: ' + p.getTotalLength());
  const mid = p.getPointAtLength(25);
  assert(near(mid.x, 15) && near(mid.y, 20), 'path getPointAtLength');
  assert(near(c.getTotalLength(), 2 * Math.PI * 10, 0.2), 'circle getTotalLength');
  assert(c.isPointInFill(s.createSVGPoint ? Object.assign(s.createSVGPoint(), { x: 50, y: 50 }) : new DOMPoint(50, 50)) === true, 'isPointInFill inside');
  assert(c.isPointInFill(new DOMPoint(100, 100)) === false, 'isPointInFill outside');
  assert(t.getNumberOfChars() === 5 && t.getComputedTextLength() > 0, 'SVGTextContentElement');
  assert(a1.href.baseVal === '#modern', 'SVGAElement href > xlink:href');
  console.log('PASS');
})();
</script></body></html>)HTML";

    std::string log;
    GRAVITY_TEST_CHECK(run_w1d_js_page(kHtml, log));
    GRAVITY_TEST_CHECK(log == kPassSentinel);
    return 0;
}

int test_w1d_quickjs_cssom_selectors_compat() {
    constexpr std::string_view kHtml = R"HTML(<!DOCTYPE html>
<html><head><style id="st">
@media screen { .a { color: red; } }
@font-palette-values --pal { font-family: MyFont; base-palette: 1; override-colors: 0 invalid-color; }
@position-try --pt { top: 10px; position: fixed; }
</style></head><body>
<div id="host"><span class="x">1</span><span class="y">2</span><span class="x">3</span></div>
<div id="box" style="width:100px;height:100px"></div>
<script>
(function(){ try {
  const assert = (cond, msg) => { if (!cond) throw new Error(msg); };
  const sheet = new CSSStyleSheet();
  sheet.replaceSync('.foo { color: red; &.bar { color: blue; } @media all { opacity: 0.5; } }');
  assert(sheet.cssRules.length === 1, 'replaceSync rule count');
  const sr = sheet.cssRules[0];
  assert(sr.cssRules.length === 2, 'nested rules: ' + sr.cssRules.length);
  assert(sr.cssRules[1].cssRules[0] instanceof CSSNestedDeclarations, 'CSSNestedDeclarations in nested @media');
  sr.insertRule('z-index: 2;', 2);
  assert(sr.cssRules[2] instanceof CSSNestedDeclarations, 'CSSNestedDeclarations via insertRule');
  sheet.insertRule('.baz { margin: 4px; }', 1);
  assert(sheet.cssRules.length === 2, 'insertRule');
  sheet.deleteRule(1);
  assert(sheet.cssRules.length === 1, 'deleteRule');

  const stSheet = document.getElementById('st').sheet;
  const mr = stSheet.cssRules[0];
  assert(mr.media.mediaText === 'screen', 'CSSMediaRule.media');
  mr.media.appendMedium('print');
  assert(mr.media.length === 2 && mr.media.mediaText === 'screen, print', 'appendMedium');
  mr.media.deleteMedium('screen');
  assert(mr.media.mediaText === 'print', 'deleteMedium');

  const fpv = stSheet.cssRules[1];
  assert(fpv.basePalette === '1' && fpv.overrideColors === '' && fpv.cssText.indexOf('override-colors') === -1, 'CSSFontPaletteValuesRule filtering');

  const ptr = stSheet.cssRules[2];
  assert(ptr instanceof CSSPositionTryRule && ptr.style.getPropertyValue('top') === '10px' && ptr.style.getPropertyValue('position') === '', 'CSSPositionTryRule filter');

  assert(CSS.supports('display', 'grid') === true, 'CSS.supports 2-arg valid');
  assert(CSS.supports('transform', 'none scale(2)') === false, 'transform none mixed invalid');
  assert(CSS.supports('transform', 'scale(50%)') === true, 'transform scale % valid');
  assert(CSS.supports('clip-path', 'shape(from 0px 0px, curve to 100% 50% with 20px 30px from start / 40px 50px from origin)') === true, 'shape() control-point origin');
  assert(CSS.supports('background-image', 'linear-gradient(30deg, color(srgb 1 0 0), blue)') === true, 'gradient color(srgb)');
  assert(CSS.supports('background-image', '-webkit-radial-gradient(center, circle, red, blue)') === true, 'compat -webkit-radial-gradient');
  assert(CSS.supports('background-image', '-webkit-radial-gradient(center, -10px 20px, red, blue)') === false, 'compat invalid neg radius');
  assert(CSS.supports('selector(:has(.x))') === true, 'CSS.supports selector(:has)');
  assert(CSS.supports('selector(::scroll-button(*))') === true, 'CSS.supports ::scroll-button');
  assert(CSS.supports('(display: flex) and (not (color: bogus))') === true, 'CSS.supports condition');

  const host = document.getElementById('host');
  assert(host.matches(':has(> .y)') === true && host.matches(':has(> .z)') === false, ':has() matching');
  assert(host.querySelectorAll(':is(.x, .y)').length === 3, ':is() matching');
  assert(host.querySelectorAll(':where(.x)').length === 2, ':where() matching');
  assert(host.querySelectorAll(':nth-child(2 of .x)').length === 1, ':nth-child(of S)');

  const box = document.getElementById('box');
  box.style.display = '-webkit-flex';
  assert(getComputedStyle(box).display === 'flex', 'compat -webkit-flex');
  box.style.display = '-webkit-box';
  assert(getComputedStyle(box).display === '-webkit-box', 'compat -webkit-box');
  box.style.overflow = 'hidden auto';
  assert(box.style.overflowX === 'hidden' && box.style.overflowY === 'auto' && getComputedStyle(box).overflow === 'hidden auto', 'overflow shorthand');
  box.style.columns = 'initial';
  assert(getComputedStyle(box).columns === 'auto', 'columns initial');
  box.style.fontWeight = '450.5';
  assert(getComputedStyle(box).fontWeight === '450.5', 'fractional font-weight');
  console.log('PASS');
} catch (e) { console.log('FAIL: ' + (e && e.message ? e.message : String(e))); }
})();
</script></body></html>)HTML";

    std::string log;
    GRAVITY_TEST_CHECK(run_w1d_js_page(kHtml, log));
    GRAVITY_TEST_CHECK(log == kPassSentinel);
    return 0;
}

int test_w1d_quickjs_animations_and_composition() {
    constexpr std::string_view kHtml = R"HTML(<!DOCTYPE html>
<html><head><style>
.wrap { position: relative; width: 50px; height: 50px; }
.abs { position: absolute; width: 10px; height: 50px; }
.tf { width: 100px; height: 100px; transform: skewX(45deg); }
.bs { width: 50px; height: 50px; color: green; }
.mk::marker { animation: mka 2s -1s paused linear; }
@keyframes mka { from { font-size: 10px; text-combine-upright: all; } to { font-size: 30px; text-combine-upright: all; } }
</style></head><body>
<div class="wrap"><div id="abs" class="abs"></div></div>
<div id="tf" class="tf"></div>
<div id="bs" class="bs"></div>
<ul><li id="mk" class="mk">item</li></ul>
<script>
(function(){
  const assert = (cond, msg) => { if (!cond) throw new Error(msg); };
  const abs = document.getElementById('abs');
  const a1 = abs.animate([{ left: 'calc(50% - 25px)' }, { left: 'calc(100% - 10px)' }], { duration: 1000, fill: 'both' });
  a1.currentTime = 500;
  assert(getComputedStyle(abs).left === '20px', 'calc inset interpolation: ' + getComputedStyle(abs).left);

  const tf = document.getElementById('tf');
  const a2 = tf.animate([{ transform: 'skewX(30deg)', composite: 'accumulate' }, { transform: 'skewX(70deg)', composite: 'accumulate' }], { duration: 1000, fill: 'both' });
  a2.currentTime = 0;
  const m = getComputedStyle(tf).transform;
  assert(m.startsWith('matrix(1, 0, 3.732'), 'skewX accumulate uses raw stylesheet transform: ' + m);

  const bs = document.getElementById('bs');
  const a3 = bs.animate([{ boxShadow: '10px 10px 10px 10px rgb(0 0 0)' }, { boxShadow: '10px 10px 10px 10px color(srgb 1 1 1)' }], { duration: 1000, fill: 'both' });
  a3.currentTime = 300;
  assert(getComputedStyle(bs).boxShadow === 'rgb(46, 46, 46) 10px 10px 10px 10px', 'box-shadow oklab: ' + getComputedStyle(bs).boxShadow);

  const mk = document.getElementById('mk');
  const mcs = getComputedStyle(mk, '::marker');
  assert(mcs.fontSize === '20px', '::marker animation font-size: ' + mcs.fontSize);
  assert(mcs.textCombineUpright === 'none', '::marker non-animatable text-combine-upright: ' + mcs.textCombineUpright);
  console.log('PASS');
})();
</script></body></html>)HTML";

    std::string log;
    GRAVITY_TEST_CHECK(run_w1d_js_page(kHtml, log));
    GRAVITY_TEST_CHECK(log == kPassSentinel);
    return 0;
}

int test_w2_quickjs_svg_cssom_anchor_and_smil() {
    constexpr std::string_view kHtml = R"HTML(<!DOCTYPE html>
<html><head><style>
@font-face { font-family: "QFont"; src: url("N\"O\999999") format("opentype"), local(two idents); font-width: 75%; }
#mc { column-wrap: nowrap; columns: 100px / 100px; }
#ffv { font-family: QFont; }
#hl { color: red; }
#hl span { color: blue; }
#hl::selection { color: currentcolor; }
#svgbox { border-radius: 50%; }
#ztxt { font: 20px/1 Ahem; zoom: 3; }
#sm_cc { color: rgb(0, 128, 0); }
</style></head><body style="margin:0">
<div id="mc"></div>
<div id="ls" style="letter-spacing:2px;font-size:12px;zoom:2">abc</div>
<div id="hl">a <span id="hlc">b</span></div>
<div id="tf" style="width:300px;height:200px;transform:translate(calc(30px + 20%), calc(-200px + 100%)) rotate(calc(1turn - 400grad)) scale(calc(5 + 2), calc(5 - 2));"></div>
<div id="xss_anc" style="anchor-name:--xa;position:absolute;left:10px;top:10px;width:40px;height:40px"></div>
<div id="xss_tgt" style="position:absolute;left:anchor(--xa calc((window.__cssXssFired=true, 50%)));position-anchor:ident(calc((window.__cssXssFired=true, 1)));"></div>
<div id="shhost"></div>
<svg id="svgbox" width="200" height="200" xmlns="http://www.w3.org/2000/svg">
  <g><rect id="r6" x="5" y="5" width="10" height="10" stroke="green" stroke-width="5"/></g>
  <use id="u_cyc_a" href="#u_cyc_b"/><use id="u_cyc_b" href="#u_cyc_a"/>
  <g id="g_cyc"><use href="#g_cyc"/></g>
  <rect id="sm_cc" fill="rgb(200, 0, 0)" width="10" height="10"><animate attributeName="fill" to="currentColor" begin="0s" dur="2s" fill="freeze"/></rect>
  <text id="ztxt"><tspan id="ztsp" x="40" y="100">abc</tspan></text>
  <text dominant-baseline="hanging"><tspan id="htsp" x="50" y="150">abc</tspan></text>
  <rect id="smr" width="10" height="10" fill="red">
    <animate id="sma" attributeName="x" from="30" to="90" dur="3s" begin="indefinite" fill="freeze"/>
    <set id="sms" attributeName="fill" to="blue" begin="0s"/>
  </rect>
  <path id="smp" d="M 40 40 L 60 40 L 60 60 L 40 60 z">
    <animate attributeName="d" from="M 0 0 L 10 0 L 10 10 z" to="ERROR" begin="0s" dur="4s" fill="freeze"/>
  </path>
</svg>
<script>
(function(){
try {
  const assert = (c, m) => { if (!c) throw new Error(m); };
  /* 1. [SameObject] el.style + @font-face font-width/font-stretch alias & escaped src */
  const mc = document.getElementById('mc');
  assert(mc.style === mc.style, 'el.style SameObject');
  assert(getComputedStyle(mc).columnWrap === 'auto', 'columns resets column-wrap: ' + getComputedStyle(mc).columnWrap);
  const st = document.querySelector('style').sheet;
  const ff = st.cssRules[0];
  assert(ff.style.getPropertyValue('font-stretch') === '75%', '@font-face font-stretch alias: ' + ff.style.getPropertyValue('font-stretch'));
  assert(ff.cssText.indexOf('url("N\\"O\uFFFD")') >= 0 && ff.cssText.indexOf('local("two idents")') >= 0, '@font-face src quoting & out-of-range hex escape: ' + ff.cssText);

  /* 1b. CSS anchor(... calc(...)) & ident(calc(...)) XSS rejection */
  window.__cssXssFired = false;
  void getComputedStyle(document.getElementById('xss_tgt')).left;
  assert(window.__cssXssFired === false, 'CSS anchor/ident calc must never execute arbitrary JS');

  /* 2. Zoomed letter-spacing unzoom + transform calc with % + matrix3d rounding */
  assert(getComputedStyle(document.getElementById('ls')).letterSpacing === '2px', 'zoomed letter-spacing');
  const tfEl = document.getElementById('tf');
  assert(getComputedStyle(tfEl).transform === 'matrix(7, 0, 0, 3, 90, 0)', 'transform calc: ' + getComputedStyle(tfEl).transform);
  tfEl.style.transform = 'perspective(10px)';
  assert(getComputedStyle(tfEl).transform === 'matrix3d(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, -0.1, 0, 0, 0, 1)', 'perspective matrix3d rounding: ' + getComputedStyle(tfEl).transform);

  /* 3. CSS Typed OM base classes + CSSFontFeatureValuesMap + ShadowRoot.styleSheets */
  assert(typeof CSSStyleValue === 'function' && typeof CSSNumericValue === 'function', 'CSSStyleValue/CSSNumericValue');
  assert(CSS.px(10) instanceof CSSNumericValue && CSS.px(10) instanceof CSSStyleValue, 'CSSUnitValue inheritance');
  const sh = document.getElementById('shhost').attachShadow({ mode: 'open' });
  sh.innerHTML = '<style>div { color: green; }</style>';
  assert(Array.isArray(sh.styleSheets) && sh.styleSheets.length === 1, 'ShadowRoot.styleSheets');

  /* 4. Live matchMedia prefers-color-scheme meta tracking */
  const dq = matchMedia('(prefers-color-scheme: dark)');
  assert(dq.matches === false, 'initial light scheme');
  const mt = document.createElement('meta');
  mt.name = 'color-scheme'; mt.content = 'dark';
  document.head.appendChild(mt);
  assert(dq.matches === true, 'meta dark flips matchMedia');
  mt.remove();
  assert(dq.matches === false, 'removing meta restores light');

  /* 5. Highlight cascade currentcolor inheritance */
  assert(getComputedStyle(document.getElementById('hlc'), '::selection').color === 'rgb(0, 0, 255)', 'highlight currentcolor: ' + getComputedStyle(document.getElementById('hlc'), '::selection').color);

  /* 6. SVG border-radius hit-test, getBoundingClientRect non-rendered, text zoom & dominant-baseline, SMIL seek/d/inherit */
  const svg = document.getElementById('svgbox');
  const sb = svg.getBoundingClientRect();
  assert(document.elementFromPoint(sb.left + 10, sb.top + 10) !== svg, 'svg border-radius excludes corner');
  assert(document.elementFromPoint(sb.left + 100, sb.top + 180) === svg, 'svg border-radius includes center');
  const r6 = document.getElementById('r6');
  assert(r6.getBoundingClientRect().width === 10 && r6.isPointInStroke({ x: 7, y: 7 }) === true, 'svg rect6 bbox & stroke');
  const ztsp = document.getElementById('ztsp');
  assert(ztsp.getCharNumAtPosition({ x: 50, y: 100 }) === 0 && ztsp.getCharNumAtPosition({ x: 70, y: 100 }) === 1, 'zoomed getCharNumAtPosition');
  const htsp = document.getElementById('htsp');
  assert(Math.abs(htsp.getExtentOfChar(0).y - 147.5) <= 1.0, 'dominant-baseline hanging y: ' + htsp.getExtentOfChar(0).y);
  svg.pauseAnimations();
  const sma = document.getElementById('sma');
  svg.setCurrentTime(1); sma.beginElement();
  assert(sma.getStartTime() === 1, 'smil begin 1');
  svg.setCurrentTime(2); sma.beginElement();
  svg.setCurrentTime(3); assert(sma.getStartTime() === 2, 'smil begin 2');
  svg.setCurrentTime(2.5); assert(sma.getStartTime() === 2, 'smil backwards seek in interval');
  svg.setCurrentTime(0);
  let threw = false; try { sma.getStartTime(); } catch (e) { threw = (e.name === 'InvalidStateError'); }
  assert(threw, 'smil seek to 0 clears stale instance times');
  assert(getComputedStyle(document.getElementById('sms')).fill === 'rgb(0, 0, 255)', 'smil inherited fill on <set>');
  svg.setCurrentTime(2);
  assert(getComputedStyle(document.getElementById('smp')).d === 'none', 'smil invalid to d -> none');
  /* 7. 2-node & ancestor <use> cycle getBBox safety + non-recursive SMIL currentColor/to-animation */
  const cycB = document.getElementById('u_cyc_a').getBBox();
  const ancCycB = document.getElementById('g_cyc').getBBox();
  assert(cycB.width === 0 && cycB.height === 0 && ancCycB.width === 0 && ancCycB.height === 0, 'use cycle getBBox returns empty rect without stack overflow');
  svg.setCurrentTime(0);
  assert(getComputedStyle(document.getElementById('sm_cc')).fill === 'rgb(200, 0, 0)', 'smil to-anim base fill at t=0: ' + getComputedStyle(document.getElementById('sm_cc')).fill);
  svg.setCurrentTime(1);
  assert(getComputedStyle(document.getElementById('sm_cc')).fill === 'rgb(100, 64, 0)', 'smil to-anim currentColor midpoint at t=1: ' + getComputedStyle(document.getElementById('sm_cc')).fill);
  svg.setCurrentTime(2);
  assert(getComputedStyle(document.getElementById('sm_cc')).fill === 'rgb(0, 128, 0)', 'smil to-anim CSS currentColor at t=2: ' + getComputedStyle(document.getElementById('sm_cc')).fill);
  console.log('PASS');
} catch (e) { console.log('FAIL: ' + (e && e.message ? e.message : String(e))); }
})();
</script></body></html>)HTML";

    std::string log;
    GRAVITY_TEST_CHECK(run_w1d_js_page(kHtml, log));
    GRAVITY_TEST_CHECK(log == kPassSentinel);
    return 0;
}

#endif /* GRAVITY_HAVE_QUICKJS */

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_w1d_native_url_and_params_abi);
    GRAVITY_RUN_TEST(test_w1d_native_css_parser_security_and_regressions);
#ifdef GRAVITY_HAVE_QUICKJS
    GRAVITY_RUN_TEST(test_w1d_quickjs_whatwg_url_and_search_params);
    GRAVITY_RUN_TEST(test_w1d_quickjs_svg2_dom_and_geometry);
    GRAVITY_RUN_TEST(test_w1d_quickjs_cssom_selectors_compat);
    GRAVITY_RUN_TEST(test_w1d_quickjs_animations_and_composition);
    GRAVITY_RUN_TEST(test_w2_quickjs_svg_cssom_anchor_and_smil);
#endif
    GRAVITY_TEST_SUMMARY();
}
