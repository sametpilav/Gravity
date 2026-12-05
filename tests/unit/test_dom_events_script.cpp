#include "gravity/gravity.hpp"
#include "test_harness.h"

#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace {

int test_dom_events_capture_target_bubble_and_cancel() {
    auto doc = gravity::Document::create();
    GRAVITY_TEST_CHECK(doc.valid());
    GravityAtomTable* atoms = gravity_document_atoms(doc.handle());

    constexpr std::string_view kDiv = "div";
    constexpr std::string_view kSpan = "span";
    constexpr std::string_view kClick = "click";

    const GravityAtom div_atom = gravity_atom_intern(atoms, kDiv.data(), kDiv.size());
    const GravityAtom span_atom = gravity_atom_intern(atoms, kSpan.data(), kSpan.size());

    const GravityNodeId parent = gravity_dom_create_element(doc.handle(), GRAVITY_NS_HTML, div_atom);
    const GravityNodeId child = gravity_dom_create_element(doc.handle(), GRAVITY_NS_HTML, span_atom);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(doc.handle(), gravity_document_root(doc.handle()), parent) ==
                       GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(doc.handle(), parent, child) == GRAVITY_OK);

    struct LogState {
        std::vector<std::string> trace;
        bool stop_at_target = false;
        bool cancel_on_bubble = false;
    } state{};

    auto on_parent_cap = [](GravityDomEvent* ev, void* ctx) {
        auto* s = static_cast<LogState*>(ctx);
        if (ev->phase == GRAVITY_EVENT_CAPTURING) s->trace.emplace_back("parent:capture");
    };
    auto on_child_target = [](GravityDomEvent* ev, void* ctx) {
        auto* s = static_cast<LogState*>(ctx);
        if (ev->phase == GRAVITY_EVENT_AT_TARGET) {
            s->trace.emplace_back("child:target");
            if (s->stop_at_target) ev->propagation_stopped = true;
        }
    };
    auto on_parent_bubble = [](GravityDomEvent* ev, void* ctx) {
        auto* s = static_cast<LogState*>(ctx);
        if (ev->phase == GRAVITY_EVENT_BUBBLING) {
            s->trace.emplace_back("parent:bubble");
            if (s->cancel_on_bubble && ev->cancelable) ev->default_prevented = true;
        }
    };

    GRAVITY_TEST_CHECK(gravity_dom_add_event_listener(
                           doc.handle(), parent, kClick.data(), kClick.size(), on_parent_cap, &state,
                           true) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_add_event_listener(
                           doc.handle(), child, kClick.data(), kClick.size(), on_child_target, &state,
                           false) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_add_event_listener(
                           doc.handle(), parent, kClick.data(), kClick.size(), on_parent_bubble, &state,
                           false) == GRAVITY_OK);

    GravityDomEvent ev{};
    ev.type = kClick.data();
    ev.type_len = kClick.size();
    ev.bubbles = true;
    ev.cancelable = true;
    state.cancel_on_bubble = true;

    const bool not_canceled = gravity_dom_dispatch_event(doc.handle(), child, &ev);
    GRAVITY_TEST_CHECK(!not_canceled);
    GRAVITY_TEST_CHECK(ev.default_prevented);
    GRAVITY_TEST_CHECK(state.trace.size() == 3U);
    GRAVITY_TEST_CHECK(state.trace[0] == "parent:capture");
    GRAVITY_TEST_CHECK(state.trace[1] == "child:target");
    GRAVITY_TEST_CHECK(state.trace[2] == "parent:bubble");

    state.trace.clear();
    state.stop_at_target = true;
    state.cancel_on_bubble = false;
    GRAVITY_TEST_CHECK(gravity_dom_dispatch_event(doc.handle(), child, &ev));
    GRAVITY_TEST_CHECK(state.trace.size() == 2U);
    GRAVITY_TEST_CHECK(state.trace[0] == "parent:capture");
    GRAVITY_TEST_CHECK(state.trace[1] == "child:target");

    gravity_dom_remove_event_listener(doc.handle(), parent, kClick.data(), kClick.size(),
                                      on_parent_cap, &state, true);
    state.trace.clear();
    state.stop_at_target = false;
    GRAVITY_TEST_CHECK(gravity_dom_dispatch_event(doc.handle(), child, &ev));
    GRAVITY_TEST_CHECK(state.trace.size() == 2U);
    GRAVITY_TEST_CHECK(state.trace[0] == "child:target");
    GRAVITY_TEST_CHECK(state.trace[1] == "parent:bubble");
    return 0;
}

int test_mutation_observer_and_dom_setters() {
    auto doc = gravity::Document::create();
    GRAVITY_TEST_CHECK(doc.valid());
    GravityAtomTable* atoms = gravity_document_atoms(doc.handle());

    constexpr std::string_view kDiv = "div";
    constexpr std::string_view kP = "p";
    constexpr std::string_view kCls = "active";
    constexpr std::string_view kClsSecond = "selected";
    constexpr std::string_view kInitialText = "before";
    constexpr std::string_view kUpdatedText = "after";

    const GravityNodeId container = gravity_dom_create_element(
        doc.handle(), GRAVITY_NS_HTML, gravity_atom_intern(atoms, kDiv.data(), kDiv.size()));
    const GravityNodeId child = gravity_dom_create_element(
        doc.handle(), GRAVITY_NS_HTML, gravity_atom_intern(atoms, kP.data(), kP.size()));
    const GravityNodeId txt =
        gravity_dom_create_text(doc.handle(), kInitialText.data(), kInitialText.size());

    GRAVITY_TEST_CHECK(gravity_dom_append_child(doc.handle(), gravity_document_root(doc.handle()),
                                                container) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(doc.handle(), child, txt) == GRAVITY_OK);

    GravityMutationObserver* obs = gravity_dom_mutation_observer_create(doc.handle());
    GRAVITY_TEST_CHECK(obs != nullptr);
    GravityMutationObserverInit init{};
    init.child_list = true;
    init.attributes = true;
    init.character_data = true;
    init.subtree = true;
    GRAVITY_TEST_CHECK(gravity_dom_mutation_observer_observe(obs, container, init) == GRAVITY_OK);

    GRAVITY_TEST_CHECK(gravity_dom_append_child(doc.handle(), container, child) == GRAVITY_OK);

    bool present = false;
    GRAVITY_TEST_CHECK(gravity_dom_class_list_toggle(
                           doc.handle(), child, kCls.data(), kCls.size(), false, false, &present) ==
                       GRAVITY_OK);
    GRAVITY_TEST_CHECK(present);
    GRAVITY_TEST_CHECK(gravity_dom_class_list_toggle(doc.handle(), child, kClsSecond.data(),
                                                     kClsSecond.size(), false, false,
                                                     &present) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(present);
    GRAVITY_TEST_CHECK(gravity_dom_class_list_toggle(
                           doc.handle(), child, kCls.data(), kCls.size(), false, false, &present) ==
                       GRAVITY_OK);
    GRAVITY_TEST_CHECK(!present);

    GravityStrSpan cls_val{};
    GRAVITY_TEST_CHECK(gravity_dom_element_get_attr(doc.handle(), child, GRAVITY_ATOM_ATTR_CLASS,
                                                    &cls_val));
    GRAVITY_TEST_CHECK(std::string_view(cls_val.data, cls_val.length) == kClsSecond);

    GRAVITY_TEST_CHECK(gravity_dom_element_remove_attr(doc.handle(), child,
                                                       GRAVITY_ATOM_ATTR_CLASS) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(!gravity_dom_element_get_attr(doc.handle(), child, GRAVITY_ATOM_ATTR_CLASS,
                                                     &cls_val));

    GRAVITY_TEST_CHECK(gravity_dom_set_text(doc.handle(), txt, kUpdatedText.data(),
                                            kUpdatedText.size()) == GRAVITY_OK);
    const GravityStrSpan new_txt = gravity_dom_node_text(doc.handle(), txt);
    GRAVITY_TEST_CHECK(std::string_view(new_txt.data, new_txt.length) == kUpdatedText);

    GravityMutationRecord* recs = nullptr;
    size_t count = 0U;
    GRAVITY_TEST_CHECK(gravity_dom_mutation_observer_take_records(obs, &recs, &count) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(count >= 4U);

    bool saw_child_list = false;
    bool saw_attr = false;
    bool saw_char = false;
    for (size_t i = 0U; i < count; ++i) {
        if (recs[i].kind == GRAVITY_MUTATION_CHILD_LIST && recs[i].target == container) {
            saw_child_list = true;
        } else if (recs[i].kind == GRAVITY_MUTATION_ATTRIBUTES && recs[i].target == child) {
            saw_attr = true;
        } else if (recs[i].kind == GRAVITY_MUTATION_CHARACTER_DATA && recs[i].target == txt) {
            saw_char = true;
        }
    }
    GRAVITY_TEST_CHECK(saw_child_list && saw_attr && saw_char);
    gravity_dom_mutation_records_free(obs, recs);

    GRAVITY_TEST_CHECK(gravity_dom_mutation_observer_take_records(obs, &recs, &count) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(count == 0U);
    gravity_dom_mutation_observer_destroy(obs);
    return 0;
}

int test_dirty_flag_incremental_relayout() {
    constexpr uint32_t kViewW = 160U;
    constexpr uint32_t kViewH = 80U;
    constexpr size_t kProbeX = 80U;
    constexpr size_t kProbeY = 20U;
    constexpr size_t kRgbaBytes = 4U;

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.viewport_width = kViewW;
    cfg.viewport_height = kViewH;
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());

    constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><body style='margin:0'>"
        "<div id='card' style='width:40px;height:40px;background:#ff0000'></div>"
        "</body></html>";
    GRAVITY_TEST_CHECK(page.load_html(kHtml) == GRAVITY_OK);

    const GravityNodeId root = gravity_document_root(page.document());
    GRAVITY_TEST_CHECK(gravity_dom_node_dirty_flags(page.document(), root) == GRAVITY_DIRTY_NONE);

    /* Calling invalidate_and_relayout on clean DOM reports empty damage */
    GRAVITY_TEST_CHECK(page.invalidate_and_relayout() == GRAVITY_OK);
    GRAVITY_TEST_CHECK(page.last_damage().is_empty);

    const size_t probe_off = (kProbeY * kViewW + kProbeX) * kRgbaBytes;
    size_t fb_bytes = 0U;
    const uint8_t* px = gravity_framebuffer_pixels(page.framebuffer(), &fb_bytes);
    GRAVITY_TEST_CHECK(px != nullptr && fb_bytes == kViewW * kViewH * kRgbaBytes);
    /* Before mutation (x=80, y=20) is white canvas */
    GRAVITY_TEST_CHECK(px[probe_off + 0U] == 0xFFU && px[probe_off + 1U] == 0xFFU &&
                       px[probe_off + 2U] == 0xFFU);

    constexpr std::string_view kCardSel = "#card";
    constexpr std::string_view kNewStyle = "width:120px;height:40px;background:#0000ff";
    const GravityNodeId card = page.query_selector(kCardSel);
    GRAVITY_TEST_CHECK(card != GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(gravity_dom_element_set_attr(
                           page.document_mut(), card, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID,
                           GRAVITY_ATOM_ATTR_STYLE, kNewStyle.data(), kNewStyle.size()) ==
                       GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_node_dirty_flags(page.document(), root) != GRAVITY_DIRTY_NONE);

    GRAVITY_TEST_CHECK(page.invalidate_and_relayout() == GRAVITY_OK);
    GRAVITY_TEST_CHECK(!page.last_damage().is_empty);
    GRAVITY_TEST_CHECK(gravity_dom_node_dirty_flags(page.document(), root) == GRAVITY_DIRTY_NONE);

    px = gravity_framebuffer_pixels(page.framebuffer(), &fb_bytes);
    GRAVITY_TEST_CHECK(px[probe_off + 0U] == 0x00U && px[probe_off + 1U] == 0x00U &&
                       px[probe_off + 2U] == 0xFFU);
    return 0;
}

int test_reentrant_document_write_and_base_href_preload() {
    constexpr std::string_view kHtml =
        "<!DOCTYPE html><html><head>"
        "<base href='https://cdn.example/sub/'>"
        "<link rel='stylesheet' href='app.css'>"
        "</head><body style='margin:0'>"
        "<div id='before'>A</div>"
        "<script>sync_write</script>"
        "<div id='after'>C</div>"
        "</body></html>";

    struct HintCopy {
        std::string url;
        std::string base_url;
    };
    std::vector<HintCopy> hints;
    GravityPreloadSink sink{};
    sink.user_ctx = &hints;
    sink.emit = [](const GravityPreloadHint* h, void* ctx) {
        auto* vec = static_cast<std::vector<HintCopy>*>(ctx);
        vec->push_back(HintCopy{
            h->url.data != nullptr ? std::string(h->url.data, h->url.length) : std::string{},
            h->base_url.data != nullptr ? std::string(h->base_url.data, h->base_url.length)
                                        : std::string{}});
    };
    GRAVITY_TEST_CHECK(gravity_html_speculative_scan(kHtml.data(), kHtml.size(), &sink) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(hints.size() == 1U);
    GRAVITY_TEST_CHECK(hints[0].url == "app.css");
    GRAVITY_TEST_CHECK(hints[0].base_url == "https://cdn.example/sub/");

    struct ReentrantCheck {
        const GravityScriptHostCallbacks* host = nullptr;
        bool saw_before_mid_parse = false;
        bool saw_after_mid_parse = false;
        std::vector<std::string> events;
    } state{};

    GravityScriptRuntimePort sport{};
    sport.port_ctx = &state;
    sport.create_vm = [](const GravityScriptHostCallbacks* host, void* ctx) -> void* {
        auto* s = static_cast<ReentrantCheck*>(ctx);
        s->host = host;
        return s;
    };
    sport.destroy_vm = [](void*, void*) {};
    sport.eval_script = [](void*, const char* src, size_t len, const char*, void* ctx)
        -> GravityStatus {
        auto* s = static_cast<ReentrantCheck*>(ctx);
        s->events.emplace_back(src, len);
        constexpr std::string_view kBeforeSel = "#before";
        constexpr std::string_view kAfterSel = "#after";
        s->saw_before_mid_parse =
            (s->host->query_selector(kBeforeSel.data(), kBeforeSel.size(), s->host->host_ctx) !=
             GRAVITY_NODE_INVALID);
        s->saw_after_mid_parse =
            (s->host->query_selector(kAfterSel.data(), kAfterSel.size(), s->host->host_ctx) !=
             GRAVITY_NODE_INVALID);

        constexpr std::string_view kWrittenHtml =
            "<div id='written' style='width:50px;height:20px;background:#00ff00'>B</div>";
        return s->host->document_write(
            kWrittenHtml.data(), kWrittenHtml.size(), s->host->host_ctx);
    };
    sport.dispatch_event = [](void*, const char* name, GravityNodeId, void* ctx) -> GravityStatus {
        static_cast<ReentrantCheck*>(ctx)->events.emplace_back(name);
        return GRAVITY_OK;
    };

    GravityPageConfig cfg = gravity_page_default_config();
    cfg.script_port = sport;
    auto page = gravity::Page::create(&cfg);
    GRAVITY_TEST_CHECK(page.valid());
    GRAVITY_TEST_CHECK(page.load_html(kHtml, "https://app.test/") == GRAVITY_OK);

    /* During sync script execution, #before existed while #after was not parsed yet */
    GRAVITY_TEST_CHECK(state.saw_before_mid_parse);
    GRAVITY_TEST_CHECK(!state.saw_after_mid_parse);
    GRAVITY_TEST_CHECK(state.events.size() == 2U);
    GRAVITY_TEST_CHECK(state.events[0] == "sync_write");
    GRAVITY_TEST_CHECK(state.events[1] == "DOMContentLoaded");

    /* Written element #written must appear strictly BEFORE #after in <body> */
    constexpr std::string_view kBodySel = "body";
    const GravityNodeId body = page.query_selector(kBodySel);
    GRAVITY_TEST_CHECK(body != GRAVITY_NODE_INVALID);

    std::vector<std::string> body_ids;
    for (GravityNodeId ch = gravity_dom_node_first_child(page.document(), body);
         ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_next_sibling(page.document(), ch)) {
        GravityStrSpan id_sp{};
        if (gravity_dom_node_kind(page.document(), ch) == GRAVITY_NODE_ELEMENT &&
            gravity_dom_element_get_attr(page.document(), ch, GRAVITY_ATOM_ATTR_ID, &id_sp)) {
            body_ids.emplace_back(id_sp.data, id_sp.length);
        }
    }
    GRAVITY_TEST_CHECK(body_ids.size() == 3U);
    GRAVITY_TEST_CHECK(body_ids[0] == "before");
    GRAVITY_TEST_CHECK(body_ids[1] == "written");
    GRAVITY_TEST_CHECK(body_ids[2] == "after");
    return 0;
}

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_dom_events_capture_target_bubble_and_cancel);
    GRAVITY_RUN_TEST(test_mutation_observer_and_dom_setters);
    GRAVITY_RUN_TEST(test_dirty_flag_incremental_relayout);
    GRAVITY_RUN_TEST(test_reentrant_document_write_and_base_href_preload);
    GRAVITY_TEST_SUMMARY();
}
