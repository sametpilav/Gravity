#include "gravity/adapters/script_quickjs.h"
#include "gravity/css/css.h"
#include "gravity/dom/dom.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <deque>
#include <new>
#include <string>
#include <string_view>
#include <vector>

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4100 4244 4245 4267)
#endif
#include "quickjs.h"
#ifdef _MSC_VER
#pragma warning(pop)
#endif

struct GravityQuickJsAdapter {
    const GravityAllocator* allocator = nullptr;
    GravityQuickJsConfig config{};
    std::string console_log;
    std::string last_error;
};

namespace {

constexpr uint32_t kHttpOkMin = 200U;
constexpr uint32_t kHttpOkMax = 299U;
constexpr size_t kMaxPromiseJobsPerTurn = 1024U;
constexpr int kJsGlobalEvalFlags = JS_EVAL_TYPE_GLOBAL;

struct JsListenerEntry {
    GravityNodeId target = GRAVITY_NODE_INVALID;
    std::string type;
    bool use_capture = false;
    JSValue fn = JS_UNDEFINED;
    struct QuickJsVmState* vm = nullptr;
};

struct QuickJsVmState {
    GravityQuickJsAdapter* adapter = nullptr;
    GravityScriptHostCallbacks host{};
    JSRuntime* rt = nullptr;
    JSContext* ctx = nullptr;
    JSClassID element_class_id = 0U;
    std::deque<JsListenerEntry> listeners;
};

QuickJsVmState* vm_from_ctx(JSContext* ctx) noexcept {
    return static_cast<QuickJsVmState*>(JS_GetContextOpaque(ctx));
}

void* encode_node_opaque(GravityNodeId node) noexcept {
    return reinterpret_cast<void*>(static_cast<uintptr_t>(node) + 1U);
}

GravityNodeId decode_node_opaque(JSValueConst val, JSClassID cls_id) noexcept {
    void* p = JS_GetOpaque(val, cls_id);
    if (p == nullptr) return GRAVITY_NODE_INVALID;
    return static_cast<GravityNodeId>(reinterpret_cast<uintptr_t>(p) - 1U);
}

JSValue make_element_js(JSContext* ctx, GravityNodeId node) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr || node == GRAVITY_NODE_INVALID) {
        return JS_NULL;
    }
    JSValue obj = JS_NewObjectClass(ctx, vm->element_class_id);
    if (JS_IsException(obj)) {
        return obj;
    }
    JS_SetOpaque(obj, encode_node_opaque(node));
    return obj;
}

void record_js_exception(QuickJsVmState* vm) {
    if (vm == nullptr || vm->ctx == nullptr || vm->adapter == nullptr) return;
    JSValue exc = JS_GetException(vm->ctx);
    const char* msg = JS_ToCString(vm->ctx, exc);
    if (msg != nullptr) {
        vm->adapter->last_error = msg;
        JS_FreeCString(vm->ctx, msg);
    }
    JS_FreeValue(vm->ctx, exc);
}

void pump_microtasks(QuickJsVmState* vm) {
    if (vm == nullptr || vm->rt == nullptr) return;
    JSContext* job_ctx = nullptr;
    for (size_t i = 0U; i < kMaxPromiseJobsPerTurn && JS_IsJobPending(vm->rt); ++i) {
        const int rc = JS_ExecutePendingJob(vm->rt, &job_ctx);
        if (rc < 0) {
            record_js_exception(vm);
            break;
        }
        if (rc == 0) break;
    }
}

std::string js_to_std_string(JSContext* ctx, JSValueConst v) {
    size_t len = 0U;
    const char* s = JS_ToCStringLen(ctx, &len, v);
    if (s == nullptr) return {};
    std::string out(s, len);
    JS_FreeCString(ctx, s);
    return out;
}

GravityDocument* get_host_doc(QuickJsVmState* vm) noexcept {
    if (vm == nullptr || vm->host.get_document == nullptr) return nullptr;
    return vm->host.get_document(vm->host.host_ctx);
}

std::string collect_node_text(const GravityDocument* doc, GravityNodeId node) {
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return {};
    const GravityNodeKind k = gravity_dom_node_kind(doc, node);
    if (k == GRAVITY_NODE_TEXT) {
        const GravityStrSpan sp = gravity_dom_node_text(doc, node);
        return sp.data != nullptr ? std::string(sp.data, sp.length) : std::string{};
    }
    std::string out;
    for (GravityNodeId ch = gravity_dom_node_first_child(doc, node);
         ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_next_sibling(doc, ch)) {
        out.append(collect_node_text(doc, ch));
    }
    return out;
}

void on_dom_event_to_js(GravityDomEvent* ev, void* user_ctx) {
    auto* entry = static_cast<JsListenerEntry*>(user_ctx);
    if (entry == nullptr || entry->vm == nullptr || entry->vm->ctx == nullptr || ev == nullptr) {
        return;
    }
    QuickJsVmState* vm = entry->vm;
    JSContext* ctx = vm->ctx;

    JSValue ev_obj = JS_NewObject(ctx);
    if (JS_IsException(ev_obj)) return;
    JS_SetPropertyStr(ctx, ev_obj, "type",
                      JS_NewStringLen(ctx, ev->type != nullptr ? ev->type : "", ev->type_len));
    JS_SetPropertyStr(ctx, ev_obj, "target", make_element_js(ctx, ev->target));
    JS_SetPropertyStr(ctx, ev_obj, "currentTarget", make_element_js(ctx, ev->current_target));
    JS_SetPropertyStr(ctx, ev_obj, "eventPhase", JS_NewInt32(ctx, static_cast<int32_t>(ev->phase)));
    JS_SetPropertyStr(ctx, ev_obj, "bubbles", JS_NewBool(ctx, ev->bubbles));
    JS_SetPropertyStr(ctx, ev_obj, "cancelable", JS_NewBool(ctx, ev->cancelable));

    auto stop_prop = [](JSContext* c, JSValueConst this_val, int, JSValueConst*) -> JSValue {
        JS_SetPropertyStr(c, this_val, "_stopped", JS_NewBool(c, true));
        return JS_UNDEFINED;
    };
    auto prevent_def = [](JSContext* c, JSValueConst this_val, int, JSValueConst*) -> JSValue {
        JS_SetPropertyStr(c, this_val, "_prevented", JS_NewBool(c, true));
        return JS_UNDEFINED;
    };
    JS_SetPropertyStr(ctx, ev_obj, "stopPropagation",
                      JS_NewCFunction(ctx, stop_prop, "stopPropagation", 0));
    JS_SetPropertyStr(ctx, ev_obj, "preventDefault",
                      JS_NewCFunction(ctx, prevent_def, "preventDefault", 0));
    JS_SetPropertyStr(ctx, ev_obj, "_stopped", JS_NewBool(ctx, ev->propagation_stopped));
    JS_SetPropertyStr(ctx, ev_obj, "_prevented", JS_NewBool(ctx, ev->default_prevented));

    JSValue target_js = make_element_js(ctx, ev->current_target);
    JSValueConst argv[1] = {ev_obj};
    JSValue ret = JS_Call(ctx, entry->fn, target_js, 1, argv);
    if (JS_IsException(ret)) {
        record_js_exception(vm);
    }
    JS_FreeValue(ctx, ret);
    JS_FreeValue(ctx, target_js);
    pump_microtasks(vm);

    JSValue stopped_v = JS_GetPropertyStr(ctx, ev_obj, "_stopped");
    if (JS_ToBool(ctx, stopped_v) > 0) ev->propagation_stopped = true;
    JS_FreeValue(ctx, stopped_v);

    JSValue prev_v = JS_GetPropertyStr(ctx, ev_obj, "_prevented");
    if (ev->cancelable && JS_ToBool(ctx, prev_v) > 0) ev->default_prevented = true;
    JS_FreeValue(ctx, prev_v);

    JS_FreeValue(ctx, ev_obj);
}

/* ---------- Element Methods & Accessors ---------- */

JSValue js_elem_get_id(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NewString(ctx, "");
    GravityStrSpan val{};
    if (!gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_ID, &val)) {
        return JS_NewString(ctx, "");
    }
    return JS_NewStringLen(ctx, val.data != nullptr ? val.data : "", val.length);
}

JSValue js_elem_set_id(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        const std::string s = js_to_std_string(ctx, argv[0]);
        gravity_dom_element_set_attr(doc, node, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID,
                                     GRAVITY_ATOM_ATTR_ID, s.data(), s.size());
    }
    return JS_UNDEFINED;
}

JSValue js_elem_get_text_content(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    const std::string t = collect_node_text(doc, node);
    return JS_NewStringLen(ctx, t.data(), t.size());
}

JSValue js_elem_set_text_content(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        const std::string s = js_to_std_string(ctx, argv[0]);
        GravityNodeId ch = gravity_dom_node_first_child(doc, node);
        while (ch != GRAVITY_NODE_INVALID) {
            const GravityNodeId next = gravity_dom_node_next_sibling(doc, ch);
            gravity_dom_remove_child(doc, ch);
            ch = next;
        }
        if (!s.empty()) {
            const GravityNodeId tnode = gravity_dom_create_text(doc, s.data(), s.size());
            if (tnode != GRAVITY_NODE_INVALID) {
                gravity_dom_append_child(doc, node, tnode);
            }
        }
        gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_ALL);
    }
    return JS_UNDEFINED;
}

JSValue js_elem_get_tag_name(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NewString(ctx, "");
    const GravityAtom a = gravity_dom_node_local_name(doc, node);
    const GravityStrSpan sp = gravity_atom_name(gravity_document_atoms(doc), a);
    std::string upper(sp.data != nullptr ? sp.data : "", sp.length);
    for (char& c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return JS_NewStringLen(ctx, upper.data(), upper.size());
}

JSValue js_elem_get_attribute(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NULL;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    const std::string name = js_to_std_string(ctx, argv[0]);
    const GravityAtom a =
        gravity_atom_lookup(gravity_document_atoms(doc), name.data(), name.size());
    if (a == GRAVITY_ATOM_INVALID) return JS_NULL;
    GravityStrSpan val{};
    if (!gravity_dom_element_get_attr(doc, node, a, &val)) return JS_NULL;
    return JS_NewStringLen(ctx, val.data != nullptr ? val.data : "", val.length);
}

JSValue js_elem_set_attribute(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        const std::string name = js_to_std_string(ctx, argv[0]);
        const std::string val = js_to_std_string(ctx, argv[1]);
        const GravityAtom a =
            gravity_atom_intern_ascii_lower(gravity_document_atoms(doc), name.data(), name.size());
        if (a != GRAVITY_ATOM_INVALID) {
            gravity_dom_element_set_attr(doc, node, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID, a,
                                         val.data(), val.size());
        }
    }
    return JS_UNDEFINED;
}

JSValue js_elem_append_child(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NULL;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId parent = decode_node_opaque(this_val, vm->element_class_id);
    const GravityNodeId child = decode_node_opaque(argv[0], vm->element_class_id);
    if (doc != nullptr && parent != GRAVITY_NODE_INVALID && child != GRAVITY_NODE_INVALID) {
        if (gravity_dom_append_child(doc, parent, child) == GRAVITY_OK) {
            return JS_DupValue(ctx, argv[0]);
        }
    }
    return JS_NULL;
}

JSValue js_elem_query_selector(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NULL;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId root = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || root == GRAVITY_NODE_INVALID) return JS_NULL;
    const std::string sel_str = js_to_std_string(ctx, argv[0]);
    GravityCssSelectorList* sel = nullptr;
    if (gravity_css_parse_selector(sel_str.data(), sel_str.size(), nullptr, &sel) != GRAVITY_OK ||
        sel == nullptr) {
        return JS_NULL;
    }
    const GravityNodeId match = gravity_css_query_selector(sel, doc, root);
    gravity_css_selector_destroy(sel);
    return make_element_js(ctx, match);
}

GravityStatus register_js_listener(QuickJsVmState* vm,
                                   GravityNodeId target,
                                   const std::string& type,
                                   JSValueConst fn,
                                   bool use_capture) {
    if (vm == nullptr || target == GRAVITY_NODE_INVALID || !JS_IsFunction(vm->ctx, fn)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    GravityDocument* doc = get_host_doc(vm);
    if (doc == nullptr) return GRAVITY_ERR_INVALID_STATE;

    vm->listeners.push_back(
        JsListenerEntry{target, type, use_capture, JS_DupValue(vm->ctx, fn), vm});
    JsListenerEntry& stored = vm->listeners.back();
    const GravityStatus st = gravity_dom_add_event_listener(
        doc, target, stored.type.data(), stored.type.size(), &on_dom_event_to_js, &stored,
        use_capture);
    if (st != GRAVITY_OK) {
        JS_FreeValue(vm->ctx, stored.fn);
        vm->listeners.pop_back();
    }
    return st;
}

JSValue js_elem_add_event_listener(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    const std::string ev_type = js_to_std_string(ctx, argv[0]);
    const bool use_cap = (argc >= 3) && (JS_ToBool(ctx, argv[2]) > 0);
    (void)register_js_listener(vm, node, ev_type, argv[1], use_cap);
    return JS_UNDEFINED;
}

JSValue js_elem_dispatch_event(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_FALSE;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_FALSE;

    GravityDomEvent ev{};
    std::string type_buf;
    if (JS_IsString(argv[0])) {
        type_buf = js_to_std_string(ctx, argv[0]);
        ev.bubbles = true;
        ev.cancelable = true;
    } else if (JS_IsObject(argv[0])) {
        JSValue tv = JS_GetPropertyStr(ctx, argv[0], "type");
        type_buf = js_to_std_string(ctx, tv);
        JS_FreeValue(ctx, tv);
        JSValue bv = JS_GetPropertyStr(ctx, argv[0], "bubbles");
        ev.bubbles = JS_IsUndefined(bv) ? true : (JS_ToBool(ctx, bv) > 0);
        JS_FreeValue(ctx, bv);
        JSValue cv = JS_GetPropertyStr(ctx, argv[0], "cancelable");
        ev.cancelable = JS_IsUndefined(cv) ? true : (JS_ToBool(ctx, cv) > 0);
        JS_FreeValue(ctx, cv);
    } else {
        return JS_FALSE;
    }
    ev.type = type_buf.data();
    ev.type_len = type_buf.size();
    const bool res = gravity_dom_dispatch_event(doc, node, &ev);
    return JS_NewBool(ctx, res);
}

/* ---------- Global document, window, fetch, console ---------- */

JSValue js_doc_write(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr || vm->host.document_write == nullptr) return JS_UNDEFINED;
    std::string combined;
    for (int i = 0; i < argc; ++i) {
        combined.append(js_to_std_string(ctx, argv[i]));
    }
    (void)vm->host.document_write(combined.data(), combined.size(), vm->host.host_ctx);
    return JS_UNDEFINED;
}

JSValue js_doc_query_selector(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NULL;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr) return JS_NULL;
    const std::string sel = js_to_std_string(ctx, argv[0]);
    GravityNodeId found = GRAVITY_NODE_INVALID;
    if (vm->host.query_selector != nullptr) {
        found = vm->host.query_selector(sel.data(), sel.size(), vm->host.host_ctx);
    }
    if (found == GRAVITY_NODE_INVALID) {
        GravityDocument* doc = get_host_doc(vm);
        if (doc != nullptr) {
            GravityCssSelectorList* list = nullptr;
            if (gravity_css_parse_selector(sel.data(), sel.size(), nullptr, &list) == GRAVITY_OK &&
                list != nullptr) {
                found = gravity_css_query_selector(list, doc, GRAVITY_NODE_INVALID);
                gravity_css_selector_destroy(list);
            }
        }
    }
    return make_element_js(ctx, found);
}

JSValue js_doc_create_element(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NULL;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    if (doc == nullptr) return JS_NULL;
    const std::string tag = js_to_std_string(ctx, argv[0]);
    const GravityAtom a =
        gravity_atom_intern_ascii_lower(gravity_document_atoms(doc), tag.data(), tag.size());
    const GravityNodeId el = gravity_dom_create_element(doc, GRAVITY_NS_HTML, a);
    return make_element_js(ctx, el);
}

JSValue js_doc_add_event_listener(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    if (doc == nullptr) return JS_UNDEFINED;
    const GravityNodeId root = gravity_document_root(doc);
    const std::string ev_type = js_to_std_string(ctx, argv[0]);
    const bool use_cap = (argc >= 3) && (JS_ToBool(ctx, argv[2]) > 0);
    (void)register_js_listener(vm, root, ev_type, argv[1], use_cap);
    return JS_UNDEFINED;
}

JSValue js_doc_get_title(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    if (doc == nullptr) return JS_NewString(ctx, "");
    GravityCssSelectorList* sel = nullptr;
    if (gravity_css_parse_selector("title", 5U, nullptr, &sel) != GRAVITY_OK || sel == nullptr) {
        return JS_NewString(ctx, "");
    }
    const GravityNodeId tnode = gravity_css_query_selector(sel, doc, GRAVITY_NODE_INVALID);
    gravity_css_selector_destroy(sel);
    const std::string txt = collect_node_text(doc, tnode);
    return JS_NewStringLen(ctx, txt.data(), txt.size());
}

JSValue js_doc_set_title(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    const std::string s = js_to_std_string(ctx, argv[0]);
    if (vm != nullptr && vm->host.set_title != nullptr) {
        vm->host.set_title(s.data(), s.size(), vm->host.host_ctx);
    }
    return JS_UNDEFINED;
}

JSValue js_global_fetch(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    JSValue resolving[2] = {JS_UNDEFINED, JS_UNDEFINED};
    JSValue promise = JS_NewPromiseCapability(ctx, resolving);
    if (JS_IsException(promise)) return promise;

    auto reject_str = [&](const char* reason) -> JSValue {
        JSValue err = JS_NewString(ctx, reason);
        JSValue res = JS_Call(ctx, resolving[1], JS_UNDEFINED, 1, &err);
        JS_FreeValue(ctx, res);
        JS_FreeValue(ctx, err);
        JS_FreeValue(ctx, resolving[0]);
        JS_FreeValue(ctx, resolving[1]);
        return promise;
    };

    if (argc < 1 || vm == nullptr || vm->host.fetch_url == nullptr) {
        return reject_str("fetch not available");
    }

    const std::string url_str = js_to_std_string(ctx, argv[0]);
    std::string method = "GET";
    std::string req_body;
    if (argc >= 2 && JS_IsObject(argv[1])) {
        JSValue mv = JS_GetPropertyStr(ctx, argv[1], "method");
        if (!JS_IsUndefined(mv) && !JS_IsNull(mv)) method = js_to_std_string(ctx, mv);
        JS_FreeValue(ctx, mv);
        JSValue bv = JS_GetPropertyStr(ctx, argv[1], "body");
        if (!JS_IsUndefined(bv) && !JS_IsNull(bv)) req_body = js_to_std_string(ctx, bv);
        JS_FreeValue(ctx, bv);
    }

    uint16_t status = 0U;
    GravityOwnedBuffer resp_buf{};
    const GravityStatus st = vm->host.fetch_url(
        url_str.data(), url_str.size(), method.data(), method.size(),
        reinterpret_cast<const uint8_t*>(req_body.data()), req_body.size(), &status,
        vm->adapter != nullptr ? vm->adapter->allocator : nullptr, &resp_buf, vm->host.host_ctx);

    if (st != GRAVITY_OK) {
        gravity_owned_buffer_free(&resp_buf);
        return reject_str(gravity_status_string(st));
    }

    JSValue resp_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, resp_obj, "status", JS_NewInt32(ctx, static_cast<int32_t>(status)));
    JS_SetPropertyStr(ctx, resp_obj, "ok",
                      JS_NewBool(ctx, status >= kHttpOkMin && status <= kHttpOkMax));
    const std::string body_str(
        resp_buf.data != nullptr ? reinterpret_cast<const char*>(resp_buf.data) : "",
        resp_buf.length);
    gravity_owned_buffer_free(&resp_buf);

    JS_SetPropertyStr(ctx, resp_obj, "_bodyText",
                      JS_NewStringLen(ctx, body_str.data(), body_str.size()));

    auto text_fn = [](JSContext* c, JSValueConst this_v, int, JSValueConst*) -> JSValue {
        JSValue rf[2] = {JS_UNDEFINED, JS_UNDEFINED};
        JSValue p = JS_NewPromiseCapability(c, rf);
        JSValue b = JS_GetPropertyStr(c, this_v, "_bodyText");
        JSValue r = JS_Call(c, rf[0], JS_UNDEFINED, 1, &b);
        JS_FreeValue(c, r);
        JS_FreeValue(c, b);
        JS_FreeValue(c, rf[0]);
        JS_FreeValue(c, rf[1]);
        return p;
    };
    auto json_fn = [](JSContext* c, JSValueConst this_v, int, JSValueConst*) -> JSValue {
        JSValue rf[2] = {JS_UNDEFINED, JS_UNDEFINED};
        JSValue p = JS_NewPromiseCapability(c, rf);
        JSValue b = JS_GetPropertyStr(c, this_v, "_bodyText");
        const std::string raw = js_to_std_string(c, b);
        JS_FreeValue(c, b);
        JSValue parsed = JS_ParseJSON(c, raw.data(), raw.size(), "<fetch-json>");
        if (JS_IsException(parsed)) {
            JSValue exc = JS_GetException(c);
            JSValue r = JS_Call(c, rf[1], JS_UNDEFINED, 1, &exc);
            JS_FreeValue(c, r);
            JS_FreeValue(c, exc);
        } else {
            JSValue r = JS_Call(c, rf[0], JS_UNDEFINED, 1, &parsed);
            JS_FreeValue(c, r);
        }
        JS_FreeValue(c, parsed);
        JS_FreeValue(c, rf[0]);
        JS_FreeValue(c, rf[1]);
        return p;
    };
    JS_SetPropertyStr(ctx, resp_obj, "text", JS_NewCFunction(ctx, text_fn, "text", 0));
    JS_SetPropertyStr(ctx, resp_obj, "json", JS_NewCFunction(ctx, json_fn, "json", 0));

    JSValue call_res = JS_Call(ctx, resolving[0], JS_UNDEFINED, 1, &resp_obj);
    JS_FreeValue(ctx, call_res);
    JS_FreeValue(ctx, resp_obj);
    JS_FreeValue(ctx, resolving[0]);
    JS_FreeValue(ctx, resolving[1]);
    return promise;
}

JSValue js_console_log(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr || vm->adapter == nullptr || !vm->adapter->config.enable_console_capture) {
        return JS_UNDEFINED;
    }
    if (!vm->adapter->console_log.empty()) vm->adapter->console_log.push_back('\n');
    for (int i = 0; i < argc; ++i) {
        if (i > 0) vm->adapter->console_log.push_back(' ');
        vm->adapter->console_log.append(js_to_std_string(ctx, argv[i]));
    }
    return JS_UNDEFINED;
}

void setup_dom_globals(QuickJsVmState* vm) {
    JSContext* ctx = vm->ctx;
    JS_NewClassID(vm->rt, &vm->element_class_id);
    JSClassDef elem_def{};
    elem_def.class_name = "Element";
    JS_NewClass(vm->rt, vm->element_class_id, &elem_def);

    JSValue proto = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, proto, "getAttribute",
                      JS_NewCFunction(ctx, &js_elem_get_attribute, "getAttribute", 1));
    JS_SetPropertyStr(ctx, proto, "setAttribute",
                      JS_NewCFunction(ctx, &js_elem_set_attribute, "setAttribute", 2));
    JS_SetPropertyStr(ctx, proto, "appendChild",
                      JS_NewCFunction(ctx, &js_elem_append_child, "appendChild", 1));
    JS_SetPropertyStr(ctx, proto, "querySelector",
                      JS_NewCFunction(ctx, &js_elem_query_selector, "querySelector", 1));
    JS_SetPropertyStr(ctx, proto, "addEventListener",
                      JS_NewCFunction(ctx, &js_elem_add_event_listener, "addEventListener", 3));
    JS_SetPropertyStr(ctx, proto, "dispatchEvent",
                      JS_NewCFunction(ctx, &js_elem_dispatch_event, "dispatchEvent", 1));

    const auto def_prop = [&](const char* name, JSCFunction* getter, JSCFunction* setter) {
        JSAtom a = JS_NewAtom(ctx, name);
        JS_DefinePropertyGetSet(
            ctx, proto, a,
            getter != nullptr ? JS_NewCFunction(ctx, getter, name, 0) : JS_UNDEFINED,
            setter != nullptr ? JS_NewCFunction(ctx, setter, name, 1) : JS_UNDEFINED,
            JS_PROP_CONFIGURABLE);
        JS_FreeAtom(ctx, a);
    };
    def_prop("id", &js_elem_get_id, &js_elem_set_id);
    def_prop("textContent", &js_elem_get_text_content, &js_elem_set_text_content);
    def_prop("tagName", &js_elem_get_tag_name, nullptr);
    JS_SetClassProto(ctx, vm->element_class_id, proto);

    JSValue global = JS_GetGlobalObject(ctx);
    JSValue doc_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, doc_obj, "write",
                      JS_NewCFunction(ctx, &js_doc_write, "write", 1));
    JS_SetPropertyStr(ctx, doc_obj, "querySelector",
                      JS_NewCFunction(ctx, &js_doc_query_selector, "querySelector", 1));
    JS_SetPropertyStr(ctx, doc_obj, "createElement",
                      JS_NewCFunction(ctx, &js_doc_create_element, "createElement", 1));
    JS_SetPropertyStr(ctx, doc_obj, "addEventListener",
                      JS_NewCFunction(ctx, &js_doc_add_event_listener, "addEventListener", 3));
    {
        JSAtom title_a = JS_NewAtom(ctx, "title");
        JS_DefinePropertyGetSet(
            ctx, doc_obj, title_a,
            JS_NewCFunction(ctx, &js_doc_get_title, "title", 0),
            JS_NewCFunction(ctx, &js_doc_set_title, "title", 1),
            JS_PROP_CONFIGURABLE);
        JS_FreeAtom(ctx, title_a);
    }

    JSValue console_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, console_obj, "log",
                      JS_NewCFunction(ctx, &js_console_log, "log", 1));

    JS_SetPropertyStr(ctx, global, "document", doc_obj);
    JS_SetPropertyStr(ctx, global, "window", JS_DupValue(ctx, global));
    JS_SetPropertyStr(ctx, global, "self", JS_DupValue(ctx, global));
    JS_SetPropertyStr(ctx, global, "console", console_obj);
    JS_SetPropertyStr(ctx, global, "fetch",
                      JS_NewCFunction(ctx, &js_global_fetch, "fetch", 2));
    JS_SetPropertyStr(ctx, global, "addEventListener",
                      JS_NewCFunction(ctx, &js_doc_add_event_listener, "addEventListener", 3));
    JS_FreeValue(ctx, global);
}

/* ---------- GravityScriptRuntimePort Thunks ---------- */

void* port_create_vm(const GravityScriptHostCallbacks* host, void* port_ctx) {
    auto* adapter = static_cast<GravityQuickJsAdapter*>(port_ctx);
    if (adapter == nullptr) return nullptr;
    const GravityAllocator* alloc =
        adapter->allocator != nullptr ? adapter->allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(QuickJsVmState), alignof(QuickJsVmState));
    if (mem == nullptr) return nullptr;

    auto* vm = new (mem) QuickJsVmState{};
    vm->adapter = adapter;
    if (host != nullptr) vm->host = *host;
    vm->rt = JS_NewRuntime();
    if (vm->rt == nullptr) {
        vm->~QuickJsVmState();
        gravity_free_aligned(alloc, vm, sizeof(QuickJsVmState), alignof(QuickJsVmState));
        return nullptr;
    }
    JS_SetMemoryLimit(vm->rt, adapter->config.memory_limit_bytes > 0U
                                  ? adapter->config.memory_limit_bytes
                                  : static_cast<size_t>(GRAVITY_QUICKJS_DEFAULT_MEMORY_LIMIT_BYTES));
    JS_SetMaxStackSize(vm->rt, adapter->config.max_stack_size_bytes > 0U
                                    ? adapter->config.max_stack_size_bytes
                                    : static_cast<size_t>(GRAVITY_QUICKJS_DEFAULT_MAX_STACK_BYTES));
    vm->ctx = JS_NewContext(vm->rt);
    if (vm->ctx == nullptr) {
        JS_FreeRuntime(vm->rt);
        vm->~QuickJsVmState();
        gravity_free_aligned(alloc, vm, sizeof(QuickJsVmState), alignof(QuickJsVmState));
        return nullptr;
    }
    JS_SetContextOpaque(vm->ctx, vm);
    setup_dom_globals(vm);
    return vm;
}

void port_destroy_vm(void* raw_vm, void* port_ctx) {
    auto* adapter = static_cast<GravityQuickJsAdapter*>(port_ctx);
    auto* vm = static_cast<QuickJsVmState*>(raw_vm);
    if (vm == nullptr) return;
    if (vm->ctx != nullptr) {
        for (JsListenerEntry& entry : vm->listeners) {
            JS_FreeValue(vm->ctx, entry.fn);
            entry.fn = JS_UNDEFINED;
        }
        vm->listeners.clear();
        JS_FreeContext(vm->ctx);
        vm->ctx = nullptr;
    }
    if (vm->rt != nullptr) {
        JS_FreeRuntime(vm->rt);
        vm->rt = nullptr;
    }
    const GravityAllocator* alloc =
        adapter != nullptr && adapter->allocator != nullptr ? adapter->allocator
                                                            : gravity_default_allocator();
    vm->~QuickJsVmState();
    gravity_free_aligned(alloc, vm, sizeof(QuickJsVmState), alignof(QuickJsVmState));
}

GravityStatus port_eval_script(void* raw_vm,
                               const char* source_utf8,
                               size_t source_len,
                               const char* source_url,
                               void*) {
    auto* vm = static_cast<QuickJsVmState*>(raw_vm);
    if (vm == nullptr || vm->ctx == nullptr || (source_utf8 == nullptr && source_len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    if (source_len == 0U) return GRAVITY_OK;

    const std::string src(source_utf8, source_len);
    const char* filename = source_url != nullptr ? source_url : "<inline>";
    JSValue val = JS_Eval(vm->ctx, src.data(), src.size(), filename, kJsGlobalEvalFlags);
    GravityStatus st = GRAVITY_OK;
    if (JS_IsException(val)) {
        record_js_exception(vm);
        st = GRAVITY_ERR_SYNTAX;
    }
    JS_FreeValue(vm->ctx, val);
    pump_microtasks(vm);
    return st;
}

GravityStatus port_dispatch_event(void* raw_vm,
                                  const char* event_name,
                                  GravityNodeId target,
                                  void*) {
    auto* vm = static_cast<QuickJsVmState*>(raw_vm);
    if (vm == nullptr || vm->ctx == nullptr || event_name == nullptr) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    (void)target;
    /* page.cpp dispatches the DOMContentLoaded GravityDomEvent directly on the DOM tree;
     * avoid duplicate firing and drain any queued Promise microtasks cleanly. */
    pump_microtasks(vm);
    return GRAVITY_OK;
}

} /* namespace */

extern "C" {

GravityQuickJsConfig gravity_script_quickjs_default_config(void) {
    GravityQuickJsConfig cfg{};
    cfg.allocator = nullptr;
    cfg.memory_limit_bytes = GRAVITY_QUICKJS_DEFAULT_MEMORY_LIMIT_BYTES;
    cfg.max_stack_size_bytes = GRAVITY_QUICKJS_DEFAULT_MAX_STACK_BYTES;
    cfg.enable_console_capture = true;
    return cfg;
}

GravityStatus gravity_script_quickjs_create(const GravityQuickJsConfig* config,
                                            GravityQuickJsAdapter** out_adapter) {
    if (out_adapter == nullptr) return GRAVITY_ERR_INVALID_ARG;
    *out_adapter = nullptr;
    const GravityQuickJsConfig eff =
        config != nullptr ? *config : gravity_script_quickjs_default_config();
    const GravityAllocator* alloc =
        eff.allocator != nullptr ? eff.allocator : gravity_default_allocator();
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityQuickJsAdapter),
                                      alignof(GravityQuickJsAdapter));
    if (mem == nullptr) return GRAVITY_ERR_OOM;

    auto* ad = new (mem) GravityQuickJsAdapter{};
    ad->allocator = alloc;
    ad->config = eff;
    ad->config.allocator = alloc;
    *out_adapter = ad;
    return GRAVITY_OK;
}

void gravity_script_quickjs_destroy(GravityQuickJsAdapter* adapter) {
    if (adapter == nullptr) return;
    const GravityAllocator* alloc = adapter->allocator;
    adapter->~GravityQuickJsAdapter();
    gravity_free_aligned(alloc, adapter, sizeof(GravityQuickJsAdapter),
                         alignof(GravityQuickJsAdapter));
}

GravityScriptRuntimePort gravity_script_quickjs_runtime_port(GravityQuickJsAdapter* adapter) {
    GravityScriptRuntimePort port{};
    port.create_vm = &port_create_vm;
    port.destroy_vm = &port_destroy_vm;
    port.eval_script = &port_eval_script;
    port.dispatch_event = &port_dispatch_event;
    port.port_ctx = adapter;
    return port;
}

GravityStrSpan gravity_script_quickjs_console_log(const GravityQuickJsAdapter* adapter) {
    if (adapter == nullptr) return GravityStrSpan{};
    return GravityStrSpan{adapter->console_log.data(), adapter->console_log.size()};
}

GravityStrSpan gravity_script_quickjs_last_error(const GravityQuickJsAdapter* adapter) {
    if (adapter == nullptr) return GravityStrSpan{};
    return GravityStrSpan{adapter->last_error.data(), adapter->last_error.size()};
}

} /* extern "C" */
