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

int test_phase14_dom_l4_fragment_replace_clone_contains_normalize_chardata_inner_html() {
    auto doc = gravity::Document::create();
    GRAVITY_TEST_CHECK(doc.valid());
    GravityDocument* d = doc.handle();
    GravityAtomTable* atoms = doc.atoms();

    const GravityAtom a_div = gravity_atom_intern(atoms, "div", 3U);
    const GravityAtom a_span = gravity_atom_intern(atoms, "span", 4U);
    const GravityAtom a_p = gravity_atom_intern(atoms, "p", 1U);

    const GravityNodeId parent = gravity_dom_create_element(d, GRAVITY_NS_HTML, a_div);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(d, doc.root(), parent) == GRAVITY_OK);

    /* Hierarchy checks: cannot insert Text or 2nd Element into Document */
    const GravityNodeId bad_txt = gravity_dom_create_text(d, "bad", 3U);
    const GravityNodeId bad_el = gravity_dom_create_element(d, GRAVITY_NS_HTML, a_div);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(d, doc.root(), bad_txt) == GRAVITY_ERR_INVALID_ARG);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(d, doc.root(), bad_el) == GRAVITY_ERR_INVALID_STATE);

    /* DocumentFragment atomic transfer & emptying */
    const GravityNodeId frag = gravity_dom_create_fragment(d);
    const GravityNodeId c1 = gravity_dom_create_element(d, GRAVITY_NS_HTML, a_span);
    const GravityNodeId c2 = gravity_dom_create_element(d, GRAVITY_NS_HTML, a_p);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(d, frag, c1) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(d, frag, c2) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(d, parent, frag) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_node_first_child(d, frag) == GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(gravity_dom_node_first_child(d, parent) == c1);
    GRAVITY_TEST_CHECK(gravity_dom_node_next_sibling(d, c1) == c2);
    GRAVITY_TEST_CHECK(gravity_dom_contains(d, doc.root(), c2));
    GRAVITY_TEST_CHECK(!gravity_dom_contains(d, c2, parent));

    /* replaceChild + cloneNode(deep) including <template> */
    const GravityNodeId c3 = gravity_dom_create_element(d, GRAVITY_NS_HTML, GRAVITY_ATOM_B);
    GRAVITY_TEST_CHECK(gravity_dom_replace_child(d, parent, c3, c1) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_node_first_child(d, parent) == c3);
    GRAVITY_TEST_CHECK(gravity_dom_node_parent(d, c1) == GRAVITY_NODE_INVALID);

    const GravityNodeId tpl = gravity_dom_create_element(d, GRAVITY_NS_HTML, GRAVITY_ATOM_TEMPLATE);
    const GravityNodeId tpl_frag = gravity_dom_create_fragment(d);
    GRAVITY_TEST_CHECK(gravity_dom_set_template_content(d, tpl, tpl_frag) == GRAVITY_OK);
    const GravityNodeId inner_span = gravity_dom_create_element(d, GRAVITY_NS_HTML, a_span);
    GRAVITY_TEST_CHECK(gravity_dom_append_text_to_node(d, inner_span, "tpl", 3U) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(d, tpl_frag, inner_span) == GRAVITY_OK);

    GravityNodeId tpl_clone = GRAVITY_NODE_INVALID;
    GRAVITY_TEST_CHECK(gravity_dom_clone_node(d, tpl, true, &tpl_clone) == GRAVITY_OK);
    const GravityNodeId cloned_frag = gravity_dom_template_content(d, tpl_clone);
    GRAVITY_TEST_CHECK(cloned_frag != GRAVITY_NODE_INVALID && cloned_frag != tpl_frag);
    GravityOwnedBuffer tc_buf{};
    GRAVITY_TEST_CHECK(gravity_dom_text_content(
        d, gravity_dom_node_first_child(d, cloned_frag), nullptr, &tc_buf) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string_view(reinterpret_cast<const char*>(tc_buf.data), tc_buf.length) == "tpl");
    gravity_owned_buffer_free(&tc_buf);

    /* normalize + CharacterData on Text and arena-backed Comment */
    const GravityNodeId t1 = gravity_dom_create_text(d, "He", 2U);
    const GravityNodeId t_empty = gravity_dom_create_text(d, "", 0U);
    const GravityNodeId t2 = gravity_dom_create_text(d, "llo", 3U);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(d, c2, t1) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(d, c2, t_empty) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(d, c2, t2) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_normalize(d, c2) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_node_first_child(d, c2) == t1);
    GRAVITY_TEST_CHECK(gravity_dom_node_last_child(d, c2) == t1);
    const GravityStrSpan merged = gravity_dom_node_text(d, t1);
    GRAVITY_TEST_CHECK(std::string_view(merged.data, merged.length) == "Hello");

    GRAVITY_TEST_CHECK(gravity_dom_character_data_insert(d, t1, 5U, "!!", 2U) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_character_data_delete(d, t1, 5U, 1U) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_character_data_replace(d, t1, 0U, 2U, "Ye", 2U) == GRAVITY_OK);
    GravityOwnedBuffer sub{};
    GRAVITY_TEST_CHECK(gravity_dom_character_data_substring(d, t1, 0U, 6U, nullptr, &sub) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string_view(reinterpret_cast<const char*>(sub.data), sub.length) == "Yello!");
    gravity_owned_buffer_free(&sub);

    const GravityNodeId com = gravity_dom_create_comment(d, "old", 3U);
    GRAVITY_TEST_CHECK(gravity_dom_character_data_replace(d, com, 0U, 3U, "updated-comment", 15U) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string_view(gravity_dom_node_text(d, com).data,
                                        gravity_dom_node_text(d, com).length) == "updated-comment");

    /* innerHTML / outerHTML */
    GRAVITY_TEST_CHECK(gravity_html_set_inner_html(d, c3, "<em>Hi</em>", 11U, nullptr) == GRAVITY_OK);
    GravityOwnedBuffer ih{};
    GRAVITY_TEST_CHECK(gravity_html_get_inner_html(d, c3, nullptr, &ih) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string_view(reinterpret_cast<const char*>(ih.data), ih.length) == "<em>Hi</em>");
    gravity_owned_buffer_free(&ih);
    GRAVITY_TEST_CHECK(gravity_html_get_outer_html(d, c3, nullptr, &ih) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(std::string_view(reinterpret_cast<const char*>(ih.data), ih.length) == "<b><em>Hi</em></b>");
    gravity_owned_buffer_free(&ih);
    return 0;
}

int test_phase14_shadow_slots_event_retargeting_composed_and_abort() {
    auto doc = gravity::Document::create();
    GravityDocument* d = doc.handle();
    GravityAtomTable* atoms = doc.atoms();

    const GravityAtom a_div = gravity_atom_intern(atoms, "div", 3U);
    const GravityAtom a_span = gravity_atom_intern(atoms, "span", 4U);
    const GravityNodeId outer = gravity_dom_create_element(d, GRAVITY_NS_HTML, a_div);
    const GravityNodeId host = gravity_dom_create_element(d, GRAVITY_NS_HTML, a_div);
    const GravityNodeId slotted_el = gravity_dom_create_element(d, GRAVITY_NS_HTML, a_span);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(d, doc.root(), outer) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(d, outer, host) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_element_set_attr(
        d, slotted_el, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID, GRAVITY_ATOM_ATTR_SLOT, "hdr", 3U) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(d, host, slotted_el) == GRAVITY_OK);

    /* Open ShadowRoot with named <slot name="hdr"> + internal <button> */
    const GravityNodeId sr = gravity_dom_attach_shadow(d, host, GRAVITY_SHADOW_MODE_OPEN);
    GRAVITY_TEST_CHECK(sr != GRAVITY_NODE_INVALID);
    const GravityNodeId slot_hdr = gravity_dom_create_element(d, GRAVITY_NS_HTML, GRAVITY_ATOM_SLOT);
    GRAVITY_TEST_CHECK(gravity_dom_element_set_attr(
        d, slot_hdr, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID, GRAVITY_ATOM_ATTR_NAME, "hdr", 3U) == GRAVITY_OK);
    const GravityNodeId shadow_btn = gravity_dom_create_element(d, GRAVITY_NS_HTML, GRAVITY_ATOM_BUTTON);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(d, sr, slot_hdr) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(d, sr, shadow_btn) == GRAVITY_OK);

    GRAVITY_TEST_CHECK(gravity_dom_assigned_slot(d, slotted_el) == slot_hdr);
    GravityNodeId* assigned = nullptr;
    size_t assigned_cnt = 0U;
    GRAVITY_TEST_CHECK(gravity_dom_slot_assigned_nodes(d, slot_hdr, true, nullptr, &assigned, &assigned_cnt) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(assigned_cnt == 1U && assigned[0] == slotted_el);
    gravity_dom_assigned_nodes_free(nullptr, assigned);

    struct Trace {
        std::vector<std::string> log;
        std::vector<GravityNodeId> seen_targets;
        size_t comp_path_outer = 0U;
        size_t comp_path_shadow = 0U;
        bool use_immediate = false;
    } tr{};

    auto on_shadow_btn = [](GravityDomEvent* ev, void* u) {
        auto* t = static_cast<Trace*>(u);
        t->log.emplace_back("shadow_btn");
        t->seen_targets.push_back(ev->target);
        t->comp_path_shadow = ev->composed_path_len;
    };
    auto on_outer = [](GravityDomEvent* ev, void* u) {
        auto* t = static_cast<Trace*>(u);
        t->log.emplace_back("outer");
        t->seen_targets.push_back(ev->target);
        t->comp_path_outer = ev->composed_path_len;
    };
    GRAVITY_TEST_CHECK(gravity_dom_add_event_listener(d, shadow_btn, "ping", 4U, on_shadow_btn, &tr, false) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_add_event_listener(d, outer, "ping", 4U, on_outer, &tr, false) == GRAVITY_OK);

    /* composed = false stops at ShadowRoot boundary */
    GravityDomEvent ev_local{};
    ev_local.type = "ping";
    ev_local.type_len = 4U;
    ev_local.bubbles = true;
    ev_local.composed = false;
    gravity_dom_dispatch_event(d, shadow_btn, &ev_local);
    GRAVITY_TEST_CHECK(tr.log.size() == 1U && tr.log[0] == "shadow_btn");

    /* composed = true crosses ShadowRoot and retargets target outside to host */
    tr.log.clear();
    tr.seen_targets.clear();
    GravityDomEvent ev_comp{};
    ev_comp.type = "ping";
    ev_comp.type_len = 4U;
    ev_comp.bubbles = true;
    ev_comp.composed = true;
    gravity_dom_dispatch_event(d, shadow_btn, &ev_comp);
    GRAVITY_TEST_CHECK(tr.log.size() == 2U);
    GRAVITY_TEST_CHECK(tr.seen_targets[0] == shadow_btn);
    GRAVITY_TEST_CHECK(tr.seen_targets[1] == host);
    GRAVITY_TEST_CHECK(tr.comp_path_outer >= 4U); /* shadow_btn, sr, host, outer */

    /* stopPropagation vs stopImmediatePropagation + passive + once + AbortController */
    struct AdvTrace {
        int calls = 0;
        int once_calls = 0;
        bool abort_removed = false;
        bool stop_immediate = false;
    } adv{};

    GravityAbortController* ac = gravity_dom_abort_controller_create(nullptr);
    GravityEventListenerOptions once_opt{};
    once_opt.once = true;
    GravityEventListenerOptions passive_opt{};
    passive_opt.passive = true;
    GravityEventListenerOptions abort_opt{};
    abort_opt.signal = gravity_dom_abort_controller_signal(ac);

    auto l1 = [](GravityDomEvent* ev, void* u) {
        auto* a = static_cast<AdvTrace*>(u);
        ++a->calls;
        if (a->stop_immediate) gravity_dom_event_stop_immediate_propagation(ev);
        else gravity_dom_event_stop_propagation(ev);
    };
    auto l2 = [](GravityDomEvent* ev, void* u) {
        (void)ev;
        ++static_cast<AdvTrace*>(u)->calls;
    };
    auto l_once = [](GravityDomEvent*, void* u) { ++static_cast<AdvTrace*>(u)->once_calls; };
    auto l_passive = [](GravityDomEvent* ev, void*) { ev->default_prevented = true; };
    auto l_abort = [](GravityDomEvent*, void* u) { static_cast<AdvTrace*>(u)->abort_removed = true; };

    GRAVITY_TEST_CHECK(gravity_dom_add_event_listener(d, outer, "tap", 3U, l1, &adv, false) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_add_event_listener(d, outer, "tap", 3U, l2, &adv, false) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_add_event_listener_ex(d, outer, "once", 4U, l_once, &adv, once_opt) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_add_event_listener_ex(d, outer, "wheel", 5U, l_passive, &adv, passive_opt) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_add_event_listener_ex(d, outer, "sig", 3U, l_abort, &adv, abort_opt) == GRAVITY_OK);

    GravityDomEvent tap{};
    tap.type = "tap";
    tap.type_len = 3U;
    tap.bubbles = true;
    adv.stop_immediate = false;
    gravity_dom_dispatch_event(d, outer, &tap);
    GRAVITY_TEST_CHECK(adv.calls == 2); /* stopPropagation allows sibling listener on same target */

    adv.calls = 0;
    adv.stop_immediate = true;
    gravity_dom_dispatch_event(d, outer, &tap);
    GRAVITY_TEST_CHECK(adv.calls == 1); /* stopImmediatePropagation blocks second listener */

    GravityDomEvent once_ev{};
    once_ev.type = "once";
    once_ev.type_len = 4U;
    gravity_dom_dispatch_event(d, outer, &once_ev);
    gravity_dom_dispatch_event(d, outer, &once_ev);
    GRAVITY_TEST_CHECK(adv.once_calls == 1);

    GravityDomEvent wheel{};
    wheel.type = "wheel";
    wheel.type_len = 5U;
    wheel.cancelable = true;
    GRAVITY_TEST_CHECK(gravity_dom_dispatch_event(d, outer, &wheel)); /* passive cannot cancel */

    gravity_dom_abort_controller_abort(ac);
    GRAVITY_TEST_CHECK(gravity_dom_abort_signal_aborted(gravity_dom_abort_controller_signal(ac)));
    GravityDomEvent sig_ev{};
    sig_ev.type = "sig";
    sig_ev.type_len = 3U;
    gravity_dom_dispatch_event(d, outer, &sig_ev);
    GRAVITY_TEST_CHECK(!adv.abort_removed);
    gravity_dom_abort_controller_destroy(ac);
    return 0;
}

int test_phase14_mutation_observer_range_and_live_nodelist() {
    auto doc = gravity::Document::create();
    GravityDocument* d = doc.handle();
    GravityAtomTable* atoms = doc.atoms();
    const GravityAtom a_div = gravity_atom_intern(atoms, "div", 3U);
    const GravityAtom a_p = gravity_atom_intern(atoms, "p", 1U);

    const GravityNodeId root_box = gravity_dom_create_element(d, GRAVITY_NS_HTML, a_div);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(d, doc.root(), root_box) == GRAVITY_OK);

    /* MutationObserver attributeFilter, oldValue, addedNodes/removedNodes, and flush callback */
    struct ObsCtx {
        size_t callback_invocations = 0U;
        size_t attr_records = 0U;
        size_t child_records = 0U;
        std::string last_old_val;
    } obs_ctx{};

    GravityMutationObserver* obs = gravity_dom_mutation_observer_create_ex(
        d,
        [](GravityMutationObserver*, const GravityMutationRecord* recs, size_t cnt, void* u) {
            auto* c = static_cast<ObsCtx*>(u);
            ++c->callback_invocations;
            for (size_t i = 0U; i < cnt; ++i) {
                if (recs[i].kind == GRAVITY_MUTATION_ATTRIBUTES) {
                    ++c->attr_records;
                    if (recs[i].old_value.data != nullptr) {
                        c->last_old_val.assign(recs[i].old_value.data, recs[i].old_value.length);
                    }
                } else if (recs[i].kind == GRAVITY_MUTATION_CHILD_LIST && recs[i].added_count > 0U) {
                    ++c->child_records;
                }
            }
        },
        &obs_ctx);

    const GravityStrSpan filter_arr[1] = {{ "id", 2U }};
    GravityMutationObserverInit minit{};
    minit.child_list = true;
    minit.attributes = true;
    minit.attribute_old_value = true;
    minit.attribute_filter = filter_arr;
    minit.attribute_filter_count = 1U;
    GRAVITY_TEST_CHECK(gravity_dom_mutation_observer_observe(obs, root_box, minit) == GRAVITY_OK);

    /* Live NodeList checking */
    GravityDomNodeList* kids = gravity_dom_child_nodes_live(d, root_box);
    GravityDomNodeList* ps = gravity_dom_get_elements_by_tag_name_live(d, root_box, "p", 1U);
    GRAVITY_TEST_CHECK(gravity_dom_node_list_length(kids) == 0U);
    GRAVITY_TEST_CHECK(gravity_dom_node_list_length(ps) == 0U);

    const GravityNodeId p1 = gravity_dom_create_element(d, GRAVITY_NS_HTML, a_p);
    const GravityNodeId txt = gravity_dom_create_text(d, "abcdef", 6U);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(d, p1, txt) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(d, root_box, p1) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_node_list_length(kids) == 1U);
    GRAVITY_TEST_CHECK(gravity_dom_node_list_item(kids, 0U) == p1);
    GRAVITY_TEST_CHECK(gravity_dom_node_list_length(ps) == 1U);

    GRAVITY_TEST_CHECK(gravity_dom_element_set_attr(
        d, root_box, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID, GRAVITY_ATOM_ATTR_CLASS, "skip", 4U) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_element_set_attr(
        d, root_box, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID, GRAVITY_ATOM_ATTR_ID, "first", 5U) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_element_set_attr(
        d, root_box, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID, GRAVITY_ATOM_ATTR_ID, "second", 6U) == GRAVITY_OK);
    gravity_dom_flush_mutation_observers(d);
    GRAVITY_TEST_CHECK(obs_ctx.callback_invocations == 1U);
    GRAVITY_TEST_CHECK(obs_ctx.attr_records == 2U); /* "class" filtered out! */
    GRAVITY_TEST_CHECK(obs_ctx.child_records == 1U);
    GRAVITY_TEST_CHECK(obs_ctx.last_old_val == "first");

    /* Live Range tracking */
    GravityDomRange* rng = gravity_dom_range_create(d);
    GRAVITY_TEST_CHECK(gravity_dom_range_set_start(rng, txt, 2U) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_range_set_end(rng, txt, 5U) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_character_data_insert(d, txt, 1U, "XX", 2U) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_range_start_offset(rng) == 4U);
    GRAVITY_TEST_CHECK(gravity_dom_range_end_offset(rng) == 7U);
    GravityNodeId extracted = GRAVITY_NODE_INVALID;
    GRAVITY_TEST_CHECK(gravity_dom_range_extract_contents(rng, &extracted) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_range_collapsed(rng));
    const GravityStrSpan ext_txt = gravity_dom_node_text(d, gravity_dom_node_first_child(d, extracted));
    GRAVITY_TEST_CHECK(std::string_view(ext_txt.data, ext_txt.length) == "cde");

    gravity_dom_range_destroy(rng);
    gravity_dom_node_list_destroy(kids);
    gravity_dom_node_list_destroy(ps);
    gravity_dom_mutation_observer_destroy(obs);
    return 0;
}

int test_batch8_custom_defined_placeholder_and_option_disabled() {
    const std::string html =
        "<!doctype html><html><body>"
        "<x-card id='def_el'></x-card>"
        "<x-pending id='undef_el'></x-pending>"
        "<input id='inp_empty' placeholder='name'>"
        "<input id='inp_filled' placeholder='name' value='ok'>"
        "<select id='sel_dis' disabled>"
        "  <option id='opt_in_dis_sel'>A</option>"
        "</select>"
        "<select id='sel_ok'>"
        "  <optgroup id='og_dis' disabled><option id='opt_in_dis_og'>B</option></optgroup>"
        "  <option id='opt_ok'>C</option>"
        "</select>"
        "</body></html>";

    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(html.data(), html.size(), nullptr, &doc) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(doc != nullptr);

    const GravityNodeId def_el = gravity::CssSelector::parse("#def_el").query_first(doc);
    const GravityNodeId undef_el = gravity::CssSelector::parse("#undef_el").query_first(doc);
    const GravityNodeId inp_empty = gravity::CssSelector::parse("#inp_empty").query_first(doc);
    const GravityNodeId inp_filled = gravity::CssSelector::parse("#inp_filled").query_first(doc);
    const GravityNodeId opt_dis_sel = gravity::CssSelector::parse("#opt_in_dis_sel").query_first(doc);
    const GravityNodeId opt_dis_og = gravity::CssSelector::parse("#opt_in_dis_og").query_first(doc);
    const GravityNodeId opt_ok = gravity::CssSelector::parse("#opt_ok").query_first(doc);
    GRAVITY_TEST_CHECK(def_el != GRAVITY_NODE_INVALID && undef_el != GRAVITY_NODE_INVALID &&
                       inp_empty != GRAVITY_NODE_INVALID && inp_filled != GRAVITY_NODE_INVALID &&
                       opt_dis_sel != GRAVITY_NODE_INVALID && opt_dis_og != GRAVITY_NODE_INVALID &&
                       opt_ok != GRAVITY_NODE_INVALID);

    GRAVITY_TEST_CHECK(!gravity_dom_is_custom_defined(doc, def_el));
    gravity_dom_set_custom_defined(doc, def_el, true);
    GRAVITY_TEST_CHECK(gravity_dom_is_custom_defined(doc, def_el));
    GRAVITY_TEST_CHECK(!gravity_dom_is_custom_defined(doc, undef_el));

    auto sel_def = gravity::CssSelector::parse("x-card:defined");
    auto sel_undef = gravity::CssSelector::parse("x-pending:not(:defined)");
    auto sel_ph = gravity::CssSelector::parse("input:placeholder-shown");
    auto sel_dis = gravity::CssSelector::parse("option:disabled");
    GRAVITY_TEST_CHECK(sel_def.query_first(doc) == def_el);
    GRAVITY_TEST_CHECK(sel_undef.query_first(doc) == undef_el);
    GRAVITY_TEST_CHECK(sel_ph.query_first(doc) == inp_empty);
    GRAVITY_TEST_CHECK(gravity::CssSelector::parse("#inp_filled:placeholder-shown").query_first(doc) ==
                       GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(sel_dis.query_first(doc) == opt_dis_sel);
    GRAVITY_TEST_CHECK(gravity::CssSelector::parse("#opt_in_dis_og:disabled").query_first(doc) == opt_dis_og);
    GRAVITY_TEST_CHECK(gravity::CssSelector::parse("#opt_ok:disabled").query_first(doc) == GRAVITY_NODE_INVALID);

    gravity_document_destroy(doc);
    return 0;
}

int test_batch12_shadow_manual_slotting_movebefore_and_focus_related_target() {
    constexpr std::string_view kHtml =
        "<!doctype html><html><body>"
        "<div id='mhost'><div id='m1'>A</div><div id='m2'>B</div></div>"
        "<div id='d1'><span id='child_m'>M</span></div>"
        "<div id='d2'></div>"
        "<div id='shost'></div><button id='outside'>Out</button>"
        "</body></html>";

    GravityHtmlParseOptions opts = gravity_html_default_options();
    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), &opts, &doc) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(doc != nullptr);

    const GravityNodeId mhost = gravity::CssSelector::parse("#mhost").query_first(doc);
    const GravityNodeId m1 = gravity::CssSelector::parse("#m1").query_first(doc);
    const GravityNodeId m2 = gravity::CssSelector::parse("#m2").query_first(doc);
    const GravityNodeId msr = gravity_dom_attach_shadow(doc, mhost, GRAVITY_SHADOW_MODE_OPEN);
    GRAVITY_TEST_CHECK(msr != GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(gravity_dom_shadow_set_manual_slotting(doc, msr, true) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_shadow_is_manual_slotting(doc, msr));

    const GravityAtom slot_atom =
        gravity_atom_lookup(gravity_document_atoms_const(doc), "slot", 4U);
    const GravityNodeId mslot = gravity_dom_create_element(doc, GRAVITY_NS_HTML, slot_atom);
    GRAVITY_TEST_CHECK(mslot != GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(doc, msr, mslot) == GRAVITY_OK);
    /* Manual slotting: light children stay unassigned until explicitly assigned. */
    GRAVITY_TEST_CHECK(gravity_dom_assigned_slot(doc, m1) == GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(gravity_dom_assigned_slot(doc, m2) == GRAVITY_NODE_INVALID);
    const GravityNodeId assign_list[1] = {m2};
    GRAVITY_TEST_CHECK(gravity_dom_slot_assign_nodes(doc, mslot, assign_list, 1U) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_assigned_slot(doc, m1) == GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(gravity_dom_assigned_slot(doc, m2) == mslot);

    /* moveBefore marks old parent, new parent, and moved node dirty without hierarchy corruption. */
    const GravityNodeId d1 = gravity::CssSelector::parse("#d1").query_first(doc);
    const GravityNodeId d2 = gravity::CssSelector::parse("#d2").query_first(doc);
    const GravityNodeId child_m = gravity::CssSelector::parse("#child_m").query_first(doc);
    gravity_dom_clear_dirty_subtree(doc, gravity_document_root(doc));
    GRAVITY_TEST_CHECK(gravity_dom_move_before(doc, d2, child_m, GRAVITY_NODE_INVALID) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_node_parent(doc, child_m) == d2);
    GRAVITY_TEST_CHECK((gravity_dom_node_dirty_flags(doc, d1) & GRAVITY_DIRTY_STYLE) != 0U);
    GRAVITY_TEST_CHECK((gravity_dom_node_dirty_flags(doc, d2) & GRAVITY_DIRTY_STYLE) != 0U);

    /* Composed focusin retargets relatedTarget when focus crosses ShadowRoot boundary. */
    const GravityNodeId shost = gravity::CssSelector::parse("#shost").query_first(doc);
    const GravityNodeId outside = gravity::CssSelector::parse("#outside").query_first(doc);
    const GravityNodeId sroot = gravity_dom_attach_shadow(doc, shost, GRAVITY_SHADOW_MODE_CLOSED);
    const GravityAtom btn_atom =
        gravity_atom_lookup(gravity_document_atoms_const(doc), "button", 6U);
    const GravityNodeId inner_btn = gravity_dom_create_element(doc, GRAVITY_NS_HTML, btn_atom);
    GRAVITY_TEST_CHECK(sroot != GRAVITY_NODE_INVALID && inner_btn != GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(doc, sroot, inner_btn) == GRAVITY_OK);

    GravityNodeId seen_related_at_outside = GRAVITY_NODE_INVALID;
    auto on_focusout = [](GravityDomEvent* ev, void* uctx) {
        *static_cast<GravityNodeId*>(uctx) = ev->related_target;
    };
    GRAVITY_TEST_CHECK(gravity_dom_add_event_listener(
        doc, outside, "focusout", 8U, on_focusout, &seen_related_at_outside, false) ==
                       GRAVITY_OK);

    GravityDomEvent fe{};
    fe.type = "focusout";
    fe.type_len = 8U;
    fe.bubbles = true;
    fe.composed = true;
    fe.related_target = inner_btn;
    (void)gravity_dom_dispatch_event(doc, outside, &fe);
    GRAVITY_TEST_CHECK(seen_related_at_outside == shost);

    gravity_document_destroy(doc);
    return 0;
}

int test_shadow_clonable_deep_and_shallow_copy() {
    constexpr std::string_view kHtml =
        "<!doctype html><html><body>"
        "<div id='clonable_host'></div>"
        "<div id='plain_host'></div>"
        "</body></html>";

    GravityHtmlParseOptions opts = gravity_html_default_options();
    GravityDocument* doc = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kHtml.data(), kHtml.size(), &opts, &doc) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(doc != nullptr);

    const GravityNodeId clonable_host = gravity::CssSelector::parse("#clonable_host").query_first(doc);
    const GravityNodeId plain_host = gravity::CssSelector::parse("#plain_host").query_first(doc);
    const GravityNodeId c_sr = gravity_dom_attach_shadow(doc, clonable_host, GRAVITY_SHADOW_MODE_OPEN);
    const GravityNodeId p_sr = gravity_dom_attach_shadow(doc, plain_host, GRAVITY_SHADOW_MODE_OPEN);
    GRAVITY_TEST_CHECK(c_sr != GRAVITY_NODE_INVALID && p_sr != GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(!gravity_dom_shadow_is_clonable(doc, c_sr));
    GRAVITY_TEST_CHECK(gravity_dom_shadow_set_clonable(doc, c_sr, true) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_shadow_is_clonable(doc, c_sr));

    const GravityAtom span_atom =
        gravity_atom_lookup(gravity_document_atoms_const(doc), "span", 4U);
    const GravityAtom safe_span = (span_atom != GRAVITY_ATOM_INVALID)
                                      ? span_atom
                                      : gravity_atom_intern_ascii_lower(gravity_document_atoms(doc), "span", 4U);
    const GravityNodeId c_child = gravity_dom_create_element(doc, GRAVITY_NS_HTML, safe_span);
    const GravityNodeId p_child = gravity_dom_create_element(doc, GRAVITY_NS_HTML, safe_span);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(doc, c_sr, c_child) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(doc, p_sr, p_child) == GRAVITY_OK);

    /* Deep clone duplicates clonable shadow tree; shallow clone does not copy shadow children. */
    GravityNodeId deep_c = GRAVITY_NODE_INVALID;
    GRAVITY_TEST_CHECK(gravity_dom_clone_node(doc, clonable_host, true, &deep_c) == GRAVITY_OK);
    const GravityNodeId deep_sr = gravity_dom_shadow_root(doc, deep_c);
    GRAVITY_TEST_CHECK(deep_c != GRAVITY_NODE_INVALID && deep_sr != GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(gravity_dom_shadow_is_clonable(doc, deep_sr));
    GRAVITY_TEST_CHECK(gravity_dom_node_first_child(doc, deep_sr) != GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(gravity_dom_node_first_child(doc, deep_sr) != c_child);

    GravityNodeId shallow_c = GRAVITY_NODE_INVALID;
    GRAVITY_TEST_CHECK(gravity_dom_clone_node(doc, clonable_host, false, &shallow_c) == GRAVITY_OK);
    const GravityNodeId shallow_sr = gravity_dom_shadow_root(doc, shallow_c);
    GRAVITY_TEST_CHECK(shallow_sr != GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(gravity_dom_node_first_child(doc, shallow_sr) == GRAVITY_NODE_INVALID);

    GravityNodeId deep_p = GRAVITY_NODE_INVALID;
    GRAVITY_TEST_CHECK(gravity_dom_clone_node(doc, plain_host, true, &deep_p) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(deep_p != GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(gravity_dom_shadow_root(doc, deep_p) == GRAVITY_NODE_INVALID);

    gravity_document_destroy(doc);
    return 0;
}

int test_s3_t08_host_including_ancestor_and_declarative_shadow_clonable() {
    /* 1. DOM §4.2.2 host-including inclusive ancestor rejection across ShadowRoot & <template> content */
    auto doc = gravity::Document::create();
    GRAVITY_TEST_CHECK(doc.valid());
    GravityDocument* d = doc.handle();
    GravityAtomTable* atoms = doc.atoms();
    constexpr std::string_view kDiv = "div";
    constexpr std::string_view kSpan = "span";
    constexpr std::string_view kTemplate = "template";
    const GravityAtom a_div = gravity_atom_intern(atoms, kDiv.data(), kDiv.size());
    const GravityAtom a_span = gravity_atom_intern(atoms, kSpan.data(), kSpan.size());
    const GravityAtom a_tpl = gravity_atom_intern(atoms, kTemplate.data(), kTemplate.size());

    const GravityNodeId host = gravity_dom_create_element(d, GRAVITY_NS_HTML, a_div);
    const GravityNodeId sr = gravity_dom_attach_shadow(d, host, GRAVITY_SHADOW_MODE_OPEN);
    const GravityNodeId inner = gravity_dom_create_element(d, GRAVITY_NS_HTML, a_span);
    const GravityNodeId inner_child = gravity_dom_create_element(d, GRAVITY_NS_HTML, a_span);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(d, doc.root(), host) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(d, sr, inner) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(d, inner, inner_child) == GRAVITY_OK);

    /* Tree-only contains() must remain false across ShadowRoot boundary (DOM §4.4). */
    GRAVITY_TEST_CHECK(!gravity_dom_contains(d, host, inner));
    GRAVITY_TEST_CHECK(!gravity_dom_contains(d, sr, host));

    /* All mutation entrypoints must reject inserting/moving/replacing host into its own shadow tree. */
    GRAVITY_TEST_CHECK(gravity_dom_append_child(d, inner, host) == GRAVITY_ERR_INVALID_ARG);
    GRAVITY_TEST_CHECK(gravity_dom_insert_before(d, inner, host, inner_child) == GRAVITY_ERR_INVALID_ARG);
    GRAVITY_TEST_CHECK(gravity_dom_replace_child(d, inner, host, inner_child) == GRAVITY_ERR_INVALID_ARG);
    GRAVITY_TEST_CHECK(gravity_dom_move_before(d, inner, host, inner_child) == GRAVITY_ERR_INVALID_ARG);
    const GravityNodeId repl_arr[1] = {host};
    GRAVITY_TEST_CHECK(gravity_dom_replace_children(d, inner, repl_arr, 1U) == GRAVITY_ERR_INVALID_ARG);
    GRAVITY_TEST_CHECK(gravity_dom_node_parent(d, host) == doc.root());
    GRAVITY_TEST_CHECK(gravity_dom_node_parent(d, inner_child) == inner);

    /* Template content host-including inclusive ancestor rejection (crashing cycle regression). */
    const GravityNodeId tpl = gravity_dom_create_element(d, GRAVITY_NS_HTML, a_tpl);
    const GravityNodeId tpl_frag = gravity_dom_create_fragment(d);
    const GravityNodeId tpl_inner = gravity_dom_create_element(d, GRAVITY_NS_HTML, a_div);
    GRAVITY_TEST_CHECK(gravity_dom_set_template_content(d, tpl, tpl_frag) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(d, host, tpl) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(gravity_dom_append_child(d, tpl_frag, tpl_inner) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(!gravity_dom_contains(d, tpl, tpl_inner));
    GRAVITY_TEST_CHECK(gravity_dom_append_child(d, tpl_inner, tpl) == GRAVITY_ERR_INVALID_ARG);
    GRAVITY_TEST_CHECK(gravity_dom_replace_child(d, tpl_frag, tpl, tpl_inner) == GRAVITY_ERR_INVALID_ARG);
    GRAVITY_TEST_CHECK(gravity_dom_move_before(d, tpl_inner, tpl, GRAVITY_NODE_INVALID) == GRAVITY_ERR_INVALID_ARG);

    /* 2. Declarative <template shadowrootmode="open" shadowrootclonable> flag propagation. */
    constexpr std::string_view kDeclHtml =
        "<!doctype html><html><body>"
        "<div id='dhost'><template shadowrootmode='open' shadowrootclonable shadowrootdelegatesfocus>"
        "<span>decl</span></template></div>"
        "</body></html>";
    GravityHtmlParseOptions opts = gravity_html_default_options();
    GravityDocument* parsed = nullptr;
    GRAVITY_TEST_CHECK(gravity_html_parse_utf8(kDeclHtml.data(), kDeclHtml.size(), &opts, &parsed) == GRAVITY_OK);
    GRAVITY_TEST_CHECK(parsed != nullptr);
    const GravityNodeId dhost = gravity::CssSelector::parse("#dhost").query_first(parsed);
    const GravityNodeId dsr = gravity_dom_shadow_root(parsed, dhost);
    GRAVITY_TEST_CHECK(dhost != GRAVITY_NODE_INVALID && dsr != GRAVITY_NODE_INVALID);
    GRAVITY_TEST_CHECK(gravity_dom_shadow_is_clonable(parsed, dsr));
    GravityNodeId cloned_host = GRAVITY_NODE_INVALID;
    GRAVITY_TEST_CHECK(gravity_dom_clone_node(parsed, dhost, true, &cloned_host) == GRAVITY_OK);
    const GravityNodeId cloned_sr = gravity_dom_shadow_root(parsed, cloned_host);
    GRAVITY_TEST_CHECK(cloned_sr != GRAVITY_NODE_INVALID && gravity_dom_shadow_is_clonable(parsed, cloned_sr));
    GRAVITY_TEST_CHECK(gravity_dom_node_first_child(parsed, cloned_sr) != GRAVITY_NODE_INVALID);
    gravity_document_destroy(parsed);
    return 0;
}

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_dom_events_capture_target_bubble_and_cancel);
    GRAVITY_RUN_TEST(test_mutation_observer_and_dom_setters);
    GRAVITY_RUN_TEST(test_dirty_flag_incremental_relayout);
    GRAVITY_RUN_TEST(test_reentrant_document_write_and_base_href_preload);
    GRAVITY_RUN_TEST(test_phase14_dom_l4_fragment_replace_clone_contains_normalize_chardata_inner_html);
    GRAVITY_RUN_TEST(test_phase14_shadow_slots_event_retargeting_composed_and_abort);
    GRAVITY_RUN_TEST(test_phase14_mutation_observer_range_and_live_nodelist);
    GRAVITY_RUN_TEST(test_batch8_custom_defined_placeholder_and_option_disabled);
    GRAVITY_RUN_TEST(test_batch12_shadow_manual_slotting_movebefore_and_focus_related_target);
    GRAVITY_RUN_TEST(test_shadow_clonable_deep_and_shallow_copy);
    GRAVITY_RUN_TEST(test_s3_t08_host_including_ancestor_and_declarative_shadow_clonable);
    GRAVITY_TEST_SUMMARY();
}
