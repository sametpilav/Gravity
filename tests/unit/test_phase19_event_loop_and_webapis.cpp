#include "gravity/gravity.hpp"
#include "gravity/adapters/reference_ports.h"
#ifdef GRAVITY_HAVE_QUICKJS
#include "gravity/adapters/script_quickjs.h"
#endif
#include "test_harness.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

constexpr uint32_t kViewportW = 320U;
constexpr uint32_t kViewportH = 240U;
constexpr uint64_t kInitialClockMs = 1000ULL;
constexpr int64_t kInitialEpochSec = 1700000000LL;
constexpr uint64_t kTimerStepMs = 10ULL;
constexpr uint64_t kFrameStepMs = 16ULL;
constexpr uint32_t kRgbaBytesPerPixel = 4U;
constexpr uint8_t kChannelFull = 0xFFU;
constexpr uint8_t kChannelThresholdHigh = 200U;
constexpr uint8_t kChannelThresholdLow = 60U;
constexpr uint32_t kMediaFrameW = 64U;
constexpr uint32_t kMediaFrameH = 32U;
constexpr uint16_t kHttpOk = 200U;
constexpr size_t kMinimalNumFormAttrs = 5U;

struct MockMediaPlayerState {
    uint32_t step_count = 0U;
    std::vector<uint8_t> frame_rgba;
    std::string loaded_src;
};

struct MockWsState {
    GravityWebSocketCallbacks callbacks{};
    GravityWebSocketState state = GRAVITY_WS_CONNECTING;
    std::string connected_url;
    std::vector<std::string> sent_messages;
    bool open_emitted = false;
    bool close_emitted = false;
    uint16_t closed_code = 0U;
    std::string closed_reason;
};

void* mock_media_create(const char* url_utf8, size_t url_len, bool is_video, void* port_ctx) {
    (void)is_video;
    auto* st = static_cast<MockMediaPlayerState*>(port_ctx);
    if (st == nullptr || url_utf8 == nullptr) return nullptr;
    st->loaded_src.assign(url_utf8, url_len);
    st->step_count = 0U;
    st->frame_rgba.assign(static_cast<size_t>(kMediaFrameW) * kMediaFrameH * kRgbaBytesPerPixel, 0U);
    return st;
}

void mock_media_destroy(void*, void*) {}
void mock_media_play(void*, void*) {}
void mock_media_pause(void*, void*) {}

bool mock_media_step(void* player,
                     uint64_t advance_ms,
                     uint32_t* out_w,
                     uint32_t* out_h,
                     const uint8_t** out_rgba,
                     size_t* out_len,
                     double* out_cur_time_sec,
                     double* out_dur_sec,
                     void*) {
    auto* st = static_cast<MockMediaPlayerState*>(player);
    if (st == nullptr || advance_ms == 0U) return false;
    ++st->step_count;
    for (size_t i = 0U; i < st->frame_rgba.size(); i += kRgbaBytesPerPixel) {
        st->frame_rgba[i + 0U] = 0x10U;
        st->frame_rgba[i + 1U] = 0x20U;
        st->frame_rgba[i + 2U] = 0xFAU;
        st->frame_rgba[i + 3U] = kChannelFull;
    }
    if (out_w != nullptr) *out_w = kMediaFrameW;
    if (out_h != nullptr) *out_h = kMediaFrameH;
    if (out_rgba != nullptr) *out_rgba = st->frame_rgba.data();
    if (out_len != nullptr) *out_len = st->frame_rgba.size();
    if (out_cur_time_sec != nullptr) *out_cur_time_sec = static_cast<double>(st->step_count) * 0.016;
    if (out_dur_sec != nullptr) *out_dur_sec = 10.0;
    return true;
}

GravityStatus mock_ws_connect(const char* url,
                              size_t url_len,
                              const GravityStrSpan*,
                              size_t,
                              const GravityWebSocketCallbacks* callbacks,
                              void** out_handle,
                              void* port_ctx) {
    auto* ws = static_cast<MockWsState*>(port_ctx);
    if (ws == nullptr || callbacks == nullptr || out_handle == nullptr || url == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    ws->callbacks = *callbacks;
    ws->connected_url.assign(url, url_len);
    ws->state = GRAVITY_WS_CONNECTING;
    ws->open_emitted = false;
    ws->close_emitted = false;
    ws->sent_messages.clear();
    *out_handle = ws;
    return GRAVITY_OK;
}

GravityStatus mock_ws_send_text(void* handle, const char* utf8, size_t len, void*) {
    auto* ws = static_cast<MockWsState*>(handle);
    if (ws == nullptr || utf8 == nullptr) return GRAVITY_ERR_INVALID_ARG;
    ws->sent_messages.emplace_back(utf8, len);
    return GRAVITY_OK;
}

GravityStatus mock_ws_send_binary(void*, const uint8_t*, size_t, void*) {
    return GRAVITY_OK;
}

GravityStatus mock_ws_close(void* handle, uint16_t code, const char* reason, size_t len, void*) {
    auto* ws = static_cast<MockWsState*>(handle);
    if (ws == nullptr) return GRAVITY_ERR_INVALID_ARG;
    ws->state = GRAVITY_WS_CLOSED;
    ws->closed_code = code;
    if (reason != nullptr && len > 0U) ws->closed_reason.assign(reason, len);
    if (!ws->close_emitted) {
        ws->close_emitted = true;
        if (ws->callbacks.on_close != nullptr) {
            ws->callbacks.on_close(code, reason, len, true, ws->callbacks.user_ctx);
        }
    }
    return GRAVITY_OK;
}

GravityStatus mock_ws_poll(void* handle, void*) {
    auto* ws = static_cast<MockWsState*>(handle);
    if (ws == nullptr) return GRAVITY_ERR_INVALID_ARG;
    if (!ws->open_emitted && ws->state == GRAVITY_WS_CONNECTING) {
        ws->open_emitted = true;
        ws->state = GRAVITY_WS_OPEN;
        if (ws->callbacks.on_open != nullptr) {
            ws->callbacks.on_open(ws->callbacks.user_ctx);
        }
        static constexpr char kReply[] = "ws-echo";
        if (ws->callbacks.on_message != nullptr) {
            ws->callbacks.on_message(reinterpret_cast<const uint8_t*>(kReply),
                                     sizeof(kReply) - 1U, false, ws->callbacks.user_ctx);
        }
    }
    return GRAVITY_OK;
}

GravityWebSocketState mock_ws_state(const void* handle, void*) {
    const auto* ws = static_cast<const MockWsState*>(handle);
    return ws != nullptr ? ws->state : GRAVITY_WS_CLOSED;
}

int test_interactive_pointer_key_scroll_and_focus() {
    auto tr = gravity::MemoryTransport::create();
    GRAVITY_TEST_CHECK(tr.valid());
    static constexpr std::string_view kNextHtml =
        "<!DOCTYPE html><html><body><p id='arrived'>next-page</p></body></html>";
    const std::array<GravityHttpHeaderView, 1> html_hdr = {{
        {{"Content-Type", 12U}, {"text/html; charset=utf-8", 24U}},
    }};
    GRAVITY_TEST_CHECK(tr.add_route("https://p19.local/next.html", kHttpOk, html_hdr,
                                    {reinterpret_cast<const uint8_t*>(kNextHtml.data()),
                                     kNextHtml.size()}) == GRAVITY_OK);

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kViewportW;
    cfg.viewport_height = kViewportH;
    cfg.transport = tr.port();
    cfg.enable_scripting = false;

    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    static constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><head><style>"
        "body{margin:0}"
        "#btn{display:block;width:100px;height:30px;background:#112233}"
        "#btn:hover{background:#ff0000}"
        "#cb{display:block;width:24px;height:24px;background:#444444}"
        "#cb:checked{background:#00ff00}"
        "#in1{display:block;width:120px;height:24px}"
        "#rb1,#rb2{display:block;width:20px;height:20px}"
        "#sc{display:block;width:120px;height:40px;overflow:auto}"
        "#sc-inner{display:block;width:100px;height:180px}"
        "#lnk{display:block;width:80px;height:24px}"
        "</style></head><body>"
        "<button id='btn' tabindex='2'>Go</button>"
        "<input id='cb' type='checkbox' tabindex='3'>"
        "<input id='in1' type='text' tabindex='1' value='ab'>"
        "<input id='rb1' type='radio' name='grp' value='one' checked>"
        "<input id='rb2' type='radio' name='grp' value='two'>"
        "<div id='sc'><div id='sc-inner'>scroll me</div></div>"
        "<a id='lnk' href='/next.html'>Link</a>"
        "</body></html>";
    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://p19.local/index.html") == GRAVITY_OK);

    const GravityNodeId btn = page.query_selector("#btn");
    const GravityNodeId cb = page.query_selector("#cb");
    const GravityNodeId in1 = page.query_selector("#in1");
    const GravityNodeId rb1 = page.query_selector("#rb1");
    const GravityNodeId rb2 = page.query_selector("#rb2");
    const GravityNodeId sc = page.query_selector("#sc");
    const GravityNodeId lnk = page.query_selector("#lnk");
    GRAVITY_TEST_CHECK(btn != GRAVITY_NODE_INVALID && cb != GRAVITY_NODE_INVALID &&
                       in1 != GRAVITY_NODE_INVALID && rb1 != GRAVITY_NODE_INVALID &&
                       rb2 != GRAVITY_NODE_INVALID && sc != GRAVITY_NODE_INVALID &&
                       lnk != GRAVITY_NODE_INVALID);

    /* Hover over #btn -> :hover turns pixels red (sample right side clear of "Go" text glyph) */
    GravityLayoutBoxView btn_bv{}, cb_bv{}, rb2_bv{}, sc_bv{}, lnk_bv{};
    GRAVITY_TEST_CHECK(gravity_layout_get_box(
        page.layout(), gravity_layout_box_for_node(page.layout(), btn), &btn_bv));
    GravityPointerEvent pev{};
    pev.kind = GRAVITY_POINTER_MOVE;
    pev.x_px = btn_bv.border_box.x + 80.0F;
    pev.y_px = btn_bv.border_box.y + 15.0F;
    GRAVITY_TEST_CHECK(page.dispatch_pointer_event(pev) == GRAVITY_OK);

    const GravityComputedStyle* btn_st = gravity_css_style_for_node(page.styles(), btn);
    GRAVITY_TEST_CHECK(btn_st != nullptr && btn_st->background_color.r > kChannelThresholdHigh &&
                       btn_st->background_color.g < kChannelThresholdLow);

    size_t fb_bytes = 0U;
    const uint8_t* px = gravity_framebuffer_pixels(page.framebuffer(), &fb_bytes);
    GRAVITY_TEST_CHECK(px != nullptr);
    const uint32_t bx = static_cast<uint32_t>(btn_bv.border_box.x + 80.0F);
    const uint32_t by = static_cast<uint32_t>(btn_bv.border_box.y + 15.0F);
    const size_t btn_off = (static_cast<size_t>(by) * kViewportW + bx) * kRgbaBytesPerPixel;
    GRAVITY_TEST_CHECK(px[btn_off + 0U] > kChannelThresholdHigh &&
                       px[btn_off + 1U] < kChannelThresholdLow &&
                       px[btn_off + 2U] < kChannelThresholdLow);

    /* Click #cb -> :checked activates */
    GRAVITY_TEST_CHECK(gravity_layout_get_box(
        page.layout(), gravity_layout_box_for_node(page.layout(), cb), &cb_bv));
    pev.kind = GRAVITY_POINTER_CLICK;
    pev.x_px = cb_bv.border_box.x + 8.0F;
    pev.y_px = cb_bv.border_box.y + 8.0F;
    GRAVITY_TEST_CHECK(page.dispatch_pointer_event(pev) == GRAVITY_OK);
    GravityAtomTable* atoms = gravity_document_atoms(page.document_mut());
    const GravityAtom checked_atom = gravity_atom_lookup(atoms, "checked", 7U);
    GRAVITY_TEST_CHECK(checked_atom != GRAVITY_ATOM_INVALID &&
                       gravity_dom_element_has_attr(page.document(), cb, checked_atom));

    /* Click #rb2 -> switches checked radio in group 'grp' */
    GRAVITY_TEST_CHECK(gravity_layout_get_box(
        page.layout(), gravity_layout_box_for_node(page.layout(), rb2), &rb2_bv));
    pev.kind = GRAVITY_POINTER_CLICK;
    pev.x_px = rb2_bv.border_box.x + 8.0F;
    pev.y_px = rb2_bv.border_box.y + 8.0F;
    GRAVITY_TEST_CHECK(page.dispatch_pointer_event(pev) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(!gravity_dom_element_has_attr(page.document(), rb1, checked_atom));
    GRAVITY_TEST_CHECK(gravity_dom_element_has_attr(page.document(), rb2, checked_atom));

    /* Tab order respects positive tabindex (tabindex=1 -> #in1, then tabindex=2 -> #btn) */
    GravityKeyEvent kev{};
    kev.kind = GRAVITY_KEY_DOWN;
    std::memcpy(kev.key, "Tab", 4U);
    GRAVITY_TEST_CHECK(page.dispatch_key_event(kev) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(page.focused_node() == in1);

    /* Type 'c' into #in1 -> value becomes "abc", then Backspace -> "ab" */
    GravityKeyEvent type_c{};
    type_c.kind = GRAVITY_KEY_DOWN;
    type_c.key[0] = 'c';
    type_c.codepoint = 'c';
    GRAVITY_TEST_CHECK(page.dispatch_key_event(type_c) == GRAVITY_OK);
    const GravityAtom val_atom = gravity_atom_lookup(atoms, "value", 5U);
    GravityStrSpan val_sp{};
    GRAVITY_TEST_CHECK(val_atom != GRAVITY_ATOM_INVALID &&
                       gravity_dom_element_get_attr(page.document(), in1, val_atom, &val_sp));
    GRAVITY_TEST_CHECK(std::string_view(val_sp.data, val_sp.length) == "abc");

    GravityKeyEvent bs_ev{};
    bs_ev.kind = GRAVITY_KEY_DOWN;
    std::memcpy(bs_ev.key, "Backspace", 10U);
    GRAVITY_TEST_CHECK(page.dispatch_key_event(bs_ev) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_element_get_attr(page.document(), in1, val_atom, &val_sp));
    GRAVITY_TEST_CHECK(std::string_view(val_sp.data, val_sp.length) == "ab");

    /* Advance Tab again -> moves focus to #btn (tabindex=2) */
    GRAVITY_TEST_CHECK(page.dispatch_key_event(kev) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(page.focused_node() == btn);

    /* Scroll inside #sc -> container scroll event dispatches onto #sc */
    int sc_scroll_hits = 0;
    auto on_sc_scroll = +[](GravityDomEvent* ev, void* ctx) {
        if (ev != nullptr && ev->phase == GRAVITY_EVENT_AT_TARGET) {
            *static_cast<int*>(ctx) += 1;
        }
    };
    GRAVITY_TEST_CHECK(gravity_dom_add_event_listener(
        page.document_mut(), sc, "scroll", 6U, on_sc_scroll, &sc_scroll_hits, false) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_layout_get_box(
        page.layout(), gravity_layout_box_for_node(page.layout(), sc), &sc_bv));
    GRAVITY_TEST_CHECK(page.dispatch_scroll_event(
        0.0F, 50.0F, sc_bv.border_box.x + 10.0F, sc_bv.border_box.y + 10.0F) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(sc_scroll_hits == 1);

    /* Click <a href="/next.html"> -> navigates page cleanly */
    GRAVITY_TEST_CHECK(gravity_layout_get_box(
        page.layout(), gravity_layout_box_for_node(page.layout(), lnk), &lnk_bv));
    pev.kind = GRAVITY_POINTER_CLICK;
    pev.x_px = lnk_bv.border_box.x + 10.0F;
    pev.y_px = lnk_bv.border_box.y + 10.0F;
    GRAVITY_TEST_CHECK(page.dispatch_pointer_event(pev) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(page.query_selector("#arrived") != GRAVITY_NODE_INVALID);
    return 0;
}

int test_forms_validation_and_urlencoded_serialization() {
    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kViewportW;
    cfg.viewport_height = kViewportH;
    cfg.enable_scripting = false;

    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    static constexpr std::string_view kFormHtml =
        "<!DOCTYPE html><html><body>"
        "<form id='f' action='/submit' method='post'>"
        "<input id='u' name='user' required minlength='3' value='ok'>"
        "<input id='m' name='mail' type='email' value='badmail'>"
        "<input id='n' name='age' type='number' min='10' max='99' value='25'>"
        "<input id='c' name='agree' type='checkbox' value='yes' checked>"
        "<textarea id='t' name='bio'>hi there</textarea>"
        "</form></body></html>";
    GRAVITY_TEST_CHECK(page.load_html(kFormHtml, "https://form.local/") == GRAVITY_OK);

    const GravityNodeId form = page.query_selector("#f");
    const GravityNodeId u = page.query_selector("#u");
    const GravityNodeId m = page.query_selector("#m");
    GRAVITY_TEST_CHECK(form != GRAVITY_NODE_INVALID && u != GRAVITY_NODE_INVALID &&
                       m != GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(!page.check_form_validity(u));
    GRAVITY_TEST_CHECK(!page.check_form_validity(m));
    GRAVITY_TEST_CHECK(!page.check_form_validity(form));

    GravityAtomTable* atoms = gravity_document_atoms(page.document_mut());
    const GravityAtom val_atom = gravity_atom_intern_ascii_lower(atoms, "value", 5U);
    GRAVITY_TEST_CHECK(gravity_dom_element_set_attr(
        page.document_mut(), u, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID, val_atom, "alice", 5U) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_element_set_attr(
        page.document_mut(), m, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID, val_atom, "a@b.c", 5U) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(page.check_form_validity(form));

    GravityOwnedBuffer encoded{};
    GRAVITY_TEST_CHECK(page.serialize_form(form, &encoded) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(encoded.data != nullptr && encoded.length > kMinimalNumFormAttrs);
    const std::string qs(reinterpret_cast<const char*>(encoded.data), encoded.length);
    gravity_owned_buffer_free(&encoded);
    GRAVITY_TEST_CHECK(qs == "user=alice&mail=a%40b.c&age=25&agree=yes&bio=hi+there");
    return 0;
}

int test_wai_aria_accessibility_tree() {
    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kViewportW;
    cfg.viewport_height = kViewportH;
    cfg.enable_scripting = false;

    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    static constexpr std::string_view kAriaHtml =
        "<!DOCTYPE html><html><body>"
        "<header>Top</header>"
        "<nav aria-label='Main Nav'><a href='/home'>Home</a></nav>"
        "<main>"
        "<h1>Welcome Title</h1>"
        "<button>Go</button>"
        "<input type='checkbox' aria-label='Accept' checked>"
        "<img src='a.png' alt='Logo'>"
        "<div aria-hidden='true'><button>HiddenBtn</button></div>"
        "<div style='display:none'><button>DisplayNone</button></div>"
        "</main></body></html>";
    GRAVITY_TEST_CHECK(page.load_html(kAriaHtml, "https://a11y.local/") == GRAVITY_OK);

    auto ax = gravity::AccessibilityTree::build(page);
    GRAVITY_TEST_CHECK(ax.valid() && ax.count() >= 6U);

    bool saw_banner = false, saw_nav = false, saw_link = false, saw_heading = false;
    bool saw_button = false, saw_checkbox = false, saw_img = false;
    for (size_t i = 0U; i < ax.count(); ++i) {
        GravityAccessibilityNode n{};
        GRAVITY_TEST_CHECK(ax.node_at(i, &n));
        if (n.role == GRAVITY_ARIA_BANNER) saw_banner = true;
        if (n.role == GRAVITY_ARIA_NAVIGATION && std::string_view(n.name) == "Main Nav") saw_nav = true;
        if (n.role == GRAVITY_ARIA_LINK && std::string_view(n.name) == "Home") saw_link = true;
        if (n.role == GRAVITY_ARIA_HEADING && n.heading_level == 1U &&
            std::string_view(n.name) == "Welcome Title") {
            saw_heading = true;
        }
        if (n.role == GRAVITY_ARIA_BUTTON) {
            GRAVITY_TEST_CHECK(std::string_view(n.name) != "HiddenBtn");
            GRAVITY_TEST_CHECK(std::string_view(n.name) != "DisplayNone");
            if (std::string_view(n.name) == "Go") saw_button = true;
        }
        if (n.role == GRAVITY_ARIA_CHECKBOX && std::string_view(n.name) == "Accept" && n.checked) {
            saw_checkbox = true;
        }
        if (n.role == GRAVITY_ARIA_IMG && std::string_view(n.name) == "Logo") saw_img = true;
    }
    GRAVITY_TEST_CHECK(saw_banner && saw_nav && saw_link && saw_heading &&
                       saw_button && saw_checkbox && saw_img);
    return 0;
}

int test_reference_wasm_and_media_port_direct() {
    /* Verify GravityWasmPort interpreter directly on valid WASM 1.0 binary: add(i32, i32) -> i32 */
    static constexpr uint8_t kWasmFullAdd[] = {
        0x00U, 0x61U, 0x73U, 0x6DU, 0x01U, 0x00U, 0x00U, 0x00U,
        0x01U, 0x07U, 0x01U, 0x60U, 0x02U, 0x7FU, 0x7FU, 0x01U, 0x7FU,
        0x03U, 0x02U, 0x01U, 0x00U,
        0x07U, 0x07U, 0x01U, 0x03U, 0x61U, 0x64U, 0x64U, 0x00U, 0x00U,
        0x0AU, 0x09U, 0x01U, 0x07U, 0x00U, 0x20U, 0x00U, 0x20U, 0x01U, 0x6AU, 0x0BU,
    };
    GravityWasmPort wasm = gravity_ref_wasm_port(nullptr);
    void* inst = wasm.instantiate(kWasmFullAdd, sizeof(kWasmFullAdd), wasm.port_ctx);
    GRAVITY_TEST_CHECK(inst != nullptr);
    GRAVITY_TEST_CHECK(wasm.export_count(inst, wasm.port_ctx) == 1U);
    char ename[32]{};
    GRAVITY_TEST_CHECK(wasm.export_name_at(inst, 0U, ename, sizeof(ename), wasm.port_ctx));
    GRAVITY_TEST_CHECK(std::string_view(ename) == "add");

    GravityWasmValue args[2]{};
    args[0].kind = GRAVITY_WASM_VAL_I32; args[0].v.i32 = 19;
    args[1].kind = GRAVITY_WASM_VAL_I32; args[1].v.i32 = 23;
    GravityWasmValue res{};
    GRAVITY_TEST_CHECK(wasm.call_export(inst, "add", 3U, args, 2U, &res, wasm.port_ctx) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(res.v.i32 == 42);
    wasm.destroy_instance(inst, wasm.port_ctx);

    /* Verify MediaPort stepping inside GravityPage::tick */
    MockMediaPlayerState media_state{};
    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kViewportW;
    cfg.viewport_height = kViewportH;
    cfg.media_port.create_player = &mock_media_create;
    cfg.media_port.destroy_player = &mock_media_destroy;
    cfg.media_port.play = &mock_media_play;
    cfg.media_port.pause = &mock_media_pause;
    cfg.media_port.step_and_get_frame = &mock_media_step;
    cfg.media_port.port_ctx = &media_state;

    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());
    static constexpr std::string_view kVidHtml =
        "<!DOCTYPE html><html><body style='margin:0'>"
        "<video id='v' width='64' height='32' src='/clip.mp4' style='display:block'></video>"
        "</body></html>";
    GRAVITY_TEST_CHECK(page.load_html(kVidHtml, "https://media.local/") == GRAVITY_OK);
    GRAVITY_TEST_CHECK(media_state.loaded_src == "/clip.mp4");
    GRAVITY_TEST_CHECK(page.tick(kFrameStepMs) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(media_state.step_count == 1U);

    size_t fb_bytes = 0U;
    const uint8_t* px = gravity_framebuffer_pixels(page.framebuffer(), &fb_bytes);
    GRAVITY_TEST_CHECK(px != nullptr);
    const size_t p_mid = (16U * kViewportW + 16U) * kRgbaBytesPerPixel;
    GRAVITY_TEST_CHECK(px[p_mid + 0U] == 0x10U && px[p_mid + 1U] == 0x20U &&
                       px[p_mid + 2U] == 0xFAU);
    return 0;
}

int test_interactive_onsubmit_and_damage_invariants_without_quickjs() {
    auto tr = gravity::MemoryTransport::create();
    GRAVITY_TEST_CHECK(tr.valid());
    static constexpr std::string_view kSubmittedHtml =
        "<!DOCTYPE html><html><body><p id='submitted-ok'>done</p></body></html>";
    const std::array<GravityHttpHeaderView, 1> html_hdr = {{
        {{"Content-Type", 12U}, {"text/html; charset=utf-8", 24U}},
    }};
    GRAVITY_TEST_CHECK(tr.add_route("https://p19-core.local/submitted.html", kHttpOk, html_hdr,
                                    {reinterpret_cast<const uint8_t*>(kSubmittedHtml.data()),
                                     kSubmittedHtml.size()}) == GRAVITY_OK);

    /* 1. C++ DOM submit listener calling preventDefault cancels navigation; uncanceled submits cleanly. */
    {
        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = kViewportW;
        cfg.viewport_height = kViewportH;
        cfg.transport = tr.port();
        cfg.enable_scripting = false;
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());

        static constexpr std::string_view kHtml =
            "<!DOCTYPE html><html><body style='margin:0'>"
            "<div id='plain' style='width:80px;height:24px'>0</div>"
            "<form id='f' action='/submitted.html'>"
            "<button id='go' type='submit' style='display:block;width:90px;height:28px'>Go</button>"
            "</form></body></html>";
        GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://p19-core.local/index.html") == GRAVITY_OK);

        /* Clean relayout and no-op pointer event must report empty damage. */
        GRAVITY_TEST_CHECK(page.invalidate_and_relayout() == GRAVITY_OK);
        const GravityDamageRegion dmg_clean = page.last_damage();
        GRAVITY_TEST_CHECK(dmg_clean.is_empty && dmg_clean.dirty_tile_count == 0U);

        const GravityNodeId plain = page.query_selector("#plain");
        const GravityNodeId form = page.query_selector("#f");
        const GravityNodeId go = page.query_selector("#go");
        GRAVITY_TEST_CHECK(plain != GRAVITY_NODE_INVALID && form != GRAVITY_NODE_INVALID &&
                           go != GRAVITY_NODE_INVALID);

        /* Text-only mutation without opaque root background must still produce non-empty clamped damage. */
        static constexpr std::string_view kUpdatedDigit = "1";
        GRAVITY_TEST_CHECK(gravity_dom_set_text_content(
                               page.document_mut(), plain, kUpdatedDigit.data(),
                               kUpdatedDigit.size()) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(page.invalidate_and_relayout() == GRAVITY_OK);
        const GravityDamageRegion dmg_text = page.last_damage();
        GRAVITY_TEST_CHECK(!dmg_text.is_empty && dmg_text.dirty_tile_count > 0U);
        GRAVITY_TEST_CHECK(dmg_text.bounds.x >= 0.0F && dmg_text.bounds.y >= 0.0F &&
                           dmg_text.bounds.x + dmg_text.bounds.width <= static_cast<float>(kViewportW) &&
                           dmg_text.bounds.y + dmg_text.bounds.height <= static_cast<float>(kViewportH));

        /* Repeated no-op click on already-hovered #plain clears stale damage. */
        GravityLayoutBoxView plain_bv{};
        GRAVITY_TEST_CHECK(gravity_layout_get_box(
            page.layout(), gravity_layout_box_for_node(page.layout(), plain), &plain_bv));
        constexpr float kHitInsetPx = 6.0F;
        GravityPointerEvent pev{};
        pev.kind = GRAVITY_POINTER_MOVE;
        pev.x_px = plain_bv.border_box.x + kHitInsetPx;
        pev.y_px = plain_bv.border_box.y + kHitInsetPx;
        GRAVITY_TEST_CHECK(page.dispatch_pointer_event(pev) == GRAVITY_OK);
        pev.kind = GRAVITY_POINTER_CLICK;
        GRAVITY_TEST_CHECK(page.dispatch_pointer_event(pev) == GRAVITY_OK);
        const GravityDamageRegion dmg_noop_click = page.last_damage();
        GRAVITY_TEST_CHECK(dmg_noop_click.is_empty && dmg_noop_click.dirty_tile_count == 0U);

        /* Register canceling submit listener -> click on submit button does NOT navigate. */
        struct SubmitTrace {
            int count = 0;
            bool should_cancel = true;
        } sub_trace{};
        auto on_submit = +[](GravityDomEvent* ev, void* ctx) {
            auto* st = static_cast<SubmitTrace*>(ctx);
            ++st->count;
            if (st->should_cancel) gravity_dom_event_prevent_default(ev);
        };
        GRAVITY_TEST_CHECK(gravity_dom_add_event_listener(
                               page.document_mut(), form, "submit", 6U, on_submit, &sub_trace,
                               false) == GRAVITY_OK);

        GravityLayoutBoxView go_bv{};
        GRAVITY_TEST_CHECK(gravity_layout_get_box(
            page.layout(), gravity_layout_box_for_node(page.layout(), go), &go_bv));
        pev.kind = GRAVITY_POINTER_CLICK;
        pev.x_px = go_bv.border_box.x + kHitInsetPx;
        pev.y_px = go_bv.border_box.y + kHitInsetPx;
        GRAVITY_TEST_CHECK(page.dispatch_pointer_event(pev) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(sub_trace.count == 1);
        GRAVITY_TEST_CHECK(page.query_selector("#submitted-ok") == GRAVITY_NODE_INVALID);
        GRAVITY_TEST_CHECK(page.query_selector("#f") != GRAVITY_NODE_INVALID);

        /* Allow submission -> navigates to /submitted.html. */
        sub_trace.should_cancel = false;
        GRAVITY_TEST_CHECK(page.dispatch_pointer_event(pev) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(sub_trace.count == 2);
        GRAVITY_TEST_CHECK(page.query_selector("#submitted-ok") != GRAVITY_NODE_INVALID);
    }

    /* 2. Minimal non-DOM-binding mock script runtime: inline onclick & onsubmit="return false" fallback. */
    {
        struct MockEvalLog {
            std::vector<std::string> evals;
        } log{};
        GravityScriptRuntimePort sport{};
        sport.port_ctx = &log;
        sport.create_vm = [](const GravityScriptHostCallbacks*, void* ctx) -> void* { return ctx; };
        sport.destroy_vm = [](void*, void*) {};
        sport.eval_script = [](void*, const char* src, size_t len, const char*, void* ctx)
            -> GravityStatus {
            static_cast<MockEvalLog*>(ctx)->evals.emplace_back(src, len);
            return GRAVITY_OK;
        };

        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = kViewportW;
        cfg.viewport_height = kViewportH;
        cfg.transport = tr.port();
        cfg.script_port = sport;
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());

        static constexpr std::string_view kMockHtml =
            "<!DOCTYPE html><html><body style='margin:0'>"
            "<button id='b' type='button' style='display:block;width:90px;height:28px' "
            "onclick='mock_click()'>Tap</button>"
            "<form id='fm' action='/submitted.html' onsubmit='mock_sub(); return false'>"
            "<button id='sb' type='submit' style='display:block;width:90px;height:28px'>Send</button>"
            "</form></body></html>";
        GRAVITY_TEST_CHECK(page.load_html(kMockHtml, "https://p19-core.local/mock.html") == GRAVITY_OK);

        constexpr float kHitInsetPx = 8.0F;
        GravityLayoutBoxView b_bv{}, sb_bv{};
        GRAVITY_TEST_CHECK(gravity_layout_get_box(
            page.layout(), gravity_layout_box_for_node(page.layout(), page.query_selector("#b")),
            &b_bv));
        GRAVITY_TEST_CHECK(gravity_layout_get_box(
            page.layout(), gravity_layout_box_for_node(page.layout(), page.query_selector("#sb")),
            &sb_bv));

        GravityPointerEvent pev{};
        pev.kind = GRAVITY_POINTER_CLICK;
        pev.x_px = b_bv.border_box.x + kHitInsetPx;
        pev.y_px = b_bv.border_box.y + kHitInsetPx;
        GRAVITY_TEST_CHECK(page.dispatch_pointer_event(pev) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(log.evals.size() == 1U && log.evals[0] == "mock_click()");

        pev.x_px = sb_bv.border_box.x + kHitInsetPx;
        pev.y_px = sb_bv.border_box.y + kHitInsetPx;
        GRAVITY_TEST_CHECK(page.dispatch_pointer_event(pev) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(log.evals.size() == 2U && log.evals[1] == "mock_sub(); return false");
        GRAVITY_TEST_CHECK(page.query_selector("#submitted-ok") == GRAVITY_NODE_INVALID);
    }
    return 0;
}

#ifdef GRAVITY_HAVE_QUICKJS
int test_event_loop_manual_clock_modules_and_async_apis() {
    GravityManualClockState clock{};
    GRAVITY_TEST_CHECK(gravity_ref_manual_clock_init(&clock, kInitialClockMs, kInitialEpochSec) == GRAVITY_OK);

    auto tr = gravity::MemoryTransport::create();
    GRAVITY_TEST_CHECK(tr.valid());
    const std::array<GravityHttpHeaderView, 1> js_hdr = {{
        {{"Content-Type", 12U}, {"application/javascript", 22U}},
    }};
    const std::array<GravityHttpHeaderView, 1> json_hdr = {{
        {{"Content-Type", 12U}, {"application/json", 16U}},
    }};
    static constexpr std::string_view kModMath = "export function sq(x) { return x * x; }\n";
    static constexpr std::string_view kModMain =
        "import { sq } from './mod_math.js';\n"
        "globalThis._modVal = sq(7);\n";
    static constexpr std::string_view kAsyncJs = "globalThis._asyncRan = true;\n";
    static constexpr std::string_view kPingJson = R"({"pong":77})";

    GRAVITY_TEST_CHECK(tr.add_route("https://ev.local/mod_math.js", kHttpOk, js_hdr,
                                    {reinterpret_cast<const uint8_t*>(kModMath.data()),
                                     kModMath.size()}) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(tr.add_route("https://ev.local/main_mod.js", kHttpOk, js_hdr,
                                    {reinterpret_cast<const uint8_t*>(kModMain.data()),
                                     kModMain.size()}) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(tr.add_route("https://ev.local/async.js", kHttpOk, js_hdr,
                                    {reinterpret_cast<const uint8_t*>(kAsyncJs.data()),
                                     kAsyncJs.size()}) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(tr.add_route("https://ev.local/api/ping.json", kHttpOk, json_hdr,
                                    {reinterpret_cast<const uint8_t*>(kPingJson.data()),
                                     kPingJson.size()}) == GRAVITY_OK);

    gravity::QuickJsRuntime qjs;
    GRAVITY_TEST_CHECK(qjs.valid());

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kViewportW;
    cfg.viewport_height = kViewportH;
    cfg.clock_port = clock.port;
    cfg.transport = tr.port();
    cfg.script_port = qjs.port();

    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    static constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><head><style>"
        "@keyframes fade { 0% { opacity: 0; } 100% { opacity: 1; } }"
        "#anim { width: 20px; height: 20px; animation: fade 1s linear; }"
        "</style></head><body>"
        "<div id='out'></div><div id='anim'></div>"
        "<script type='module' src='/main_mod.js'></script>"
        "<script async src='/async.js'></script>"
        "<script>"
        "globalThis.events = [];"
        "window.addEventListener('load', function(){ events.push('load'); });"
        "const badT = setTimeout(function(){ events.push('BAD'); }, 10);"
        "clearTimeout(badT);"
        "setTimeout(function(){ events.push('t10'); }, 10);"
        "let ivN = 0;"
        "const ivId = setInterval(function(){ ivN++; events.push('iv' + ivN); if (ivN >= 2) clearInterval(ivId); }, 20);"
        "requestAnimationFrame(function(ts){ events.push('raf:' + Math.floor(ts)); });"
        "queueMicrotask(function(){ events.push('micro'); });"
        "fetch('/api/ping.json').then(r => r.json()).then(d => {"
        "  events.push('fetch:' + d.pong);"
        "  document.getElementById('out').setAttribute('data-res', events.join(',') + '|m=' + globalThis._modVal + '|a=' + globalThis._asyncRan);"
        "});"
        "setTimeout(function(){"
        "  document.getElementById('out').setAttribute('data-final', events.join(','));"
        "}, 45);"
        "</script></body></html>";

    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://ev.local/page.html") == GRAVITY_OK);
    GRAVITY_TEST_CHECK(page.now_ms() == kInitialClockMs);

    /* tick(0): drains async.js, async fetch('/api/ping.json'), 'load' event, and queueMicrotask */
    GRAVITY_TEST_CHECK(page.tick(0U) == GRAVITY_OK);

    /* Advance 16ms: fires t10 + rAF(1016) */
    clock.monotonic_ms += kFrameStepMs;
    GRAVITY_TEST_CHECK(page.tick(kFrameStepMs) == GRAVITY_OK);

    /* Advance to 1050ms in steps: fires iv1 (@20), iv2 (@40), t45 (@45) */
    clock.monotonic_ms += kTimerStepMs;
    GRAVITY_TEST_CHECK(page.tick(kTimerStepMs) == GRAVITY_OK);
    clock.monotonic_ms += kFrameStepMs;
    GRAVITY_TEST_CHECK(page.tick(kFrameStepMs) == GRAVITY_OK);
    clock.monotonic_ms += kTimerStepMs;
    GRAVITY_TEST_CHECK(page.tick(kTimerStepMs) == GRAVITY_OK);

    const GravityNodeId out = page.query_selector("#out");
    GRAVITY_TEST_CHECK(out != GRAVITY_NODE_INVALID);
    GravityAtomTable* atoms = gravity_document_atoms(page.document_mut());
    const GravityAtom res_atom = gravity_atom_lookup(atoms, "data-res", 8U);
    const GravityAtom fin_atom = gravity_atom_lookup(atoms, "data-final", 10U);
    GravityStrSpan res_sp{}, fin_sp{};
    GRAVITY_TEST_CHECK(res_atom != GRAVITY_ATOM_INVALID && fin_atom != GRAVITY_ATOM_INVALID);
    GRAVITY_TEST_CHECK(gravity_dom_element_get_attr(page.document(), out, res_atom, &res_sp));
    GRAVITY_TEST_CHECK(gravity_dom_element_get_attr(page.document(), out, fin_atom, &fin_sp));

    const std::string_view res_sv(res_sp.data, res_sp.length);
    const std::string_view fin_sv(fin_sp.data, fin_sp.length);
    GRAVITY_TEST_CHECK(res_sv.find("|m=49|a=true") != std::string_view::npos);
    GRAVITY_TEST_CHECK(fin_sv.find("BAD") == std::string_view::npos);
    GRAVITY_TEST_CHECK(fin_sv.find("load") != std::string_view::npos);
    GRAVITY_TEST_CHECK(fin_sv.find("micro") != std::string_view::npos);
    GRAVITY_TEST_CHECK(fin_sv.find("t10") != std::string_view::npos);
    GRAVITY_TEST_CHECK(fin_sv.find("raf:") != std::string_view::npos);
    GRAVITY_TEST_CHECK(fin_sv.find("iv1") != std::string_view::npos);
    GRAVITY_TEST_CHECK(fin_sv.find("iv2") != std::string_view::npos);
    GRAVITY_TEST_CHECK(fin_sv.find("iv3") == std::string_view::npos);
    return 0;
}

int test_quickjs_webapis_canvas_wasm_ws_and_observers() {
    gravity::QuickJsRuntime qjs;
    GRAVITY_TEST_CHECK(qjs.valid());

    MockWsState ws_state{};
    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kViewportW;
    cfg.viewport_height = kViewportH;
    cfg.script_port = qjs.port();
    cfg.canvas2d_port = gravity_ref_canvas2d_port(nullptr);
    cfg.wasm_port = gravity_ref_wasm_port(nullptr);
    cfg.websocket_port.connect = &mock_ws_connect;
    cfg.websocket_port.send_text = &mock_ws_send_text;
    cfg.websocket_port.send_binary = &mock_ws_send_binary;
    cfg.websocket_port.close = &mock_ws_close;
    cfg.websocket_port.poll = &mock_ws_poll;
    cfg.websocket_port.state = &mock_ws_state;
    cfg.websocket_port.port_ctx = &ws_state;

    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    static constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><body style='margin:0'>"
        "<div id='box' style='width:60px;height:40px'>init</div>"
        "<canvas id='cv' width='80' height='80' style='display:block'></canvas>"
        "<div id='report'></div>"
        "<script>"
        "const box = document.getElementById('box');"
        "box.innerHTML = '<span>hi</span>';"
        "box.classList.add('alpha', 'beta');"
        "box.classList.remove('alpha');"
        "const tog = box.classList.toggle('gamma');"
        "box.style.backgroundColor = '#ff0000';"
        "box.dataset.userKey = 'v42';"
        "let obsHits = 0;"
        "const mo = new MutationObserver(recs => { obsHits += recs.length; });"
        "mo.observe(box, { attributes: true, childList: true, subtree: true });"
        "box.setAttribute('data-ping', '1');"
        "let customDetail = 0;"
        "box.addEventListener('customPing', e => { customDetail = e.detail.score; });"
        "box.dispatchEvent(new CustomEvent('customPing', { bubbles: true, detail: { score: 99 } }));"
        "const u = new URL('https://example.com:8080/p/a?x=1&y=2#h');"
        "const p = new URLSearchParams(u.search);"
        "p.set('z', '3');"
        "const enc = new TextEncoder().encode('OK!');"
        "const dec = new TextDecoder().decode(enc);"
        "const b64 = atob(btoa('gravity'));"
        "localStorage.setItem('k', 'val1');"
        "sessionStorage.setItem('sk', 'val2');"
        "const cv = document.getElementById('cv');"
        "const c2d = cv.getContext('2d');"
        "c2d.fillStyle = '#00ff00';"
        "c2d.fillRect(0, 0, 80, 80);"
        "const wasmBytes = new Uint8Array([0,97,115,109,1,0,0,0, 1,7,1,96,2,127,127,1,127, 3,2,1,0, 7,7,1,3,97,100,100,0,0, 10,9,1,7,0,32,0,32,1,106,11]);"
        "WebAssembly.instantiate(wasmBytes).then(res => {"
        "  globalThis._wasmSum = res.instance.exports.add(19, 23);"
        "});"
        "const ws = new WebSocket('wss://chat.local/room');"
        "globalThis._wsMsgs = [];"
        "ws.onopen = () => { ws.send('hello-ws'); };"
        "ws.onmessage = ev => { globalThis._wsMsgs.push(ev.data); ws.close(1000, 'bye'); };"
        "ws.onclose = () => { globalThis._wsClosed = true; };"
        "queueMicrotask(() => {"
        "  const rep = ["
        "    box.outerHTML.includes('<span>hi</span>') ? 1 : 0,"
        "    box.classList.contains('beta') && tog ? 1 : 0,"
        "    box.getAttribute('data-user-key') === 'v42' ? 1 : 0,"
        "    obsHits >= 1 ? 1 : 0,"
        "    customDetail,"
        "    u.hostname + ':' + p.get('z'),"
        "    dec + ':' + b64,"
        "    localStorage.getItem('k') + ':' + sessionStorage.getItem('sk'),"
        "    Math.round(box.getBoundingClientRect().width),"
        "    getComputedStyle(box).backgroundColor,"
        "    globalThis._wasmSum"
        "  ].join('|');"
        "  document.getElementById('report').setAttribute('data-summary', rep);"
        "});"
        "</script></body></html>";

    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://webapi.local/") == GRAVITY_OK);
    GRAVITY_TEST_CHECK(page.tick(kFrameStepMs) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(page.tick(kFrameStepMs) == GRAVITY_OK);

    const GravityNodeId rep = page.query_selector("#report");
    GRAVITY_TEST_CHECK(rep != GRAVITY_NODE_INVALID);
    GravityAtomTable* atoms = gravity_document_atoms(page.document_mut());
    const GravityAtom sum_atom = gravity_atom_lookup(atoms, "data-summary", 12U);
    GravityStrSpan sum_sp{};
    GRAVITY_TEST_CHECK(sum_atom != GRAVITY_ATOM_INVALID &&
                       gravity_dom_element_get_attr(page.document(), rep, sum_atom, &sum_sp));
    const std::string_view sum_sv(sum_sp.data, sum_sp.length);
    GRAVITY_TEST_CHECK(sum_sv.find("1|1|1|1|99|example.com:3|OK!:gravity|val1:val2|") !=
                       std::string_view::npos);
    GRAVITY_TEST_CHECK(sum_sv.find("|42") != std::string_view::npos);

    /* Verify Canvas2D pixels rendered green inside <canvas> region (below 40px box) */
    size_t fb_bytes = 0U;
    const uint8_t* px = gravity_framebuffer_pixels(page.framebuffer(), &fb_bytes);
    GRAVITY_TEST_CHECK(px != nullptr);
    const size_t cv_px = (60U * kViewportW + 20U) * kRgbaBytesPerPixel;
    GRAVITY_TEST_CHECK(px[cv_px + 0U] < kChannelThresholdLow &&
                       px[cv_px + 1U] > kChannelThresholdHigh &&
                       px[cv_px + 2U] < kChannelThresholdLow);

    /* Verify WebSocket port interactions */
    GRAVITY_TEST_CHECK(ws_state.connected_url == "wss://chat.local/room");
    GRAVITY_TEST_CHECK(!ws_state.sent_messages.empty() && ws_state.sent_messages[0] == "hello-ws");
    GRAVITY_TEST_CHECK(ws_state.closed_code == 1000U && ws_state.closed_reason == "bye");
    return 0;
}

int test_phase24_observers_abort_fetch_worker_and_postmessage() {
    gravity::QuickJsRuntime qjs;
    GRAVITY_TEST_CHECK(qjs.valid());

    GravityThreadPool* pool = nullptr;
    GRAVITY_TEST_CHECK(gravity_ref_thread_pool_create(4U, nullptr, &pool) == GRAVITY_OK);
    const GravityScriptRuntimePort rt_port = qjs.port();
    GravityRefWorkerPoolPortState* wport_state = nullptr;
    GRAVITY_TEST_CHECK(gravity_ref_worker_port_create(pool, &rt_port, nullptr, &wport_state) == GRAVITY_OK);

    static constexpr char kJsonBody[] = "{\"ok\":42}";
    const GravityStaticRouteEntry routes[] = {
        {"https://app.local/data", 22U, kHttpOk, "application/json", 16U,
         reinterpret_cast<const uint8_t*>(kJsonBody), sizeof(kJsonBody) - 1U},
    };
    GravityStaticTransportState tr{};
    GRAVITY_TEST_CHECK(gravity_ref_static_transport_init(&tr, routes, 1U, nullptr) == GRAVITY_OK);

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kViewportW;
    cfg.viewport_height = kViewportH;
    cfg.script_port = rt_port;
    cfg.transport = tr.port;
    cfg.worker_port = gravity_ref_worker_port(wport_state);
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    constexpr std::string_view kHtml =
        "<!DOCTYPE html><body style='margin:0'>"
        "<div id='target' style='width:100px;height:40px;background:blue'></div>"
        "<iframe id='sub' width='120' height='60' "
        "srcdoc='<script>window.onmessage=e=>{window.parent.postMessage({echo:e.data}, \"*\");};</script><body style=\"margin:0;width:120px;height:60px;background:rgb(0,220,0)\"></body>'></iframe>"
        "<script>"
        "const out = {};"
        "const tgt = document.getElementById('target');"
        "const ro = new ResizeObserver(es => { out.ro = Math.round(es[0].contentRect.width) + 'x' + Math.round(es[0].contentRect.height); });"
        "ro.observe(tgt);"
        "const io = new IntersectionObserver(es => { out.io = es[0].isIntersecting + ':' + (es[0].intersectionRatio > 0); });"
        "io.observe(tgt);"
        "const ac = new AbortController();"
        "ac.abort('stop-now');"
        "fetch('https://app.local/data', { signal: ac.signal }).catch(e => { out.aborted = (ac.signal.aborted && ac.signal.reason === 'stop-now' && !!e); });"
        "const hdr = new Headers({'Content-Type': 'application/json'});"
        "const fd = new FormData();"
        "fd.append('k', 'v1');"
        "out.fd = hdr.get('content-type') + ':' + fd.get('k');"
        "const mc = new MessageChannel();"
        "mc.port2.onmessage = e => { out.mc = e.data.msg; };"
        "mc.port1.postMessage({ msg: 'chan-ok' });"
        "let popped = null;"
        "window.addEventListener('popstate', e => { popped = e.state ? e.state.step : -1; out.pop = popped; });"
        "history.pushState({ step: 1 }, '', '/p1');"
        "history.pushState({ step: 2 }, '', '/p2');"
        "out.hist = history.length + ':' + location.pathname + ':' + history.state.step;"
        "history.back();"
        "out.backLoc = location.pathname;"
        "window.addEventListener('message', e => { if (e.data && e.data.echo) out.frame = e.data.echo; });"
        "document.getElementById('sub').contentWindow.postMessage('hi-sub', '*');"
        "const w = new Worker('self.onmessage = e => { self.postMessage(e.data * 2); };');"
        "w.onmessage = e => { out.worker = e.data; console.log(JSON.stringify(out)); w.terminate(); };"
        "w.postMessage(21);"
        "fetch(new Request('https://app.local/data')).then(r => r.body.getReader().read()).then(c => { out.stream = (!c.done && c.value.length > 0); });"
        "</script></body>";

    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://app.local/") == GRAVITY_OK);
    constexpr int kWorkerPollMaxIters = 200;
    constexpr int kWorkerPollSleepMs = 5;
    for (int i = 0; i < kWorkerPollMaxIters; ++i) {
        GRAVITY_TEST_CHECK(page.tick(kFrameStepMs) == GRAVITY_OK);
        if (qjs.console_log().find("\"worker\":42") != std::string::npos) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(kWorkerPollSleepMs));
    }
    if (!qjs.last_error().empty()) {
        const std::string_view err = qjs.last_error();
        std::printf("Phase 24 JS err: %.*s\n", static_cast<int>(err.size()), err.data());
    }
    GRAVITY_TEST_CHECK(qjs.last_error().empty());

    const std::string clog(qjs.console_log());
    if (clog.find("\"worker\":42") == std::string::npos) {
        std::printf("Phase 24 log: [%s]\n", clog.c_str());
    }
    GRAVITY_TEST_CHECK(clog.find("\"ro\":\"100x40\"") != std::string::npos);
    GRAVITY_TEST_CHECK(clog.find("\"io\":\"true:true\"") != std::string::npos);
    GRAVITY_TEST_CHECK(clog.find("\"aborted\":true") != std::string::npos);
    GRAVITY_TEST_CHECK(clog.find("\"fd\":\"application/json:v1\"") != std::string::npos);
    GRAVITY_TEST_CHECK(clog.find("\"mc\":\"chan-ok\"") != std::string::npos);
    GRAVITY_TEST_CHECK(clog.find("\"hist\":\"3:/p2:2\"") != std::string::npos);
    GRAVITY_TEST_CHECK(clog.find("\"backLoc\":\"/p1\"") != std::string::npos);
    GRAVITY_TEST_CHECK(clog.find("\"pop\":1") != std::string::npos);
    GRAVITY_TEST_CHECK(clog.find("\"frame\":\"hi-sub\"") != std::string::npos);
    GRAVITY_TEST_CHECK(clog.find("\"worker\":42") != std::string::npos);
    GRAVITY_TEST_CHECK(clog.find("\"stream\":true") != std::string::npos);

    /* Verify multi-doc <iframe> green framebuffer composited into parent page */
    GRAVITY_TEST_CHECK(gravity_page_subframe_count(page.handle()) == 1U);
    GravityNodeId sub_nid = GRAVITY_NODE_INVALID;
    GravityPage* sub_pg = gravity_page_subframe_at(page.handle(), 0U, &sub_nid);
    GRAVITY_TEST_CHECK(sub_pg != nullptr && sub_nid != GRAVITY_NODE_INVALID);
    size_t fb_bytes = 0U;
    const uint8_t* px = gravity_framebuffer_pixels(page.framebuffer(), &fb_bytes);
    GRAVITY_TEST_CHECK(px != nullptr);
    const size_t sub_px = (60U * kViewportW + 20U) * kRgbaBytesPerPixel;
    GRAVITY_TEST_CHECK(px[sub_px + 0U] < kChannelThresholdLow &&
                       px[sub_px + 1U] > kChannelThresholdHigh &&
                       px[sub_px + 2U] < kChannelThresholdLow);

    page = gravity::Page();
    gravity_ref_worker_port_destroy(wport_state);
    gravity_ref_thread_pool_destroy(pool);
    return 0;
}

int test_batch9_deferred_paint_materialization() {
    gravity::QuickJsRuntime qjs;
    GRAVITY_TEST_CHECK(qjs.valid());

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kViewportW;
    cfg.viewport_height = kViewportH;
    cfg.script_port = qjs.port();
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    /* Verify offsetWidth (layout-only flush clearing display_list) followed by direct render succeeds cleanly */
    constexpr std::string_view kHtml =
        "<!doctype html><body style='margin:0'>"
        "<div id='box' style='width:90px;height:30px;background:rgb(10,20,30)'></div>"
        "<script>"
        "const b = document.getElementById('box');"
        "b.style.width = '120px';"
        "const w = b.offsetWidth;"
        "console.log('W=' + w);"
        "</script></body>";

    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://app.local/render") == GRAVITY_OK);
    GRAVITY_TEST_CHECK(qjs.console_log().find("W=120") != std::string::npos);

    /* Mutate via script/dom dirty and flush display_list lazily via render */
    const GravityNodeId box_n = gravity::CssSelector::parse("#box").query_first(page.document());
    GRAVITY_TEST_CHECK(box_n != GRAVITY_NODE_INVALID);
    gravity_dom_mark_dirty(page.document_mut(), box_n, GRAVITY_DIRTY_STYLE | GRAVITY_DIRTY_LAYOUT);
    GRAVITY_TEST_CHECK(page.invalidate_and_relayout() == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_page_render(page.handle()) == GRAVITY_OK);
    return 0;
}

int test_batch11_scroll_client_metrics_and_style_proxy() {
    gravity::QuickJsRuntime qjs;
    GRAVITY_TEST_CHECK(qjs.valid());

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kViewportW;
    cfg.viewport_height = kViewportH;
    cfg.script_port = qjs.port();
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    constexpr std::string_view kHtml =
        "<!doctype html><body style='margin:0'>"
        "<div id='sc' style='width:100px;height:80px;border:3px solid black;overflow:scroll'>"
        "  <div style='width:250px;height:40px'>wide</div>"
        "</div>"
        "<script>"
        "const el = document.getElementById('sc');"
        "const m = [el.clientLeft, el.clientTop, el.clientWidth, el.clientHeight, el.scrollWidth, el.scrollHeight, ('grid-template-columns' in el.style)];"
        "console.log('METRICS=' + JSON.stringify(m));"
        "</script></body>";

    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://app.local/metrics") == GRAVITY_OK);
    GRAVITY_TEST_CHECK(qjs.console_log().find("METRICS=[3,3,100,80,250,80,true]") != std::string::npos);
    return 0;
}

int test_batch12_movebefore_state_scroll_snap_and_xpath() {
    gravity::QuickJsRuntime qjs;
    GRAVITY_TEST_CHECK(qjs.valid());

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kViewportW;
    cfg.viewport_height = kViewportH;
    cfg.script_port = qjs.port();
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    constexpr std::string_view kHtml =
        "<!doctype html><html><head><style>"
        "#sc { scroll-snap-type: x mandatory; overflow-x: auto; position: relative; width: 400px; height: 100px; }"
        ".it { scroll-snap-align: start; position: absolute; top: 0; width: 300px; height: 50px; }"
        "#b2 { left: 700.5px; width: 500px; }"
        "</style></head><body>"
        "<div id='sc'><div class='it' style='left:0'>1</div><div id='b2' class='it'>2</div></div>"
        "<div id='a'></div><div id='b'></div>"
        "<dialog id='dlg'><input id='inp'></dialog>"
        "<script>"
        "const dlg = document.getElementById('dlg');"
        "const inp = document.getElementById('inp');"
        "dlg.showModal(); inp.focus();"
        "document.getElementById('b').moveBefore(dlg, null);"
        "const modalKept = dlg.open && dlg.matches(':modal') && document.activeElement === inp;"
        "const reg = new CustomElementRegistry();"
        "class ScopedEl extends HTMLElement {}"
        "reg.define('b12-el', ScopedEl);"
        "const ce = document.createElement('b12-el');"
        "const ceScoped = document.createElement('b12-el', { customElementRegistry: reg });"
        "const sr = document.getElementById('a').attachShadow({ mode: 'open', customElementRegistry: reg });"
        "document.getElementById('b').appendChild(ce);"
        "sr.moveBefore(ce, null);"
        "const ceOk = (ce.customElementRegistry === window.customElements) && !ce.matches(':defined') && (ceScoped.customElementRegistry === reg);"
        "const sc = document.getElementById('sc');"
        "sc.scrollTo({ left: 850.5 });"
        "const snapOk = Math.abs(sc.scrollLeft - 700.5) < 1.0;"
        "const dEl = document.createElement('div');"
        "dEl.setAttribute('data-k', 'v');"
        "const dChild = dEl.appendChild(document.createElement('span'));"
        "const xp = document.evaluate('(. | @* | ./*)', dEl, null, XPathResult.ORDERED_NODE_SNAPSHOT_TYPE, null);"
        "const xpOk = xp.snapshotLength === 3 && xp.snapshotItem(0) === dEl && xp.snapshotItem(1).nodeType === 2 && xp.snapshotItem(2) === dChild;"
        "console.log('B12=' + [modalKept, ceOk, snapOk, xpOk].join(','));"
        "</script></body></html>";

    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://app.local/b12") == GRAVITY_OK);
    GRAVITY_TEST_CHECK(qjs.console_log().find("B12=true,true,true,true") != std::string::npos);
    return 0;
}

int test_faz_a_defer_script_timer_and_domcontentloaded_order() {
    GravityManualClockState clock{};
    GRAVITY_TEST_CHECK(gravity_ref_manual_clock_init(&clock, kInitialClockMs, kInitialEpochSec) == GRAVITY_OK);

    auto tr = gravity::MemoryTransport::create();
    GRAVITY_TEST_CHECK(tr.valid());
    const std::array<GravityHttpHeaderView, 1> js_hdr = {{
        {{"Content-Type", 12U}, {"application/javascript", 22U}},
    }};
    static constexpr std::string_view kDeferExtJs =
        "order.push('defer-ext');\n"
        "setTimeout(() => {\n"
        "  order.push(dcl ? 't1-after-dcl' : 't1-before-dcl');\n"
        "  setTimeout(() => { order.push(dcl ? 't2-after-dcl' : 't2-before-dcl'); console.log('FAZA=' + order.join(',')); }, 0);\n"
        "}, 0);\n";
    GRAVITY_TEST_CHECK(tr.add_route("https://html.local/defer_order.js", kHttpOk, js_hdr,
                                    {reinterpret_cast<const uint8_t*>(kDeferExtJs.data()),
                                     kDeferExtJs.size()}) == GRAVITY_OK);

    gravity::QuickJsRuntime qjs;
    GRAVITY_TEST_CHECK(qjs.valid());

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kViewportW;
    cfg.viewport_height = kViewportH;
    cfg.clock_port = clock.port;
    cfg.transport = tr.port();
    cfg.script_port = qjs.port();
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    static constexpr std::string_view kHtml =
        "<!doctype html><html><head><script>"
        "globalThis.dcl = false;"
        "globalThis.order = [];"
        "document.addEventListener('DOMContentLoaded', () => { dcl = true; order.push('dcl'); });"
        "window.addEventListener('load', () => { order.push('load'); });"
        "</script></head><body>"
        "<script defer src=\"data:text/javascript,order.push('defer-data')\"></script>"
        "<script defer src='/defer_order.js'></script>"
        "<script>order.push('sync');</script>"
        "</body></html>";

    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://html.local/index.html") == GRAVITY_OK);
    clock.monotonic_ms += kFrameStepMs;
    GRAVITY_TEST_CHECK(page.tick(kFrameStepMs) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(qjs.last_error().empty());

    constexpr std::string_view kExpectedPrefix =
        "sync,defer-data,defer-ext,t1-before-dcl,dcl,load,t2-after-dcl";
    GRAVITY_TEST_CHECK(qjs.console_log().find(std::string("FAZA=") + std::string(kExpectedPrefix)) !=
                       std::string::npos);
    return 0;
}

int test_fazb_body_onload_attribute_runs_once_and_flex_image_cross_min_transfer() {
    gravity::QuickJsRuntime qjs;
    GRAVITY_TEST_CHECK(qjs.valid());

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kViewportW;
    cfg.viewport_height = kViewportH;
    cfg.script_port = qjs.port();
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    /* HTML §8.1.8.1: a body `onload` content attribute is a window event handler and must run
     * exactly once. CSS Flexbox §9.2 + CSS Sizing 4 §5.1: a `min-height` on an aspect-ratio flex
     * item with an automatic cross size transfers through the ratio to the main size. */
    static constexpr std::string_view kHtml =
        "<!doctype html><html><head><style>"
        ".f{display:flex;width:40px;height:40px;align-items:flex-start}"
        ".f>*{min-width:0;min-height:0}"
        "</style></head>"
        "<body onload=\"window.__onloadRuns=(window.__onloadRuns||0)+1\">"
        "<div class='f'><img id='i' width='16' height='16' style='width:auto;height:auto;min-height:34px'></div>"
        "<div class='f'><img id='i2' width='16' height='16' style='width:10px;min-height:30px'></div>"
        "<style>@scope (.sq) { & { z-index: 4; } }</style><div class='sq' id='sq'></div>"
        "<div id='si'><style>@scope { :scope { z-index: 7; } }</style></div>"
        "<script>"
        "window.addEventListener('load',()=>{setTimeout(()=>{"
        "const s=document.createElement('span'); s.id='fazbNamed'; document.body.appendChild(s);"
        "console.log('FAZB2=' + document.getElementById('i2').offsetWidth + 'x' + document.getElementById('i2').offsetHeight);"
        "console.log('BIND=' + (typeof fazbNamed));"
        "console.log('SCOPE=' + getComputedStyle(document.getElementById('sq')).zIndex + ',' + getComputedStyle(document.getElementById('si')).zIndex);"
        "const i=document.getElementById('i');"
        "console.log('FAZB=' + window.__onloadRuns + ',' + i.offsetWidth + 'x' + i.offsetHeight);"
        "},0);});"
        "</script></body></html>";
    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://faz-b.local/") == GRAVITY_OK);
    for (int i = 0; i < 4; ++i) GRAVITY_TEST_CHECK(page.tick(kFrameStepMs) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(qjs.last_error().empty());
    GRAVITY_TEST_CHECK(qjs.console_log().find("FAZB=1,34x34") != std::string::npos);
    /* HTML §7.3.3 named access on Window: a dynamically inserted element with an id is
     * immediately reachable as a global. */
    GRAVITY_TEST_CHECK(qjs.console_log().find("FAZB2=10x30") != std::string::npos);
    GRAVITY_TEST_CHECK(qjs.console_log().find("BIND=object") != std::string::npos);
    /* CSS Cascade 6 §2.5: `&` at the top level of @scope is :where(:scope); a prelude-less @scope
     * is rooted at the parent element of its owner <style>. */
    GRAVITY_TEST_CHECK(qjs.console_log().find("SCOPE=4,7") != std::string::npos);
    return 0;
}

int test_iframe_custom_element_pending_text_and_shadow_focus_related() {
    gravity::QuickJsRuntime qjs;
    GRAVITY_TEST_CHECK(qjs.valid());

    constexpr uint32_t kVpWidthPx = 640U;
    constexpr uint32_t kVpHeightPx = 480U;
    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kVpWidthPx;
    cfg.viewport_height = kVpHeightPx;
    cfg.script_port = qjs.port();
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    constexpr std::string_view kHtml =
        "<!DOCTYPE html><body>"
        "<div id='host'></div><input id='lightInput'>"
        "<script>"
        "const iframe = document.createElement('iframe');"
        "document.body.appendChild(iframe);"
        "const doc = iframe.contentDocument; const win = iframe.contentWindow;"
        "doc.open(); doc.write('<!DOCTYPE html><body>');"
        "let observed = 'INIT';"
        "win.customElements.define('x-sync-inspect', class extends win.HTMLElement {"
        "  constructor() { super(); const c = doc.getElementById('target'); observed = c ? (c.firstChild ? c.firstChild.data : 'NO_FC') : 'NO_C'; }"
        "});"
        "doc.write('<div id=\"target\">before<x-sync-inspect></x-sync-inspect>after</div>');"
        "doc.close();"
        "const fc = doc.getElementById('target') && doc.getElementById('target').firstChild;"
        "console.log('OBS=' + String(observed) + '|FC_AFTER=' + (fc ? fc.data + ':' + fc.nodeType : 'NONE'));"
        "const root = host.attachShadow({ mode: 'closed' });"
        "root.innerHTML = '<input id=\"shadowInput\">';"
        "let winRel = null; let tgtRel = null;"
        "root.getElementById('shadowInput').focus();"
        "window.addEventListener('focus', e => { if (winRel === null) winRel = (e.relatedTarget === host); }, true);"
        "lightInput.addEventListener('focus', e => { tgtRel = (e.relatedTarget === host); }, true);"
        "lightInput.focus();"
        "console.log('REL=' + winRel + ',' + tgtRel);"
        "</script></body></html>";
    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://focus-ce.local/") == GRAVITY_OK);
    if (qjs.console_log().find("OBS=before|") == std::string::npos) {
        std::printf("[diag] console=%.*s err=%.*s\n",
                    static_cast<int>(qjs.console_log().size()), qjs.console_log().data(),
                    static_cast<int>(qjs.last_error().size()), qjs.last_error().data());
    }
    GRAVITY_TEST_CHECK(qjs.last_error().empty());
    GRAVITY_TEST_CHECK(qjs.console_log().find("OBS=before|") != std::string::npos);
    GRAVITY_TEST_CHECK(qjs.console_log().find("REL=true,true") != std::string::npos);
    return 0;
}
int test_quickjs_single_fire_onclick_text_hit_onsubmit_and_damage() {
    auto tr = gravity::MemoryTransport::create();
    GRAVITY_TEST_CHECK(tr.valid());
    static constexpr std::string_view kNextHtml =
        "<!DOCTYPE html><html><body><p id='navigated'>submitted-next</p></body></html>";
    const std::array<GravityHttpHeaderView, 1> html_hdr = {{
        {{"Content-Type", 12U}, {"text/html; charset=utf-8", 24U}},
    }};
    GRAVITY_TEST_CHECK(tr.add_route("https://p19-qjs.local/submitted.html", kHttpOk, html_hdr,
                                    {reinterpret_cast<const uint8_t*>(kNextHtml.data()),
                                     kNextHtml.size()}) == GRAVITY_OK);

    auto get_attr_str = [](const GravityDocument* doc, GravityNodeId nid,
                           std::string_view attr_name) -> std::string {
        const GravityAtom a = gravity_atom_lookup(
            gravity_document_atoms_const(doc), attr_name.data(), attr_name.size());
        GravityStrSpan sp{};
        if (a != GRAVITY_ATOM_INVALID && gravity_dom_element_get_attr(doc, nid, a, &sp) &&
            sp.data != nullptr) {
            return std::string(sp.data, sp.length);
        }
        return {};
    };

    /* 1. Single-fire onclick (element clear area + text area + inner child span), addEventListener,
          onsubmit="return false", addEventListener('submit', preventDefault), and damage invariants. */
    {
        gravity::QuickJsRuntime qjs;
        GRAVITY_TEST_CHECK(qjs.valid());

        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = kViewportW;
        cfg.viewport_height = kViewportH;
        cfg.transport = tr.port();
        cfg.script_port = qjs.port();
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());

        static constexpr std::string_view kHtml =
            "<!DOCTYPE html><html><body style='margin:0;background:#ffffff'>"
            "<button id='btn' type='button' "
            "style='display:block;width:140px;height:32px;padding:0;border:0;background:#224466;color:#ffffff' "
            "onclick=\"window.__clicks=(window.__clicks||0)+1;"
            "document.getElementById('cnt').textContent=String(window.__clicks);"
            "document.getElementById('stats').setAttribute('data-clicks',String(window.__clicks));\">"
            "Click</button>"
            "<button id='nested' type='button' "
            "style='display:block;width:140px;height:32px;padding:0;border:0;background:#335544' "
            "onclick=\"window.__nested=(window.__nested||0)+1;"
            "document.getElementById('stats').setAttribute('data-nested',String(window.__nested));\">"
            "<span id='inner' style='display:inline-block;width:80px;height:24px'>Inner</span>"
            "</button>"
            "<div id='cnt' style='width:80px;height:20px'>0</div>"
            "<div id='stats' style='width:10px;height:10px'></div>"
            "<form id='fRetFalse' action='/submitted.html' "
            "onsubmit=\"window.__rf=(window.__rf||0)+1;"
            "document.getElementById('stats').setAttribute('data-rf',String(window.__rf));return false;\">"
            "<button id='bRetFalse' type='submit' style='display:block;width:100px;height:24px'>RF</button>"
            "</form>"
            "<form id='fPrevDef' action='/submitted.html'>"
            "<button id='bPrevDef' type='submit' style='display:block;width:100px;height:24px'>PD</button>"
            "</form>"
            "<form id='fAllow' action='/submitted.html'>"
            "<button id='bAllow' type='submit' style='display:block;width:100px;height:24px'>OK</button>"
            "</form>"
            "<script>"
            "document.getElementById('btn').addEventListener('click', function(){"
            "  window.__lis=(window.__lis||0)+1;"
            "  document.getElementById('stats').setAttribute('data-lis',String(window.__lis));"
            "});"
            "document.getElementById('fPrevDef').addEventListener('submit', function(e){"
            "  window.__pd=(window.__pd||0)+1;"
            "  document.getElementById('stats').setAttribute('data-pd',String(window.__pd));"
            "  e.preventDefault();"
            "});"
            "</script></body></html>";

        GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://p19-qjs.local/app.html") == GRAVITY_OK);
        GRAVITY_TEST_CHECK(qjs.last_error().empty());

        const GravityNodeId btn = page.query_selector("#btn");
        const GravityNodeId inner = page.query_selector("#inner");
        const GravityNodeId stats = page.query_selector("#stats");
        const GravityNodeId b_rf = page.query_selector("#bRetFalse");
        const GravityNodeId b_pd = page.query_selector("#bPrevDef");
        const GravityNodeId b_ok = page.query_selector("#bAllow");
        GRAVITY_TEST_CHECK(btn != GRAVITY_NODE_INVALID && inner != GRAVITY_NODE_INVALID &&
                           stats != GRAVITY_NODE_INVALID && b_rf != GRAVITY_NODE_INVALID &&
                           b_pd != GRAVITY_NODE_INVALID && b_ok != GRAVITY_NODE_INVALID);

        GravityLayoutBoxView btn_bv{}, inner_bv{}, rf_bv{}, pd_bv{}, ok_bv{};
        GRAVITY_TEST_CHECK(gravity_layout_get_box(
            page.layout(), gravity_layout_box_for_node(page.layout(), btn), &btn_bv));
        GRAVITY_TEST_CHECK(gravity_layout_get_box(
            page.layout(), gravity_layout_box_for_node(page.layout(), inner), &inner_bv));
        GRAVITY_TEST_CHECK(gravity_layout_get_box(
            page.layout(), gravity_layout_box_for_node(page.layout(), b_rf), &rf_bv));
        GRAVITY_TEST_CHECK(gravity_layout_get_box(
            page.layout(), gravity_layout_box_for_node(page.layout(), b_pd), &pd_bv));
        GRAVITY_TEST_CHECK(gravity_layout_get_box(
            page.layout(), gravity_layout_box_for_node(page.layout(), b_ok), &ok_bv));

        constexpr float kClearRightOffsetPx = 110.0F;
        constexpr float kTextHitOffsetX = 12.0F;
        constexpr float kMidOffsetY = 12.0F;
        constexpr float kBtnOffsetX = 16.0F;
        constexpr float kBtnOffsetY = 10.0F;

        /* Click #btn clear element region: onclick + addEventListener each fire exactly once. */
        GravityPointerEvent pev{};
        pev.kind = GRAVITY_POINTER_CLICK;
        pev.x_px = btn_bv.border_box.x + kClearRightOffsetPx;
        pev.y_px = btn_bv.border_box.y + kMidOffsetY;
        GRAVITY_TEST_CHECK(page.dispatch_pointer_event(pev) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(qjs.last_error().empty());
        GRAVITY_TEST_CHECK(get_attr_str(page.document(), stats, "data-clicks") == "1");
        GRAVITY_TEST_CHECK(get_attr_str(page.document(), stats, "data-lis") == "1");

        /* Text mutation in #cnt produced valid, non-empty, clamped incremental damage. */
        const GravityDamageRegion dmg_click1 = page.last_damage();
        GRAVITY_TEST_CHECK(!dmg_click1.is_empty && dmg_click1.dirty_tile_count > 0U);
        GRAVITY_TEST_CHECK(dmg_click1.bounds.width < static_cast<float>(kViewportW) ||
                           dmg_click1.bounds.height < static_cast<float>(kViewportH));

        /* Click #btn directly over its text region ("Click"): still increments strictly by +1. */
        pev.x_px = btn_bv.border_box.x + kTextHitOffsetX;
        pev.y_px = btn_bv.border_box.y + kMidOffsetY;
        GRAVITY_TEST_CHECK(page.dispatch_pointer_event(pev) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(get_attr_str(page.document(), stats, "data-clicks") == "2");
        GRAVITY_TEST_CHECK(get_attr_str(page.document(), stats, "data-lis") == "2");

        /* Click inner child <span> inside #nested: bubbles to #nested onclick exactly once. */
        pev.x_px = inner_bv.border_box.x + kTextHitOffsetX;
        pev.y_px = inner_bv.border_box.y + kBtnOffsetY;
        GRAVITY_TEST_CHECK(page.dispatch_pointer_event(pev) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(get_attr_str(page.document(), stats, "data-nested") == "1");
        GRAVITY_TEST_CHECK(page.dispatch_pointer_event(pev) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(get_attr_str(page.document(), stats, "data-nested") == "2");

        /* Second click on #nested changed only data-nested (no visual change) -> empty damage. */
        const GravityDamageRegion dmg_nested_noop = page.last_damage();
        GRAVITY_TEST_CHECK(dmg_nested_noop.is_empty && dmg_nested_noop.dirty_tile_count == 0U);

        /* Click submit inside #fRetFalse (onsubmit="... return false"): runs once, blocks navigation. */
        pev.x_px = rf_bv.border_box.x + kBtnOffsetX;
        pev.y_px = rf_bv.border_box.y + kBtnOffsetY;
        GRAVITY_TEST_CHECK(page.dispatch_pointer_event(pev) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(qjs.last_error().empty());
        GRAVITY_TEST_CHECK(get_attr_str(page.document(), stats, "data-rf") == "1");
        GRAVITY_TEST_CHECK(page.query_selector("#navigated") == GRAVITY_NODE_INVALID);

        /* Click submit inside #fPrevDef (addEventListener submit + preventDefault): blocks navigation. */
        pev.x_px = pd_bv.border_box.x + kBtnOffsetX;
        pev.y_px = pd_bv.border_box.y + kBtnOffsetY;
        GRAVITY_TEST_CHECK(page.dispatch_pointer_event(pev) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(qjs.last_error().empty());
        GRAVITY_TEST_CHECK(get_attr_str(page.document(), stats, "data-pd") == "1");
        GRAVITY_TEST_CHECK(page.query_selector("#navigated") == GRAVITY_NODE_INVALID);

        /* Click submit inside #fAllow (no cancellation): navigates to /submitted.html. */
        pev.x_px = ok_bv.border_box.x + kBtnOffsetX;
        pev.y_px = ok_bv.border_box.y + kBtnOffsetY;
        GRAVITY_TEST_CHECK(page.dispatch_pointer_event(pev) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(page.query_selector("#navigated") != GRAVITY_NODE_INVALID);
    }

    /* 2. Scriptless-body HTML (no <script> tag, only inline onclick & onsubmit) + SVG <use> single-fire. */
    {
        gravity::QuickJsRuntime qjs;
        GRAVITY_TEST_CHECK(qjs.valid());

        GravityPageConfig cfg = gravity_page_default_config();
        cfg.viewport_width = kViewportW;
        cfg.viewport_height = kViewportH;
        cfg.transport = tr.port();
        cfg.script_port = qjs.port();
        auto page = gravity::Page::create(&cfg);
        GRAVITY_TEST_CHECK(page.valid());

        static constexpr std::string_view kInlineOnlyHtml =
            "<!DOCTYPE html><html><body style='margin:0'>"
            "<div id='out'></div>"
            "<button id='onlyBtn' type='button' style='display:block;width:100px;height:28px' "
            "onclick=\"window.__o=(window.__o||0)+1;document.getElementById('out').setAttribute('data-o',String(window.__o));\">"
            "Solo</button>"
            "<form id='onlyForm' action='/submitted.html' "
            "onsubmit=\"window.__s=(window.__s||0)+1;document.getElementById('out').setAttribute('data-s',String(window.__s));return false;\">"
            "<button id='onlySub' type='submit' style='display:block;width:100px;height:28px'>Sub</button>"
            "</form>"
            "<svg width='80' height='40' style='display:block'>"
            "<defs><rect id='r' width='80' height='40' "
            "onmouseover=\"window.__mo=(window.__mo||0)+1;document.getElementById('out').setAttribute('data-mo',String(window.__mo));\" "
            "onclick=\"window.__uc=(window.__uc||0)+1;document.getElementById('out').setAttribute('data-uc',String(window.__uc));\"/></defs>"
            "<use href='#r'/>"
            "</svg>"
            "</body></html>";

        GRAVITY_TEST_CHECK(page.load_html(kInlineOnlyHtml, "https://p19-qjs.local/inline.html") == GRAVITY_OK);
        GRAVITY_TEST_CHECK(qjs.last_error().empty());

        const GravityNodeId out = page.query_selector("#out");
        const GravityNodeId solo = page.query_selector("#onlyBtn");
        const GravityNodeId sub = page.query_selector("#onlySub");
        const GravityNodeId svg = page.query_selector("svg");
        GRAVITY_TEST_CHECK(out != GRAVITY_NODE_INVALID && solo != GRAVITY_NODE_INVALID &&
                           sub != GRAVITY_NODE_INVALID && svg != GRAVITY_NODE_INVALID);

        GravityLayoutBoxView solo_bv{}, sub_bv{}, svg_bv{};
        GRAVITY_TEST_CHECK(gravity_layout_get_box(
            page.layout(), gravity_layout_box_for_node(page.layout(), solo), &solo_bv));
        GRAVITY_TEST_CHECK(gravity_layout_get_box(
            page.layout(), gravity_layout_box_for_node(page.layout(), sub), &sub_bv));
        GRAVITY_TEST_CHECK(gravity_layout_get_box(
            page.layout(), gravity_layout_box_for_node(page.layout(), svg), &svg_bv));

        constexpr float kProbeOffsetPx = 12.0F;
        GravityPointerEvent pev{};
        pev.kind = GRAVITY_POINTER_CLICK;
        pev.x_px = solo_bv.border_box.x + kProbeOffsetPx;
        pev.y_px = solo_bv.border_box.y + kProbeOffsetPx;
        GRAVITY_TEST_CHECK(page.dispatch_pointer_event(pev) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(get_attr_str(page.document(), out, "data-o") == "1");

        pev.x_px = sub_bv.border_box.x + kProbeOffsetPx;
        pev.y_px = sub_bv.border_box.y + kProbeOffsetPx;
        GRAVITY_TEST_CHECK(page.dispatch_pointer_event(pev) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(get_attr_str(page.document(), out, "data-s") == "1");
        GRAVITY_TEST_CHECK(page.query_selector("#navigated") == GRAVITY_NODE_INVALID);

        pev.kind = GRAVITY_POINTER_MOVE;
        pev.x_px = svg_bv.content_box.x + kProbeOffsetPx;
        pev.y_px = svg_bv.content_box.y + kProbeOffsetPx;
        GRAVITY_TEST_CHECK(page.dispatch_pointer_event(pev) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(get_attr_str(page.document(), out, "data-mo") == "1");

        pev.kind = GRAVITY_POINTER_CLICK;
        GRAVITY_TEST_CHECK(page.dispatch_pointer_event(pev) == GRAVITY_OK);
        GRAVITY_TEST_CHECK(get_attr_str(page.document(), out, "data-uc") == "1");
        GRAVITY_TEST_CHECK(qjs.last_error().empty());
    }
    return 0;
}
#endif

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_interactive_pointer_key_scroll_and_focus);
    GRAVITY_RUN_TEST(test_forms_validation_and_urlencoded_serialization);
    GRAVITY_RUN_TEST(test_wai_aria_accessibility_tree);
    GRAVITY_RUN_TEST(test_reference_wasm_and_media_port_direct);
    GRAVITY_RUN_TEST(test_interactive_onsubmit_and_damage_invariants_without_quickjs);
#ifdef GRAVITY_HAVE_QUICKJS
    GRAVITY_RUN_TEST(test_event_loop_manual_clock_modules_and_async_apis);
    GRAVITY_RUN_TEST(test_quickjs_webapis_canvas_wasm_ws_and_observers);
    GRAVITY_RUN_TEST(test_phase24_observers_abort_fetch_worker_and_postmessage);
    GRAVITY_RUN_TEST(test_batch9_deferred_paint_materialization);
    GRAVITY_RUN_TEST(test_batch11_scroll_client_metrics_and_style_proxy);
    GRAVITY_RUN_TEST(test_batch12_movebefore_state_scroll_snap_and_xpath);
    GRAVITY_RUN_TEST(test_faz_a_defer_script_timer_and_domcontentloaded_order);
    GRAVITY_RUN_TEST(test_fazb_body_onload_attribute_runs_once_and_flex_image_cross_min_transfer);
    GRAVITY_RUN_TEST(test_iframe_custom_element_pending_text_and_shadow_focus_related);
    GRAVITY_RUN_TEST(test_quickjs_single_fire_onclick_text_hit_onsubmit_and_damage);
#endif
    GRAVITY_TEST_SUMMARY();
}
