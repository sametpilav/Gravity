#include "gravity/gravity.hpp"
#ifdef GRAVITY_HAVE_QUICKJS
#include "gravity/adapters/script_quickjs.h"
#endif
#include "test_harness.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

namespace {

constexpr std::string_view kBaseUrl = "https://w1e.test/page.html";

#ifdef GRAVITY_HAVE_QUICKJS
constexpr uint32_t kTestViewportW = 800U;
constexpr uint32_t kTestViewportH = 600U;
constexpr uint64_t kTickStepMs = 10ULL;
constexpr size_t kTickRounds = 8U;
constexpr std::string_view kOutSelector = "#out";
constexpr std::string_view kPassSentinel = "PASS";

struct JsTestRun {
    bool ok = false;
    std::string output;
    std::string last_error;
};

JsTestRun run_html_script_case(std::string_view html) {
    JsTestRun res{};
    GravityQuickJsConfig qcfg = gravity_script_quickjs_default_config();
    qcfg.enable_console_capture = true;
    GravityQuickJsAdapter* qjs = nullptr;
    if (gravity_script_quickjs_create(&qcfg, &qjs) != GRAVITY_OK || qjs == nullptr) {
        res.last_error = "failed to create QuickJS adapter";
        return res;
    }

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kTestViewportW;
    cfg.viewport_height = kTestViewportH;
    cfg.enable_scripting = true;
    cfg.script_port = gravity_script_quickjs_runtime_port(qjs);

    {
        auto page = gravity::Page::create(&cfg);
        if (!page.valid()) {
            gravity_script_quickjs_destroy(qjs);
            res.last_error = "failed to create GravityPage";
            return res;
        }

        const GravityStatus load_st = page.load_html(html, kBaseUrl);
        for (size_t i = 0U; i < kTickRounds; ++i) {
            (void)gravity_page_tick(page.handle(), kTickStepMs);
        }

        const GravityStrSpan err_sp = gravity_script_quickjs_last_error(qjs);
        if (err_sp.data != nullptr && err_sp.length > 0U) {
            res.last_error.assign(err_sp.data, err_sp.length);
        }

        const GravityDocument* doc = gravity_page_document(page.handle());
        const GravityNodeId out_node =
            gravity_page_query_selector(page.handle(), kOutSelector.data(), kOutSelector.size());
        if (doc != nullptr && out_node != GRAVITY_NODE_INVALID) {
            GravityOwnedBuffer txt_buf{};
            if (gravity_dom_text_content(doc, out_node, nullptr, &txt_buf) == GRAVITY_OK &&
                txt_buf.data != nullptr && txt_buf.length > 0U) {
                res.output.assign(reinterpret_cast<const char*>(txt_buf.data), txt_buf.length);
            }
            gravity_owned_buffer_free(&txt_buf);
        }

        res.ok = (load_st == GRAVITY_OK) && res.last_error.empty() && (res.output == kPassSentinel);
        if (!res.ok) {
            const GravityStrSpan clog = gravity_script_quickjs_console_log(qjs);
            std::fprintf(stderr,
                         "[w1e-test] FAIL out='%s' err='%s' log='%.*s'\n",
                         res.output.c_str(),
                         res.last_error.c_str(),
                         static_cast<int>(clog.length),
                         clog.data != nullptr ? clog.data : "");
        }
    }
    gravity_script_quickjs_destroy(qjs);
    return res;
}
#endif

int test_w1e_spec_constants_and_dom_smoke() {
    /* WHATWG HTML §4.12.5 Canvas 2D, §4.8.11 Media & §4.10 Form named constants */
    GRAVITY_TEST_CHECK(GRAVITY_CANVAS2D_DEFAULT_WIDTH == 300);
    GRAVITY_TEST_CHECK(GRAVITY_CANVAS2D_DEFAULT_HEIGHT == 150);
    GRAVITY_TEST_CHECK(GRAVITY_CANVAS2D_MAX_SAVE_DEPTH == 64);
    GRAVITY_TEST_CHECK(GRAVITY_CANVAS2D_DEFAULT_FONT_PX == 10);
    GRAVITY_TEST_CHECK(GRAVITY_CANVAS2D_DEFAULT_MITER_LIMIT == 10);
    GRAVITY_TEST_CHECK(GRAVITY_HTML_MEDIA_HAVE_NOTHING == 0 &&
                       GRAVITY_HTML_MEDIA_HAVE_METADATA == 1 &&
                       GRAVITY_HTML_MEDIA_HAVE_CURRENT_DATA == 2 &&
                       GRAVITY_HTML_MEDIA_HAVE_FUTURE_DATA == 3 &&
                       GRAVITY_HTML_MEDIA_HAVE_ENOUGH_DATA == 4);
    GRAVITY_TEST_CHECK(GRAVITY_HTML_MEDIA_NETWORK_EMPTY == 0 &&
                       GRAVITY_HTML_MEDIA_NETWORK_IDLE == 1 &&
                       GRAVITY_HTML_MEDIA_NETWORK_LOADING == 2 &&
                       GRAVITY_HTML_MEDIA_NETWORK_NO_SOURCE == 3);
    GRAVITY_TEST_CHECK(GRAVITY_HTML_FORM_DEFAULT_INPUT_SIZE == 20);
    GRAVITY_TEST_CHECK(GRAVITY_HTML_FORM_DEFAULT_TEXTAREA_COLS == 20);
    GRAVITY_TEST_CHECK(GRAVITY_HTML_FORM_DEFAULT_TEXTAREA_ROWS == 2);

    GravityPageConfig cfg = gravity_page_default_config();
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());
    constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><body><form id='f'><input name='q' required></form>"
        "<canvas id='c'></canvas></body></html>";
    GRAVITY_TEST_CHECK(page.load_html(kHtml, kBaseUrl) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_page_query_selector(page.handle(), "#f", 2U) != GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(gravity_page_query_selector(page.handle(), "#c", 2U) != GRAVITY_NODE_INVALID);

#ifdef GRAVITY_HAVE_QUICKJS
    const GravityQuickJsConfig qcfg = gravity_script_quickjs_default_config();
    GRAVITY_TEST_CHECK(qcfg.eval_timeout_ms == GRAVITY_QUICKJS_DEFAULT_EVAL_TIMEOUT_MS);
#endif
    return 0;
}

#ifdef GRAVITY_HAVE_QUICKJS
int test_w1e_forms_constraint_validation_all_11_flags() {
    constexpr std::string_view kHtml = R"HTML(<!doctype html>
<html><body>
<div id="out">FAIL</div>
<form id="frm">
  <input id="req" type="text" required>
  <input id="em" type="email" value="not-an-email">
  <input id="ur" type="url" value="not a url">
  <input id="pat" type="text" pattern="[a-z]{3}" value="12">
  <input id="num" type="number" min="10" max="20" step="2" value="5">
  <input id="len" type="text" minlength="3" maxlength="5" value="ab">
  <fieldset id="fs" disabled>
    <legend><input id="inFirstLegend" name="fl" required value="ok"></legend>
    <legend><input id="inSecondLegend" name="sl" required value=""></legend>
    <input id="inBody" name="bd" required value="">
  </fieldset>
  <input id="dis" type="text" disabled required>
</form>
<script>
const assert = (c, m) => { if (!c) throw new Error('ASSERT: ' + m); };
const req = document.getElementById('req');
assert(req.willValidate === true, 'req.willValidate');
assert(req.validity.valueMissing === true, 'valueMissing');
assert(req.validity.valid === false, 'req invalid');
let invalidFired = false;
req.addEventListener('invalid', () => { invalidFired = true; });
assert(req.checkValidity() === false, 'checkValidity false');
assert(invalidFired === true, 'invalid event fired');
assert(req.reportValidity() === false, 'reportValidity false');
assert(req.matches(':invalid') === true, ':invalid');
req.value = 'ok';
assert(req.validity.valueMissing === false && req.validity.valid === true, 'req valid');
assert(req.matches(':valid') === true, ':valid');

const em = document.getElementById('em');
assert(em.validity.typeMismatch === true, 'email typeMismatch');
em.value = 'user@example.com';
assert(em.validity.typeMismatch === false && em.validity.valid === true, 'email valid');

const ur = document.getElementById('ur');
assert(ur.validity.typeMismatch === true, 'url typeMismatch');
ur.value = 'https://example.org/path';
assert(ur.validity.typeMismatch === false, 'url valid');

const pat = document.getElementById('pat');
assert(pat.validity.patternMismatch === true, 'patternMismatch');
pat.value = 'abc';
assert(pat.validity.patternMismatch === false, 'pattern valid');

const num = document.getElementById('num');
assert(num.validity.rangeUnderflow === true, 'rangeUnderflow');
assert(num.validity.stepMismatch === true, 'stepMismatch 5');
num.value = '25';
assert(num.validity.rangeOverflow === true, 'rangeOverflow');
num.value = '13';
assert(num.validity.rangeUnderflow === false && num.validity.rangeOverflow === false, 'in range');
assert(num.validity.stepMismatch === true, 'stepMismatch 13');
num.value = '14';
assert(num.validity.valid === true, 'num valid 14');

/* Custom validity */
num.setCustomValidity('bad number');
assert(num.validity.customError === true && num.validity.valid === false, 'customError');
assert(num.validationMessage === 'bad number', 'validationMessage');
num.setCustomValidity('');
assert(num.validity.customError === false && num.validity.valid === true, 'clear customError');

/* Fieldset disabled + first legend exemption (HTML §4.10.16) */
const fl = document.getElementById('inFirstLegend');
const sl = document.getElementById('inSecondLegend');
const bd = document.getElementById('inBody');
const dis = document.getElementById('dis');
assert(fl.willValidate === true, 'first legend exempt from fieldset disabled');
assert(sl.willValidate === false, 'second legend disabled by fieldset');
assert(bd.willValidate === false, 'fieldset body disabled');
assert(dis.willValidate === false, 'disabled input barred');

/* All 11 ValidityState keys present */
const keys = ['valueMissing','typeMismatch','patternMismatch','tooLong','tooShort',
              'rangeUnderflow','rangeOverflow','stepMismatch','badInput','customError','valid'];
for (const k of keys) assert(typeof req.validity[k] === 'boolean', 'key ' + k);

assert(document.getElementById('frm').checkValidity() === true, 'form checkValidity');
document.getElementById('out').textContent = 'PASS';
</script>
</body></html>)HTML";
    const JsTestRun r = run_html_script_case(kHtml);
    GRAVITY_TEST_CHECK(r.ok);
    return 0;
}

int test_w1e_forms_select_option_input_formdata() {
    constexpr std::string_view kHtml = R"HTML(<!doctype html>
<html><body>
<div id="out">FAIL</div>
<form id="f1">
  <label for="txt">Name</label>
  <input id="txt" name="n" type="text" value="init">
  <input id="chk" name="c" type="checkbox" value="yes">
  <input id="r1" name="rg" type="radio" value="a" checked>
  <input id="r2" name="rg" type="radio" value="b">
  <input id="stepn" name="num" type="number" min="0" max="10" step="2" value="4">
  <input id="dt" name="d" type="date" value="2026-05-15">
  <select id="sel" name="s">
    <optgroup label="G1"><option value="o1">One</option></optgroup>
    <option value="o2" selected>Two</option>
  </select>
  <button id="subBtn" name="act" value="go" type="submit">Go</button>
</form>
<input id="ext" form="f1" name="outside" value="linked">
<script>
const assert = (c, m) => { if (!c) throw new Error('ASSERT: ' + m); };
const f1 = document.getElementById('f1');
const txt = document.getElementById('txt');
const chk = document.getElementById('chk');
const r1 = document.getElementById('r1');
const r2 = document.getElementById('r2');
const stepn = document.getElementById('stepn');
const dt = document.getElementById('dt');
const sel = document.getElementById('sel');
const subBtn = document.getElementById('subBtn');
const ext = document.getElementById('ext');

/* form="id" association & HTMLFormControlsCollection */
assert(ext.form === f1, 'form="id" association');
assert(f1.elements.length === 9, 'elements length ' + f1.elements.length);
assert(txt.labels.length === 1 && txt.labels[0].htmlFor === 'txt', 'input.labels');

/* Dirty value & selection */
txt.value = 'hello world';
txt.setAttribute('value', 'attrChanged');
assert(txt.value === 'hello world', 'dirty value preserved');
txt.setSelectionRange(0, 5, 'forward');
assert(txt.selectionStart === 0 && txt.selectionEnd === 5 && txt.selectionDirection === 'forward', 'selection');
txt.setRangeText('HI', 0, 5, 'select');
assert(txt.value === 'HI world' && txt.selectionStart === 0 && txt.selectionEnd === 2, 'setRangeText');

/* Radio group mutual exclusion & dirty checkedness */
r2.checked = true;
assert(r1.checked === false && r2.checked === true, 'radio mutual exclusion');

/* stepUp / stepDown / valueAsNumber / valueAsDate */
assert(stepn.valueAsNumber === 4, 'valueAsNumber');
stepn.stepUp(2);
assert(stepn.value === '8', 'stepUp(2)');
stepn.stepDown(1);
assert(stepn.value === '6', 'stepDown(1)');
/* Extreme out-of-range valueAsNumber / valueAsDate must not trigger float-cast-overflow UB */
dt.valueAsNumber = 1e25;
assert(dt.value === '', 'extreme date valueAsNumber safely clears');
dt.value = '2026-05-15';
assert(dt.valueAsDate instanceof Date && dt.valueAsDate.getUTCFullYear() === 2026, 'valueAsDate');

/* HTMLSelectElement & new Option() */
assert(sel.options.length === 2 && sel.selectedIndex === 1 && sel.value === 'o2', 'select initial');
const opt3 = new Option('Three', 'o3', false, true);
sel.add(opt3);
assert(sel.options.length === 3 && sel.selectedIndex === 2 && sel.selectedOptions.length === 1, 'select.add');
sel.remove(0);
assert(sel.options.length === 2 && sel.value === 'o3', 'select.remove');

/* FormData(form, submitter) + FormDataEvent */
let fdEventSeen = false;
f1.addEventListener('formdata', ev => { fdEventSeen = true; ev.formData.append('hook', '1'); });
const fd = new FormData(f1, subBtn);
assert(fdEventSeen === true, 'formdata event fired');
assert(fd.get('n') === 'HI world', 'fd n');
assert(fd.get('rg') === 'b', 'fd rg');
assert(fd.get('num') === '6', 'fd num');
assert(fd.get('s') === 'o3', 'fd s');
assert(fd.get('act') === 'go', 'fd submitter');
assert(fd.get('outside') === 'linked', 'fd outside');
assert(fd.get('hook') === '1', 'fd hook');

/* requestSubmit(submitter) */
let submitterSeen = null;
f1.addEventListener('submit', ev => { ev.preventDefault(); submitterSeen = ev.submitter; });
f1.requestSubmit(subBtn);
assert(submitterSeen === subBtn, 'requestSubmit submitter');

/* reset() restores dirty value & checkedness */
chk.checked = true;
f1.reset();
assert(txt.value === 'attrChanged', 'reset restores defaultValue');
assert(chk.checked === false, 'reset restores checked');
assert(r1.checked === true && r2.checked === false, 'reset restores radio');

document.getElementById('out').textContent = 'PASS';
</script>
</body></html>)HTML";
    const JsTestRun r = run_html_script_case(kHtml);
    GRAVITY_TEST_CHECK(r.ok);
    return 0;
}

int test_w1e_canvas2d_software_backing_store() {
    constexpr std::string_view kHtml = R"HTML(<!doctype html>
<html><body>
<div id="out">FAIL</div>
<canvas id="c" width="64" height="64"></canvas>
<script>
const assert = (c, m) => { if (!c) throw new Error('ASSERT: ' + m); };
const c = document.getElementById('c');
const ctx = c.getContext('2d', { alpha: true, colorSpace: 'srgb' });
assert(ctx instanceof CanvasRenderingContext2D, 'instanceof CanvasRenderingContext2D');

/* Solid fillRect + getImageData RGBA verification */
ctx.fillStyle = '#ff0000';
ctx.fillRect(0, 0, 32, 32);
let px = ctx.getImageData(10, 10, 1, 1).data;
assert(px[0] === 255 && px[1] === 0 && px[2] === 0 && px[3] === 255, 'solid red pixel');

/* clearRect */
ctx.clearRect(8, 8, 4, 4);
px = ctx.getImageData(10, 10, 1, 1).data;
assert(px[3] === 0, 'cleared pixel transparent');

/* save/restore + affine transform + globalAlpha blending */
ctx.save();
ctx.translate(32, 0);
ctx.scale(2, 2);
ctx.fillStyle = '#0000ff';
ctx.globalAlpha = 0.5;
ctx.fillRect(0, 0, 16, 16);
const m = ctx.getTransform();
assert(m.a === 2 && m.d === 2 && m.e === 32, 'getTransform');
ctx.restore();
assert(ctx.globalAlpha === 1 && ctx.getTransform().a === 1, 'restore state');
px = ctx.getImageData(40, 10, 1, 1).data;
assert(px[2] === 255 && px[3] >= 126 && px[3] <= 129, 'alpha blue pixel ' + px[3]);

/* Paths: moveTo/lineTo/bezier/quadratic/arc/ellipse/roundRect/clip/isPointInPath */
ctx.beginPath();
ctx.moveTo(0, 32);
ctx.lineTo(30, 32);
ctx.lineTo(30, 62);
ctx.lineTo(0, 62);
ctx.closePath();
assert(ctx.isPointInPath(15, 45) === true, 'isPointInPath inside');
assert(ctx.isPointInPath(50, 45) === false, 'isPointInPath outside');
ctx.fillStyle = '#00ff00';
ctx.fill();
px = ctx.getImageData(15, 45, 1, 1).data;
assert(px[0] === 0 && px[1] === 255 && px[2] === 0 && px[3] === 255, 'filled path green');

/* Path2D + curves + roundRect + stroke */
const p2 = new Path2D('M 34 34 L 60 34 L 60 60 L 34 60 Z');
assert(ctx.isPointInPath(p2, 45, 45) === true, 'Path2D SVG d');
ctx.beginPath();
ctx.arc(48, 48, 10, 0, Math.PI * 2);
ctx.strokeStyle = '#ffffff';
ctx.lineWidth = 2;
ctx.stroke();
assert(ctx.isPointInStroke(58, 48) === true, 'isPointInStroke on circle');

ctx.beginPath();
ctx.roundRect(2, 2, 10, 10, 3);
ctx.quadraticCurveTo(15, 5, 20, 12);
ctx.bezierCurveTo(22, 14, 24, 16, 26, 18);
ctx.ellipse(20, 20, 4, 2, 0, 0, Math.PI * 2);

/* Linear & radial gradients */
const lg = ctx.createLinearGradient(0, 0, 64, 0);
lg.addColorStop(0, '#ff0000');
lg.addColorStop(1, '#0000ff');
ctx.fillStyle = lg;
ctx.fillRect(0, 60, 64, 4);
const gLeft = ctx.getImageData(1, 61, 1, 1).data;
const gRight = ctx.getImageData(62, 61, 1, 1).data;
assert(gLeft[0] > gLeft[2] && gRight[2] > gRight[0], 'linear gradient ramp');

const rg = ctx.createRadialGradient(32, 32, 1, 32, 32, 16);
rg.addColorStop(0, '#ffffff');
rg.addColorStop(1, '#000000');
assert(rg instanceof CanvasGradient, 'CanvasGradient');

/* ImageData create/put + error validation */
const idata = ctx.createImageData(2, 2);
assert(idata instanceof ImageData && idata.width === 2 && idata.height === 2, 'createImageData');
idata.data[0] = 12; idata.data[1] = 34; idata.data[2] = 56; idata.data[3] = 255;
ctx.putImageData(idata, 0, 0);
px = ctx.getImageData(0, 0, 1, 1).data;
assert(px[0] === 12 && px[1] === 34 && px[2] === 56 && px[3] === 255, 'putImageData roundtrip');
let threw = false;
try { new ImageData(0, 10); } catch (e) { threw = (e.name === 'IndexSizeError'); }
assert(threw, 'ImageData zero width throws IndexSizeError');

/* Composite ops + toDataURL PNG signature */
ctx.globalCompositeOperation = 'copy';
assert(ctx.globalCompositeOperation === 'copy', 'composite op');
const pngUrl = c.toDataURL('image/png');
assert(pngUrl.startsWith('data:image/png;base64,iVBORw0KGgo'), 'valid PNG base64 magic header');
const probePng = globalThis._gravityProbeImage(pngUrl);
assert(probePng.ok === true && probePng.w === 64 && probePng.h === 64, 'PNG roundtrip 64x64');
const jpgUrl = c.toDataURL('image/jpeg');
assert(jpgUrl.startsWith('data:image/jpeg;base64,/9j/'), 'valid JPEG SOI magic header');

/* Overflow/OOM hardening: extreme getImageData/putImageData coords & drawImage(HTMLImageElement) */
let oobThrew = false;
try { ctx.getImageData(0, 0, 1e20, 10); } catch (e) { oobThrew = (e.name === 'IndexSizeError'); }
assert(oobThrew, 'huge getImageData throws IndexSizeError');
ctx.putImageData(idata, 1e20, 0, 0, 0, 1e20, 2);
const svgImg = new Image();
svgImg.src = "data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='64' height='64'><rect width='64' height='64' fill='green'/></svg>";
ctx.drawImage(svgImg, 0, 0, 64, 64);
const compUrl = c.toDataURL();
assert(compUrl.startsWith('data:image/svg+xml;charset=utf-8,'), 'drawImage(HTMLImageElement) composite SVG toDataURL');
const probeComp = globalThis._gravityProbeImage(compUrl);
assert(probeComp.ok === true && probeComp.w === 64 && probeComp.h === 64, 'composite SVG probe 64x64');

document.getElementById('out').textContent = 'PASS';
</script>
</body></html>)HTML";
    const JsTestRun r = run_html_script_case(kHtml);
    GRAVITY_TEST_CHECK(r.ok);
    return 0;
}

int test_w1e_embedded_images_picture_maps() {
    constexpr std::string_view kHtml = R"HTML(<!doctype html>
<html><body style="margin:0">
<div id="out">FAIL</div>
<picture id="pic">
  <source media="(max-width: 100px)" srcset="data:image/svg+xml,<svg%20xmlns='http://www.w3.org/2000/svg'%20width='10'%20height='10'></svg>">
  <source media="(min-width: 200px)" type="image/svg+xml" srcset="data:image/svg+xml,<svg%20xmlns='http://www.w3.org/2000/svg'%20width='80'%20height='40'></svg> 2x">
  <img id="pimg" src="data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='20' height='20'></svg>">
</picture>
<img id="mapimg" src="data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='100' height='100'></svg>" usemap="#m1" width="100" height="100">
<map name="m1">
  <area id="a1" shape="rect" coords="0,0,50,50" href="https://w1e.test/hit">
  <area id="a2" shape="circle" coords="75,75,20" href="https://w1e.test/circ">
</map>
<script>
const assert = (c, m) => { if (!c) throw new Error('ASSERT: ' + m); };
/* Image constructor & fetchPriority */
const im = new Image(40, 20);
assert(im instanceof HTMLImageElement && im.width === 40 && im.height === 20, 'new Image');
im.fetchPriority = 'high';
assert(im.fetchPriority === 'high', 'fetchPriority');

/* <picture> + <source media/type/srcset> + 2x density-corrected natural dims */
const pimg = document.getElementById('pimg');
assert(pimg.naturalWidth === 40 && pimg.naturalHeight === 20, '2x SVG natural dims ' + pimg.naturalWidth + 'x' + pimg.naturalHeight);
assert(pimg.currentSrc.includes("width='80'"), 'picture selected matching source');
assert(pimg.complete === true, 'pimg complete');

/* HTMLAreaElement WebIDL stringifier immune to own shadowed href */
const a1 = document.getElementById('a1');
assert(a1.toString() === 'https://w1e.test/hit', 'area.toString');
Object.defineProperty(a1, 'href', { configurable: true, get(){ throw new Error('shadowed'); } });
assert(a1.toString() === 'https://w1e.test/hit', 'area.toString ignores shadowed href');

/* Image map coords hit-testing */
assert(globalThis._gravityHitTestArea('rect', '0,0,50,50', 25, 25) === true, 'rect hit');
assert(globalThis._gravityHitTestArea('rect', '0,0,50,50', 60, 25) === false, 'rect miss');
assert(globalThis._gravityHitTestArea('circle', '75,75,20', 75, 75) === true, 'circle hit');
assert(globalThis._gravityHitTestArea('poly', '0,0,20,0,0,20', 5, 5) === true, 'poly hit');
assert(globalThis._gravityHitTestArea('default', '', 999, 999) === true, 'default hit');

/* decode() resolves on valid PNG data URI and rejects on invalid image */
const png1x1 = 'data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==';
const good = new Image();
good.src = png1x1;
const bad = new Image();
bad.src = 'data:text/plain,not-an-image';
Promise.all([
  good.decode().then(() => { assert(good.naturalWidth === 1 && good.naturalHeight === 1, '1x1 png'); }),
  bad.decode().then(() => { throw new Error('bad decode should reject'); }, e => { assert(e.name === 'EncodingError', 'EncodingError'); })
]).then(() => {
  document.getElementById('out').textContent = 'PASS';
});
</script>
</body></html>)HTML";
    const JsTestRun r = run_html_script_case(kHtml);
    GRAVITY_TEST_CHECK(r.ok);
    return 0;
}

int test_w1e_media_state_machine_and_tracks() {
    constexpr std::string_view kHtml = R"HTML(<!doctype html>
<html><body>
<div id="out">FAIL</div>
<video id="v"></video>
<script>
const assert = (c, m) => { if (!c) throw new Error('ASSERT: ' + m); };
const v = document.getElementById('v');
const a = new Audio();
assert(a instanceof HTMLAudioElement && a instanceof HTMLMediaElement, 'new Audio()');
assert(a.preload === 'auto', 'Audio default preload');

/* Constants & TimeRanges */
assert(HTMLMediaElement.HAVE_NOTHING === 0 && HTMLMediaElement.HAVE_ENOUGH_DATA === 4, 'HAVE_*');
assert(HTMLMediaElement.NETWORK_EMPTY === 0 && HTMLMediaElement.NETWORK_NO_SOURCE === 3, 'NETWORK_*');
const tr0 = v.buffered;
assert(tr0 instanceof TimeRanges && tr0.length === 0, 'empty TimeRanges');
let rangeErr = false;
try { tr0.start(0); } catch (e) { rangeErr = (e.name === 'IndexSizeError'); }
assert(rangeErr, 'TimeRanges.start(0) throws IndexSizeError');

/* canPlayType codec validation */
assert(v.canPlayType('video/mp4') === 'maybe', 'video/mp4 maybe');
assert(v.canPlayType('video/mp4; codecs=') === 'maybe', 'empty codecs maybe');
assert(v.canPlayType('video/mp4; codecs="avc1.42E01E, mp4a.40.2"') === 'probably', 'h264+aac probably');
assert(v.canPlayType('video/mp4; codecs="bogus"') === '', 'bogus codec empty');
assert(v.canPlayType('application/octet-stream') === '', 'octet-stream empty');

/* volume, muted, playbackRate, controlsList */
assert(v.volume === 1 && v.muted === false && v.playbackRate === 1, 'initial media props');
v.volume = 0.25; v.muted = true; v.playbackRate = 1.5;
assert(v.volume === 0.25 && v.muted === true && v.playbackRate === 1.5, 'updated media props');
let volErr = false;
try { v.volume = 1.5; } catch (e) { volErr = (e.name === 'IndexSizeError'); }
assert(volErr, 'volume > 1 IndexSizeError');
assert(v.controlsList.supports('nodownload') === true && v.controlsList.supports('bogus') === false, 'controlsList');

/* TextTrack / VTTCue / TextTrackCue / TrackEvent */
let cueCtorThrew = false;
try { new TextTrackCue(0, 1, 'x'); } catch (e) { cueCtorThrew = (e instanceof TypeError); }
assert(cueCtorThrew, 'TextTrackCue illegal constructor');
const track = v.addTextTrack('subtitles', 'English', 'en');
const c1 = new VTTCue(5, 10, 'second');
const c2 = new VTTCue(1, 3, 'first');
c2.endTime = Infinity;
track.addCue(c1);
track.addCue(c2);
assert(track.cues.length === 2 && track.cues[0] === c2 && track.cues[1] === c1, 'cue sorted order');
c1.startTime = 0;
assert(track.cues[0] === c1, 'cue re-sorted on startTime mutation');
const tev = new TrackEvent('addtrack', { track });
assert(tev instanceof TrackEvent && tev.track === track, 'TrackEvent');
tev.track = null;
assert(tev.track === track, 'TrackEvent.track readonly');

/* Binary container sniffing (ISO BMFF ftyp vs invalid text payload) */
assert(globalThis._gravityProbeMedia('data:video/mp4;base64,AAAAGGZ0eXBpc29t') === true, 'valid MP4 ftyp sniff');
assert(globalThis._gravityProbeMedia('data:text/plain,not-a-media-container') === false, 'reject text media payload');

/* Resource selection & play()/pause() AbortError promise semantics */
assert(v.networkState === HTMLMediaElement.NETWORK_EMPTY, 'initial NETWORK_EMPTY');
const playP = v.play();
assert(v.networkState === HTMLMediaElement.NETWORK_NO_SOURCE, 'sync NETWORK_NO_SOURCE');
v.pause();
playP.then(() => { throw new Error('play should reject on pause'); }, e => {
  assert(e.name === 'AbortError', 'pause rejects pending play with AbortError');
  assert(v.networkState === HTMLMediaElement.NETWORK_EMPTY, 'stable state resets to NETWORK_EMPTY');
  document.getElementById('out').textContent = 'PASS';
});
</script>
</body></html>)HTML";
    const JsTestRun r = run_html_script_case(kHtml);
    GRAVITY_TEST_CHECK(r.ok);
    return 0;
}

int test_w2_forms_media_vtt_and_placeholder_regressions() {
    constexpr std::string_view kHtml = R"HTML(<!doctype html>
<html><body>
<div id="out">FAIL</div>
<form id="f"><div id="wrap"><input id="r1" type="radio" name="g" checked><input id="r2" type="radio" name="g"></div></form>
<input id="ph_empty" placeholder="">
<video id="mv"></video>
<script>
const assert = (c, m) => { if (!c) throw new Error('ASSERT: ' + m); };

/* 1. Empty placeholder still matches :placeholder-shown (HTML §4.10.5.3.10) */
assert(document.getElementById('ph_empty').matches(':placeholder-shown') === true, 'empty placeholder matches :placeholder-shown');

/* 2. Subtree form-owner disconnect resets radio group association */
const f = document.getElementById('f');
const wrap = document.getElementById('wrap');
const r1 = document.getElementById('r1');
assert(r1.form === f, 'r1 initially owned by f');
wrap.remove();
assert(r1.form === null, 'r1 form cleared after ancestor wrapper removed');

/* 3. VTTCue empty cue getCueAsHTML returns empty Text node */
const emptyCue = new VTTCue(0, 1, '');
const frag = emptyCue.getCueAsHTML();
assert(frag.childNodes.length === 0 || (frag.childNodes.length === 1 && frag.firstChild.nodeType === 3 && frag.firstChild.data === ''), 'empty VTTCue fragment');

/* 4. HTMLMediaElement srcObject resets currentSrc & default track honors before play macrotask */
let doneMask = 0;
const markDone = bit => { doneMask |= bit; if (doneMask === 3) document.getElementById('out').textContent = 'PASS'; };
const mv = document.getElementById('mv');
mv.src = 'data:video/mp4;base64,AAAAGGZ0eXBpc29t';
mv.srcObject = {};
assert(mv.currentSrc === '', 'srcObject clears currentSrc');
mv.srcObject = null;
const tr = document.createElement('track');
tr.default = true;
mv.appendChild(tr);
assert(tr.track.cues === null, 'track cues null before honor-user-prefs task');
mv.onplay = () => {
  assert(tr.track.cues !== null && tr.track.mode === 'showing', 'default track enabled before play task');
  markDone(1);
};
mv.play();

/* 5. Sandboxed / cross-origin iframe parent isolation (HTML §7.2.3) */
window.__parentSecret = 'secret-token';
window.addEventListener('message', ev => {
  assert(ev.origin === 'null', 'sandboxed postMessage origin is null');
  assert(ev.data && ev.data.rBlocked === true, 'sandboxed parent.document read throws SecurityError');
  assert(ev.data && ev.data.wBlocked === true, 'sandboxed parent write throws SecurityError');
  assert(ev.data && ev.data.leakedGlobal === false, 'sandboxed globalThis isolated from parent');
  assert(typeof window.__pwn === 'undefined', 'parent window not mutated by sandboxed subdoc');
  markDone(2);
});
globalThis._gravityEvalSubdocHtml(
  '<script>let rBlocked=false,wBlocked=false; try { void parent.document; } catch(e) { rBlocked=(e.name==="SecurityError"); } try { parent.__pwn=1; } catch(e) { wBlocked=(e.name==="SecurityError"); } parent.postMessage({ rBlocked, wBlocked, leakedGlobal: (typeof globalThis.__parentSecret !== "undefined") }, "*");<\/script>',
  'https://example.org/sandboxed.html',
  true
);
</script>
</body></html>)HTML";
    const JsTestRun r = run_html_script_case(kHtml);
    GRAVITY_TEST_CHECK(r.ok);
    return 0;
}
int test_s3_t08_forms_crashtest_nfa_selectedcontent_and_face() {
    constexpr std::string_view kHtml = R"HTML(<!doctype html>
<html><body>
<div id="out">FAIL</div>
<input id="redos_inp" pattern="(\d+)*$" value="1111111111111111111111111111111111111111!">
<input id="nul_inp" pattern="\0" value="0">
<input id="emoji_inp" maxlength="10">
<form id="face_form"><rangegroup id="rg1"><x-face-ctrl id="fc1" name="fcv"></x-face-ctrl></rangegroup></form>
<select id="sc_sel">
  <button><selectedcontent id="sc_out"></selectedcontent></button>
  <option selected><span>one</span><iframe></iframe><div id="sc_host"><template shadowrootmode="open" shadowrootclonable><span>sh</span><iframe></iframe></template></div></option>
  <option><span>two</span></option>
</select>
<a id="act_link" href="#nav"><label id="act_lbl"><span id="act_span">go</span></label></a>
<input id="act_chk" type="checkbox">
<input id="sl_inp" type="text">
<script>
const assert = (c, m) => { if (!c) throw new Error('ASSERT: ' + m); };

/* 1. Ken Thompson linear-time NFA prevents ReDoS, handles \0 NUL fallback, & wires :invalid in querySelectorAll */
const nulInp = document.getElementById('nul_inp');
assert(nulInp.validity.patternMismatch === true, '\\0 pattern must not match literal 0');
nulInp.value = '\0';
assert(nulInp.validity.valid === true, '\\0 pattern matches NUL char via JS RegExp fallback');

const redos = document.getElementById('redos_inp');
assert(redos.validity.patternMismatch === true, 'ReDoS pattern mismatch detected linearly');
assert(redos.matches(':invalid') === true, 'matches(:invalid) true on mismatched input');
assert(Array.from(document.querySelectorAll(':invalid')).includes(redos), 'querySelectorAll(:invalid) finds mismatched input');
redos.value = '1234567890';
assert(redos.validity.valid === true, 'matching digits valid');
assert(Array.from(document.querySelectorAll(':valid')).includes(redos), 'querySelectorAll(:valid) finds valid input');

/* 3. execCommand surrogate-pair-safe maxLength truncation */
const einp = document.getElementById('emoji_inp');
einp.focus();
assert(document.execCommand('InsertHTML', false, '\uD83D\uDC68\u200D\uD83D\uDC69\u200D\uD83D\uDC67\u200D\uD83D\uDC66') === true, 'execCommand InsertHTML');
assert(einp.value === '\uD83D\uDC68\u200D\uD83D\uDC69\u200D\uD83D\uDC67\u200D', 'no orphaned high surrogate at maxlength boundary');

/* 4. Form-Associated Custom Element attachInternals().setFormValue + formDisabledCallback + FormData */
const disabledLog = [];
class XFaceCtrl extends HTMLElement {
  static formAssociated = true;
  constructor(){ super(); this._i = this.attachInternals(); this._i.setFormValue('face-ok'); }
  formDisabledCallback(d){ disabledLog.push(d); }
}
customElements.define('x-face-ctrl', XFaceCtrl);
const fc1 = document.getElementById('fc1');
const rg1 = document.getElementById('rg1');
const fd1 = new FormData(document.getElementById('face_form'));
assert(fd1.get('fcv') === 'face-ok', 'FormData includes enabled FACE value');
assert(fc1.matches(':enabled') === true, 'FACE initially :enabled');
rg1.disabled = true;
assert(fc1.matches(':disabled') === true, 'FACE inherits rangegroup disabled');
assert(disabledLog.length === 1 && disabledLog[0] === true, 'formDisabledCallback(true) fired');
assert(new FormData(document.getElementById('face_form')).get('fcv') === null, 'FormData excludes disabled FACE');
rg1.disabled = false;
assert(disabledLog.length === 2 && disabledLog[1] === false, 'formDisabledCallback(false) fired');

/* 5. selectedcontent omits iframe & clones shadowrootclonable shadow tree + multiple guard */
const scOut = document.getElementById('sc_out');
assert(scOut.querySelector('span').textContent === 'one', 'selectedcontent cloned option');
assert(scOut.querySelectorAll('iframe').length === 0, 'selectedcontent omitted iframe');
const clonedSr = scOut.querySelector('#sc_host').shadowRoot;
assert(clonedSr !== null && clonedSr.querySelector('span').textContent === 'sh', 'clonable shadow root cloned');
assert(clonedSr.querySelectorAll('iframe').length === 0, 'iframe omitted inside cloned shadow root');
const scSel = document.getElementById('sc_sel');
scSel.multiple = true;
scSel.options[1].selected = true;
assert(scOut.querySelector('span').textContent === 'one', 'multiple select does not update selectedcontent');

/* 6. Post-dispatch dynamic <label htmlFor> mutation inside <a href> */
const actLbl = document.getElementById('act_lbl');
const actChk = document.getElementById('act_chk');
actLbl.addEventListener('click', () => { actLbl.htmlFor = 'act_chk'; });
document.getElementById('act_span').click();
assert(actChk.checked === true, 'dynamically assigned label control clicked');
assert(location.hash === '', 'link activation suppressed by dynamic label control');

/* 7. Batched select() events + input.scrollLeft preservation */
const sl = document.getElementById('sl_inp');
sl.value = '0123456789'.repeat(100);
sl.scrollLeft = 33;
sl.select();
assert(sl.scrollLeft === 33, 'input.scrollLeft preserved across select()');

document.getElementById('out').textContent = 'PASS';
</script>
</body></html>)HTML";
    const JsTestRun r = run_html_script_case(kHtml);
    GRAVITY_TEST_CHECK(r.ok);
    return 0;
}

int test_s3_t08_canvas_raster_security_media_and_svg_offbox() {
    constexpr std::string_view kHtml = R"HTML(<!doctype html>
<html><body style="margin:0">
<div id="out">FAIL</div>
<canvas id="c1" width="16" height="16"></canvas>
<canvas id="c2" width="16" height="16"></canvas>
<div style="display:-webkit-box; width:50px;"><img id="svgflex" src="data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='200' height='200'></svg>" style="max-width:50px;"></div>
<video id="v_inv"></video>
<script>
const assert = (c, m) => { if (!c) throw new Error('ASSERT: ' + m); };

/* 1. PNG & JPEG toDataURL -> drawImage pixel roundtrip + JPEG alpha black-compositing + quality scaling */
const c1 = document.getElementById('c1');
const ctx1 = c1.getContext('2d');
ctx1.fillStyle = 'rgba(255, 0, 0, 0.5)';
ctx1.fillRect(0, 0, 16, 16);
const pngUrl = c1.toDataURL('image/png');
const jpgHi = c1.toDataURL('image/jpeg', 0.99);
const jpgLo = c1.toDataURL('image/jpeg', 0.01);
assert(jpgHi.startsWith('data:image/jpeg;base64,/9j/'), 'JPEG data URL valid');
assert(jpgHi.length > jpgLo.length, 'JPEG quality 0.99 larger than 0.01');

const c2 = document.getElementById('c2');
const ctx2 = c2.getContext('2d');
const pImg = new Image();
pImg.src = pngUrl;
ctx2.drawImage(pImg, 0, 0);
const pPx = ctx2.getImageData(4, 4, 1, 1).data;
assert(pPx[0] === 255 && pPx[1] === 0 && pPx[2] === 0 && pPx[3] === 128, 'PNG decode roundtrip exact RGBA');

ctx2.clearRect(0, 0, 16, 16);
const jImg = new Image();
jImg.src = jpgHi;
ctx2.drawImage(jImg, 0, 0);
const jPx = ctx2.getImageData(4, 4, 1, 1).data;
assert(Math.abs(jPx[0] - 128) <= 8 && jPx[1] <= 8 && jPx[2] <= 8 && jPx[3] === 255, 'JPEG black-composited alpha roundtrip');

/* 2. Canvas 2D origin-clean taint on cross-origin + scheme-relative <img> + cross-context pattern + reset/resize clear */
const xImg = new Image();
xImg.src = 'https://other-origin.example/taint.png';
ctx2.drawImage(xImg, 0, 0);
let threwUrl = false, threwGet = false;
try { c2.toDataURL(); } catch (e) { threwUrl = (e.name === 'SecurityError'); }
try { ctx2.getImageData(0, 0, 1, 1); } catch (e) { threwGet = (e.name === 'SecurityError'); }
assert(threwUrl && threwGet, 'cross-origin drawImage throws SecurityError');
const pat = ctx1.createPattern(c2, 'repeat');
ctx1.fillStyle = pat;
let patThrew = false;
try { c1.toDataURL(); } catch (e) { patThrew = (e.name === 'SecurityError'); }
assert(patThrew, 'unclean canvas pattern taints target canvas');
c1.width = c1.width;
assert(c1.toDataURL().startsWith('data:image/png;base64,'), 'canvas resize resets origin-clean');
ctx2.reset();
assert(c2.toDataURL().startsWith('data:image/png;base64,'), 'ctx.reset() resets origin-clean');
const relCrossImg = new Image();
relCrossImg.src = '//other-origin.example/scheme-relative.png';
ctx2.drawImage(relCrossImg, 0, 0);
let relThrew = false;
try { c2.toDataURL(); } catch (e) { relThrew = (e.name === 'SecurityError'); }
assert(relThrew, 'scheme-relative cross-origin drawImage throws SecurityError');
ctx2.reset();

/* 3. WHATWG Encoding §10.1 windows-1252 URL query percent-encoding */
const encUrl = globalThis._gravityEncodeUrlWin1252('https://w1e.test/img?x=\u00DF&\u20AC');
assert(encUrl === 'https://w1e.test/img?x=%DF&%80', 'windows-1252 query encoding: ' + encUrl);

/* 4. #141 _useSvgOffBox delegates SVG <img> offsetWidth to layout inside -webkit-box/flex/grid */
const svgFlex = document.getElementById('svgflex');
assert(svgFlex.offsetWidth <= 50, 'SVG img inside -webkit-box uses layout offsetWidth, got ' + svgFlex.offsetWidth);

/* 5. WHATWG HTML §4.8.5 iframe detach ownership transfer (iframe-append-to-child-document + node-appendchild-crash UAF) */
const selfFrame = document.createElement('iframe');
document.body.appendChild(selfFrame);
const childWin = selfFrame.contentWindow;
assert(childWin && childWin.parent === window, 'childWindow.parent is window before detach');
childWin.document.body.appendChild(selfFrame);
assert(childWin.parent === null, 'childWindow.parent is null after moving iframe into its own document');
assert(selfFrame.contentWindow === null, 'iframe.contentWindow is null after moving into own document');
assert(childWin.document.body.firstChild === selfFrame, 'iframe moved into owned detached document body');

/* 6. HTMLMediaElement invalid URL preserves currentSrc + post-tick detached iframe document survival */
const vInv = document.getElementById('v_inv');
vInv.src = 'data:video/mp4;base64,AAAAGGZ0eXBpc29t';
Promise.resolve().then(() => {
  const prevSrc = vInv.currentSrc;
  assert(prevSrc.startsWith('data:video/mp4'), 'initial valid currentSrc set');
  vInv.src = 'https://test:test/';
  Promise.resolve().then(() => {
    assert(vInv.currentSrc === prevSrc, 'invalid URL load preserves previous currentSrc');
    setTimeout(() => {
      assert(childWin.document.body.firstChild === selfFrame, 'owned detached iframe doc survives subframe GC tick');
      document.getElementById('out').textContent = 'PASS';
    }, 0);
  });
});
</script>
</body></html>)HTML";
    const JsTestRun r = run_html_script_case(kHtml);
    GRAVITY_TEST_CHECK(r.ok);

    /* 7. Adopting document.body (containing live iframe) into iframe.contentDocument.body survives post-tick GC */
    static constexpr std::string_view kBodySelfAdoptHtml = R"HTML(<!doctype html>
<html><body>
<div id="out">PENDING</div>
<iframe id="f"></iframe>
<select>Text<option id="opt"></option></select>
<script>
const f = document.getElementById('f');
const opt = document.getElementById('opt');
const fDoc = f.contentDocument;
opt.remove();
fDoc.body.appendChild(document.body);
setTimeout(() => {
  if (fDoc.body.querySelector('#f') === f) {
    const out = document.createElement('div');
    out.id = 'out';
    out.textContent = 'PASS';
    document.documentElement.appendChild(out);
  }
}, 0);
</script>
</body></html>)HTML";
    const JsTestRun r_adopt = run_html_script_case(kBodySelfAdoptHtml);
    GRAVITY_TEST_CHECK(r_adopt.ok);
    return 0;
}
#endif

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_w1e_spec_constants_and_dom_smoke);
#ifdef GRAVITY_HAVE_QUICKJS
    GRAVITY_RUN_TEST(test_w1e_forms_constraint_validation_all_11_flags);
    GRAVITY_RUN_TEST(test_w1e_forms_select_option_input_formdata);
    GRAVITY_RUN_TEST(test_w1e_canvas2d_software_backing_store);
    GRAVITY_RUN_TEST(test_w1e_embedded_images_picture_maps);
    GRAVITY_RUN_TEST(test_w1e_media_state_machine_and_tracks);
    GRAVITY_RUN_TEST(test_w2_forms_media_vtt_and_placeholder_regressions);
    GRAVITY_RUN_TEST(test_s3_t08_forms_crashtest_nfa_selectedcontent_and_face);
    GRAVITY_RUN_TEST(test_s3_t08_canvas_raster_security_media_and_svg_offbox);
#endif
    GRAVITY_TEST_SUMMARY();
}
