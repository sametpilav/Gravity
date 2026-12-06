#include "gravity/adapters/script_quickjs.h"
#include "gravity/css/css.h"
#include "gravity/dom/dom.h"
#include "gravity/encoding/encoding.h"
#include "gravity/html/html.h"
#include "gravity/url/url.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <new>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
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
constexpr float kCanvasDefaultFontPx = 16.0F;
constexpr float kCanvasDefaultLineW = 1.0F;
constexpr size_t kComputedStyleBufSize = 4096U;
constexpr int kDomNodeTypeElement = 1;
constexpr int kDomNodeTypeText = 3;
constexpr int kDomNodeTypeComment = 8;
constexpr int kDomNodeTypeDocument = 9;
constexpr int kDomNodeTypeFragment = 11;

struct QuickJsVmState;

struct JsListenerEntry {
    GravityNodeId target = GRAVITY_NODE_INVALID;
    std::string type;
    bool use_capture = false;
    bool once = false;
    bool removed = false;
    JSValue fn = JS_UNDEFINED;
    QuickJsVmState* vm = nullptr;
};

struct JsCallbackEntry {
    JSValue fn = JS_UNDEFINED;
    std::vector<JSValue> bound_args;
    bool repeat = false;
};

struct JsPendingFetch {
    JSValue resolve_fn = JS_UNDEFINED;
    JSValue reject_fn = JS_UNDEFINED;
};

struct JsMutationObserverWrap {
    QuickJsVmState* vm = nullptr;
    GravityMutationObserver* obs = nullptr;
    JSValue cb = JS_UNDEFINED;
};

struct JsWebSocketWrap {
    QuickJsVmState* vm = nullptr;
    void* handle = nullptr;
    JSValue js_obj = JS_UNDEFINED; /* non-owning weak ref cleared on finalize */
    bool closed = false;
    bool close_sent = false;
};

struct JsCanvas2DWrap {
    GravityNodeId node = GRAVITY_NODE_INVALID;
    const GravityCanvas2DPort* port = nullptr;
    void* ctx_handle = nullptr;
    GravityCssColor fill_color{0U, 0U, 0U, 255U};
    GravityCssColor stroke_color{0U, 0U, 0U, 255U};
    float line_width = kCanvasDefaultLineW;
    float font_px = kCanvasDefaultFontPx;
};

struct JsUrlWrap {
    GravityUrl* url = nullptr;
};

struct JsParamsWrap {
    GravityUrlSearchParams* params = nullptr;
};

struct JsWasmInstWrap {
    const GravityWasmPort* port = nullptr;
    void* inst = nullptr;
};

struct JsCustomElementDef {
    std::string tag_lower;
    JSValue ctor = JS_UNDEFINED;
    std::vector<std::string> observed_attributes;
    std::vector<JSValue> when_defined_resolvers;
};

struct JsDetachedDocWrap {
    QuickJsVmState* vm = nullptr;
    GravityDocument* doc = nullptr;
};

struct JsDetachedElemWrap {
    GravityDocument* doc = nullptr;
    GravityNodeId node = GRAVITY_NODE_INVALID;
};

struct QuickJsVmState {
    GravityQuickJsAdapter* adapter = nullptr;
    GravityScriptHostCallbacks host{};
    JSRuntime* rt = nullptr;
    JSContext* ctx = nullptr;

    JSClassID element_class_id = 0U;
    JSClassID detached_doc_class_id = 0U;
    JSClassID detached_elem_class_id = 0U;
    JSClassID canvas2d_class_id = 0U;
    JSClassID url_class_id = 0U;
    JSClassID params_class_id = 0U;
    JSClassID mo_class_id = 0U;
    JSClassID ws_class_id = 0U;
    JSClassID wasm_class_id = 0U;

    std::deque<JsListenerEntry> listeners;
    std::unordered_map<uint32_t, JsCallbackEntry> callbacks;
    std::unordered_map<uint32_t, JsPendingFetch> pending_fetches;
    std::unordered_map<uintptr_t, JSValue> event_details;
    std::unordered_map<std::string, JsCustomElementDef> custom_elements;
    std::unordered_map<GravityNodeId, JSValue> custom_wrappers;
    std::unordered_set<GravityNodeId> upgraded_custom_nodes;
    std::unordered_map<uint32_t, JSValue> active_workers;
    JSValue notify_observers_fn = JS_UNDEFINED;
    JSValue dispatch_channel_fn = JS_UNDEFINED;
    std::vector<std::pair<std::string, std::string>> local_storage;
    std::vector<std::pair<std::string, std::string>> session_storage;
    std::vector<JsWebSocketWrap*> open_websockets;
    std::string document_cookie;
    uint32_t next_cb_id = 1U;
    uint32_t next_detail_id = 1U;
    bool destroying = false;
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

void record_js_exception(QuickJsVmState* vm);

JSValue make_element_js(JSContext* ctx, GravityNodeId node) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    if (auto wit = vm->custom_wrappers.find(node); wit != vm->custom_wrappers.end()) {
        return JS_DupValue(ctx, wit->second);
    }
    JSValue obj = JS_NewObjectClass(ctx, vm->element_class_id);
    if (JS_IsException(obj)) return obj;
    JS_SetOpaque(obj, encode_node_opaque(node));
    vm->custom_wrappers[node] = JS_DupValue(ctx, obj);
    return obj;
}

bool is_valid_custom_element_name(std::string_view name) noexcept {
    if (name.size() < 2U) return false;
    if (name[0] < 'a' || name[0] > 'z') return false;
    bool has_hyphen = false;
    for (const char ch : name) {
        if (ch == '-') {
            has_hyphen = true;
        } else if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
                     ch == '.' || ch == '_')) {
            return false;
        }
    }
    if (!has_hyphen) return false;
    return name != "annotation-xml" && name != "color-profile" && name != "font-face" &&
           name != "font-face-src" && name != "font-face-uri" && name != "font-face-format" &&
           name != "font-face-name" && name != "missing-glyph";
}

bool is_valid_shadow_host_tag(std::string_view tag_low) noexcept {
    if (is_valid_custom_element_name(tag_low)) return true;
    return tag_low == "article" || tag_low == "aside" || tag_low == "blockquote" ||
           tag_low == "body" || tag_low == "div" || tag_low == "footer" ||
           tag_low == "h1" || tag_low == "h2" || tag_low == "h3" || tag_low == "h4" ||
           tag_low == "h5" || tag_low == "h6" || tag_low == "header" || tag_low == "main" ||
           tag_low == "nav" || tag_low == "p" || tag_low == "section" || tag_low == "span";
}

bool is_node_connected_doc(const GravityDocument* doc, GravityNodeId node) noexcept {
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return false;
    const GravityNodeId root = gravity_document_root(doc);
    GravityNodeId cur = node;
    while (cur != GRAVITY_NODE_INVALID) {
        if (cur == root) return true;
        if (gravity_dom_node_kind(doc, cur) == GRAVITY_NODE_SHADOW_ROOT) {
            cur = gravity_dom_shadow_host(doc, cur);
        } else {
            cur = gravity_dom_node_parent(doc, cur);
        }
    }
    return false;
}

void invoke_custom_reaction(QuickJsVmState* vm,
                            GravityNodeId node,
                            const char* method_name,
                            int argc,
                            JSValueConst* argv) {
    if (vm == nullptr || vm->ctx == nullptr || vm->destroying) return;
    auto wit = vm->custom_wrappers.find(node);
    if (wit == vm->custom_wrappers.end()) return;
    JSContext* ctx = vm->ctx;
    JSValue fn = JS_GetPropertyStr(ctx, wit->second, method_name);
    if (JS_IsFunction(ctx, fn)) {
        JSValue r = JS_Call(ctx, fn, wit->second, argc, argv);
        if (JS_IsException(r)) record_js_exception(vm);
        JS_FreeValue(ctx, r);
    }
    JS_FreeValue(ctx, fn);
}

void upgrade_node_if_custom(QuickJsVmState* vm, GravityDocument* doc, GravityNodeId node) {
    if (vm == nullptr || vm->ctx == nullptr || doc == nullptr || node == GRAVITY_NODE_INVALID ||
        gravity_dom_node_kind(doc, node) != GRAVITY_NODE_ELEMENT ||
        vm->custom_elements.empty()) {
        return;
    }
    if (vm->upgraded_custom_nodes.contains(node)) return;
    const GravityStrSpan sp = gravity_dom_node_tag_name(doc, node);
    if (sp.data == nullptr || sp.length == 0U) return;
    std::string tag_low(sp.data, sp.length);
    for (char& ch : tag_low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    auto it = vm->custom_elements.find(tag_low);
    if (it == vm->custom_elements.end()) return;

    JSContext* ctx = vm->ctx;
    JSValue raw = JS_UNDEFINED;
    if (auto wit = vm->custom_wrappers.find(node); wit != vm->custom_wrappers.end()) {
        raw = JS_DupValue(ctx, wit->second);
    } else {
        raw = JS_NewObjectClass(ctx, vm->element_class_id);
        if (JS_IsException(raw)) {
            record_js_exception(vm);
            return;
        }
        JS_SetOpaque(raw, encode_node_opaque(node));
        vm->custom_wrappers[node] = JS_DupValue(ctx, raw);
    }
    vm->upgraded_custom_nodes.insert(node);
    JSValue proto = JS_GetPropertyStr(ctx, it->second.ctor, "prototype");
    if (JS_IsObject(proto)) {
        (void)JS_SetPrototype(ctx, raw, proto);
    }
    JS_FreeValue(ctx, proto);

    JSValue global = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, global, "_gravityPendingUpgrade", raw);
    JSValue ctor_fn = JS_GetPropertyStr(ctx, global, "_gravityRunCustomCtor");
    if (JS_IsFunction(ctx, ctor_fn)) {
        JSValue c_arg = JS_DupValue(ctx, it->second.ctor);
        JSValue res = JS_Call(ctx, ctor_fn, global, 1, &c_arg);
        if (JS_IsException(res)) record_js_exception(vm);
        JS_FreeValue(ctx, res);
        JS_FreeValue(ctx, c_arg);
    }
    JS_FreeValue(ctx, ctor_fn);
    JS_SetPropertyStr(ctx, global, "_gravityPendingUpgrade", JS_NULL);
    JS_FreeValue(ctx, global);

    for (const std::string& attr_name : it->second.observed_attributes) {
        const GravityAtom a = gravity_atom_lookup(
            gravity_document_atoms(doc), attr_name.data(), attr_name.size());
        GravityStrSpan av{};
        if (a != GRAVITY_ATOM_INVALID && gravity_dom_element_get_attr(doc, node, a, &av)) {
            JSValueConst cargs[3] = {
                JS_NewStringLen(ctx, attr_name.data(), attr_name.size()),
                JS_NULL,
                JS_NewStringLen(ctx, av.data != nullptr ? av.data : "", av.length),
            };
            invoke_custom_reaction(vm, node, "attributeChangedCallback", 3, const_cast<JSValue*>(cargs));
            JS_FreeValue(ctx, const_cast<JSValue&>(cargs[0]));
            JS_FreeValue(ctx, const_cast<JSValue&>(cargs[2]));
        }
    }
}

void notify_subtree_connection(QuickJsVmState* vm,
                               GravityDocument* doc,
                               GravityNodeId root_node,
                               bool connected) {
    if (vm == nullptr || doc == nullptr || root_node == GRAVITY_NODE_INVALID ||
        vm->custom_elements.empty()) {
        return;
    }
    std::vector<GravityNodeId> stk{root_node};
    while (!stk.empty()) {
        const GravityNodeId nid = stk.back();
        stk.pop_back();
        if (gravity_dom_node_kind(doc, nid) == GRAVITY_NODE_ELEMENT) {
            if (connected) upgrade_node_if_custom(vm, doc, nid);
            invoke_custom_reaction(
                vm, nid, connected ? "connectedCallback" : "disconnectedCallback", 0, nullptr);
            const GravityNodeId sr = gravity_dom_shadow_root(doc, nid);
            if (sr != GRAVITY_NODE_INVALID) stk.push_back(sr);
        }
        std::vector<GravityNodeId> kids;
        for (GravityNodeId c = gravity_dom_node_first_child(doc, nid);
             c != GRAVITY_NODE_INVALID;
             c = gravity_dom_node_next_sibling(doc, c)) {
            kids.push_back(c);
        }
        for (size_t i = kids.size(); i > 0U; --i) stk.push_back(kids[i - 1U]);
    }
}

void maybe_notify_custom_attr_change(QuickJsVmState* vm,
                                     GravityDocument* doc,
                                     GravityNodeId node,
                                     std::string_view attr_name,
                                     bool had_old,
                                     std::string_view old_val,
                                     bool has_new,
                                     std::string_view new_val) {
    if (vm == nullptr || vm->ctx == nullptr || doc == nullptr ||
        !vm->custom_wrappers.contains(node)) {
        return;
    }
    const GravityStrSpan sp = gravity_dom_node_tag_name(doc, node);
    if (sp.data == nullptr) return;
    std::string tag_low(sp.data, sp.length);
    for (char& ch : tag_low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    auto it = vm->custom_elements.find(tag_low);
    if (it == vm->custom_elements.end()) return;
    std::string attr_low(attr_name);
    for (char& ch : attr_low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    bool obs = false;
    for (const auto& oa : it->second.observed_attributes) {
        if (oa == attr_low) { obs = true; break; }
    }
    if (!obs) return;
    JSContext* ctx = vm->ctx;
    JSValue args[3] = {
        JS_NewStringLen(ctx, attr_low.data(), attr_low.size()),
        had_old ? JS_NewStringLen(ctx, old_val.data(), old_val.size()) : JS_NULL,
        has_new ? JS_NewStringLen(ctx, new_val.data(), new_val.size()) : JS_NULL,
    };
    invoke_custom_reaction(vm, node, "attributeChangedCallback", 3, args);
    JS_FreeValue(ctx, args[0]);
    JS_FreeValue(ctx, args[1]);
    JS_FreeValue(ctx, args[2]);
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

void dispatch_ws_event_on_js(QuickJsVmState* vm,
                             JsWebSocketWrap* ws,
                             const char* type_name,
                             const char* prop_name,
                             JSValue data_val) {
    if (vm == nullptr || ws == nullptr || JS_IsUndefined(ws->js_obj)) {
        JS_FreeValue(vm->ctx, data_val);
        return;
    }
    JSContext* ctx = vm->ctx;
    JSValue ev = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, ev, "type", JS_NewString(ctx, type_name));
    JS_SetPropertyStr(ctx, ev, "data", data_val);
    JSValue handler = JS_GetPropertyStr(ctx, ws->js_obj, prop_name);
    if (JS_IsFunction(ctx, handler)) {
        JSValue r = JS_Call(ctx, handler, ws->js_obj, 1, &ev);
        if (JS_IsException(r)) record_js_exception(vm);
        JS_FreeValue(ctx, r);
    }
    JS_FreeValue(ctx, handler);
    JS_FreeValue(ctx, ev);
}

void poll_websockets_and_observers(QuickJsVmState* vm) {
    if (vm == nullptr || vm->ctx == nullptr || vm->destroying) return;
    GravityDocument* doc = get_host_doc(vm);
    if (doc != nullptr) gravity_dom_flush_mutation_observers(doc);

    if (vm->host.get_websocket_port != nullptr && !vm->open_websockets.empty()) {
        const GravityWebSocketPort* wp = vm->host.get_websocket_port(vm->host.host_ctx);
        if (wp != nullptr && wp->poll != nullptr) {
            std::vector<JsWebSocketWrap*> snapshot = vm->open_websockets;
            for (JsWebSocketWrap* ws : snapshot) {
                if (ws == nullptr || ws->handle == nullptr || ws->closed) continue;
                (void)wp->poll(ws->handle, wp->port_ctx);
                if (wp->state != nullptr && wp->state(ws->handle, wp->port_ctx) == GRAVITY_WS_CLOSED && !ws->closed) {
                    ws->closed = true;
                    if (!JS_IsUndefined(ws->js_obj)) {
                        JS_SetPropertyStr(vm->ctx, ws->js_obj, "readyState",
                                          JS_NewInt32(vm->ctx, static_cast<int32_t>(GRAVITY_WS_CLOSED)));
                    }
                }
            }
        }
    }
}

void pump_microtasks(QuickJsVmState* vm) {
    if (vm == nullptr || vm->rt == nullptr) return;
    poll_websockets_and_observers(vm);
    JSContext* job_ctx = nullptr;
    for (size_t i = 0U; i < kMaxPromiseJobsPerTurn && JS_IsJobPending(vm->rt); ++i) {
        const int rc = JS_ExecutePendingJob(vm->rt, &job_ctx);
        if (rc < 0) {
            record_js_exception(vm);
            break;
        }
        if (rc == 0) break;
    }
    poll_websockets_and_observers(vm);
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

bool elem_get_attr_ci(const GravityDocument* doc,
                      GravityNodeId node,
                      std::string_view name,
                      GravityStrSpan* out) {
    GravityAtomTable* atoms = gravity_document_atoms(const_cast<GravityDocument*>(doc));
    const GravityAtom a = gravity_atom_lookup(atoms, name.data(), name.size());
    return a != GRAVITY_ATOM_INVALID && gravity_dom_element_get_attr(doc, node, a, out);
}

void elem_set_attr_ci(GravityDocument* doc,
                      GravityNodeId node,
                      std::string_view name,
                      std::string_view val) {
    GravityAtomTable* atoms = gravity_document_atoms(doc);
    const GravityAtom a = gravity_atom_intern_ascii_lower(atoms, name.data(), name.size());
    if (a != GRAVITY_ATOM_INVALID) {
        gravity_dom_element_set_attr(doc, node, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID, a,
                                     val.data(), val.size());
    }
}

void elem_remove_attr_ci(GravityDocument* doc, GravityNodeId node, std::string_view name) {
    GravityAtomTable* atoms = gravity_document_atoms(doc);
    const GravityAtom a = gravity_atom_lookup(atoms, name.data(), name.size());
    if (a != GRAVITY_ATOM_INVALID) gravity_dom_element_remove_attr(doc, node, a);
}

void on_dom_event_to_js(GravityDomEvent* ev, void* user_ctx) {
    auto* entry = static_cast<JsListenerEntry*>(user_ctx);
    if (entry == nullptr || entry->removed || entry->vm == nullptr || entry->vm->ctx == nullptr ||
        ev == nullptr || entry->vm->destroying) {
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
    JS_SetPropertyStr(ctx, ev_obj, "composed", JS_NewBool(ctx, ev->composed));
    JSValue cp_arr = JS_NewArray(ctx);
    if (ev->composed_path != nullptr && ev->composed_path_len > 0U) {
        for (size_t i = 0U; i < ev->composed_path_len; ++i) {
            JS_SetPropertyUint32(ctx, cp_arr, static_cast<uint32_t>(i),
                                 make_element_js(ctx, ev->composed_path[i]));
        }
    }
    JS_SetPropertyStr(ctx, ev_obj, "_composedPathArr", cp_arr);
    auto get_comp_path = [](JSContext* c, JSValueConst this_val, int, JSValueConst*) -> JSValue {
        return JS_GetPropertyStr(c, this_val, "_composedPathArr");
    };
    JS_SetPropertyStr(ctx, ev_obj, "composedPath",
                      JS_NewCFunction(ctx, get_comp_path, "composedPath", 0));

    if (ev->detail != nullptr) {
        const uintptr_t did = reinterpret_cast<uintptr_t>(ev->detail);
        if (auto dit = vm->event_details.find(did); dit != vm->event_details.end()) {
            JS_SetPropertyStr(ctx, ev_obj, "detail", JS_DupValue(ctx, dit->second));
        } else {
            JS_SetPropertyStr(ctx, ev_obj, "detail", JS_NULL);
        }
    } else {
        JS_SetPropertyStr(ctx, ev_obj, "detail", JS_NULL);
    }

    auto stop_prop = [](JSContext* c, JSValueConst this_val, int, JSValueConst*) -> JSValue {
        JS_SetPropertyStr(c, this_val, "_stopped", JS_NewBool(c, true));
        return JS_UNDEFINED;
    };
    auto stop_imm = [](JSContext* c, JSValueConst this_val, int, JSValueConst*) -> JSValue {
        JS_SetPropertyStr(c, this_val, "_stopped", JS_NewBool(c, true));
        JS_SetPropertyStr(c, this_val, "_stopped_imm", JS_NewBool(c, true));
        return JS_UNDEFINED;
    };
    auto prevent_def = [](JSContext* c, JSValueConst this_val, int, JSValueConst*) -> JSValue {
        JS_SetPropertyStr(c, this_val, "_prevented", JS_NewBool(c, true));
        return JS_UNDEFINED;
    };
    JS_SetPropertyStr(ctx, ev_obj, "stopPropagation",
                      JS_NewCFunction(ctx, stop_prop, "stopPropagation", 0));
    JS_SetPropertyStr(ctx, ev_obj, "stopImmediatePropagation",
                      JS_NewCFunction(ctx, stop_imm, "stopImmediatePropagation", 0));
    JS_SetPropertyStr(ctx, ev_obj, "preventDefault",
                      JS_NewCFunction(ctx, prevent_def, "preventDefault", 0));
    JS_SetPropertyStr(ctx, ev_obj, "_stopped", JS_NewBool(ctx, ev->propagation_stopped));
    JS_SetPropertyStr(ctx, ev_obj, "_stopped_imm", JS_NewBool(ctx, ev->stop_immediate_propagation));
    JS_SetPropertyStr(ctx, ev_obj, "_prevented", JS_NewBool(ctx, ev->default_prevented));

    JSValue fn_dup = JS_DupValue(ctx, entry->fn);
    if (entry->once) entry->removed = true;

    JSValue target_js = make_element_js(ctx, ev->current_target);
    JSValueConst argv[1] = {ev_obj};
    JSValue ret = JS_Call(ctx, fn_dup, target_js, 1, argv);
    if (JS_IsException(ret)) record_js_exception(vm);
    JS_FreeValue(ctx, ret);
    JS_FreeValue(ctx, fn_dup);
    JS_FreeValue(ctx, target_js);
    pump_microtasks(vm);

    JSValue stopped_v = JS_GetPropertyStr(ctx, ev_obj, "_stopped");
    if (JS_ToBool(ctx, stopped_v) > 0) ev->propagation_stopped = true;
    JS_FreeValue(ctx, stopped_v);

    JSValue stop_imm_v = JS_GetPropertyStr(ctx, ev_obj, "_stopped_imm");
    if (JS_ToBool(ctx, stop_imm_v) > 0) ev->stop_immediate_propagation = true;
    JS_FreeValue(ctx, stop_imm_v);

    JSValue prev_v = JS_GetPropertyStr(ctx, ev_obj, "_prevented");
    if (ev->cancelable && JS_ToBool(ctx, prev_v) > 0) ev->default_prevented = true;
    JS_FreeValue(ctx, prev_v);

    JS_FreeValue(ctx, ev_obj);
}

/* ======================== Element Methods & Accessors ======================== */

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

JSValue js_elem_get_class_name(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NewString(ctx, "");
    GravityStrSpan val{};
    if (!gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_CLASS, &val)) {
        return JS_NewString(ctx, "");
    }
    return JS_NewStringLen(ctx, val.data != nullptr ? val.data : "", val.length);
}

JSValue js_elem_set_class_name(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        const std::string s = js_to_std_string(ctx, argv[0]);
        gravity_dom_element_set_attr(doc, node, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID,
                                     GRAVITY_ATOM_ATTR_CLASS, s.data(), s.size());
        gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_STYLE | GRAVITY_DIRTY_LAYOUT);
    }
    return JS_UNDEFINED;
}

JSValue js_elem_get_value(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NewString(ctx, "");
    if (gravity_dom_node_local_name(doc, node) == GRAVITY_ATOM_TEXTAREA) {
        const std::string t = collect_node_text(doc, node);
        return JS_NewStringLen(ctx, t.data(), t.size());
    }
    GravityStrSpan val{};
    if (elem_get_attr_ci(doc, node, "value", &val) && val.data != nullptr) {
        return JS_NewStringLen(ctx, val.data, val.length);
    }
    return JS_NewString(ctx, "");
}

JSValue js_elem_set_value(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        const std::string s = js_to_std_string(ctx, argv[0]);
        if (gravity_dom_node_local_name(doc, node) == GRAVITY_ATOM_TEXTAREA) {
            gravity_dom_set_text_content(doc, node, s.data(), s.size());
        } else {
            elem_set_attr_ci(doc, node, "value", s);
        }
        gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_ALL);
    }
    return JS_UNDEFINED;
}

JSValue js_elem_get_checked(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_FALSE;
    GravityStrSpan sp{};
    return JS_NewBool(ctx, elem_get_attr_ci(doc, node, "checked", &sp));
}

JSValue js_elem_set_checked(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        if (JS_ToBool(ctx, argv[0]) > 0) elem_set_attr_ci(doc, node, "checked", "checked");
        else elem_remove_attr_ci(doc, node, "checked");
        gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_STYLE);
    }
    return JS_UNDEFINED;
}

JSValue js_elem_get_disabled(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_FALSE;
    GravityStrSpan sp{};
    return JS_NewBool(ctx, elem_get_attr_ci(doc, node, "disabled", &sp));
}

JSValue js_elem_set_disabled(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        if (JS_ToBool(ctx, argv[0]) > 0) elem_set_attr_ci(doc, node, "disabled", "disabled");
        else elem_remove_attr_ci(doc, node, "disabled");
        gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_STYLE);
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
        gravity_dom_set_text_content(doc, node, s.data(), s.size());
        gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_ALL);
    }
    return JS_UNDEFINED;
}

JSValue js_elem_get_inner_html(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NewString(ctx, "");
    GravityOwnedBuffer buf{};
    if (gravity_html_get_inner_html(
            doc, node, vm->adapter != nullptr ? vm->adapter->allocator : nullptr, &buf) != GRAVITY_OK) {
        gravity_owned_buffer_free(&buf);
        return JS_NewString(ctx, "");
    }
    JSValue res = JS_NewStringLen(
        ctx, buf.data != nullptr ? reinterpret_cast<const char*>(buf.data) : "", buf.length);
    gravity_owned_buffer_free(&buf);
    return res;
}

JSValue js_elem_set_inner_html(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        const std::string html = js_to_std_string(ctx, argv[0]);
        gravity_html_set_inner_html(doc, node, html.data(), html.size(), nullptr);
        gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_ALL);
        if (is_node_connected_doc(doc, node)) {
            for (GravityNodeId c = gravity_dom_node_first_child(doc, node);
                 c != GRAVITY_NODE_INVALID;
                 c = gravity_dom_node_next_sibling(doc, c)) {
                notify_subtree_connection(vm, doc, c, true);
            }
        }
    }
    return JS_UNDEFINED;
}

JSValue js_elem_get_outer_html(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NewString(ctx, "");
    GravityOwnedBuffer buf{};
    if (gravity_html_get_outer_html(
            doc, node, vm->adapter != nullptr ? vm->adapter->allocator : nullptr, &buf) != GRAVITY_OK) {
        gravity_owned_buffer_free(&buf);
        return JS_NewString(ctx, "");
    }
    JSValue res = JS_NewStringLen(
        ctx, buf.data != nullptr ? reinterpret_cast<const char*>(buf.data) : "", buf.length);
    gravity_owned_buffer_free(&buf);
    return res;
}

JSValue js_elem_get_tag_name(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NewString(ctx, "");
    const GravityNodeKind k = gravity_dom_node_kind(doc, node);
    if (k == GRAVITY_NODE_TEXT) return JS_NewString(ctx, "#text");
    if (k == GRAVITY_NODE_DOCUMENT) return JS_NewString(ctx, "#document");
    const GravityStrSpan sp = gravity_dom_node_tag_name(doc, node);
    std::string upper(sp.data != nullptr ? sp.data : "", sp.length);
    for (char& c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return JS_NewStringLen(ctx, upper.data(), upper.size());
}

JSValue js_elem_get_node_type(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NewInt32(ctx, kDomNodeTypeElement);
    switch (gravity_dom_node_kind(doc, node)) {
        case GRAVITY_NODE_TEXT: return JS_NewInt32(ctx, kDomNodeTypeText);
        case GRAVITY_NODE_COMMENT: return JS_NewInt32(ctx, kDomNodeTypeComment);
        case GRAVITY_NODE_DOCUMENT: return JS_NewInt32(ctx, kDomNodeTypeDocument);
        case GRAVITY_NODE_DOCUMENT_FRAGMENT:
        case GRAVITY_NODE_SHADOW_ROOT: return JS_NewInt32(ctx, kDomNodeTypeFragment);
        default: return JS_NewInt32(ctx, kDomNodeTypeElement);
    }
}

JSValue js_elem_get_parent(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    return make_element_js(ctx, gravity_dom_node_parent(doc, node));
}

JSValue js_elem_get_first_child(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    return make_element_js(ctx, gravity_dom_node_first_child(doc, node));
}

JSValue js_elem_get_first_elem_child(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    for (GravityNodeId ch = gravity_dom_node_first_child(doc, node); ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_next_sibling(doc, ch)) {
        if (gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_ELEMENT) return make_element_js(ctx, ch);
    }
    return JS_NULL;
}

JSValue js_elem_get_last_child(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    return make_element_js(ctx, gravity_dom_node_last_child(doc, node));
}

JSValue js_elem_get_next_sibling(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    return make_element_js(ctx, gravity_dom_node_next_sibling(doc, node));
}

JSValue js_elem_get_next_elem_sibling(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    for (GravityNodeId s = gravity_dom_node_next_sibling(doc, node); s != GRAVITY_NODE_INVALID;
         s = gravity_dom_node_next_sibling(doc, s)) {
        if (gravity_dom_node_kind(doc, s) == GRAVITY_NODE_ELEMENT) return make_element_js(ctx, s);
    }
    return JS_NULL;
}

JSValue js_elem_get_prev_sibling(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    return make_element_js(ctx, gravity_dom_node_prev_sibling(doc, node));
}

JSValue make_child_array(JSContext* ctx, GravityDocument* doc, GravityNodeId parent, bool elements_only) {
    JSValue arr = JS_NewArray(ctx);
    if (doc == nullptr || parent == GRAVITY_NODE_INVALID) return arr;
    uint32_t idx = 0U;
    for (GravityNodeId ch = gravity_dom_node_first_child(doc, parent); ch != GRAVITY_NODE_INVALID;
         ch = gravity_dom_node_next_sibling(doc, ch)) {
        if (!elements_only || gravity_dom_node_kind(doc, ch) == GRAVITY_NODE_ELEMENT) {
            JS_SetPropertyUint32(ctx, arr, idx++, make_element_js(ctx, ch));
        }
    }
    return arr;
}

JSValue js_elem_get_children(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    return make_child_array(ctx, get_host_doc(vm),
                            decode_node_opaque(this_val, vm->element_class_id), true);
}

JSValue js_elem_get_child_nodes(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    return make_child_array(ctx, get_host_doc(vm),
                            decode_node_opaque(this_val, vm->element_class_id), false);
}

JSValue js_elem_get_attribute(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NULL;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    const std::string name = js_to_std_string(ctx, argv[0]);
    GravityStrSpan val{};
    if (!elem_get_attr_ci(doc, node, name, &val)) return JS_NULL;
    return JS_NewStringLen(ctx, val.data != nullptr ? val.data : "", val.length);
}

JSValue js_elem_set_attribute(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        const std::string aname = js_to_std_string(ctx, argv[0]);
        const std::string nval = js_to_std_string(ctx, argv[1]);
        GravityStrSpan old_sp{};
        const bool had_old = elem_get_attr_ci(doc, node, aname, &old_sp);
        const std::string old_s =
            had_old && old_sp.data != nullptr ? std::string(old_sp.data, old_sp.length) : std::string{};
        elem_set_attr_ci(doc, node, aname, nval);
        maybe_notify_custom_attr_change(vm, doc, node, aname, had_old, old_s, true, nval);
    }
    return JS_UNDEFINED;
}

JSValue js_elem_remove_attribute(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        const std::string aname = js_to_std_string(ctx, argv[0]);
        GravityStrSpan old_sp{};
        const bool had_old = elem_get_attr_ci(doc, node, aname, &old_sp);
        const std::string old_s =
            had_old && old_sp.data != nullptr ? std::string(old_sp.data, old_sp.length) : std::string{};
        elem_remove_attr_ci(doc, node, aname);
        if (had_old) {
            maybe_notify_custom_attr_change(vm, doc, node, aname, true, old_s, false, {});
        }
    }
    return JS_UNDEFINED;
}

JSValue js_elem_has_attribute(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_FALSE;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_FALSE;
    GravityStrSpan val{};
    return JS_NewBool(ctx, elem_get_attr_ci(doc, node, js_to_std_string(ctx, argv[0]), &val));
}

JSValue js_elem_append_child(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NULL;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId parent = decode_node_opaque(this_val, vm->element_class_id);
    const GravityNodeId child = decode_node_opaque(argv[0], vm->element_class_id);
    if (doc != nullptr && parent != GRAVITY_NODE_INVALID && child != GRAVITY_NODE_INVALID) {
        const bool was_conn = is_node_connected_doc(doc, child);
        if (gravity_dom_append_child(doc, parent, child) == GRAVITY_OK) {
            if (!was_conn && is_node_connected_doc(doc, child)) {
                notify_subtree_connection(vm, doc, child, true);
            }
            return JS_DupValue(ctx, argv[0]);
        }
    }
    return JS_NULL;
}

JSValue js_elem_remove_child(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    (void)this_val;
    if (argc < 1) return JS_NULL;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId child = decode_node_opaque(argv[0], vm->element_class_id);
    if (doc != nullptr && child != GRAVITY_NODE_INVALID) {
        const bool was_conn = is_node_connected_doc(doc, child);
        if (gravity_dom_remove_child(doc, child) == GRAVITY_OK) {
            if (was_conn) notify_subtree_connection(vm, doc, child, false);
            return JS_DupValue(ctx, argv[0]);
        }
    }
    return JS_NULL;
}

JSValue js_elem_insert_before(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NULL;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId parent = decode_node_opaque(this_val, vm->element_class_id);
    const GravityNodeId child = decode_node_opaque(argv[0], vm->element_class_id);
    const GravityNodeId ref =
        (argc >= 2 && !JS_IsNull(argv[1]) && !JS_IsUndefined(argv[1]))
            ? decode_node_opaque(argv[1], vm->element_class_id)
            : GRAVITY_NODE_INVALID;
    if (doc != nullptr && parent != GRAVITY_NODE_INVALID && child != GRAVITY_NODE_INVALID) {
        const bool was_conn = is_node_connected_doc(doc, child);
        if (gravity_dom_insert_before(doc, parent, child, ref) == GRAVITY_OK) {
            if (!was_conn && is_node_connected_doc(doc, child)) {
                notify_subtree_connection(vm, doc, child, true);
            }
            return JS_DupValue(ctx, argv[0]);
        }
    }
    return JS_NULL;
}

JSValue js_elem_replace_child(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_NULL;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId parent = decode_node_opaque(this_val, vm->element_class_id);
    const GravityNodeId nc = decode_node_opaque(argv[0], vm->element_class_id);
    const GravityNodeId oc = decode_node_opaque(argv[1], vm->element_class_id);
    if (doc != nullptr && parent != GRAVITY_NODE_INVALID && nc != GRAVITY_NODE_INVALID &&
        oc != GRAVITY_NODE_INVALID) {
        const bool old_conn = is_node_connected_doc(doc, oc);
        const bool new_conn = is_node_connected_doc(doc, nc);
        if (gravity_dom_replace_child(doc, parent, nc, oc) == GRAVITY_OK) {
            if (old_conn) notify_subtree_connection(vm, doc, oc, false);
            if (!new_conn && is_node_connected_doc(doc, nc)) {
                notify_subtree_connection(vm, doc, nc, true);
            }
            return JS_DupValue(ctx, argv[1]);
        }
    }
    return JS_NULL;
}

JSValue js_elem_clone_node(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    const bool deep = (argc >= 1) && (JS_ToBool(ctx, argv[0]) > 0);
    GravityNodeId out = GRAVITY_NODE_INVALID;
    if (doc != nullptr && node != GRAVITY_NODE_INVALID &&
        gravity_dom_clone_node(doc, node, deep, &out) == GRAVITY_OK) {
        return make_element_js(ctx, out);
    }
    return JS_NULL;
}

JSValue js_elem_remove(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        const bool was_conn = is_node_connected_doc(doc, node);
        if (gravity_dom_remove_child(doc, node) == GRAVITY_OK && was_conn) {
            notify_subtree_connection(vm, doc, node, false);
        }
    }
    return JS_UNDEFINED;
}

JSValue js_elem_attach_shadow(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1 || !JS_IsObject(argv[0])) {
        return JS_ThrowTypeError(ctx, "attachShadow requires an init dictionary with mode");
    }
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId host = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || host == GRAVITY_NODE_INVALID ||
        gravity_dom_node_kind(doc, host) != GRAVITY_NODE_ELEMENT) {
        return JS_ThrowTypeError(ctx, "attachShadow invalid host element");
    }
    const GravityStrSpan tsp = gravity_dom_node_tag_name(doc, host);
    std::string tag_low(tsp.data != nullptr ? tsp.data : "", tsp.length);
    for (char& ch : tag_low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (!is_valid_shadow_host_tag(tag_low) ||
        gravity_dom_shadow_root(doc, host) != GRAVITY_NODE_INVALID) {
        return JS_ThrowTypeError(ctx, "NotSupportedError: element cannot attachShadow");
    }
    JSValue mv = JS_GetPropertyStr(ctx, argv[0], "mode");
    const std::string mode_s = js_to_std_string(ctx, mv);
    JS_FreeValue(ctx, mv);
    if (mode_s != "open" && mode_s != "closed") {
        return JS_ThrowTypeError(ctx, "attachShadow mode must be 'open' or 'closed'");
    }
    const GravityShadowMode mode =
        (mode_s == "closed") ? GRAVITY_SHADOW_MODE_CLOSED : GRAVITY_SHADOW_MODE_OPEN;
    const GravityNodeId sr = gravity_dom_attach_shadow(doc, host, mode);
    if (sr == GRAVITY_NODE_INVALID) return JS_ThrowTypeError(ctx, "NotSupportedError");
    return make_element_js(ctx, sr);
}

JSValue js_elem_get_shadow_root(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    const GravityNodeId sr = gravity_dom_shadow_root(doc, node);
    if (sr == GRAVITY_NODE_INVALID ||
        gravity_dom_shadow_mode(doc, sr) != GRAVITY_SHADOW_MODE_OPEN) {
        return JS_NULL;
    }
    return make_element_js(ctx, sr);
}

JSValue js_elem_get_shadow_host(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_UNDEFINED;
    const GravityNodeId host = gravity_dom_shadow_host(doc, node);
    return (host != GRAVITY_NODE_INVALID) ? make_element_js(ctx, host) : JS_UNDEFINED;
}

JSValue js_elem_get_shadow_mode(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID ||
        gravity_dom_node_kind(doc, node) != GRAVITY_NODE_SHADOW_ROOT) {
        return JS_UNDEFINED;
    }
    return JS_NewString(
        ctx, gravity_dom_shadow_mode(doc, node) == GRAVITY_SHADOW_MODE_CLOSED ? "closed" : "open");
}

JSValue js_elem_get_slot_attr(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NewString(ctx, "");
    GravityStrSpan val{};
    if (!gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_SLOT, &val) ||
        val.data == nullptr) {
        return JS_NewString(ctx, "");
    }
    return JS_NewStringLen(ctx, val.data, val.length);
}

JSValue js_elem_set_slot_attr(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        const std::string v = js_to_std_string(ctx, argv[0]);
        gravity_dom_element_set_attr(doc, node, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID,
                                     GRAVITY_ATOM_ATTR_SLOT, v.data(), v.size());
    }
    return JS_UNDEFINED;
}

JSValue js_elem_get_assigned_slot(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    return make_element_js(ctx, gravity_dom_assigned_slot(doc, node));
}

JSValue js_slot_assigned_impl(JSContext* ctx,
                              JSValueConst this_val,
                              int argc,
                              JSValueConst* argv,
                              bool elements_only) {
    JSValue arr = JS_NewArray(ctx);
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return arr;
    bool flatten = false;
    if (argc >= 1 && JS_IsObject(argv[0])) {
        JSValue fv = JS_GetPropertyStr(ctx, argv[0], "flatten");
        flatten = JS_ToBool(ctx, fv) > 0;
        JS_FreeValue(ctx, fv);
    }
    GravityNodeId* nodes = nullptr;
    size_t count = 0U;
    const GravityAllocator* alloc = vm->adapter != nullptr ? vm->adapter->allocator : nullptr;
    if (gravity_dom_slot_assigned_nodes(doc, node, flatten, alloc, &nodes, &count) == GRAVITY_OK &&
        nodes != nullptr) {
        uint32_t out_i = 0U;
        for (size_t i = 0U; i < count; ++i) {
            if (elements_only && gravity_dom_node_kind(doc, nodes[i]) != GRAVITY_NODE_ELEMENT) {
                continue;
            }
            JS_SetPropertyUint32(ctx, arr, out_i++, make_element_js(ctx, nodes[i]));
        }
        gravity_dom_assigned_nodes_free(alloc, nodes);
    }
    return arr;
}

JSValue js_elem_assigned_nodes(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    return js_slot_assigned_impl(ctx, this_val, argc, argv, false);
}

JSValue js_elem_assigned_elements(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    return js_slot_assigned_impl(ctx, this_val, argc, argv, true);
}

JSValue js_elem_get_element_by_id(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NULL;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId root = decode_node_opaque(this_val, vm->element_class_id);
    if (doc == nullptr || root == GRAVITY_NODE_INVALID) return JS_NULL;
    const std::string target_id = js_to_std_string(ctx, argv[0]);
    const GravityNodeId wanted_tree = gravity_dom_tree_root(doc, root);
    std::vector<GravityNodeId> stk{root};
    while (!stk.empty()) {
        const GravityNodeId nid = stk.back();
        stk.pop_back();
        if (nid != root && gravity_dom_node_kind(doc, nid) == GRAVITY_NODE_ELEMENT &&
            gravity_dom_tree_root(doc, nid) == wanted_tree) {
            GravityStrSpan idsp{};
            if (gravity_dom_element_get_attr(doc, nid, GRAVITY_ATOM_ATTR_ID, &idsp) &&
                std::string_view(idsp.data, idsp.length) == target_id) {
                return make_element_js(ctx, nid);
            }
        }
        std::vector<GravityNodeId> kids;
        for (GravityNodeId ch = gravity_dom_node_first_child(doc, nid);
             ch != GRAVITY_NODE_INVALID;
             ch = gravity_dom_node_next_sibling(doc, ch)) {
            kids.push_back(ch);
        }
        for (size_t i = kids.size(); i > 0U; --i) stk.push_back(kids[i - 1U]);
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

JSValue query_all_to_js_array(JSContext* ctx,
                              const GravityDocument* doc,
                              GravityNodeId root,
                              const std::string& sel_str) {
    JSValue arr = JS_NewArray(ctx);
    if (doc == nullptr) return arr;
    GravityCssSelectorList* sel = nullptr;
    if (gravity_css_parse_selector(sel_str.data(), sel_str.size(), nullptr, &sel) != GRAVITY_OK ||
        sel == nullptr) {
        return arr;
    }
    GravityNodeId* nodes = nullptr;
    size_t count = 0U;
    if (gravity_css_query_selector_all(sel, doc, root, nullptr, &nodes, &count) == GRAVITY_OK) {
        for (size_t i = 0U; i < count; ++i) {
            JS_SetPropertyUint32(ctx, arr, static_cast<uint32_t>(i), make_element_js(ctx, nodes[i]));
        }
        gravity_css_node_list_free(nullptr, nodes);
    }
    gravity_css_selector_destroy(sel);
    return arr;
}

JSValue js_elem_query_selector_all(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NewArray(ctx);
    QuickJsVmState* vm = vm_from_ctx(ctx);
    return query_all_to_js_array(
        ctx, get_host_doc(vm), decode_node_opaque(this_val, vm->element_class_id),
        js_to_std_string(ctx, argv[0]));
}

JSValue js_elem_get_bounding_rect(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    float r[4]{0.0F, 0.0F, 0.0F, 0.0F};
    if (vm != nullptr && vm->host.get_bounding_rect != nullptr && node != GRAVITY_NODE_INVALID) {
        (void)vm->host.get_bounding_rect(node, r, vm->host.host_ctx);
    }
    JSValue obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, obj, "x", JS_NewFloat64(ctx, r[0]));
    JS_SetPropertyStr(ctx, obj, "y", JS_NewFloat64(ctx, r[1]));
    JS_SetPropertyStr(ctx, obj, "left", JS_NewFloat64(ctx, r[0]));
    JS_SetPropertyStr(ctx, obj, "top", JS_NewFloat64(ctx, r[1]));
    JS_SetPropertyStr(ctx, obj, "width", JS_NewFloat64(ctx, r[2]));
    JS_SetPropertyStr(ctx, obj, "height", JS_NewFloat64(ctx, r[3]));
    JS_SetPropertyStr(ctx, obj, "right", JS_NewFloat64(ctx, r[0] + r[2]));
    JS_SetPropertyStr(ctx, obj, "bottom", JS_NewFloat64(ctx, r[1] + r[3]));
    return obj;
}

JSValue js_elem_offset_width(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    float r[4]{};
    const GravityNodeId n = decode_node_opaque(this_val, vm->element_class_id);
    if (vm != nullptr && vm->host.get_bounding_rect != nullptr) {
        (void)vm->host.get_bounding_rect(n, r, vm->host.host_ctx);
    }
    return JS_NewFloat64(ctx, r[2]);
}

JSValue js_elem_offset_height(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    float r[4]{};
    const GravityNodeId n = decode_node_opaque(this_val, vm->element_class_id);
    if (vm != nullptr && vm->host.get_bounding_rect != nullptr) {
        (void)vm->host.get_bounding_rect(n, r, vm->host.host_ctx);
    }
    return JS_NewFloat64(ctx, r[3]);
}

JSValue js_elem_focus(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    const GravityNodeId n = decode_node_opaque(this_val, vm->element_class_id);
    if (vm != nullptr && vm->host.set_focus_node != nullptr && n != GRAVITY_NODE_INVALID) {
        vm->host.set_focus_node(n, vm->host.host_ctx);
    }
    return JS_UNDEFINED;
}

JSValue js_elem_blur(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    const GravityNodeId n = decode_node_opaque(this_val, vm->element_class_id);
    if (vm != nullptr && vm->host.get_focus_node != nullptr &&
        vm->host.set_focus_node != nullptr &&
        vm->host.get_focus_node(vm->host.host_ctx) == n) {
        vm->host.set_focus_node(GRAVITY_NODE_INVALID, vm->host.host_ctx);
    }
    return JS_UNDEFINED;
}

JSValue js_elem_click(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId n = decode_node_opaque(this_val, vm->element_class_id);
    if (doc != nullptr && n != GRAVITY_NODE_INVALID) {
        GravityDomEvent ev{};
        ev.type = "click"; ev.type_len = 5U;
        ev.bubbles = true; ev.cancelable = true;
        (void)gravity_dom_dispatch_event(doc, n, &ev);
    }
    return JS_UNDEFINED;
}

GravityStatus register_js_listener(QuickJsVmState* vm,
                                   GravityNodeId target,
                                   const std::string& type,
                                   JSValueConst fn,
                                   bool use_capture,
                                   bool once) {
    if (vm == nullptr || target == GRAVITY_NODE_INVALID || !JS_IsFunction(vm->ctx, fn) ||
        vm->listeners.size() >= static_cast<size_t>(GRAVITY_MAX_JS_LISTENERS)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    GravityDocument* doc = get_host_doc(vm);
    if (doc == nullptr) return GRAVITY_ERR_INVALID_STATE;

    vm->listeners.push_back(
        JsListenerEntry{target, type, use_capture, once, false, JS_DupValue(vm->ctx, fn), vm});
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

void parse_listener_opts(JSContext* ctx, int argc, JSValueConst* argv, bool& cap, bool& once) {
    cap = false;
    once = false;
    if (argc < 3) return;
    if (JS_IsObject(argv[2])) {
        JSValue cv = JS_GetPropertyStr(ctx, argv[2], "capture");
        cap = JS_ToBool(ctx, cv) > 0;
        JS_FreeValue(ctx, cv);
        JSValue ov = JS_GetPropertyStr(ctx, argv[2], "once");
        once = JS_ToBool(ctx, ov) > 0;
        JS_FreeValue(ctx, ov);
    } else {
        cap = JS_ToBool(ctx, argv[2]) > 0;
    }
}

JSValue js_elem_add_event_listener(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    bool cap = false, once = false;
    parse_listener_opts(ctx, argc, argv, cap, once);
    (void)register_js_listener(vm, node, js_to_std_string(ctx, argv[0]), argv[1], cap, once);
    return JS_UNDEFINED;
}

JSValue js_elem_remove_event_listener(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    const std::string t = js_to_std_string(ctx, argv[0]);
    bool cap = false, once = false;
    parse_listener_opts(ctx, argc, argv, cap, once);
    (void)once;
    for (JsListenerEntry& le : vm->listeners) {
        if (!le.removed && le.target == node && le.type == t && le.use_capture == cap &&
            JS_VALUE_GET_PTR(le.fn) == JS_VALUE_GET_PTR(argv[1])) {
            le.removed = true;
            if (doc != nullptr) {
                gravity_dom_remove_event_listener(
                    doc, node, le.type.data(), le.type.size(), &on_dom_event_to_js, &le, cap);
            }
        }
    }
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
    uintptr_t detail_key = 0U;
    if (JS_IsString(argv[0])) {
        type_buf = js_to_std_string(ctx, argv[0]);
        ev.bubbles = true;
        ev.cancelable = true;
    } else if (JS_IsObject(argv[0])) {
        JSValue tv = JS_GetPropertyStr(ctx, argv[0], "type");
        type_buf = js_to_std_string(ctx, tv);
        JS_FreeValue(ctx, tv);
        JSValue bv = JS_GetPropertyStr(ctx, argv[0], "bubbles");
        ev.bubbles = JS_IsUndefined(bv) ? false : (JS_ToBool(ctx, bv) > 0);
        JS_FreeValue(ctx, bv);
        JSValue cv = JS_GetPropertyStr(ctx, argv[0], "cancelable");
        ev.cancelable = JS_IsUndefined(cv) ? false : (JS_ToBool(ctx, cv) > 0);
        JS_FreeValue(ctx, cv);
        JSValue dv = JS_GetPropertyStr(ctx, argv[0], "detail");
        if (!JS_IsUndefined(dv)) {
            detail_key = static_cast<uintptr_t>(vm->next_detail_id++);
            vm->event_details[detail_key] = dv;
            ev.detail = reinterpret_cast<void*>(detail_key);
        } else {
            JS_FreeValue(ctx, dv);
        }
        JSValue cmp_v = JS_GetPropertyStr(ctx, argv[0], "composed");
        ev.composed = JS_IsUndefined(cmp_v) ? false : (JS_ToBool(ctx, cmp_v) > 0);
        JS_FreeValue(ctx, cmp_v);
    } else {
        return JS_FALSE;
    }
    ev.type = type_buf.data();
    ev.type_len = type_buf.size();
    const bool res = gravity_dom_dispatch_event(doc, node, &ev);
    if (detail_key != 0U) {
        if (auto it = vm->event_details.find(detail_key); it != vm->event_details.end()) {
            JS_FreeValue(ctx, it->second);
            vm->event_details.erase(it);
        }
    }
    return JS_NewBool(ctx, res);
}

/* ---------- CanvasRenderingContext2D Wrapper ---------- */
void canvas2d_finalizer(JSRuntime*, JSValue val) {
    JSClassID cid = 0U;
    void* p = JS_GetAnyOpaque(val, &cid);
    delete static_cast<JsCanvas2DWrap*>(p);
}

void canvas_sync_styles(JSContext* ctx, JSValueConst this_val, JsCanvas2DWrap* w) {
    JSValue fs = JS_GetPropertyStr(ctx, this_val, "fillStyle");
    if (JS_IsString(fs)) {
        const std::string s = js_to_std_string(ctx, fs);
        GravityCssColor c{};
        if (gravity_css_parse_color(s.data(), s.size(), &c)) w->fill_color = c;
    }
    JS_FreeValue(ctx, fs);
    JSValue ss = JS_GetPropertyStr(ctx, this_val, "strokeStyle");
    if (JS_IsString(ss)) {
        const std::string s = js_to_std_string(ctx, ss);
        GravityCssColor c{};
        if (gravity_css_parse_color(s.data(), s.size(), &c)) w->stroke_color = c;
    }
    JS_FreeValue(ctx, ss);
    JSValue lw = JS_GetPropertyStr(ctx, this_val, "lineWidth");
    double lwv = 0.0;
    if (JS_ToFloat64(ctx, &lwv, lw) == 0 && lwv > 0.0) w->line_width = static_cast<float>(lwv);
    JS_FreeValue(ctx, lw);
}

void mark_canvas_dirty(JSContext* ctx, GravityNodeId node) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_PAINT | GRAVITY_DIRTY_LAYOUT);
    }
}

JSValue js_c2d_fill_rect(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 4) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    auto* w = static_cast<JsCanvas2DWrap*>(JS_GetOpaque(tv, vm->canvas2d_class_id));
    if (w == nullptr || w->port == nullptr || w->port->fill_rect == nullptr) return JS_UNDEFINED;
    canvas_sync_styles(ctx, tv, w);
    double x = 0, y = 0, rw = 0, rh = 0;
    JS_ToFloat64(ctx, &x, argv[0]); JS_ToFloat64(ctx, &y, argv[1]);
    JS_ToFloat64(ctx, &rw, argv[2]); JS_ToFloat64(ctx, &rh, argv[3]);
    w->port->fill_rect(w->ctx_handle, static_cast<float>(x), static_cast<float>(y),
                       static_cast<float>(rw), static_cast<float>(rh), w->fill_color,
                       w->port->port_ctx);
    mark_canvas_dirty(ctx, w->node);
    return JS_UNDEFINED;
}

JSValue js_c2d_stroke_rect(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 4) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    auto* w = static_cast<JsCanvas2DWrap*>(JS_GetOpaque(tv, vm->canvas2d_class_id));
    if (w == nullptr || w->port == nullptr || w->port->stroke_rect == nullptr) return JS_UNDEFINED;
    canvas_sync_styles(ctx, tv, w);
    double x = 0, y = 0, rw = 0, rh = 0;
    JS_ToFloat64(ctx, &x, argv[0]); JS_ToFloat64(ctx, &y, argv[1]);
    JS_ToFloat64(ctx, &rw, argv[2]); JS_ToFloat64(ctx, &rh, argv[3]);
    w->port->stroke_rect(w->ctx_handle, static_cast<float>(x), static_cast<float>(y),
                         static_cast<float>(rw), static_cast<float>(rh), w->stroke_color,
                         w->line_width, w->port->port_ctx);
    mark_canvas_dirty(ctx, w->node);
    return JS_UNDEFINED;
}

JSValue js_c2d_clear_rect(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 4) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    auto* w = static_cast<JsCanvas2DWrap*>(JS_GetOpaque(tv, vm->canvas2d_class_id));
    if (w == nullptr || w->port == nullptr || w->port->clear_rect == nullptr) return JS_UNDEFINED;
    double x = 0, y = 0, rw = 0, rh = 0;
    JS_ToFloat64(ctx, &x, argv[0]); JS_ToFloat64(ctx, &y, argv[1]);
    JS_ToFloat64(ctx, &rw, argv[2]); JS_ToFloat64(ctx, &rh, argv[3]);
    w->port->clear_rect(w->ctx_handle, static_cast<float>(x), static_cast<float>(y),
                        static_cast<float>(rw), static_cast<float>(rh), w->port->port_ctx);
    mark_canvas_dirty(ctx, w->node);
    return JS_UNDEFINED;
}

JSValue js_c2d_begin_path(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    auto* w = static_cast<JsCanvas2DWrap*>(JS_GetOpaque(tv, vm->canvas2d_class_id));
    if (w != nullptr && w->port != nullptr && w->port->begin_path != nullptr) {
        w->port->begin_path(w->ctx_handle, w->port->port_ctx);
    }
    return JS_UNDEFINED;
}

JSValue js_c2d_move_to(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    auto* w = static_cast<JsCanvas2DWrap*>(JS_GetOpaque(tv, vm->canvas2d_class_id));
    if (w != nullptr && w->port != nullptr && w->port->move_to != nullptr) {
        double x = 0, y = 0; JS_ToFloat64(ctx, &x, argv[0]); JS_ToFloat64(ctx, &y, argv[1]);
        w->port->move_to(w->ctx_handle, static_cast<float>(x), static_cast<float>(y), w->port->port_ctx);
    }
    return JS_UNDEFINED;
}

JSValue js_c2d_line_to(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    auto* w = static_cast<JsCanvas2DWrap*>(JS_GetOpaque(tv, vm->canvas2d_class_id));
    if (w != nullptr && w->port != nullptr && w->port->line_to != nullptr) {
        double x = 0, y = 0; JS_ToFloat64(ctx, &x, argv[0]); JS_ToFloat64(ctx, &y, argv[1]);
        w->port->line_to(w->ctx_handle, static_cast<float>(x), static_cast<float>(y), w->port->port_ctx);
    }
    return JS_UNDEFINED;
}

JSValue js_c2d_arc(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 5) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    auto* w = static_cast<JsCanvas2DWrap*>(JS_GetOpaque(tv, vm->canvas2d_class_id));
    if (w != nullptr && w->port != nullptr && w->port->arc != nullptr) {
        double cx = 0, cy = 0, r = 0, sa = 0, ea = 0;
        JS_ToFloat64(ctx, &cx, argv[0]); JS_ToFloat64(ctx, &cy, argv[1]);
        JS_ToFloat64(ctx, &r, argv[2]); JS_ToFloat64(ctx, &sa, argv[3]); JS_ToFloat64(ctx, &ea, argv[4]);
        const bool ccw = (argc >= 6) && (JS_ToBool(ctx, argv[5]) > 0);
        w->port->arc(w->ctx_handle, static_cast<float>(cx), static_cast<float>(cy),
                     static_cast<float>(r), static_cast<float>(sa), static_cast<float>(ea), ccw,
                     w->port->port_ctx);
    }
    return JS_UNDEFINED;
}

JSValue js_c2d_close_path(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    auto* w = static_cast<JsCanvas2DWrap*>(JS_GetOpaque(tv, vm->canvas2d_class_id));
    if (w != nullptr && w->port != nullptr && w->port->close_path != nullptr) {
        w->port->close_path(w->ctx_handle, w->port->port_ctx);
    }
    return JS_UNDEFINED;
}

JSValue js_c2d_fill(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    auto* w = static_cast<JsCanvas2DWrap*>(JS_GetOpaque(tv, vm->canvas2d_class_id));
    if (w != nullptr && w->port != nullptr && w->port->fill_path != nullptr) {
        canvas_sync_styles(ctx, tv, w);
        w->port->fill_path(w->ctx_handle, w->fill_color, w->port->port_ctx);
        mark_canvas_dirty(ctx, w->node);
    }
    return JS_UNDEFINED;
}

JSValue js_c2d_stroke(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    auto* w = static_cast<JsCanvas2DWrap*>(JS_GetOpaque(tv, vm->canvas2d_class_id));
    if (w != nullptr && w->port != nullptr && w->port->stroke_path != nullptr) {
        canvas_sync_styles(ctx, tv, w);
        w->port->stroke_path(w->ctx_handle, w->stroke_color, w->line_width, w->port->port_ctx);
        mark_canvas_dirty(ctx, w->node);
    }
    return JS_UNDEFINED;
}

JSValue js_c2d_save(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    auto* w = static_cast<JsCanvas2DWrap*>(JS_GetOpaque(tv, vm->canvas2d_class_id));
    if (w != nullptr && w->port != nullptr && w->port->save != nullptr) w->port->save(w->ctx_handle, w->port->port_ctx);
    return JS_UNDEFINED;
}
JSValue js_c2d_restore(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    auto* w = static_cast<JsCanvas2DWrap*>(JS_GetOpaque(tv, vm->canvas2d_class_id));
    if (w != nullptr && w->port != nullptr && w->port->restore != nullptr) w->port->restore(w->ctx_handle, w->port->port_ctx);
    return JS_UNDEFINED;
}
JSValue js_c2d_translate(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    auto* w = static_cast<JsCanvas2DWrap*>(JS_GetOpaque(tv, vm->canvas2d_class_id));
    if (w != nullptr && w->port != nullptr && w->port->translate != nullptr) {
        double x = 0, y = 0; JS_ToFloat64(ctx, &x, argv[0]); JS_ToFloat64(ctx, &y, argv[1]);
        w->port->translate(w->ctx_handle, static_cast<float>(x), static_cast<float>(y), w->port->port_ctx);
    }
    return JS_UNDEFINED;
}
JSValue js_c2d_rotate(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    auto* w = static_cast<JsCanvas2DWrap*>(JS_GetOpaque(tv, vm->canvas2d_class_id));
    if (w != nullptr && w->port != nullptr && w->port->rotate != nullptr) {
        double a = 0; JS_ToFloat64(ctx, &a, argv[0]);
        w->port->rotate(w->ctx_handle, static_cast<float>(a), w->port->port_ctx);
    }
    return JS_UNDEFINED;
}
JSValue js_c2d_scale(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    auto* w = static_cast<JsCanvas2DWrap*>(JS_GetOpaque(tv, vm->canvas2d_class_id));
    if (w != nullptr && w->port != nullptr && w->port->scale != nullptr) {
        double x = 1, y = 1; JS_ToFloat64(ctx, &x, argv[0]); JS_ToFloat64(ctx, &y, argv[1]);
        w->port->scale(w->ctx_handle, static_cast<float>(x), static_cast<float>(y), w->port->port_ctx);
    }
    return JS_UNDEFINED;
}
JSValue js_c2d_fill_text(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 3) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    auto* w = static_cast<JsCanvas2DWrap*>(JS_GetOpaque(tv, vm->canvas2d_class_id));
    if (w != nullptr && w->port != nullptr && w->port->fill_text != nullptr) {
        canvas_sync_styles(ctx, tv, w);
        const std::string s = js_to_std_string(ctx, argv[0]);
        double x = 0, y = 0; JS_ToFloat64(ctx, &x, argv[1]); JS_ToFloat64(ctx, &y, argv[2]);
        w->port->fill_text(w->ctx_handle, s.data(), s.size(), static_cast<float>(x),
                           static_cast<float>(y), w->font_px, w->fill_color, w->port->port_ctx);
        mark_canvas_dirty(ctx, w->node);
    }
    return JS_UNDEFINED;
}

JSValue js_elem_get_context(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NULL;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    const std::string kind = js_to_std_string(ctx, argv[0]);
    if (kind != "2d" || vm == nullptr || vm->host.get_canvas_2d == nullptr) return JS_NULL;
    const GravityNodeId node = decode_node_opaque(this_val, vm->element_class_id);
    if (node == GRAVITY_NODE_INVALID) return JS_NULL;
    void* cctx = nullptr;
    const GravityCanvas2DPort* cport = vm->host.get_canvas_2d(node, &cctx, vm->host.host_ctx);
    if (cport == nullptr || cctx == nullptr) return JS_NULL;
    auto* w = new (std::nothrow) JsCanvas2DWrap{node, cport, cctx};
    if (w == nullptr) return JS_NULL;
    JSValue obj = JS_NewObjectClass(ctx, vm->canvas2d_class_id);
    JS_SetOpaque(obj, w);
    JS_SetPropertyStr(ctx, obj, "fillStyle", JS_NewString(ctx, "#000000"));
    JS_SetPropertyStr(ctx, obj, "strokeStyle", JS_NewString(ctx, "#000000"));
    JS_SetPropertyStr(ctx, obj, "lineWidth", JS_NewFloat64(ctx, 1.0));
    JS_SetPropertyStr(ctx, obj, "font", JS_NewString(ctx, "16px sans-serif"));
    return obj;
}

/* Native CSS inline style helper called by JS el.style Proxy */
JSValue js_native_set_inline_style(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 3) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    const GravityNodeId node = decode_node_opaque(argv[0], vm->element_class_id);
    if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_UNDEFINED;
    const std::string prop = js_to_std_string(ctx, argv[1]);
    const std::string val = js_to_std_string(ctx, argv[2]);
    GravityStrSpan cur{};
    std::string style_str;
    if (gravity_dom_element_get_attr(doc, node, GRAVITY_ATOM_ATTR_STYLE, &cur) &&
        cur.data != nullptr && cur.length > 0U) {
        style_str.assign(cur.data, cur.length);
        if (!style_str.empty() && style_str.back() != ';') style_str.push_back(';');
    }
    if (!prop.empty() && !val.empty()) {
        style_str.append(prop);
        style_str.push_back(':');
        style_str.append(val);
        style_str.push_back(';');
    }
    gravity_dom_element_set_attr(doc, node, GRAVITY_NS_NONE, GRAVITY_ATOM_INVALID,
                                 GRAVITY_ATOM_ATTR_STYLE, style_str.data(), style_str.size());
    gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_ALL);
    return JS_UNDEFINED;
}

/* ======================== Document, Window, Timers, URL, Text, Storage ======================== */

JSValue js_doc_write(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr || vm->host.document_write == nullptr) return JS_UNDEFINED;
    std::string combined;
    for (int i = 0; i < argc; ++i) combined.append(js_to_std_string(ctx, argv[i]));
    (void)vm->host.document_write(combined.data(), combined.size(), vm->host.host_ctx);
    return JS_UNDEFINED;
}

JSValue js_doc_open(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm != nullptr && vm->host.document_open != nullptr) (void)vm->host.document_open(vm->host.host_ctx);
    return JS_UNDEFINED;
}

JSValue js_doc_close(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm != nullptr && vm->host.document_close != nullptr) (void)vm->host.document_close(vm->host.host_ctx);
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

JSValue js_doc_query_selector_all(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NewArray(ctx);
    QuickJsVmState* vm = vm_from_ctx(ctx);
    return query_all_to_js_array(ctx, get_host_doc(vm), GRAVITY_NODE_INVALID, js_to_std_string(ctx, argv[0]));
}

JSValue js_doc_get_element_by_id(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NULL;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    if (doc == nullptr) return JS_NULL;
    const std::string target_id = js_to_std_string(ctx, argv[0]);
    const GravityNodeId doc_root = gravity_document_root(doc);
    const size_t n = gravity_document_node_count(doc);
    for (size_t i = 1U; i <= n; ++i) {
        const GravityNodeId nid = static_cast<GravityNodeId>(i);
        if (gravity_dom_node_kind(doc, nid) != GRAVITY_NODE_ELEMENT) continue;
        if (gravity_dom_tree_root(doc, nid) != doc_root) continue;
        GravityStrSpan idsp{};
        if (gravity_dom_element_get_attr(doc, nid, GRAVITY_ATOM_ATTR_ID, &idsp) &&
            std::string_view(idsp.data, idsp.length) == target_id) {
            return make_element_js(ctx, nid);
        }
    }
    return JS_NULL;
}

JSValue js_doc_create_element(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NULL;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    if (doc == nullptr) return JS_NULL;
    const std::string tag = js_to_std_string(ctx, argv[0]);
    const GravityAtom a = gravity_atom_intern_ascii_lower(gravity_document_atoms(doc), tag.data(), tag.size());
    const GravityNodeId el = gravity_dom_create_element(doc, GRAVITY_NS_HTML, a);
    upgrade_node_if_custom(vm, doc, el);
    return make_element_js(ctx, el);
}

/* ---------- CustomElementRegistry & DOMParser / XMLSerializer ---------- */
JSValue js_custom_elements_define(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2 || !JS_IsFunction(ctx, argv[1])) {
        return JS_ThrowTypeError(ctx, "customElements.define(name, ctor) requires function ctor");
    }
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr) return JS_UNDEFINED;
    std::string name = js_to_std_string(ctx, argv[0]);
    for (char& ch : name) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (!is_valid_custom_element_name(name)) {
        return JS_ThrowSyntaxError(ctx, "Invalid custom element name");
    }
    if (vm->custom_elements.contains(name)) {
        return JS_ThrowTypeError(ctx, "NotSupportedError: custom element already defined");
    }
    JsCustomElementDef def;
    def.tag_lower = name;
    def.ctor = JS_DupValue(ctx, argv[1]);
    JSValue obs_val = JS_GetPropertyStr(ctx, argv[1], "observedAttributes");
    if (JS_IsArray(obs_val)) {
        JSValue len_v = JS_GetPropertyStr(ctx, obs_val, "length");
        uint32_t olen = 0U;
        (void)JS_ToUint32(ctx, &olen, len_v);
        JS_FreeValue(ctx, len_v);
        for (uint32_t i = 0U; i < olen; ++i) {
            JSValue item = JS_GetPropertyUint32(ctx, obs_val, i);
            std::string s = js_to_std_string(ctx, item);
            for (char& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            if (!s.empty()) def.observed_attributes.push_back(std::move(s));
            JS_FreeValue(ctx, item);
        }
    }
    JS_FreeValue(ctx, obs_val);

    auto existing = std::move(vm->custom_elements[name]);
    def.when_defined_resolvers = std::move(existing.when_defined_resolvers);
    vm->custom_elements[name] = std::move(def);

    GravityDocument* doc = get_host_doc(vm);
    if (doc != nullptr) {
        const size_t n = gravity_document_node_count(doc);
        for (size_t i = 1U; i <= n; ++i) {
            const GravityNodeId nid = static_cast<GravityNodeId>(i);
            if (gravity_dom_node_kind(doc, nid) != GRAVITY_NODE_ELEMENT) continue;
            const GravityStrSpan sp = gravity_dom_node_tag_name(doc, nid);
            if (sp.data == nullptr) continue;
            std::string tl(sp.data, sp.length);
            for (char& ch : tl) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            if (tl == name && is_node_connected_doc(doc, nid)) {
                upgrade_node_if_custom(vm, doc, nid);
                invoke_custom_reaction(vm, nid, "connectedCallback", 0, nullptr);
            }
        }
    }

    auto& stored = vm->custom_elements[name];
    for (JSValue res_fn : stored.when_defined_resolvers) {
        JSValue arg = JS_DupValue(ctx, stored.ctor);
        JSValue r = JS_Call(ctx, res_fn, JS_UNDEFINED, 1, &arg);
        if (JS_IsException(r)) record_js_exception(vm);
        JS_FreeValue(ctx, r);
        JS_FreeValue(ctx, arg);
        JS_FreeValue(ctx, res_fn);
    }
    stored.when_defined_resolvers.clear();
    pump_microtasks(vm);
    return JS_UNDEFINED;
}

JSValue js_custom_elements_get(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr) return JS_UNDEFINED;
    std::string name = js_to_std_string(ctx, argv[0]);
    for (char& ch : name) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    auto it = vm->custom_elements.find(name);
    if (it == vm->custom_elements.end() || JS_IsUndefined(it->second.ctor)) return JS_UNDEFINED;
    return JS_DupValue(ctx, it->second.ctor);
}

JSValue js_custom_elements_when_defined(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_ThrowTypeError(ctx, "whenDefined requires name");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    std::string name = js_to_std_string(ctx, argv[0]);
    for (char& ch : name) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    JSValue resolvers[2]{JS_UNDEFINED, JS_UNDEFINED};
    JSValue p = JS_NewPromiseCapability(ctx, resolvers);
    if (JS_IsException(p)) return p;
    if (!is_valid_custom_element_name(name)) {
        JSValue err = JS_NewError(ctx);
        JSValue r = JS_Call(ctx, resolvers[1], JS_UNDEFINED, 1, &err);
        JS_FreeValue(ctx, r);
        JS_FreeValue(ctx, err);
        JS_FreeValue(ctx, resolvers[0]);
        JS_FreeValue(ctx, resolvers[1]);
        return p;
    }
    auto it = vm->custom_elements.find(name);
    if (it != vm->custom_elements.end() && !JS_IsUndefined(it->second.ctor)) {
        JSValue arg = JS_DupValue(ctx, it->second.ctor);
        JSValue r = JS_Call(ctx, resolvers[0], JS_UNDEFINED, 1, &arg);
        JS_FreeValue(ctx, r);
        JS_FreeValue(ctx, arg);
        JS_FreeValue(ctx, resolvers[0]);
    } else {
        vm->custom_elements[name].when_defined_resolvers.push_back(resolvers[0]);
    }
    JS_FreeValue(ctx, resolvers[1]);
    return p;
}

JSValue js_custom_el_alloc_for_tag(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NULL;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    if (doc == nullptr) return JS_NULL;
    JSValue ctor = argv[0];
    for (const auto& [tag_nm, def] : vm->custom_elements) {
        if (JS_VALUE_GET_PTR(def.ctor) == JS_VALUE_GET_PTR(ctor)) {
            const GravityAtom a = gravity_atom_intern_ascii_lower(
                gravity_document_atoms(doc), tag_nm.data(), tag_nm.size());
            const GravityNodeId el = gravity_dom_create_element(doc, GRAVITY_NS_HTML, a);
            JSValue raw = JS_NewObjectClass(ctx, vm->element_class_id);
            if (JS_IsException(raw)) return raw;
            JS_SetOpaque(raw, encode_node_opaque(el));
            JSValue proto = JS_GetPropertyStr(ctx, ctor, "prototype");
            if (JS_IsObject(proto)) (void)JS_SetPrototype(ctx, raw, proto);
            JS_FreeValue(ctx, proto);
            vm->custom_wrappers[el] = JS_DupValue(ctx, raw);
            vm->upgraded_custom_nodes.insert(el);
            return raw;
        }
    }
    return JS_NULL;
}

void detached_doc_finalizer(JSRuntime*, JSValue val) {
    JSClassID cid = 0U;
    void* p = JS_GetAnyOpaque(val, &cid);
    auto* w = static_cast<JsDetachedDocWrap*>(p);
    if (w != nullptr) {
        if (w->doc != nullptr) gravity_document_destroy(w->doc);
        delete w;
    }
}

void detached_elem_finalizer(JSRuntime*, JSValue val) {
    JSClassID cid = 0U;
    void* p = JS_GetAnyOpaque(val, &cid);
    delete static_cast<JsDetachedElemWrap*>(p);
}

JSValue make_detached_elem_js(JSContext* ctx, GravityDocument* ddoc, GravityNodeId node) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr || ddoc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NULL;
    JSValue obj = JS_NewObjectClass(ctx, vm->detached_elem_class_id);
    if (JS_IsException(obj)) return obj;
    JS_SetOpaque(obj, new JsDetachedElemWrap{ddoc, node});
    return obj;
}

JSValue js_detached_elem_tag(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    auto* w = static_cast<JsDetachedElemWrap*>(JS_GetOpaque(this_val, vm->detached_elem_class_id));
    if (w == nullptr || w->doc == nullptr) return JS_NewString(ctx, "");
    const GravityStrSpan sp = gravity_dom_node_tag_name(w->doc, w->node);
    std::string up(sp.data != nullptr ? sp.data : "", sp.length);
    for (char& ch : up) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    return JS_NewStringLen(ctx, up.data(), up.size());
}

JSValue js_detached_elem_text(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    auto* w = static_cast<JsDetachedElemWrap*>(JS_GetOpaque(this_val, vm->detached_elem_class_id));
    if (w == nullptr || w->doc == nullptr) return JS_NewString(ctx, "");
    const std::string t = collect_node_text(w->doc, w->node);
    return JS_NewStringLen(ctx, t.data(), t.size());
}

JSValue js_detached_elem_get_attr(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NULL;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    auto* w = static_cast<JsDetachedElemWrap*>(JS_GetOpaque(this_val, vm->detached_elem_class_id));
    if (w == nullptr || w->doc == nullptr) return JS_NULL;
    GravityStrSpan val{};
    if (!elem_get_attr_ci(w->doc, w->node, js_to_std_string(ctx, argv[0]), &val)) return JS_NULL;
    return JS_NewStringLen(ctx, val.data != nullptr ? val.data : "", val.length);
}

JSValue js_detached_doc_qs(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NULL;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    auto* w = static_cast<JsDetachedDocWrap*>(JS_GetOpaque(this_val, vm->detached_doc_class_id));
    if (w == nullptr || w->doc == nullptr) return JS_NULL;
    const std::string s = js_to_std_string(ctx, argv[0]);
    GravityCssSelectorList* sel = nullptr;
    if (gravity_css_parse_selector(s.data(), s.size(), nullptr, &sel) != GRAVITY_OK || sel == nullptr) {
        return JS_NULL;
    }
    const GravityNodeId found = gravity_css_query_selector(sel, w->doc, gravity_document_root(w->doc));
    gravity_css_selector_destroy(sel);
    return make_detached_elem_js(ctx, w->doc, found);
}

JSValue js_detached_doc_el(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    auto* w = static_cast<JsDetachedDocWrap*>(JS_GetOpaque(this_val, vm->detached_doc_class_id));
    return (w != nullptr && w->doc != nullptr)
               ? make_detached_elem_js(ctx, w->doc, gravity_document_element(w->doc))
               : JS_NULL;
}

JSValue js_dom_parser_ctor(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    JSValue obj = JS_NewObject(ctx);
    auto parse_fn = [](JSContext* c, JSValueConst, int argc, JSValueConst* argv) -> JSValue {
        if (argc < 2) return JS_ThrowTypeError(c, "DOMParser.parseFromString requires (str, type)");
        QuickJsVmState* vm = vm_from_ctx(c);
        const std::string src = js_to_std_string(c, argv[0]);
        const std::string mime = js_to_std_string(c, argv[1]);
        if (mime != "text/html" && mime != "text/xml" && mime != "application/xml" &&
            mime != "application/xhtml+xml" && mime != "image/svg+xml") {
            return JS_ThrowTypeError(c, "Unsupported DOMParser MIME type");
        }
        GravityDocument* parsed = nullptr;
        if (gravity_html_parse_utf8(src.data(), src.size(), nullptr, &parsed) != GRAVITY_OK ||
            parsed == nullptr) {
            return JS_NULL;
        }
        JSValue d = JS_NewObjectClass(c, vm->detached_doc_class_id);
        JS_SetOpaque(d, new JsDetachedDocWrap{vm, parsed});
        return d;
    };
    JS_SetPropertyStr(ctx, obj, "parseFromString",
                      JS_NewCFunction(ctx, parse_fn, "parseFromString", 2));
    return obj;
}

JSValue js_xml_serializer_ctor(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    JSValue obj = JS_NewObject(ctx);
    auto ser_fn = [](JSContext* c, JSValueConst, int argc, JSValueConst* argv) -> JSValue {
        if (argc < 1) return JS_NewString(c, "");
        QuickJsVmState* vm = vm_from_ctx(c);
        GravityDocument* doc = nullptr;
        GravityNodeId node = GRAVITY_NODE_INVALID;
        if (auto* dw = static_cast<JsDetachedDocWrap*>(
                JS_GetOpaque(argv[0], vm->detached_doc_class_id))) {
            doc = dw->doc;
            node = gravity_document_root(doc);
        } else if (auto* ew = static_cast<JsDetachedElemWrap*>(
                       JS_GetOpaque(argv[0], vm->detached_elem_class_id))) {
            doc = ew->doc;
            node = ew->node;
        } else {
            doc = get_host_doc(vm);
            node = decode_node_opaque(argv[0], vm->element_class_id);
        }
        if (doc == nullptr || node == GRAVITY_NODE_INVALID) return JS_NewString(c, "");
        GravityOwnedBuffer buf{};
        if (gravity_html_serialize(doc, node, nullptr, &buf) != GRAVITY_OK) {
            gravity_owned_buffer_free(&buf);
            return JS_NewString(c, "");
        }
        JSValue res = JS_NewStringLen(
            c, buf.data != nullptr ? reinterpret_cast<const char*>(buf.data) : "", buf.length);
        gravity_owned_buffer_free(&buf);
        return res;
    };
    JS_SetPropertyStr(ctx, obj, "serializeToString",
                      JS_NewCFunction(ctx, ser_fn, "serializeToString", 1));
    return obj;
}

JSValue js_doc_create_text_node(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    if (doc == nullptr) return JS_NULL;
    const std::string s = argc >= 1 ? js_to_std_string(ctx, argv[0]) : std::string{};
    return make_element_js(ctx, gravity_dom_create_text(doc, s.data(), s.size()));
}

JSValue js_doc_create_fragment(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    return doc != nullptr ? make_element_js(ctx, gravity_dom_create_fragment(doc)) : JS_NULL;
}

JSValue js_doc_add_event_listener(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    if (doc == nullptr) return JS_UNDEFINED;
    bool cap = false, once = false;
    parse_listener_opts(ctx, argc, argv, cap, once);
    (void)register_js_listener(vm, gravity_document_root(doc), js_to_std_string(ctx, argv[0]), argv[1], cap, once);
    return JS_UNDEFINED;
}

JSValue js_doc_dispatch_event(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    if (doc == nullptr) return JS_FALSE;
    JSValue root_js = make_element_js(ctx, gravity_document_root(doc));
    JSValue r = js_elem_dispatch_event(ctx, root_js, argc, argv);
    JS_FreeValue(ctx, root_js);
    return r;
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

JSValue js_doc_get_elem(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    return doc != nullptr ? make_element_js(ctx, gravity_document_element(doc)) : JS_NULL;
}

JSValue js_doc_body_single(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    if (doc == nullptr) return JS_NULL;
    GravityCssSelectorList* sel = nullptr;
    GravityNodeId body = GRAVITY_NODE_INVALID;
    if (gravity_css_parse_selector("body", 4U, nullptr, &sel) == GRAVITY_OK && sel != nullptr) {
        body = gravity_css_query_selector(sel, doc, GRAVITY_NODE_INVALID);
        gravity_css_selector_destroy(sel);
    }
    return make_element_js(ctx, body);
}

JSValue js_doc_active_element(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr || vm->host.get_focus_node == nullptr) return JS_NULL;
    return make_element_js(ctx, vm->host.get_focus_node(vm->host.host_ctx));
}

JSValue js_doc_get_cookie(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    return JS_NewStringLen(ctx, vm->document_cookie.data(), vm->document_cookie.size());
}

JSValue js_doc_set_cookie(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    const std::string line = js_to_std_string(ctx, argv[0]);
    const size_t sc = line.find(';');
    const std::string kv = (sc != std::string::npos) ? line.substr(0U, sc) : line;
    if (!kv.empty()) {
        if (!vm->document_cookie.empty()) vm->document_cookie.append("; ");
        vm->document_cookie.append(kv);
    }
    return JS_UNDEFINED;
}

/* ---------- Timers, rAF, microtasks, performance, scroll, getComputedStyle ---------- */

uint32_t alloc_js_callback(QuickJsVmState* vm, JSValueConst fn, int argc, JSValueConst* argv, int arg_start, bool repeat) {
    if (vm == nullptr || !JS_IsFunction(vm->ctx, fn) ||
        vm->callbacks.size() >= static_cast<size_t>(GRAVITY_EVENT_LOOP_MAX_TIMERS)) {
        return 0U;
    }
    const uint32_t cb_id = vm->next_cb_id++;
    JsCallbackEntry entry{};
    entry.fn = JS_DupValue(vm->ctx, fn);
    entry.repeat = repeat;
    for (int i = arg_start; i < argc; ++i) entry.bound_args.push_back(JS_DupValue(vm->ctx, argv[i]));
    vm->callbacks.emplace(cb_id, std::move(entry));
    return cb_id;
}

JSValue js_set_timer_impl(JSContext* ctx, int argc, JSValueConst* argv, bool repeat) {
    if (argc < 1 || !JS_IsFunction(ctx, argv[0])) return JS_NewInt32(ctx, 0);
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr || vm->host.set_timer == nullptr) return JS_NewInt32(ctx, 0);
    double ms_d = 0.0;
    if (argc >= 2) (void)JS_ToFloat64(ctx, &ms_d, argv[1]);
    const uint64_t delay = ms_d > 0.0 ? static_cast<uint64_t>(ms_d) : 0ULL;
    const uint32_t cb_id = alloc_js_callback(vm, argv[0], argc, argv, 2, repeat);
    if (cb_id == 0U) return JS_NewInt32(ctx, 0);
    const uint32_t tid = vm->host.set_timer(delay, repeat, cb_id, vm->host.host_ctx);
    if (tid == 0U) {
        if (auto it = vm->callbacks.find(cb_id); it != vm->callbacks.end()) {
            JS_FreeValue(ctx, it->second.fn);
            for (JSValue v : it->second.bound_args) JS_FreeValue(ctx, v);
            vm->callbacks.erase(it);
        }
    }
    return JS_NewUint32(ctx, tid);
}

JSValue js_set_timeout(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    return js_set_timer_impl(ctx, argc, argv, false);
}
JSValue js_set_interval(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    return js_set_timer_impl(ctx, argc, argv, true);
}
JSValue js_clear_timer(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    uint32_t tid = 0U;
    if (vm != nullptr && vm->host.clear_timer != nullptr && JS_ToUint32(ctx, &tid, argv[0]) == 0 && tid > 0U) {
        vm->host.clear_timer(tid, vm->host.host_ctx);
    }
    return JS_UNDEFINED;
}

JSValue js_request_animation_frame(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1 || !JS_IsFunction(ctx, argv[0])) return JS_NewInt32(ctx, 0);
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr || vm->host.request_animation_frame == nullptr) return JS_NewInt32(ctx, 0);
    const uint32_t cb_id = alloc_js_callback(vm, argv[0], 0, nullptr, 0, false);
    if (cb_id == 0U) return JS_NewInt32(ctx, 0);
    return JS_NewUint32(ctx, vm->host.request_animation_frame(cb_id, vm->host.host_ctx));
}

JSValue js_cancel_animation_frame(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    uint32_t rid = 0U;
    if (vm != nullptr && vm->host.cancel_animation_frame != nullptr &&
        JS_ToUint32(ctx, &rid, argv[0]) == 0 && rid > 0U) {
        vm->host.cancel_animation_frame(rid, vm->host.host_ctx);
    }
    return JS_UNDEFINED;
}

JSValue js_queue_microtask(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1 || !JS_IsFunction(ctx, argv[0])) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr || vm->host.queue_microtask == nullptr) return JS_UNDEFINED;
    const uint32_t cb_id = alloc_js_callback(vm, argv[0], 0, nullptr, 0, false);
    if (cb_id != 0U) vm->host.queue_microtask(cb_id, vm->host.host_ctx);
    return JS_UNDEFINED;
}

JSValue js_perf_now(JSContext* ctx, JSValueConst, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    const uint64_t ms = (vm != nullptr && vm->host.now_ms != nullptr) ? vm->host.now_ms(vm->host.host_ctx) : 0ULL;
    return JS_NewFloat64(ctx, static_cast<double>(ms));
}

JSValue js_scroll_to(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_UNDEFINED;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    double x = 0.0, y = 0.0;
    JS_ToFloat64(ctx, &x, argv[0]); JS_ToFloat64(ctx, &y, argv[1]);
    if (vm != nullptr && vm->host.scroll_to != nullptr) {
        vm->host.scroll_to(static_cast<float>(x), static_cast<float>(y), vm->host.host_ctx);
    }
    return JS_UNDEFINED;
}

JSValue js_get_computed_style(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NewObject(ctx);
    QuickJsVmState* vm = vm_from_ctx(ctx);
    const GravityNodeId node = decode_node_opaque(argv[0], vm->element_class_id);
    std::string css_text;
    if (vm != nullptr && vm->host.get_computed_style_text != nullptr && node != GRAVITY_NODE_INVALID) {
        std::vector<char> buf(kComputedStyleBufSize, '\0');
        size_t out_len = 0U;
        if (vm->host.get_computed_style_text(node, buf.data(), buf.size(), &out_len, vm->host.host_ctx)) {
            css_text.assign(buf.data(), out_len);
        }
    }
    JSValue obj = JS_NewObject(ctx);
    size_t pos = 0U;
    while (pos < css_text.size()) {
        size_t semi = css_text.find(';', pos);
        if (semi == std::string::npos) semi = css_text.size();
        const std::string_view decl(css_text.data() + pos, semi - pos);
        const size_t col = decl.find(':');
        if (col != std::string_view::npos) {
            std::string_view k = decl.substr(0U, col);
            std::string_view v = decl.substr(col + 1U);
            while (!k.empty() && k.front() == ' ') k.remove_prefix(1U);
            while (!v.empty() && v.front() == ' ') v.remove_prefix(1U);
            while (!v.empty() && v.back() == ' ') v.remove_suffix(1U);
            if (!k.empty()) {
                std::string kstr(k);
                JS_SetPropertyStr(ctx, obj, kstr.c_str(), JS_NewStringLen(ctx, v.data(), v.size()));
            }
        }
        pos = semi + 1U;
    }
    auto gpv = [](JSContext* c, JSValueConst tv, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1) return JS_NewString(c, "");
        const std::string key = js_to_std_string(c, av[0]);
        JSValue v = JS_GetPropertyStr(c, tv, key.c_str());
        if (JS_IsUndefined(v)) { JS_FreeValue(c, v); return JS_NewString(c, ""); }
        return v;
    };
    JS_SetPropertyStr(ctx, obj, "getPropertyValue", JS_NewCFunction(ctx, gpv, "getPropertyValue", 1));
    return obj;
}

/* ---------- Fetch (Async-first + tick drained cleanly) ---------- */

JSValue build_fetch_response_obj(JSContext* ctx, uint16_t status, const uint8_t* body, size_t len) {
    JSValue resp_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, resp_obj, "status", JS_NewInt32(ctx, static_cast<int32_t>(status)));
    JS_SetPropertyStr(ctx, resp_obj, "ok",
                      JS_NewBool(ctx, status >= kHttpOkMin && status <= kHttpOkMax));
    JS_SetPropertyStr(ctx, resp_obj, "_bodyText",
                      JS_NewStringLen(ctx, body != nullptr ? reinterpret_cast<const char*>(body) : "", len));
    auto text_fn = [](JSContext* c, JSValueConst this_v, int, JSValueConst*) -> JSValue {
        JSValue rf[2] = {JS_UNDEFINED, JS_UNDEFINED};
        JSValue p = JS_NewPromiseCapability(c, rf);
        JSValue b = JS_GetPropertyStr(c, this_v, "_bodyText");
        JSValue r = JS_Call(c, rf[0], JS_UNDEFINED, 1, &b);
        JS_FreeValue(c, r); JS_FreeValue(c, b);
        JS_FreeValue(c, rf[0]); JS_FreeValue(c, rf[1]);
        return p;
    };
    auto json_clean = [](JSContext* c, JSValueConst this_v, int, JSValueConst*) -> JSValue {
        JSValue rf[2] = {JS_UNDEFINED, JS_UNDEFINED};
        JSValue p = JS_NewPromiseCapability(c, rf);
        JSValue b = JS_GetPropertyStr(c, this_v, "_bodyText");
        const std::string raw = js_to_std_string(c, b);
        JS_FreeValue(c, b);
        JSValue parsed = JS_ParseJSON(c, raw.data(), raw.size(), "<fetch-json>");
        if (JS_IsException(parsed)) {
            JSValue exc = JS_GetException(c);
            JSValue r = JS_Call(c, rf[1], JS_UNDEFINED, 1, &exc);
            JS_FreeValue(c, r); JS_FreeValue(c, exc);
        } else {
            JSValue r = JS_Call(c, rf[0], JS_UNDEFINED, 1, &parsed);
            JS_FreeValue(c, r);
        }
        JS_FreeValue(c, parsed);
        JS_FreeValue(c, rf[0]); JS_FreeValue(c, rf[1]);
        return p;
    };
    JS_SetPropertyStr(ctx, resp_obj, "text", JS_NewCFunction(ctx, text_fn, "text", 0));
    JS_SetPropertyStr(ctx, resp_obj, "json", JS_NewCFunction(ctx, json_clean, "json", 0));
    return resp_obj;
}

JSValue js_global_fetch(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    JSValue resolving[2] = {JS_UNDEFINED, JS_UNDEFINED};
    JSValue promise = JS_NewPromiseCapability(ctx, resolving);
    if (JS_IsException(promise)) return promise;

    auto reject_str = [&](const char* reason) -> JSValue {
        JSValue err = JS_NewString(ctx, reason);
        JSValue res = JS_Call(ctx, resolving[1], JS_UNDEFINED, 1, &err);
        JS_FreeValue(ctx, res); JS_FreeValue(ctx, err);
        JS_FreeValue(ctx, resolving[0]); JS_FreeValue(ctx, resolving[1]);
        return promise;
    };

    if (argc < 1 || vm == nullptr) return reject_str("fetch not available");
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

    if (vm->host.begin_async_fetch != nullptr) {
        const uint32_t f_id = vm->next_cb_id++;
        vm->pending_fetches.emplace(f_id, JsPendingFetch{resolving[0], resolving[1]});
        const GravityStatus st = vm->host.begin_async_fetch(
            url_str.data(), url_str.size(), method.data(), method.size(),
            reinterpret_cast<const uint8_t*>(req_body.data()), req_body.size(), f_id, vm->host.host_ctx);
        if (st == GRAVITY_OK) return promise;
        vm->pending_fetches.erase(f_id);
        return reject_str(gravity_status_string(st));
    }
    if (vm->host.fetch_url == nullptr) return reject_str("fetch not available");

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
    JSValue resp_obj = build_fetch_response_obj(ctx, status, resp_buf.data, resp_buf.length);
    gravity_owned_buffer_free(&resp_buf);
    JSValue call_res = JS_Call(ctx, resolving[0], JS_UNDEFINED, 1, &resp_obj);
    JS_FreeValue(ctx, call_res); JS_FreeValue(ctx, resp_obj);
    JS_FreeValue(ctx, resolving[0]); JS_FreeValue(ctx, resolving[1]);
    return promise;
}

/* ---------- Console, Storage, Base64, Encoding, URL, MutationObserver, WASM, WS ---------- */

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

JSValue js_btoa(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NewString(ctx, "");
    static constexpr char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const std::string s = js_to_std_string(ctx, argv[0]);
    std::string out;
    for (size_t i = 0U; i < s.size(); i += 3U) {
        const uint32_t b0 = static_cast<uint8_t>(s[i]);
        const uint32_t b1 = (i + 1U < s.size()) ? static_cast<uint8_t>(s[i + 1U]) : 0U;
        const uint32_t b2 = (i + 2U < s.size()) ? static_cast<uint8_t>(s[i + 2U]) : 0U;
        const uint32_t tri = (b0 << 16U) | (b1 << 8U) | b2;
        out.push_back(kB64[(tri >> 18U) & 63U]);
        out.push_back(kB64[(tri >> 12U) & 63U]);
        out.push_back((i + 1U < s.size()) ? kB64[(tri >> 6U) & 63U] : '=');
        out.push_back((i + 2U < s.size()) ? kB64[tri & 63U] : '=');
    }
    return JS_NewStringLen(ctx, out.data(), out.size());
}

JSValue js_atob(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NewString(ctx, "");
    const std::string in = js_to_std_string(ctx, argv[0]);
    auto dval = [](char c) noexcept -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return 26 + (c - 'a');
        if (c >= '0' && c <= '9') return 52 + (c - '0');
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    std::string out;
    uint32_t val = 0U; int bits = -8;
    for (const char c : in) {
        if (c == '=') break;
        const int d = dval(c);
        if (d < 0) continue;
        val = (val << 6U) + static_cast<uint32_t>(d);
        bits += 6;
        if (bits >= 0) { out.push_back(static_cast<char>((val >> bits) & 0xFFU)); bits -= 8; }
    }
    return JS_NewStringLen(ctx, out.data(), out.size());
}

JSValue js_text_encode(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    const std::string s = argc >= 1 ? js_to_std_string(ctx, argv[0]) : std::string{};
    return JS_NewUint8ArrayCopy(ctx, reinterpret_cast<const uint8_t*>(s.data()), s.size());
}

JSValue js_text_decode(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_NewString(ctx, "");
    size_t sz = 0U;
    const uint8_t* ptr = JS_GetUint8Array(ctx, &sz, argv[0]);
    if (ptr == nullptr) ptr = JS_GetArrayBuffer(ctx, &sz, argv[0]);
    if (ptr == nullptr || sz == 0U) return JS_NewString(ctx, "");
    JSValue enc_v = JS_GetPropertyStr(ctx, tv, "encoding");
    const std::string enc_name = js_to_std_string(ctx, enc_v);
    JS_FreeValue(ctx, enc_v);
    GravityEncodingId eid = gravity_encoding_from_label(enc_name.data(), enc_name.size());
    if (eid == GRAVITY_ENC_UNKNOWN) eid = GRAVITY_ENC_UTF8;
    GravityOwnedBuffer buf{};
    if (gravity_decode_all_to_utf8(eid, GRAVITY_DECODE_REPLACEMENT, ptr, sz, nullptr, &buf) != GRAVITY_OK) {
        gravity_owned_buffer_free(&buf);
        return JS_NewString(ctx, "");
    }
    JSValue res = JS_NewStringLen(
        ctx, buf.data != nullptr ? reinterpret_cast<const char*>(buf.data) : "", buf.length);
    gravity_owned_buffer_free(&buf);
    return res;
}

void url_finalizer(JSRuntime*, JSValue val) {
    JSClassID cid = 0U;
    auto* w = static_cast<JsUrlWrap*>(JS_GetAnyOpaque(val, &cid));
    if (w != nullptr) { gravity_url_destroy(w->url); delete w; }
}

JSValue js_url_ctor(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_ThrowTypeError(ctx, "URL requires input");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    const std::string inp = js_to_std_string(ctx, argv[0]);
    GravityUrl* base_u = nullptr;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        const std::string bs = js_to_std_string(ctx, argv[1]);
        (void)gravity_url_parse(bs.data(), bs.size(), nullptr, nullptr, &base_u);
    }
    GravityUrl* parsed = nullptr;
    const GravityStatus st = gravity_url_parse(inp.data(), inp.size(), base_u, nullptr, &parsed);
    gravity_url_destroy(base_u);
    if (st != GRAVITY_OK || parsed == nullptr) return JS_ThrowTypeError(ctx, "Invalid URL");
    JSValue obj = JS_NewObjectClass(ctx, vm->url_class_id);
    JS_SetOpaque(obj, new JsUrlWrap{parsed});
    auto set_sp = [&](const char* k, GravityStrSpan sp) {
        JS_SetPropertyStr(ctx, obj, k, JS_NewStringLen(ctx, sp.data ? sp.data : "", sp.length));
    };
    set_sp("href", gravity_url_href(parsed));
    set_sp("protocol", gravity_url_scheme(parsed));
    set_sp("host", gravity_url_host(parsed));
    set_sp("hostname", gravity_url_hostname(parsed));
    set_sp("pathname", gravity_url_pathname(parsed));
    set_sp("search", gravity_url_search(parsed));
    set_sp("hash", gravity_url_hash(parsed));
    const uint16_t prt = gravity_url_port(parsed);
    const std::string prt_s = gravity_url_has_port(parsed) ? std::to_string(prt) : std::string{};
    JS_SetPropertyStr(ctx, obj, "port", JS_NewStringLen(ctx, prt_s.data(), prt_s.size()));
    return obj;
}

void params_finalizer(JSRuntime*, JSValue val) {
    JSClassID cid = 0U;
    auto* w = static_cast<JsParamsWrap*>(JS_GetAnyOpaque(val, &cid));
    if (w != nullptr) { gravity_url_search_params_destroy(w->params); delete w; }
}

JSValue js_params_ctor(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    const std::string q = argc >= 1 ? js_to_std_string(ctx, argv[0]) : std::string{};
    const char* qp = (!q.empty() && q[0] == '?') ? (q.data() + 1U) : q.data();
    const size_t ql = (!q.empty() && q[0] == '?') ? (q.size() - 1U) : q.size();
    GravityUrlSearchParams* p = gravity_url_search_params_create(qp, ql, nullptr);
    if (p == nullptr) return JS_ThrowTypeError(ctx, "OOM");
    JSValue obj = JS_NewObjectClass(ctx, vm->params_class_id);
    JS_SetOpaque(obj, new JsParamsWrap{p});
    auto p_get = [](JSContext* c, JSValueConst tv, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1) return JS_NULL;
        auto* vm2 = vm_from_ctx(c);
        auto* pw = static_cast<JsParamsWrap*>(JS_GetOpaque(tv, vm2->params_class_id));
        if (pw == nullptr) return JS_NULL;
        const std::string nm = js_to_std_string(c, av[0]);
        GravityStrSpan sp{};
        if (!gravity_url_search_params_get(pw->params, nm.data(), nm.size(), &sp)) return JS_NULL;
        return JS_NewStringLen(c, sp.data ? sp.data : "", sp.length);
    };
    auto p_set = [](JSContext* c, JSValueConst tv, int ac, JSValueConst* av) -> JSValue {
        if (ac < 2) return JS_UNDEFINED;
        auto* vm2 = vm_from_ctx(c);
        auto* pw = static_cast<JsParamsWrap*>(JS_GetOpaque(tv, vm2->params_class_id));
        if (pw == nullptr) return JS_UNDEFINED;
        const std::string nm = js_to_std_string(c, av[0]);
        const std::string val = js_to_std_string(c, av[1]);
        gravity_url_search_params_set(pw->params, nm.data(), nm.size(), val.data(), val.size());
        return JS_UNDEFINED;
    };
    auto p_str = [](JSContext* c, JSValueConst tv, int, JSValueConst*) -> JSValue {
        auto* vm2 = vm_from_ctx(c);
        auto* pw = static_cast<JsParamsWrap*>(JS_GetOpaque(tv, vm2->params_class_id));
        if (pw == nullptr) return JS_NewString(c, "");
        GravityOwnedBuffer ob{};
        gravity_url_search_params_to_string(pw->params, nullptr, &ob);
        JSValue r = JS_NewStringLen(c, ob.data ? reinterpret_cast<const char*>(ob.data) : "", ob.length);
        gravity_owned_buffer_free(&ob);
        return r;
    };
    JS_SetPropertyStr(ctx, obj, "get", JS_NewCFunction(ctx, p_get, "get", 1));
    JS_SetPropertyStr(ctx, obj, "set", JS_NewCFunction(ctx, p_set, "set", 2));
    JS_SetPropertyStr(ctx, obj, "toString", JS_NewCFunction(ctx, p_str, "toString", 0));
    return obj;
}

void mo_finalizer(JSRuntime* rt, JSValue val) {
    JSClassID cid = 0U;
    auto* w = static_cast<JsMutationObserverWrap*>(JS_GetAnyOpaque(val, &cid));
    if (w != nullptr) {
        if (w->obs != nullptr) gravity_dom_mutation_observer_destroy(w->obs);
        JS_FreeValueRT(rt, w->cb);
        delete w;
    }
}

void mo_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func) {
    JSClassID cid = 0U;
    auto* w = static_cast<JsMutationObserverWrap*>(JS_GetAnyOpaque(val, &cid));
    if (w != nullptr) {
        JS_MarkValue(rt, w->cb, mark_func);
    }
}

void on_dom_mutation_cb(GravityMutationObserver*, const GravityMutationRecord* recs, size_t cnt, void* ctx) {
    auto* w = static_cast<JsMutationObserverWrap*>(ctx);
    if (w == nullptr || w->vm == nullptr || w->vm->ctx == nullptr || w->vm->destroying) return;
    JSContext* jctx = w->vm->ctx;
    JSValue arr = JS_NewArray(jctx);
    for (size_t i = 0U; i < cnt; ++i) {
        JSValue r = JS_NewObject(jctx);
        const char* t = (recs[i].kind == GRAVITY_MUTATION_ATTRIBUTES) ? "attributes"
                        : (recs[i].kind == GRAVITY_MUTATION_CHARACTER_DATA) ? "characterData"
                                                                            : "childList";
        JS_SetPropertyStr(jctx, r, "type", JS_NewString(jctx, t));
        JS_SetPropertyStr(jctx, r, "target", make_element_js(jctx, recs[i].target));
        JS_SetPropertyUint32(jctx, arr, static_cast<uint32_t>(i), r);
    }
    JSValue res = JS_Call(jctx, w->cb, JS_UNDEFINED, 1, &arr);
    if (JS_IsException(res)) record_js_exception(w->vm);
    JS_FreeValue(jctx, res);
    JS_FreeValue(jctx, arr);
}

JSValue js_mo_ctor(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1 || !JS_IsFunction(ctx, argv[0])) return JS_ThrowTypeError(ctx, "Callback required");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    if (doc == nullptr) return JS_NULL;
    auto* w = new JsMutationObserverWrap{};
    w->vm = vm;
    w->cb = JS_DupValue(ctx, argv[0]);
    w->obs = gravity_dom_mutation_observer_create_ex(doc, &on_dom_mutation_cb, w);
    JSValue obj = JS_NewObjectClass(ctx, vm->mo_class_id);
    JS_SetOpaque(obj, w);
    auto mo_obs = [](JSContext* c, JSValueConst tv, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1) return JS_UNDEFINED;
        auto* vm2 = vm_from_ctx(c);
        auto* mw = static_cast<JsMutationObserverWrap*>(JS_GetOpaque(tv, vm2->mo_class_id));
        const GravityNodeId tn = decode_node_opaque(av[0], vm2->element_class_id);
        if (mw == nullptr || mw->obs == nullptr || tn == GRAVITY_NODE_INVALID) return JS_UNDEFINED;
        GravityMutationObserverInit init{};
        init.child_list = true; init.attributes = true; init.subtree = true;
        if (ac >= 2 && JS_IsObject(av[1])) {
            JSValue v = JS_GetPropertyStr(c, av[1], "childList");
            if (!JS_IsUndefined(v)) init.child_list = JS_ToBool(c, v) > 0;
            JS_FreeValue(c, v);
            v = JS_GetPropertyStr(c, av[1], "attributes");
            if (!JS_IsUndefined(v)) init.attributes = JS_ToBool(c, v) > 0;
            JS_FreeValue(c, v);
            v = JS_GetPropertyStr(c, av[1], "subtree");
            if (!JS_IsUndefined(v)) init.subtree = JS_ToBool(c, v) > 0;
            JS_FreeValue(c, v);
        }
        (void)gravity_dom_mutation_observer_observe(mw->obs, tn, init);
        return JS_UNDEFINED;
    };
    auto mo_dis = [](JSContext* c, JSValueConst tv, int, JSValueConst*) -> JSValue {
        auto* vm2 = vm_from_ctx(c);
        auto* mw = static_cast<JsMutationObserverWrap*>(JS_GetOpaque(tv, vm2->mo_class_id));
        if (mw != nullptr && mw->obs != nullptr) gravity_dom_mutation_observer_disconnect(mw->obs);
        return JS_UNDEFINED;
    };
    JS_SetPropertyStr(ctx, obj, "observe", JS_NewCFunction(ctx, mo_obs, "observe", 2));
    JS_SetPropertyStr(ctx, obj, "disconnect", JS_NewCFunction(ctx, mo_dis, "disconnect", 0));
    return obj;
}

void wasm_finalizer(JSRuntime*, JSValue val) {
    JSClassID cid = 0U;
    auto* w = static_cast<JsWasmInstWrap*>(JS_GetAnyOpaque(val, &cid));
    if (w != nullptr) {
        if (w->port != nullptr && w->port->destroy_instance != nullptr && w->inst != nullptr) {
            w->port->destroy_instance(w->inst, w->port->port_ctx);
        }
        delete w;
    }
}

JSValue js_wasm_call_export(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int, JSValueConst* func_data) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    auto* w = static_cast<JsWasmInstWrap*>(JS_GetOpaque(func_data[0], vm->wasm_class_id));
    if (w == nullptr || w->port == nullptr || w->port->call_export == nullptr) return JS_UNDEFINED;
    const std::string fname = js_to_std_string(ctx, func_data[1]);
    std::vector<GravityWasmValue> args(static_cast<size_t>(argc));
    for (int i = 0; i < argc; ++i) {
        int32_t v = 0; (void)JS_ToInt32(ctx, &v, argv[i]);
        args[static_cast<size_t>(i)].kind = 0U;
        args[static_cast<size_t>(i)].v.i32 = v;
    }
    GravityWasmValue res{};
    if (w->port->call_export(w->inst, fname.data(), fname.size(),
                             args.empty() ? nullptr : args.data(), args.size(), &res,
                             w->port->port_ctx) != GRAVITY_OK) {
        return JS_ThrowInternalError(ctx, "WASM trap");
    }
    return JS_NewInt32(ctx, res.v.i32);
}

JSValue js_wasm_instantiate(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    JSValue rf[2] = {JS_UNDEFINED, JS_UNDEFINED};
    JSValue promise = JS_NewPromiseCapability(ctx, rf);
    auto reject_s = [&](const char* msg) -> JSValue {
        JSValue e = JS_NewString(ctx, msg);
        JSValue r = JS_Call(ctx, rf[1], JS_UNDEFINED, 1, &e);
        JS_FreeValue(ctx, r); JS_FreeValue(ctx, e);
        JS_FreeValue(ctx, rf[0]); JS_FreeValue(ctx, rf[1]);
        return promise;
    };
    const GravityWasmPort* wp = (vm != nullptr && vm->host.get_wasm_port != nullptr)
                                    ? vm->host.get_wasm_port(vm->host.host_ctx)
                                    : nullptr;
    if (argc < 1 || wp == nullptr || wp->instantiate == nullptr) return reject_s("WebAssembly unavailable");
    size_t sz = 0U;
    const uint8_t* ptr = JS_GetUint8Array(ctx, &sz, argv[0]);
    if (ptr == nullptr) ptr = JS_GetArrayBuffer(ctx, &sz, argv[0]);
    if (ptr == nullptr || sz == 0U) return reject_s("Invalid wasm buffer");
    void* inst = wp->instantiate(ptr, sz, wp->port_ctx);
    if (inst == nullptr) return reject_s("WASM compile error");

    auto* wrap = new JsWasmInstWrap{wp, inst};
    JSValue inst_holder = JS_NewObjectClass(ctx, vm->wasm_class_id);
    JS_SetOpaque(inst_holder, wrap);
    JSValue exports_obj = JS_NewObject(ctx);
    const size_t n_exp = wp->export_count != nullptr ? wp->export_count(inst, wp->port_ctx) : 0U;
    for (size_t i = 0U; i < n_exp; ++i) {
        char ename[128]{};
        if (wp->export_name_at != nullptr && wp->export_name_at(inst, i, ename, sizeof(ename), wp->port_ctx)) {
            JSValue fdata[2] = {inst_holder, JS_NewString(ctx, ename)};
            JS_SetPropertyStr(ctx, exports_obj, ename,
                              JS_NewCFunctionData(ctx, &js_wasm_call_export, 0, 0, 2, fdata));
            JS_FreeValue(ctx, fdata[1]);
        }
    }
    JSValue ret_obj = JS_NewObject(ctx);
    JSValue instance_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, instance_obj, "exports", exports_obj);
    JS_SetPropertyStr(ctx, instance_obj, "_holder", inst_holder);
    JS_SetPropertyStr(ctx, ret_obj, "instance", instance_obj);
    JSValue r = JS_Call(ctx, rf[0], JS_UNDEFINED, 1, &ret_obj);
    JS_FreeValue(ctx, r); JS_FreeValue(ctx, ret_obj);
    JS_FreeValue(ctx, rf[0]); JS_FreeValue(ctx, rf[1]);
    return promise;
}

void ws_finalizer(JSRuntime*, JSValue val) {
    JSClassID cid = 0U;
    auto* w = static_cast<JsWebSocketWrap*>(JS_GetAnyOpaque(val, &cid));
    if (w != nullptr) {
        w->js_obj = JS_UNDEFINED;
        if (w->vm != nullptr) {
            if (!w->close_sent && w->vm->host.get_websocket_port != nullptr && w->handle != nullptr) {
                const GravityWebSocketPort* wp = w->vm->host.get_websocket_port(w->vm->host.host_ctx);
                if (wp != nullptr && wp->close != nullptr) {
                    (void)wp->close(w->handle, 1001U, nullptr, 0U, wp->port_ctx);
                    w->close_sent = true;
                }
            }
            auto& vec = w->vm->open_websockets;
            vec.erase(std::remove(vec.begin(), vec.end(), w), vec.end());
        }
        delete w;
    }
}

void ws_cb_on_open(void* user_ctx) {
    auto* w = static_cast<JsWebSocketWrap*>(user_ctx);
    if (w == nullptr || w->vm == nullptr || w->vm->ctx == nullptr || w->vm->destroying ||
        JS_IsUndefined(w->js_obj)) {
        return;
    }
    JS_SetPropertyStr(w->vm->ctx, w->js_obj, "readyState",
                      JS_NewInt32(w->vm->ctx, static_cast<int32_t>(GRAVITY_WS_OPEN)));
    dispatch_ws_event_on_js(w->vm, w, "open", "onopen", JS_UNDEFINED);
}

void ws_cb_on_message(const uint8_t* data, size_t len, bool is_binary, void* user_ctx) {
    auto* w = static_cast<JsWebSocketWrap*>(user_ctx);
    if (w == nullptr || w->vm == nullptr || w->vm->ctx == nullptr || w->vm->destroying ||
        JS_IsUndefined(w->js_obj)) {
        return;
    }
    JSValue dv = JS_UNDEFINED;
    if (is_binary) {
        dv = JS_NewUint8ArrayCopy(w->vm->ctx, data, len);
    } else {
        dv = JS_NewStringLen(w->vm->ctx, data != nullptr ? reinterpret_cast<const char*>(data) : "", len);
    }
    dispatch_ws_event_on_js(w->vm, w, "message", "onmessage", dv);
}

void ws_cb_on_close(uint16_t code, const char* reason, size_t reason_len, bool clean, void* user_ctx) {
    (void)reason;
    (void)reason_len;
    (void)clean;
    auto* w = static_cast<JsWebSocketWrap*>(user_ctx);
    if (w == nullptr) return;
    w->closed = true;
    if (w->vm == nullptr || w->vm->ctx == nullptr || w->vm->destroying || JS_IsUndefined(w->js_obj)) {
        return;
    }
    JS_SetPropertyStr(w->vm->ctx, w->js_obj, "readyState",
                      JS_NewInt32(w->vm->ctx, static_cast<int32_t>(GRAVITY_WS_CLOSED)));
    dispatch_ws_event_on_js(w->vm, w, "close", "onclose", JS_NewInt32(w->vm->ctx, code));
}

void ws_cb_on_error(const char* message, size_t msg_len, void* user_ctx) {
    auto* w = static_cast<JsWebSocketWrap*>(user_ctx);
    if (w == nullptr || w->vm == nullptr || w->vm->ctx == nullptr || w->vm->destroying ||
        JS_IsUndefined(w->js_obj)) {
        return;
    }
    JSValue mv = (message != nullptr && msg_len > 0U) ? JS_NewStringLen(w->vm->ctx, message, msg_len) : JS_UNDEFINED;
    dispatch_ws_event_on_js(w->vm, w, "error", "onerror", mv);
}

JSValue js_ws_ctor(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_ThrowTypeError(ctx, "WebSocket requires URL");
    QuickJsVmState* vm = vm_from_ctx(ctx);
    const GravityWebSocketPort* wp = (vm != nullptr && vm->host.get_websocket_port != nullptr)
                                         ? vm->host.get_websocket_port(vm->host.host_ctx)
                                         : nullptr;
    if (wp == nullptr || wp->connect == nullptr) return JS_ThrowTypeError(ctx, "WebSocket unavailable");
    const std::string url = js_to_std_string(ctx, argv[0]);
    JSValue obj = JS_NewObjectClass(ctx, vm->ws_class_id);
    if (JS_IsException(obj)) return obj;
    auto* w = new JsWebSocketWrap{vm, nullptr, obj, false, false};
    JS_SetOpaque(obj, w);
    JS_SetPropertyStr(ctx, obj, "readyState", JS_NewInt32(ctx, static_cast<int32_t>(GRAVITY_WS_CONNECTING)));

    GravityWebSocketCallbacks cb{};
    cb.on_open = &ws_cb_on_open;
    cb.on_message = &ws_cb_on_message;
    cb.on_close = &ws_cb_on_close;
    cb.on_error = &ws_cb_on_error;
    cb.user_ctx = w;
    void* handle = nullptr;
    const GravityStatus st = wp->connect(url.data(), url.size(), nullptr, 0U, &cb, &handle, wp->port_ctx);
    if (st != GRAVITY_OK || handle == nullptr) {
        JS_SetOpaque(obj, nullptr);
        delete w;
        JS_FreeValue(ctx, obj);
        return JS_ThrowTypeError(ctx, "WebSocket connect failed");
    }
    w->handle = handle;
    vm->open_websockets.push_back(w);
    auto ws_send = [](JSContext* c, JSValueConst tv, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1) return JS_UNDEFINED;
        auto* vm2 = vm_from_ctx(c);
        auto* ww = static_cast<JsWebSocketWrap*>(JS_GetOpaque(tv, vm2->ws_class_id));
        const GravityWebSocketPort* p = vm2->host.get_websocket_port(vm2->host.host_ctx);
        if (ww == nullptr || ww->handle == nullptr || p == nullptr) return JS_UNDEFINED;
        size_t bl = 0U;
        if (const uint8_t* bp = JS_GetUint8Array(c, &bl, av[0]); bp != nullptr && p->send_binary != nullptr) {
            (void)p->send_binary(ww->handle, bp, bl, p->port_ctx);
        } else if (p->send_text != nullptr) {
            const std::string s = js_to_std_string(c, av[0]);
            (void)p->send_text(ww->handle, s.data(), s.size(), p->port_ctx);
        }
        return JS_UNDEFINED;
    };
    auto ws_close = [](JSContext* c, JSValueConst tv, int ac, JSValueConst* av) -> JSValue {
        auto* vm2 = vm_from_ctx(c);
        auto* ww = static_cast<JsWebSocketWrap*>(JS_GetOpaque(tv, vm2->ws_class_id));
        const GravityWebSocketPort* p = vm2->host.get_websocket_port(vm2->host.host_ctx);
        if (ww != nullptr && ww->handle != nullptr && p != nullptr && p->close != nullptr && !ww->close_sent) {
            int32_t code = 1000; if (ac >= 1) (void)JS_ToInt32(c, &code, av[0]);
            const std::string reason = (ac >= 2) ? js_to_std_string(c, av[1]) : std::string{};
            ww->close_sent = true;
            (void)p->close(ww->handle, static_cast<uint16_t>(code), reason.data(), reason.size(), p->port_ctx);
            ww->closed = true;
            JS_SetPropertyStr(c, tv, "readyState", JS_NewInt32(c, static_cast<int32_t>(GRAVITY_WS_CLOSED)));
        }
        return JS_UNDEFINED;
    };
    JS_SetPropertyStr(ctx, obj, "send", JS_NewCFunction(ctx, ws_send, "send", 1));
    JS_SetPropertyStr(ctx, obj, "close", JS_NewCFunction(ctx, ws_close, "close", 2));
    return obj;
}

JSValue make_storage_obj(JSContext* ctx, bool is_session) {
    JSValue obj = JS_NewObject(ctx);
    auto get_vec = [is_session](QuickJsVmState* vm) -> std::vector<std::pair<std::string, std::string>>& {
        return is_session ? vm->session_storage : vm->local_storage;
    };
    (void)get_vec;
    JS_SetPropertyStr(ctx, obj, "_s", JS_NewBool(ctx, is_session));
    auto st_get = [](JSContext* c, JSValueConst tv, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1) return JS_NULL;
        QuickJsVmState* vm = vm_from_ctx(c);
        JSValue fv = JS_GetPropertyStr(c, tv, "_s"); const bool ses = JS_ToBool(c, fv) > 0; JS_FreeValue(c, fv);
        const auto& vec = ses ? vm->session_storage : vm->local_storage;
        const std::string k = js_to_std_string(c, av[0]);
        for (const auto& p : vec) if (p.first == k) return JS_NewStringLen(c, p.second.data(), p.second.size());
        return JS_NULL;
    };
    auto st_set = [](JSContext* c, JSValueConst tv, int ac, JSValueConst* av) -> JSValue {
        if (ac < 2) return JS_UNDEFINED;
        QuickJsVmState* vm = vm_from_ctx(c);
        JSValue fv = JS_GetPropertyStr(c, tv, "_s"); const bool ses = JS_ToBool(c, fv) > 0; JS_FreeValue(c, fv);
        auto& vec = ses ? vm->session_storage : vm->local_storage;
        const std::string k = js_to_std_string(c, av[0]);
        const std::string v = js_to_std_string(c, av[1]);
        for (auto& p : vec) if (p.first == k) { p.second = v; return JS_UNDEFINED; }
        vec.emplace_back(k, v);
        return JS_UNDEFINED;
    };
    auto st_rem = [](JSContext* c, JSValueConst tv, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1) return JS_UNDEFINED;
        QuickJsVmState* vm = vm_from_ctx(c);
        JSValue fv = JS_GetPropertyStr(c, tv, "_s"); const bool ses = JS_ToBool(c, fv) > 0; JS_FreeValue(c, fv);
        auto& vec = ses ? vm->session_storage : vm->local_storage;
        const std::string k = js_to_std_string(c, av[0]);
        vec.erase(std::remove_if(vec.begin(), vec.end(), [&](const auto& p) { return p.first == k; }), vec.end());
        return JS_UNDEFINED;
    };
    auto st_clr = [](JSContext* c, JSValueConst tv, int, JSValueConst*) -> JSValue {
        QuickJsVmState* vm = vm_from_ctx(c);
        JSValue fv = JS_GetPropertyStr(c, tv, "_s"); const bool ses = JS_ToBool(c, fv) > 0; JS_FreeValue(c, fv);
        (ses ? vm->session_storage : vm->local_storage).clear();
        return JS_UNDEFINED;
    };
    JS_SetPropertyStr(ctx, obj, "getItem", JS_NewCFunction(ctx, st_get, "getItem", 1));
    JS_SetPropertyStr(ctx, obj, "setItem", JS_NewCFunction(ctx, st_set, "setItem", 2));
    JS_SetPropertyStr(ctx, obj, "removeItem", JS_NewCFunction(ctx, st_rem, "removeItem", 1));
    JS_SetPropertyStr(ctx, obj, "clear", JS_NewCFunction(ctx, st_clr, "clear", 0));
    return obj;
}

/* ---------- ES Module Loader ---------- */
char* module_normalize_fn(JSContext* ctx, const char* base, const char* name, void*) {
    if (name == nullptr) return nullptr;
    GravityUrl* b = nullptr;
    if (base != nullptr && base[0] != '<') (void)gravity_url_parse(base, std::strlen(base), nullptr, nullptr, &b);
    GravityUrl* res = nullptr;
    std::string out_str(name);
    if (gravity_url_parse(name, std::strlen(name), b, nullptr, &res) == GRAVITY_OK && res != nullptr) {
        const GravityStrSpan href = gravity_url_href(res);
        out_str.assign(href.data, href.length);
        gravity_url_destroy(res);
    }
    gravity_url_destroy(b);
    char* p = static_cast<char*>(js_malloc(ctx, out_str.size() + 1U));
    if (p != nullptr) { std::memcpy(p, out_str.data(), out_str.size()); p[out_str.size()] = '\0'; }
    return p;
}

JSModuleDef* module_loader_fn(JSContext* ctx, const char* module_name, void* opaque) {
    auto* vm = static_cast<QuickJsVmState*>(opaque);
    if (vm == nullptr || module_name == nullptr || vm->host.resolve_module == nullptr) {
        JS_ThrowReferenceError(ctx, "Module loader unavailable: %s", module_name ? module_name : "");
        return nullptr;
    }
    GravityOwnedBuffer src_buf{}, url_buf{};
    const GravityStrSpan page_url = vm->host.get_page_url != nullptr
                                        ? vm->host.get_page_url(vm->host.host_ctx)
                                        : GravityStrSpan{};
    const GravityStatus st = vm->host.resolve_module(
        module_name, std::strlen(module_name), page_url.data, page_url.length, nullptr,
        &src_buf, &url_buf, vm->host.host_ctx);
    if (st != GRAVITY_OK || src_buf.data == nullptr) {
        gravity_owned_buffer_free(&src_buf);
        gravity_owned_buffer_free(&url_buf);
        JS_ThrowReferenceError(ctx, "Failed to load module: %s", module_name);
        return nullptr;
    }
    const std::string code(reinterpret_cast<const char*>(src_buf.data), src_buf.length);
    const std::string murl = url_buf.length > 0U
                                 ? std::string(reinterpret_cast<const char*>(url_buf.data), url_buf.length)
                                 : std::string(module_name);
    gravity_owned_buffer_free(&src_buf);
    gravity_owned_buffer_free(&url_buf);

    JSValue func_val = JS_Eval(ctx, code.data(), code.size(), murl.c_str(),
                               JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(func_val)) return nullptr;
    auto* m = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(func_val));
    JS_FreeValue(ctx, func_val);
    return m;
}

void setup_dom_globals(QuickJsVmState* vm) {
    JSContext* ctx = vm->ctx;
    JS_NewClassID(vm->rt, &vm->element_class_id);
    JSClassDef elem_def{"Element", nullptr, nullptr, nullptr, nullptr};
    JS_NewClass(vm->rt, vm->element_class_id, &elem_def);

    JS_NewClassID(vm->rt, &vm->detached_doc_class_id);
    JSClassDef ddoc_def{"DOMParserDocument", &detached_doc_finalizer, nullptr, nullptr, nullptr};
    JS_NewClass(vm->rt, vm->detached_doc_class_id, &ddoc_def);

    JS_NewClassID(vm->rt, &vm->detached_elem_class_id);
    JSClassDef delem_def{"DOMParserElement", &detached_elem_finalizer, nullptr, nullptr, nullptr};
    JS_NewClass(vm->rt, vm->detached_elem_class_id, &delem_def);

    JS_NewClassID(vm->rt, &vm->canvas2d_class_id);
    JSClassDef c2d_def{"CanvasRenderingContext2D", &canvas2d_finalizer, nullptr, nullptr, nullptr};
    JS_NewClass(vm->rt, vm->canvas2d_class_id, &c2d_def);

    JS_NewClassID(vm->rt, &vm->url_class_id);
    JSClassDef url_def{"URL", &url_finalizer, nullptr, nullptr, nullptr};
    JS_NewClass(vm->rt, vm->url_class_id, &url_def);

    JS_NewClassID(vm->rt, &vm->params_class_id);
    JSClassDef prm_def{"URLSearchParams", &params_finalizer, nullptr, nullptr, nullptr};
    JS_NewClass(vm->rt, vm->params_class_id, &prm_def);

    JS_NewClassID(vm->rt, &vm->mo_class_id);
    JSClassDef mo_def{"MutationObserver", &mo_finalizer, &mo_gc_mark, nullptr, nullptr};
    JS_NewClass(vm->rt, vm->mo_class_id, &mo_def);

    JS_NewClassID(vm->rt, &vm->ws_class_id);
    JSClassDef ws_def{"WebSocket", &ws_finalizer, nullptr, nullptr, nullptr};
    JS_NewClass(vm->rt, vm->ws_class_id, &ws_def);

    JS_NewClassID(vm->rt, &vm->wasm_class_id);
    JSClassDef wasm_def{"WasmInstance", &wasm_finalizer, nullptr, nullptr, nullptr};
    JS_NewClass(vm->rt, vm->wasm_class_id, &wasm_def);

    JSValue c2d_proto = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, c2d_proto, "fillRect", JS_NewCFunction(ctx, &js_c2d_fill_rect, "fillRect", 4));
    JS_SetPropertyStr(ctx, c2d_proto, "strokeRect", JS_NewCFunction(ctx, &js_c2d_stroke_rect, "strokeRect", 4));
    JS_SetPropertyStr(ctx, c2d_proto, "clearRect", JS_NewCFunction(ctx, &js_c2d_clear_rect, "clearRect", 4));
    JS_SetPropertyStr(ctx, c2d_proto, "beginPath", JS_NewCFunction(ctx, &js_c2d_begin_path, "beginPath", 0));
    JS_SetPropertyStr(ctx, c2d_proto, "moveTo", JS_NewCFunction(ctx, &js_c2d_move_to, "moveTo", 2));
    JS_SetPropertyStr(ctx, c2d_proto, "lineTo", JS_NewCFunction(ctx, &js_c2d_line_to, "lineTo", 2));
    JS_SetPropertyStr(ctx, c2d_proto, "arc", JS_NewCFunction(ctx, &js_c2d_arc, "arc", 6));
    JS_SetPropertyStr(ctx, c2d_proto, "closePath", JS_NewCFunction(ctx, &js_c2d_close_path, "closePath", 0));
    JS_SetPropertyStr(ctx, c2d_proto, "fill", JS_NewCFunction(ctx, &js_c2d_fill, "fill", 0));
    JS_SetPropertyStr(ctx, c2d_proto, "stroke", JS_NewCFunction(ctx, &js_c2d_stroke, "stroke", 0));
    JS_SetPropertyStr(ctx, c2d_proto, "fillText", JS_NewCFunction(ctx, &js_c2d_fill_text, "fillText", 3));
    JS_SetPropertyStr(ctx, c2d_proto, "save", JS_NewCFunction(ctx, &js_c2d_save, "save", 0));
    JS_SetPropertyStr(ctx, c2d_proto, "restore", JS_NewCFunction(ctx, &js_c2d_restore, "restore", 0));
    JS_SetPropertyStr(ctx, c2d_proto, "translate", JS_NewCFunction(ctx, &js_c2d_translate, "translate", 2));
    JS_SetPropertyStr(ctx, c2d_proto, "rotate", JS_NewCFunction(ctx, &js_c2d_rotate, "rotate", 1));
    JS_SetPropertyStr(ctx, c2d_proto, "scale", JS_NewCFunction(ctx, &js_c2d_scale, "scale", 2));
    JS_SetClassProto(ctx, vm->canvas2d_class_id, c2d_proto);

    JSValue proto = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, proto, "getAttribute", JS_NewCFunction(ctx, &js_elem_get_attribute, "getAttribute", 1));
    JS_SetPropertyStr(ctx, proto, "setAttribute", JS_NewCFunction(ctx, &js_elem_set_attribute, "setAttribute", 2));
    JS_SetPropertyStr(ctx, proto, "removeAttribute", JS_NewCFunction(ctx, &js_elem_remove_attribute, "removeAttribute", 1));
    JS_SetPropertyStr(ctx, proto, "hasAttribute", JS_NewCFunction(ctx, &js_elem_has_attribute, "hasAttribute", 1));
    JS_SetPropertyStr(ctx, proto, "appendChild", JS_NewCFunction(ctx, &js_elem_append_child, "appendChild", 1));
    JS_SetPropertyStr(ctx, proto, "removeChild", JS_NewCFunction(ctx, &js_elem_remove_child, "removeChild", 1));
    JS_SetPropertyStr(ctx, proto, "insertBefore", JS_NewCFunction(ctx, &js_elem_insert_before, "insertBefore", 2));
    JS_SetPropertyStr(ctx, proto, "replaceChild", JS_NewCFunction(ctx, &js_elem_replace_child, "replaceChild", 2));
    JS_SetPropertyStr(ctx, proto, "cloneNode", JS_NewCFunction(ctx, &js_elem_clone_node, "cloneNode", 1));
    JS_SetPropertyStr(ctx, proto, "remove", JS_NewCFunction(ctx, &js_elem_remove, "remove", 0));
    JS_SetPropertyStr(ctx, proto, "querySelector", JS_NewCFunction(ctx, &js_elem_query_selector, "querySelector", 1));
    JS_SetPropertyStr(ctx, proto, "querySelectorAll", JS_NewCFunction(ctx, &js_elem_query_selector_all, "querySelectorAll", 1));
    JS_SetPropertyStr(ctx, proto, "addEventListener", JS_NewCFunction(ctx, &js_elem_add_event_listener, "addEventListener", 3));
    JS_SetPropertyStr(ctx, proto, "removeEventListener", JS_NewCFunction(ctx, &js_elem_remove_event_listener, "removeEventListener", 3));
    JS_SetPropertyStr(ctx, proto, "dispatchEvent", JS_NewCFunction(ctx, &js_elem_dispatch_event, "dispatchEvent", 1));
    JS_SetPropertyStr(ctx, proto, "getBoundingClientRect", JS_NewCFunction(ctx, &js_elem_get_bounding_rect, "getBoundingClientRect", 0));
    JS_SetPropertyStr(ctx, proto, "focus", JS_NewCFunction(ctx, &js_elem_focus, "focus", 0));
    JS_SetPropertyStr(ctx, proto, "blur", JS_NewCFunction(ctx, &js_elem_blur, "blur", 0));
    JS_SetPropertyStr(ctx, proto, "click", JS_NewCFunction(ctx, &js_elem_click, "click", 0));
    JS_SetPropertyStr(ctx, proto, "getContext", JS_NewCFunction(ctx, &js_elem_get_context, "getContext", 1));
    JS_SetPropertyStr(ctx, proto, "attachShadow", JS_NewCFunction(ctx, &js_elem_attach_shadow, "attachShadow", 1));
    JS_SetPropertyStr(ctx, proto, "assignedNodes", JS_NewCFunction(ctx, &js_elem_assigned_nodes, "assignedNodes", 1));
    JS_SetPropertyStr(ctx, proto, "assignedElements", JS_NewCFunction(ctx, &js_elem_assigned_elements, "assignedElements", 1));
    JS_SetPropertyStr(ctx, proto, "getElementById", JS_NewCFunction(ctx, &js_elem_get_element_by_id, "getElementById", 1));

    const auto def_prop = [&](JSValue obj, const char* name, JSCFunction* getter, JSCFunction* setter) {
        JSAtom a = JS_NewAtom(ctx, name);
        JS_DefinePropertyGetSet(
            ctx, obj, a,
            getter != nullptr ? JS_NewCFunction(ctx, getter, name, 0) : JS_UNDEFINED,
            setter != nullptr ? JS_NewCFunction(ctx, setter, name, 1) : JS_UNDEFINED,
            JS_PROP_CONFIGURABLE);
        JS_FreeAtom(ctx, a);
    };
    def_prop(proto, "id", &js_elem_get_id, &js_elem_set_id);
    def_prop(proto, "className", &js_elem_get_class_name, &js_elem_set_class_name);
    def_prop(proto, "value", &js_elem_get_value, &js_elem_set_value);
    def_prop(proto, "checked", &js_elem_get_checked, &js_elem_set_checked);
    def_prop(proto, "disabled", &js_elem_get_disabled, &js_elem_set_disabled);
    def_prop(proto, "textContent", &js_elem_get_text_content, &js_elem_set_text_content);
    def_prop(proto, "innerText", &js_elem_get_text_content, &js_elem_set_text_content);
    def_prop(proto, "innerHTML", &js_elem_get_inner_html, &js_elem_set_inner_html);
    def_prop(proto, "outerHTML", &js_elem_get_outer_html, nullptr);
    def_prop(proto, "tagName", &js_elem_get_tag_name, nullptr);
    def_prop(proto, "nodeName", &js_elem_get_tag_name, nullptr);
    def_prop(proto, "nodeType", &js_elem_get_node_type, nullptr);
    def_prop(proto, "parentNode", &js_elem_get_parent, nullptr);
    def_prop(proto, "parentElement", &js_elem_get_parent, nullptr);
    def_prop(proto, "firstChild", &js_elem_get_first_child, nullptr);
    def_prop(proto, "firstElementChild", &js_elem_get_first_elem_child, nullptr);
    def_prop(proto, "lastChild", &js_elem_get_last_child, nullptr);
    def_prop(proto, "nextSibling", &js_elem_get_next_sibling, nullptr);
    def_prop(proto, "nextElementSibling", &js_elem_get_next_elem_sibling, nullptr);
    def_prop(proto, "previousSibling", &js_elem_get_prev_sibling, nullptr);
    def_prop(proto, "children", &js_elem_get_children, nullptr);
    def_prop(proto, "childNodes", &js_elem_get_child_nodes, nullptr);
    def_prop(proto, "offsetWidth", &js_elem_offset_width, nullptr);
    def_prop(proto, "offsetHeight", &js_elem_offset_height, nullptr);
    def_prop(proto, "clientWidth", &js_elem_offset_width, nullptr);
    def_prop(proto, "clientHeight", &js_elem_offset_height, nullptr);
    def_prop(proto, "shadowRoot", &js_elem_get_shadow_root, nullptr);
    def_prop(proto, "host", &js_elem_get_shadow_host, nullptr);
    def_prop(proto, "mode", &js_elem_get_shadow_mode, nullptr);
    def_prop(proto, "slot", &js_elem_get_slot_attr, &js_elem_set_slot_attr);
    def_prop(proto, "assignedSlot", &js_elem_get_assigned_slot, nullptr);
    JS_SetClassProto(ctx, vm->element_class_id, proto);

    JSValue dd_proto = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, dd_proto, "querySelector", JS_NewCFunction(ctx, &js_detached_doc_qs, "querySelector", 1));
    def_prop(dd_proto, "documentElement", &js_detached_doc_el, nullptr);
    JS_SetClassProto(ctx, vm->detached_doc_class_id, dd_proto);

    JSValue de_proto = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, de_proto, "getAttribute", JS_NewCFunction(ctx, &js_detached_elem_get_attr, "getAttribute", 1));
    def_prop(de_proto, "tagName", &js_detached_elem_tag, nullptr);
    def_prop(de_proto, "textContent", &js_detached_elem_text, nullptr);
    JS_SetClassProto(ctx, vm->detached_elem_class_id, de_proto);

    JSValue global = JS_GetGlobalObject(ctx);
    JSValue doc_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, doc_obj, "open", JS_NewCFunction(ctx, &js_doc_open, "open", 0));
    JS_SetPropertyStr(ctx, doc_obj, "write", JS_NewCFunction(ctx, &js_doc_write, "write", 1));
    JS_SetPropertyStr(ctx, doc_obj, "close", JS_NewCFunction(ctx, &js_doc_close, "close", 0));
    JS_SetPropertyStr(ctx, doc_obj, "querySelector", JS_NewCFunction(ctx, &js_doc_query_selector, "querySelector", 1));
    JS_SetPropertyStr(ctx, doc_obj, "querySelectorAll", JS_NewCFunction(ctx, &js_doc_query_selector_all, "querySelectorAll", 1));
    JS_SetPropertyStr(ctx, doc_obj, "getElementById", JS_NewCFunction(ctx, &js_doc_get_element_by_id, "getElementById", 1));
    JS_SetPropertyStr(ctx, doc_obj, "createElement", JS_NewCFunction(ctx, &js_doc_create_element, "createElement", 1));
    JS_SetPropertyStr(ctx, doc_obj, "createTextNode", JS_NewCFunction(ctx, &js_doc_create_text_node, "createTextNode", 1));
    JS_SetPropertyStr(ctx, doc_obj, "createDocumentFragment", JS_NewCFunction(ctx, &js_doc_create_fragment, "createDocumentFragment", 0));
    JS_SetPropertyStr(ctx, doc_obj, "addEventListener", JS_NewCFunction(ctx, &js_doc_add_event_listener, "addEventListener", 3));
    JS_SetPropertyStr(ctx, doc_obj, "dispatchEvent", JS_NewCFunction(ctx, &js_doc_dispatch_event, "dispatchEvent", 1));
    def_prop(doc_obj, "title", &js_doc_get_title, &js_doc_set_title);
    def_prop(doc_obj, "documentElement", &js_doc_get_elem, nullptr);
    def_prop(doc_obj, "body", &js_doc_body_single, nullptr);
    def_prop(doc_obj, "activeElement", &js_doc_active_element, nullptr);
    def_prop(doc_obj, "cookie", &js_doc_get_cookie, &js_doc_set_cookie);
    JS_SetPropertyStr(ctx, doc_obj, "readyState", JS_NewString(ctx, "complete"));

    JSValue console_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, console_obj, "log", JS_NewCFunction(ctx, &js_console_log, "log", 1));
    JS_SetPropertyStr(ctx, console_obj, "warn", JS_NewCFunction(ctx, &js_console_log, "warn", 1));
    JS_SetPropertyStr(ctx, console_obj, "error", JS_NewCFunction(ctx, &js_console_log, "error", 1));

    JSValue perf_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, perf_obj, "now", JS_NewCFunction(ctx, &js_perf_now, "now", 0));

    JSValue wasm_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, wasm_obj, "instantiate", JS_NewCFunction(ctx, &js_wasm_instantiate, "instantiate", 1));

    JS_SetPropertyStr(ctx, global, "_gravitySetStyle", JS_NewCFunction(ctx, &js_native_set_inline_style, "_gravitySetStyle", 3));
    JS_SetPropertyStr(ctx, global, "_gravityElProto", JS_DupValue(ctx, proto));
    JS_SetPropertyStr(ctx, global, "_gravityTextEncode", JS_NewCFunction(ctx, &js_text_encode, "_gravityTextEncode", 1));
    JS_SetPropertyStr(ctx, global, "_gravityTextDecode", JS_NewCFunction(ctx, &js_text_decode, "_gravityTextDecode", 2));
    JS_SetPropertyStr(ctx, global, "document", doc_obj);
    JS_SetPropertyStr(ctx, global, "window", JS_DupValue(ctx, global));
    JS_SetPropertyStr(ctx, global, "self", JS_DupValue(ctx, global));
    JS_SetPropertyStr(ctx, global, "console", console_obj);
    JS_SetPropertyStr(ctx, global, "performance", perf_obj);
    JS_SetPropertyStr(ctx, global, "WebAssembly", wasm_obj);
    JS_SetPropertyStr(ctx, global, "fetch", JS_NewCFunction(ctx, &js_global_fetch, "fetch", 2));
    JS_SetPropertyStr(ctx, global, "setTimeout", JS_NewCFunction(ctx, &js_set_timeout, "setTimeout", 2));
    JS_SetPropertyStr(ctx, global, "clearTimeout", JS_NewCFunction(ctx, &js_clear_timer, "clearTimeout", 1));
    JS_SetPropertyStr(ctx, global, "setInterval", JS_NewCFunction(ctx, &js_set_interval, "setInterval", 2));
    JS_SetPropertyStr(ctx, global, "clearInterval", JS_NewCFunction(ctx, &js_clear_timer, "clearInterval", 1));
    JS_SetPropertyStr(ctx, global, "requestAnimationFrame", JS_NewCFunction(ctx, &js_request_animation_frame, "requestAnimationFrame", 1));
    JS_SetPropertyStr(ctx, global, "cancelAnimationFrame", JS_NewCFunction(ctx, &js_cancel_animation_frame, "cancelAnimationFrame", 1));
    JS_SetPropertyStr(ctx, global, "queueMicrotask", JS_NewCFunction(ctx, &js_queue_microtask, "queueMicrotask", 1));
    JS_SetPropertyStr(ctx, global, "getComputedStyle", JS_NewCFunction(ctx, &js_get_computed_style, "getComputedStyle", 1));
    JS_SetPropertyStr(ctx, global, "scrollTo", JS_NewCFunction(ctx, &js_scroll_to, "scrollTo", 2));
    JS_SetPropertyStr(ctx, global, "btoa", JS_NewCFunction(ctx, &js_btoa, "btoa", 1));
    JS_SetPropertyStr(ctx, global, "atob", JS_NewCFunction(ctx, &js_atob, "atob", 1));
    JS_SetPropertyStr(ctx, global, "localStorage", make_storage_obj(ctx, false));
    JS_SetPropertyStr(ctx, global, "sessionStorage", make_storage_obj(ctx, true));
    JS_SetPropertyStr(ctx, global, "addEventListener", JS_NewCFunction(ctx, &js_doc_add_event_listener, "addEventListener", 3));
    JS_SetPropertyStr(ctx, global, "dispatchEvent", JS_NewCFunction(ctx, &js_doc_dispatch_event, "dispatchEvent", 1));
    JS_SetPropertyStr(ctx, global, "URL", JS_NewCFunction2(ctx, &js_url_ctor, "URL", 2, JS_CFUNC_constructor, 0));
    JS_SetPropertyStr(ctx, global, "URLSearchParams", JS_NewCFunction2(ctx, &js_params_ctor, "URLSearchParams", 1, JS_CFUNC_constructor, 0));
    JS_SetPropertyStr(ctx, global, "MutationObserver", JS_NewCFunction2(ctx, &js_mo_ctor, "MutationObserver", 1, JS_CFUNC_constructor, 0));
    JSValue ce_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, ce_obj, "define", JS_NewCFunction(ctx, &js_custom_elements_define, "define", 3));
    JS_SetPropertyStr(ctx, ce_obj, "get", JS_NewCFunction(ctx, &js_custom_elements_get, "get", 1));
    JS_SetPropertyStr(ctx, ce_obj, "whenDefined", JS_NewCFunction(ctx, &js_custom_elements_when_defined, "whenDefined", 1));
    JS_SetPropertyStr(ctx, global, "customElements", ce_obj);
    JS_SetPropertyStr(ctx, global, "_gravityAllocCustom", JS_NewCFunction(ctx, &js_custom_el_alloc_for_tag, "_gravityAllocCustom", 1));
    JS_SetPropertyStr(ctx, global, "DOMParser", JS_NewCFunction2(ctx, &js_dom_parser_ctor, "DOMParser", 0, JS_CFUNC_constructor, 0));
    JS_SetPropertyStr(ctx, global, "XMLSerializer", JS_NewCFunction2(ctx, &js_xml_serializer_ctor, "XMLSerializer", 0, JS_CFUNC_constructor, 0));
    JS_SetPropertyStr(ctx, global, "WebSocket", JS_NewCFunction2(ctx, &js_ws_ctor, "WebSocket", 1, JS_CFUNC_constructor, 0));

    /* Phase 24 Native Bridges (Observers, History, Iframe PostMessage, Workers) */
    auto native_node_rect = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1) return JS_NULL;
        QuickJsVmState* v = vm_from_ctx(c);
        const GravityNodeId nid = decode_node_opaque(av[0], v->element_class_id);
        float r[4]{};
        if (v == nullptr || nid == GRAVITY_NODE_INVALID || v->host.get_bounding_rect == nullptr ||
            !v->host.get_bounding_rect(nid, r, v->host.host_ctx)) {
            return JS_NULL;
        }
        JSValue arr = JS_NewArray(c);
        for (uint32_t i = 0U; i < 4U; ++i) JS_SetPropertyUint32(c, arr, i, JS_NewFloat64(c, r[i]));
        return arr;
    };
    auto native_viewport = [](JSContext* c, JSValueConst, int, JSValueConst*) -> JSValue {
        QuickJsVmState* v = vm_from_ctx(c);
        uint32_t vw = 0U, vh = 0U;
        float sx = 0.0F, sy = 0.0F;
        if (v != nullptr && v->host.get_viewport_size != nullptr) {
            v->host.get_viewport_size(&vw, &vh, v->host.host_ctx);
        }
        if (v != nullptr && v->host.get_scroll_offset != nullptr) {
            v->host.get_scroll_offset(&sx, &sy, v->host.host_ctx);
        }
        JSValue arr = JS_NewArray(c);
        JS_SetPropertyUint32(c, arr, 0, JS_NewFloat64(c, vw));
        JS_SetPropertyUint32(c, arr, 1, JS_NewFloat64(c, vh));
        JS_SetPropertyUint32(c, arr, 2, JS_NewFloat64(c, sx));
        JS_SetPropertyUint32(c, arr, 3, JS_NewFloat64(c, sy));
        return arr;
    };
    auto native_set_hooks = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        QuickJsVmState* v = vm_from_ctx(c);
        if (v == nullptr) return JS_UNDEFINED;
        if (ac >= 1 && JS_IsFunction(c, av[0])) {
            JS_FreeValue(c, v->notify_observers_fn);
            v->notify_observers_fn = JS_DupValue(c, av[0]);
        }
        if (ac >= 2 && JS_IsFunction(c, av[1])) {
            JS_FreeValue(c, v->dispatch_channel_fn);
            v->dispatch_channel_fn = JS_DupValue(c, av[1]);
        }
        return JS_UNDEFINED;
    };
    auto native_hist_len = [](JSContext* c, JSValueConst, int, JSValueConst*) -> JSValue {
        QuickJsVmState* v = vm_from_ctx(c);
        const size_t len = (v != nullptr && v->host.history_length != nullptr)
                               ? v->host.history_length(v->host.host_ctx)
                               : 1U;
        return JS_NewUint32(c, static_cast<uint32_t>(len));
    };
    auto native_hist_state = [](JSContext* c, JSValueConst, int, JSValueConst*) -> JSValue {
        QuickJsVmState* v = vm_from_ctx(c);
        if (v == nullptr || v->host.history_state == nullptr) return JS_NULL;
        const GravityStrSpan sp = v->host.history_state(v->host.host_ctx);
        if (sp.data == nullptr || sp.length == 0U) return JS_NULL;
        JSValue val = JS_ParseJSON(c, sp.data, sp.length, "<history-state>");
        if (JS_IsException(val)) {
            JSValue exc = JS_GetException(c);
            JS_FreeValue(c, exc);
            return JS_NULL;
        }
        return val;
    };
    auto native_hist_push = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        QuickJsVmState* v = vm_from_ctx(c);
        if (v == nullptr || v->host.history_push_state == nullptr) return JS_UNDEFINED;
        std::string sjson = "null";
        if (ac >= 1 && !JS_IsUndefined(av[0])) {
            JSValue js = JS_JSONStringify(c, av[0], JS_UNDEFINED, JS_UNDEFINED);
            if (!JS_IsException(js) && !JS_IsUndefined(js)) sjson = js_to_std_string(c, js);
            JS_FreeValue(c, js);
        }
        std::string ustr;
        if (ac >= 3 && !JS_IsUndefined(av[2]) && !JS_IsNull(av[2])) ustr = js_to_std_string(c, av[2]);
        (void)v->host.history_push_state(sjson.data(), sjson.size(),
                                          ustr.empty() ? nullptr : ustr.data(), ustr.size(),
                                          v->host.host_ctx);
        return JS_UNDEFINED;
    };
    auto native_hist_replace = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        QuickJsVmState* v = vm_from_ctx(c);
        if (v == nullptr || v->host.history_replace_state == nullptr) return JS_UNDEFINED;
        std::string sjson = "null";
        if (ac >= 1 && !JS_IsUndefined(av[0])) {
            JSValue js = JS_JSONStringify(c, av[0], JS_UNDEFINED, JS_UNDEFINED);
            if (!JS_IsException(js) && !JS_IsUndefined(js)) sjson = js_to_std_string(c, js);
            JS_FreeValue(c, js);
        }
        std::string ustr;
        if (ac >= 3 && !JS_IsUndefined(av[2]) && !JS_IsNull(av[2])) ustr = js_to_std_string(c, av[2]);
        (void)v->host.history_replace_state(sjson.data(), sjson.size(),
                                             ustr.empty() ? nullptr : ustr.data(), ustr.size(),
                                             v->host.host_ctx);
        return JS_UNDEFINED;
    };
    auto native_hist_go = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        QuickJsVmState* v = vm_from_ctx(c);
        int32_t d = 0;
        if (ac >= 1) (void)JS_ToInt32(c, &d, av[0]);
        if (v != nullptr && v->host.history_go != nullptr) {
            (void)v->host.history_go(d, v->host.host_ctx);
        }
        return JS_UNDEFINED;
    };
    auto native_frame_post = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 3) return JS_UNDEFINED;
        QuickJsVmState* v = vm_from_ctx(c);
        if (v == nullptr || v->host.post_frame_message == nullptr) return JS_UNDEFINED;
        const bool to_parent = JS_ToBool(c, av[1]) > 0;
        const GravityNodeId if_node =
            to_parent ? GRAVITY_NODE_INVALID : decode_node_opaque(av[0], v->element_class_id);
        JSValue js = JS_JSONStringify(c, av[2], JS_UNDEFINED, JS_UNDEFINED);
        std::string mjson = "null";
        if (!JS_IsException(js) && !JS_IsUndefined(js)) mjson = js_to_std_string(c, js);
        JS_FreeValue(c, js);
        const std::string origin = (ac >= 4 && !JS_IsUndefined(av[3]) && !JS_IsNull(av[3]))
                                       ? js_to_std_string(c, av[3])
                                       : std::string("*");
        (void)v->host.post_frame_message(if_node, to_parent, mjson.data(), mjson.size(),
                                          origin.data(), origin.size(), v->host.host_ctx);
        return JS_UNDEFINED;
    };
    auto native_frame_url = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1) return JS_NewString(c, "about:blank");
        QuickJsVmState* v = vm_from_ctx(c);
        const GravityNodeId nid = decode_node_opaque(av[0], v->element_class_id);
        if (v == nullptr || v->host.iframe_url == nullptr || nid == GRAVITY_NODE_INVALID) {
            return JS_NewString(c, "about:blank");
        }
        const GravityStrSpan sp = v->host.iframe_url(nid, v->host.host_ctx);
        return JS_NewStringLen(c, sp.data ? sp.data : "about:blank", sp.length);
    };
    auto native_frame_set_srcdoc = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 2) return JS_UNDEFINED;
        QuickJsVmState* v = vm_from_ctx(c);
        const GravityNodeId nid = decode_node_opaque(av[0], v->element_class_id);
        const std::string html = js_to_std_string(c, av[1]);
        if (v != nullptr && v->host.iframe_set_srcdoc != nullptr && nid != GRAVITY_NODE_INVALID) {
            (void)v->host.iframe_set_srcdoc(nid, html.data(), html.size(), v->host.host_ctx);
        }
        return JS_UNDEFINED;
    };
    auto native_worker_spawn = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 2 || !JS_IsObject(av[0])) return JS_NewUint32(c, 0U);
        QuickJsVmState* v = vm_from_ctx(c);
        if (v == nullptr || v->host.spawn_worker == nullptr) return JS_NewUint32(c, 0U);
        const std::string src = js_to_std_string(c, av[1]);
        const std::string nm = ac >= 3 && !JS_IsUndefined(av[2]) ? js_to_std_string(c, av[2]) : std::string{};
        const uint32_t wid = v->host.spawn_worker(
            src.data(), src.size(), nm.data(), nm.size(), v->host.host_ctx);
        if (wid > 0U) v->active_workers[wid] = JS_DupValue(c, av[0]);
        return JS_NewUint32(c, wid);
    };
    auto native_worker_post = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 2) return JS_UNDEFINED;
        QuickJsVmState* v = vm_from_ctx(c);
        uint32_t wid = 0U;
        if (JS_ToUint32(c, &wid, av[0]) != 0 || wid == 0U || v == nullptr) return JS_UNDEFINED;
        JSValue js = JS_JSONStringify(c, av[1], JS_UNDEFINED, JS_UNDEFINED);
        std::string mjson = "null";
        if (!JS_IsException(js) && !JS_IsUndefined(js)) mjson = js_to_std_string(c, js);
        JS_FreeValue(c, js);
        if (v->host.post_worker_message != nullptr) {
            (void)v->host.post_worker_message(wid, mjson.data(), mjson.size(), v->host.host_ctx);
        }
        return JS_UNDEFINED;
    };
    auto native_worker_term = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1) return JS_UNDEFINED;
        QuickJsVmState* v = vm_from_ctx(c);
        uint32_t wid = 0U;
        if (JS_ToUint32(c, &wid, av[0]) != 0 || wid == 0U || v == nullptr) return JS_UNDEFINED;
        if (v->host.terminate_worker != nullptr) v->host.terminate_worker(wid, v->host.host_ctx);
        if (auto wit = v->active_workers.find(wid); wit != v->active_workers.end()) {
            JS_FreeValue(c, wit->second);
            v->active_workers.erase(wit);
        }
        return JS_UNDEFINED;
    };
    auto native_worker_self_post = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        QuickJsVmState* v = vm_from_ctx(c);
        if (v == nullptr || v->host.worker_post_to_parent == nullptr) return JS_UNDEFINED;
        std::string mjson = "null";
        if (ac >= 1) {
            JSValue js = JS_JSONStringify(c, av[0], JS_UNDEFINED, JS_UNDEFINED);
            if (!JS_IsException(js) && !JS_IsUndefined(js)) mjson = js_to_std_string(c, js);
            JS_FreeValue(c, js);
        }
        v->host.worker_post_to_parent(mjson.data(), mjson.size(), v->host.host_ctx);
        return JS_UNDEFINED;
    };

    JS_SetPropertyStr(ctx, global, "_gravityNodeRect", JS_NewCFunction(ctx, native_node_rect, "_gravityNodeRect", 1));
    JS_SetPropertyStr(ctx, global, "_gravityViewport", JS_NewCFunction(ctx, native_viewport, "_gravityViewport", 0));
    JS_SetPropertyStr(ctx, global, "_gravitySetHooks", JS_NewCFunction(ctx, native_set_hooks, "_gravitySetHooks", 2));
    JS_SetPropertyStr(ctx, global, "_gravityHistoryLen", JS_NewCFunction(ctx, native_hist_len, "_gravityHistoryLen", 0));
    JS_SetPropertyStr(ctx, global, "_gravityHistoryState", JS_NewCFunction(ctx, native_hist_state, "_gravityHistoryState", 0));
    JS_SetPropertyStr(ctx, global, "_gravityHistoryPush", JS_NewCFunction(ctx, native_hist_push, "_gravityHistoryPush", 3));
    JS_SetPropertyStr(ctx, global, "_gravityHistoryReplace", JS_NewCFunction(ctx, native_hist_replace, "_gravityHistoryReplace", 3));
    JS_SetPropertyStr(ctx, global, "_gravityHistoryGo", JS_NewCFunction(ctx, native_hist_go, "_gravityHistoryGo", 1));
    JS_SetPropertyStr(ctx, global, "_gravityFramePost", JS_NewCFunction(ctx, native_frame_post, "_gravityFramePost", 4));
    JS_SetPropertyStr(ctx, global, "_gravityFrameUrl", JS_NewCFunction(ctx, native_frame_url, "_gravityFrameUrl", 1));
    JS_SetPropertyStr(ctx, global, "_gravityFrameSetSrcdoc", JS_NewCFunction(ctx, native_frame_set_srcdoc, "_gravityFrameSetSrcdoc", 2));
    JS_SetPropertyStr(ctx, global, "_gravityWorkerSpawn", JS_NewCFunction(ctx, native_worker_spawn, "_gravityWorkerSpawn", 3));
    JS_SetPropertyStr(ctx, global, "_gravityWorkerPost", JS_NewCFunction(ctx, native_worker_post, "_gravityWorkerPost", 2));
    JS_SetPropertyStr(ctx, global, "_gravityWorkerTerminate", JS_NewCFunction(ctx, native_worker_term, "_gravityWorkerTerminate", 1));
    JS_SetPropertyStr(ctx, global, "_gravityWorkerSelfPost", JS_NewCFunction(ctx, native_worker_self_post, "_gravityWorkerSelfPost", 1));
    JS_SetPropertyStr(ctx, global, "_gravityIsWorkerCtx", JS_NewBool(ctx, vm->host.worker_post_to_parent != nullptr));

    if (vm->host.get_page_url != nullptr) {
        const GravityStrSpan pu = vm->host.get_page_url(vm->host.host_ctx);
        JSValue pu_val = JS_NewStringLen(ctx, pu.data ? pu.data : "", pu.length);
        JSValue loc = js_url_ctor(ctx, JS_UNDEFINED, 1, &pu_val);
        JS_FreeValue(ctx, pu_val);
        if (!JS_IsException(loc)) JS_SetPropertyStr(ctx, global, "location", loc);
        else JS_FreeValue(ctx, loc);
    }
    JS_FreeValue(ctx, global);

    /* Lightweight pure-JS bootstrap for Element.style Proxy, dataset Proxy, classList, Event, CustomEvent, TextEncoder/TextDecoder */
    static constexpr std::string_view kBootJs =
        "(function(ep, setS, te, td){\n"
        "  const toKebab = k => String(k).replace(/[A-Z]/g, m => '-' + m.toLowerCase());\n"
        "  Object.defineProperty(ep, 'style', { get(){ const el = this; return new Proxy({}, {\n"
        "    set(_, p, v){ setS(el, toKebab(p), String(v)); return true; },\n"
        "    get(_, p){ if (p === 'setProperty') return (k,v)=>setS(el,k,String(v));\n"
        "      const s = el.getAttribute('style') || ''; const m = s.match(new RegExp('(?:^|;)\\\\s*'+toKebab(p)+'\\\\s*:\\\\s*([^;]+)'));\n"
        "      return m ? m[1].trim() : ''; }\n"
        "  }); }, configurable: true });\n"
        "  Object.defineProperty(ep, 'dataset', { get(){ const el = this; return new Proxy({}, {\n"
        "    set(_, p, v){ el.setAttribute('data-' + toKebab(p), String(v)); return true; },\n"
        "    get(_, p){ return el.getAttribute('data-' + toKebab(p)); }\n"
        "  }); }, configurable: true });\n"
        "  Object.defineProperty(ep, 'classList', { get(){ const el = this;\n"
        "    const list = () => (el.className || '').trim().split(/\\s+/).filter(Boolean);\n"
        "    return {\n"
        "      contains: c => list().includes(c),\n"
        "      add: (...cs) => { const a = list(); cs.forEach(c => { if(!a.includes(c)) a.push(c); }); el.className = a.join(' '); },\n"
        "      remove: (...cs) => { el.className = list().filter(x => !cs.includes(x)).join(' '); },\n"
        "      toggle: (c, f) => { const a = list(); const has = a.includes(c);\n"
        "        const want = (f !== undefined) ? !!f : !has;\n"
        "        if (want && !has) a.push(c); else if (!want && has) a.splice(a.indexOf(c), 1);\n"
        "        el.className = a.join(' '); return want; }\n"
        "    }; }, configurable: true });\n"
        "  globalThis.Event = class Event { constructor(t, o){ this.type=String(t); this.bubbles=!!(o&&o.bubbles); this.cancelable=!!(o&&o.cancelable); this.composed=!!(o&&o.composed); } };\n"
        "  globalThis.CustomEvent = class CustomEvent extends globalThis.Event { constructor(t, o){ super(t, o); this.detail=(o&&o.detail!==undefined)?o.detail:null; } };\n"
        "  globalThis._gravityPendingUpgrade = null;\n"
        "  globalThis._gravityRunCustomCtor = function(C){ return Reflect.construct(C, [], C); };\n"
        "  globalThis.HTMLElement = class HTMLElement { constructor(){ if (globalThis._gravityPendingUpgrade) { const u = globalThis._gravityPendingUpgrade; globalThis._gravityPendingUpgrade = null; return u; } return globalThis._gravityAllocCustom(new.target); } };\n"
        "  Object.setPrototypeOf(globalThis.HTMLElement.prototype, ep);\n"
        "  globalThis.TextEncoder = class TextEncoder { encode(s){ return te(String(s)); } };\n"
        "  globalThis.TextDecoder = class TextDecoder { constructor(l){ this.encoding=l||'utf-8'; } decode(u){ return td.call(this, u); } };\n"
        "  globalThis.navigator = { userAgent: 'Gravity/0.1', language: 'en-US' };\n"
        "  globalThis.history = { length: 1, pushState(){}, replaceState(){} };\n"
        "  document.getElementsByTagName = t => document.querySelectorAll(String(t));\n"
        "  document.getElementsByClassName = c => document.querySelectorAll('.' + String(c).trim().replace(/\\s+/g, '.'));\n"
        "})(_gravityElProto, _gravitySetStyle, _gravityTextEncode, _gravityTextDecode);";
    JSValue br = JS_Eval(ctx, kBootJs.data(), kBootJs.size(), "<gravity-boot>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(br)) record_js_exception(vm);
    JS_FreeValue(ctx, br);

    static constexpr std::string_view kPhase24BootJs =
        "(function(ep){\n"
        "  class DOMRectReadOnly { constructor(x=0,y=0,w=0,h=0){ this.x=x; this.y=y; this.width=w; this.height=h; this.top=y; this.left=x; this.right=x+w; this.bottom=y+h; } }\n"
        "  globalThis.DOMRectReadOnly = DOMRectReadOnly;\n"
        "  class MessageEvent extends globalThis.Event { constructor(t, o){ super(t, o); this.data=(o&&o.data!==undefined)?o.data:null; this.origin=(o&&o.origin)||''; this.ports=(o&&o.ports)||[]; } }\n"
        "  class PopStateEvent extends globalThis.Event { constructor(t, o){ super(t, o); this.state=(o&&o.state!==undefined)?o.state:null; } }\n"
        "  globalThis.MessageEvent = MessageEvent;\n"
        "  globalThis.PopStateEvent = PopStateEvent;\n"
        "  class AbortSignal {\n"
        "    constructor(){ this.aborted=false; this.reason=undefined; this._ls=[]; this.onabort=null; }\n"
        "    addEventListener(t, fn){ if(t==='abort'&&typeof fn==='function') this._ls.push(fn); }\n"
        "    removeEventListener(t, fn){ if(t==='abort') this._ls = this._ls.filter(x => x !== fn); }\n"
        "    throwIfAborted(){ if(this.aborted) throw (this.reason !== undefined ? this.reason : new Error('AbortError')); }\n"
        "    _fireAbort(reason){ if(this.aborted) return; this.aborted=true; this.reason=(reason!==undefined)?reason:Object.assign(new Error('The operation was aborted'), {name:'AbortError'}); const ev=new globalThis.Event('abort'); if(typeof this.onabort==='function') this.onabort(ev); for(const fn of this._ls.slice()) fn(ev); }\n"
        "    static abort(reason){ const s=new AbortSignal(); s._fireAbort(reason); return s; }\n"
        "    static any(sigs){ const out=new AbortSignal(); for(const sg of (sigs||[])){ if(sg&&sg.aborted){ out._fireAbort(sg.reason); break; } if(sg&&sg.addEventListener) sg.addEventListener('abort', ()=>out._fireAbort(sg.reason)); } return out; }\n"
        "  }\n"
        "  class AbortController { constructor(){ this.signal = new AbortSignal(); } abort(reason){ this.signal._fireAbort(reason); } }\n"
        "  globalThis.AbortSignal = AbortSignal;\n"
        "  globalThis.AbortController = AbortController;\n"
        "  class Headers {\n"
        "    constructor(init){ this._m=new Map(); if(init){ const entries = (init instanceof Headers) ? Array.from(init._m.entries()) : (Array.isArray(init) ? init : Object.entries(init)); for(const [k,v] of entries) this.set(k, v); } }\n"
        "    _n(k){ return String(k).toLowerCase(); }\n"
        "    set(k,v){ this._m.set(this._n(k), String(v)); }\n"
        "    append(k,v){ const nk=this._n(k); const cur=this._m.get(nk); this._m.set(nk, cur!==undefined ? cur+', '+v : String(v)); }\n"
        "    get(k){ const v=this._m.get(this._n(k)); return v!==undefined ? v : null; }\n"
        "    has(k){ return this._m.has(this._n(k)); }\n"
        "    delete(k){ this._m.delete(this._n(k)); }\n"
        "    entries(){ return this._m.entries(); }\n"
        "    [Symbol.iterator](){ return this._m.entries(); }\n"
        "  }\n"
        "  class FormData {\n"
        "    constructor(form){ this._e=[]; if(form && form.querySelectorAll){ for(const el of form.querySelectorAll('input,select,textarea')){ const n=el.getAttribute&&el.getAttribute('name'); if(n) this.append(n, el.value||''); } } }\n"
        "    append(k,v){ this._e.push([String(k), String(v)]); }\n"
        "    set(k,v){ this.delete(k); this.append(k,v); }\n"
        "    get(k){ const s=String(k); const f=this._e.find(x=>x[0]===s); return f?f[1]:null; }\n"
        "    getAll(k){ const s=String(k); return this._e.filter(x=>x[0]===s).map(x=>x[1]); }\n"
        "    has(k){ const s=String(k); return this._e.some(x=>x[0]===s); }\n"
        "    delete(k){ const s=String(k); this._e=this._e.filter(x=>x[0]!==s); }\n"
        "    entries(){ return this._e[Symbol.iterator](); }\n"
        "    [Symbol.iterator](){ return this._e[Symbol.iterator](); }\n"
        "  }\n"
        "  class ReadableStream {\n"
        "    constructor(src){ this._q=[]; this._closed=false; const ctrl={ enqueue: c=>this._q.push(c), close: ()=>{ this._closed=true; } }; if(src&&src.start) src.start(ctrl); }\n"
        "    getReader(){ const rs=this; return { read(){ if(rs._q.length>0) return Promise.resolve({done:false, value:rs._q.shift()}); return Promise.resolve({done:true, value:undefined}); } }; }\n"
        "  }\n"
        "  class Response {\n"
        "    constructor(body='', init={}){ this._bodyText = (body===null||body===undefined)?'':String(body); this.status=(init.status!==undefined)?Number(init.status):200; this.statusText=init.statusText||''; this.ok=this.status>=200&&this.status<=299; this.headers=new Headers(init.headers); this.body=new ReadableStream({start:c=>{ if(this._bodyText.length>0) c.enqueue(new globalThis.TextEncoder().encode(this._bodyText)); c.close(); }}); }\n"
        "    text(){ return Promise.resolve(this._bodyText); }\n"
        "    json(){ try { return Promise.resolve(JSON.parse(this._bodyText)); } catch(e) { return Promise.reject(e); } }\n"
        "    arrayBuffer(){ return Promise.resolve(new globalThis.TextEncoder().encode(this._bodyText).buffer); }\n"
        "    clone(){ return new Response(this._bodyText, {status:this.status, statusText:this.statusText, headers:this.headers}); }\n"
        "  }\n"
        "  class Request {\n"
        "    constructor(input, init={}){ const base=(input instanceof Request)?input:null; this.url=base?base.url:String(input); this.method=String(init.method||(base&&base.method)||'GET').toUpperCase(); this.headers=new Headers(init.headers||(base&&base.headers)); this.body=(init.body!==undefined)?init.body:(base?base.body:undefined); this.signal=init.signal||(base?base.signal:null); }\n"
        "  }\n"
        "  globalThis.Headers=Headers; globalThis.FormData=FormData; globalThis.ReadableStream=ReadableStream; globalThis.Response=Response; globalThis.Request=Request;\n"
        "  const nativeFetch = globalThis.fetch;\n"
        "  globalThis.fetch = function(input, init){\n"
        "    const req = (input instanceof Request) ? input : new Request(input, init);\n"
        "    const sig = (init&&init.signal) || req.signal;\n"
        "    if (sig && sig.aborted) return Promise.reject(sig.reason || Object.assign(new Error('Aborted'), {name:'AbortError'}));\n"
        "    return new Promise((resolve, reject) => {\n"
        "      let aborted = false;\n"
        "      if (sig) sig.addEventListener('abort', () => { aborted = true; reject(sig.reason || Object.assign(new Error('Aborted'), {name:'AbortError'})); });\n"
        "      nativeFetch(req.url, { method: req.method, body: req.body }).then(raw => {\n"
        "        if (aborted) return;\n"
        "        raw.text().then(t => { if(!aborted) resolve(new Response(t, { status: raw.status })); }, reject);\n"
        "      }, err => { if(!aborted) reject(err); });\n"
        "    });\n"
        "  };\n"
        "  const origAdd = globalThis.addEventListener;\n"
        "  const winChLs = { message: [], popstate: [] };\n"
        "  globalThis.addEventListener = function(t, fn, o){ if(t==='message'||t==='popstate'){ if(typeof fn==='function') winChLs[t].push(fn); return; } return origAdd(t, fn, o); };\n"
        "  let curUrlStr = (globalThis.location && globalThis.location.href) ? String(globalThis.location.href) : 'about:blank';\n"
        "  globalThis._gravityCurHref = () => curUrlStr;\n"
        "  const syncLoc = u => { if(!u) return; try { const resolved = new URL(String(u), curUrlStr); curUrlStr = resolved.href; if(globalThis.location) Object.assign(globalThis.location, { href: resolved.href, pathname: resolved.pathname, search: resolved.search, hash: resolved.hash }); }catch(_){} };\n"
        "  globalThis.history = {\n"
        "    get length(){ return globalThis._gravityHistoryLen(); },\n"
        "    get state(){ return globalThis._gravityHistoryState(); },\n"
        "    pushState(s, _, u){ globalThis._gravityHistoryPush(s, _, u); syncLoc(u); },\n"
        "    replaceState(s, _, u){ globalThis._gravityHistoryReplace(s, _, u); syncLoc(u); },\n"
        "    go(d){ globalThis._gravityHistoryGo(d|0); },\n"
        "    back(){ globalThis._gravityHistoryGo(-1); },\n"
        "    forward(){ globalThis._gravityHistoryGo(1); }\n"
        "  };\n"
        "  Object.defineProperty(ep, 'contentWindow', { get(){ const el=this; return { postMessage(msg, to){ globalThis._gravityFramePost(el, false, msg, to); }, get location(){ return { href: globalThis._gravityFrameUrl(el) }; } }; }, configurable: true });\n"
        "  Object.defineProperty(ep, 'srcdoc', { get(){ return this.getAttribute('srcdoc')||''; }, set(v){ globalThis._gravityFrameSetSrcdoc(this, String(v)); }, configurable: true });\n"
        "  globalThis.parent = { postMessage(msg, to){ globalThis._gravityFramePost(null, true, msg, to); } };\n"
        "  class MessagePort {\n"
        "    constructor(){ this._peer=null; this._ls=[]; this.onmessage=null; }\n"
        "    addEventListener(t, fn){ if(t==='message'&&typeof fn==='function') this._ls.push(fn); }\n"
        "    removeEventListener(t, fn){ if(t==='message') this._ls = this._ls.filter(x=>x!==fn); }\n"
        "    _deliver(data){ const ev = new MessageEvent('message', {data}); if(typeof this.onmessage==='function') this.onmessage(ev); for(const fn of this._ls.slice()) fn(ev); }\n"
        "    postMessage(msg){ if(!this._peer) return; let cloned=msg; try{ cloned=JSON.parse(JSON.stringify(msg)); }catch(_){} const peer=this._peer; globalThis.queueMicrotask(()=>peer._deliver(cloned)); }\n"
        "    start(){}\n"
        "    close(){ this._peer=null; }\n"
        "  }\n"
        "  class MessageChannel { constructor(){ this.port1=new MessagePort(); this.port2=new MessagePort(); this.port1._peer=this.port2; this.port2._peer=this.port1; } }\n"
        "  globalThis.MessagePort=MessagePort; globalThis.MessageChannel=MessageChannel;\n"
        "  class Worker {\n"
        "    constructor(url, opts){ this._ls=[]; this.onmessage=null; this._wid = globalThis._gravityWorkerSpawn(this, String(url), opts&&opts.name?String(opts.name):''); }\n"
        "    addEventListener(t, fn){ if(t==='message'&&typeof fn==='function') this._ls.push(fn); }\n"
        "    _deliver(data){ const ev = new MessageEvent('message', {data}); if(typeof this.onmessage==='function') this.onmessage(ev); for(const fn of this._ls.slice()) fn(ev); }\n"
        "    postMessage(msg){ if(this._wid>0) globalThis._gravityWorkerPost(this._wid, msg); }\n"
        "    terminate(){ if(this._wid>0){ globalThis._gravityWorkerTerminate(this._wid); this._wid=0; } }\n"
        "  }\n"
        "  globalThis.Worker = Worker;\n"
        "  if (globalThis._gravityIsWorkerCtx) {\n"
        "    globalThis._workerMsgLs = [];\n"
        "    globalThis.postMessage = m => globalThis._gravityWorkerSelfPost(m);\n"
        "    globalThis.addEventListener = (t, fn) => { if(t==='message'&&typeof fn==='function') globalThis._workerMsgLs.push(fn); };\n"
        "  }\n"
        "  const resizeObsSet = new Set(); const interObsSet = new Set();\n"
        "  class ResizeObserver {\n"
        "    constructor(cb){ this._cb=cb; this._targets=new Map(); }\n"
        "    observe(el){ if(!el) return; if(!this._targets.has(el)) this._targets.set(el, {w:-1,h:-1}); resizeObsSet.add(this); globalThis.queueMicrotask(()=>this._check()); }\n"
        "    unobserve(el){ this._targets.delete(el); if(this._targets.size===0) resizeObsSet.delete(this); }\n"
        "    disconnect(){ this._targets.clear(); resizeObsSet.delete(this); }\n"
        "    _check(){ const entries=[]; for(const [el, prev] of this._targets.entries()){ const r=globalThis._gravityNodeRect(el); if(!r) continue; if(r[2]!==prev.w||r[3]!==prev.h){ prev.w=r[2]; prev.h=r[3]; entries.push({ target:el, contentRect:new DOMRectReadOnly(0,0,r[2],r[3]), borderBoxSize:[{inlineSize:r[2],blockSize:r[3]}], contentBoxSize:[{inlineSize:r[2],blockSize:r[3]}] }); } } if(entries.length>0) this._cb(entries, this); }\n"
        "  }\n"
        "  class IntersectionObserver {\n"
        "    constructor(cb, opts={}){ this._cb=cb; this._root=opts.root||null; const th=opts.threshold!==undefined?opts.threshold:[0]; this._th=Array.isArray(th)?th:[th]; this._targets=new Map(); }\n"
        "    observe(el){ if(!el) return; if(!this._targets.has(el)) this._targets.set(el, {lastRatio:-1,lastInt:null}); interObsSet.add(this); globalThis.queueMicrotask(()=>this._check()); }\n"
        "    unobserve(el){ this._targets.delete(el); if(this._targets.size===0) interObsSet.delete(this); }\n"
        "    disconnect(){ this._targets.clear(); interObsSet.delete(this); }\n"
        "    _check(){ const vp=globalThis._gravityViewport(); let rx=0,ry=0,rw=vp[0],rh=vp[1]; if(this._root){ const rr=globalThis._gravityNodeRect(this._root); if(rr){ rx=rr[0]; ry=rr[1]; rw=rr[2]; rh=rr[3]; } } const rootRect=new DOMRectReadOnly(rx,ry,rw,rh); const entries=[]; for(const [el, prev] of this._targets.entries()){ const r=globalThis._gravityNodeRect(el); if(!r) continue; const elRect=new DOMRectReadOnly(r[0],r[1],r[2],r[3]); const ix0=Math.max(elRect.left, rootRect.left); const iy0=Math.max(elRect.top, rootRect.top); const ix1=Math.min(elRect.right, rootRect.right); const iy1=Math.min(elRect.bottom, rootRect.bottom); const iw=Math.max(0, ix1-ix0), ih=Math.max(0, iy1-iy0); const area=r[2]*r[3]; const ratio = area>0 ? (iw*ih)/area : ((ix1>=ix0&&iy1>=iy0)?1:0); const isInt = iw>0 && ih>0 && ratio >= Math.min(...this._th); let crossed = (prev.lastInt !== isInt); if(!crossed){ for(const t of this._th){ if((prev.lastRatio<t&&ratio>=t)||(prev.lastRatio>=t&&ratio<t)) crossed=true; } } if(crossed || prev.lastRatio<0){ prev.lastRatio=ratio; prev.lastInt=isInt; entries.push({ target:el, boundingClientRect:elRect, intersectionRect:new DOMRectReadOnly(ix0,iy0,iw,ih), rootBounds:rootRect, isIntersecting:isInt, intersectionRatio:ratio }); } } if(entries.length>0) this._cb(entries, this); }\n"
        "  }\n"
        "  globalThis.ResizeObserver=ResizeObserver; globalThis.IntersectionObserver=IntersectionObserver;\n"
        "  globalThis._gravitySetHooks(\n"
        "    ()=>{ for(const ro of resizeObsSet) ro._check(); for(const io of interObsSet) io._check(); },\n"
        "    (kind, workerObj, jsonStr, originStr)=>{\n"
        "      let payload=null; try{ payload = jsonStr ? JSON.parse(jsonStr) : null; }catch(_){ payload = jsonStr; }\n"
        "      if (kind===0) { const ev=new MessageEvent('message', {data:payload, origin:originStr||''}); if(typeof globalThis.onmessage==='function') globalThis.onmessage(ev); for(const fn of winChLs.message.slice()) fn(ev); }\n"
        "      else if (kind===1 && workerObj) { workerObj._deliver(payload); }\n"
        "      else if (kind===2) { const ev=new MessageEvent('message', {data:payload}); if(typeof globalThis.onmessage==='function') globalThis.onmessage(ev); if(globalThis._workerMsgLs){ for(const fn of globalThis._workerMsgLs.slice()) fn(ev); } }\n"
        "      else if (kind===3) { if(originStr) syncLoc(originStr); const ev=new PopStateEvent('popstate', {state:payload}); if(typeof globalThis.onpopstate==='function') globalThis.onpopstate(ev); for(const fn of winChLs.popstate.slice()) fn(ev); }\n"
        "    }\n"
        "  );\n"
        "})(_gravityElProto);";
    JSValue br24 = JS_Eval(ctx, kPhase24BootJs.data(), kPhase24BootJs.size(),
                           "<gravity-boot-p24>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(br24)) record_js_exception(vm);
    JS_FreeValue(ctx, br24);
}

/* ======================== GravityScriptRuntimePort Thunks ======================== */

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
    JS_SetModuleLoaderFunc(vm->rt, &module_normalize_fn, &module_loader_fn, vm);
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
    vm->destroying = true;
    if (vm->ctx != nullptr) {
        for (JsListenerEntry& entry : vm->listeners) {
            JS_FreeValue(vm->ctx, entry.fn);
            entry.fn = JS_UNDEFINED;
        }
        vm->listeners.clear();
        for (auto& kv : vm->callbacks) {
            JS_FreeValue(vm->ctx, kv.second.fn);
            for (JSValue av : kv.second.bound_args) JS_FreeValue(vm->ctx, av);
        }
        vm->callbacks.clear();
        for (auto& kv : vm->pending_fetches) {
            JS_FreeValue(vm->ctx, kv.second.resolve_fn);
            JS_FreeValue(vm->ctx, kv.second.reject_fn);
        }
        vm->pending_fetches.clear();
        for (auto& kv : vm->event_details) JS_FreeValue(vm->ctx, kv.second);
        vm->event_details.clear();
        for (auto& kv : vm->custom_wrappers) JS_FreeValue(vm->ctx, kv.second);
        vm->custom_wrappers.clear();
        for (auto& kv : vm->custom_elements) {
            JS_FreeValue(vm->ctx, kv.second.ctor);
            for (JSValue r : kv.second.when_defined_resolvers) JS_FreeValue(vm->ctx, r);
        }
        vm->custom_elements.clear();
        for (auto& kv : vm->active_workers) JS_FreeValue(vm->ctx, kv.second);
        vm->active_workers.clear();
        JS_FreeValue(vm->ctx, vm->notify_observers_fn);
        vm->notify_observers_fn = JS_UNDEFINED;
        JS_FreeValue(vm->ctx, vm->dispatch_channel_fn);
        vm->dispatch_channel_fn = JS_UNDEFINED;
        JS_FreeContext(vm->ctx);
        vm->ctx = nullptr;
    }
    if (vm->rt != nullptr) {
        JS_RunGC(vm->rt);
        JS_FreeRuntime(vm->rt);
        vm->rt = nullptr;
    }
    const GravityAllocator* alloc =
        adapter != nullptr && adapter->allocator != nullptr ? adapter->allocator : gravity_default_allocator();
    vm->~QuickJsVmState();
    gravity_free_aligned(alloc, vm, sizeof(QuickJsVmState), alignof(QuickJsVmState));
}

GravityStatus eval_with_flags(void* raw_vm,
                              const char* source_utf8,
                              size_t source_len,
                              const char* source_url,
                              int eval_flags) {
    auto* vm = static_cast<QuickJsVmState*>(raw_vm);
    if (vm == nullptr || vm->ctx == nullptr || (source_utf8 == nullptr && source_len > 0U)) {
        return GRAVITY_ERR_INVALID_ARG;
    }
    if (source_len == 0U) return GRAVITY_OK;
    const std::string src(source_utf8, source_len);
    const char* filename = source_url != nullptr ? source_url : "<inline>";
    JSValue val = JS_Eval(vm->ctx, src.data(), src.size(), filename, eval_flags);
    GravityStatus st = GRAVITY_OK;
    if (JS_IsException(val)) {
        record_js_exception(vm);
        st = GRAVITY_ERR_SYNTAX;
    }
    JS_FreeValue(vm->ctx, val);
    pump_microtasks(vm);
    return st;
}

GravityStatus port_eval_script(void* raw_vm,
                               const char* source_utf8,
                               size_t source_len,
                               const char* source_url,
                               void*) {
    return eval_with_flags(raw_vm, source_utf8, source_len, source_url, kJsGlobalEvalFlags);
}

GravityStatus port_eval_module(void* raw_vm,
                               const char* source_utf8,
                               size_t source_len,
                               const char* source_url,
                               void*) {
    return eval_with_flags(raw_vm, source_utf8, source_len, source_url, JS_EVAL_TYPE_MODULE);
}

GravityStatus port_dispatch_event(void* raw_vm,
                                  const char* event_name,
                                  GravityNodeId,
                                  void*) {
    auto* vm = static_cast<QuickJsVmState*>(raw_vm);
    if (vm == nullptr || vm->ctx == nullptr || event_name == nullptr) return GRAVITY_ERR_INVALID_ARG;
    pump_microtasks(vm);
    return GRAVITY_OK;
}

void port_invoke_callback(void* raw_vm, uint32_t callback_id, double arg0, void*) {
    auto* vm = static_cast<QuickJsVmState*>(raw_vm);
    if (vm == nullptr || vm->ctx == nullptr) return;
    auto it = vm->callbacks.find(callback_id);
    if (it == vm->callbacks.end()) return;
    JSValue fn = JS_DupValue(vm->ctx, it->second.fn);
    std::vector<JSValue> args;
    if (!it->second.bound_args.empty()) {
        for (JSValue bv : it->second.bound_args) args.push_back(JS_DupValue(vm->ctx, bv));
    } else if (arg0 > 0.0) {
        args.push_back(JS_NewFloat64(vm->ctx, arg0));
    }
    const bool keep = it->second.repeat;
    if (!keep) {
        JS_FreeValue(vm->ctx, it->second.fn);
        for (JSValue bv : it->second.bound_args) JS_FreeValue(vm->ctx, bv);
        vm->callbacks.erase(it);
    }
    JSValue res = JS_Call(vm->ctx, fn, JS_UNDEFINED, static_cast<int>(args.size()),
                          args.empty() ? nullptr : args.data());
    if (JS_IsException(res)) record_js_exception(vm);
    JS_FreeValue(vm->ctx, res);
    JS_FreeValue(vm->ctx, fn);
    for (JSValue av : args) JS_FreeValue(vm->ctx, av);
    pump_microtasks(vm);
}

void port_resolve_fetch(void* raw_vm,
                        uint32_t callback_id,
                        GravityStatus status,
                        uint16_t http_status,
                        const uint8_t* body,
                        size_t body_len,
                        void*) {
    auto* vm = static_cast<QuickJsVmState*>(raw_vm);
    if (vm == nullptr || vm->ctx == nullptr) return;
    auto it = vm->pending_fetches.find(callback_id);
    if (it == vm->pending_fetches.end()) return;
    JSValue res_fn = it->second.resolve_fn;
    JSValue rej_fn = it->second.reject_fn;
    vm->pending_fetches.erase(it);

    if (status != GRAVITY_OK) {
        JSValue err = JS_NewString(vm->ctx, gravity_status_string(status));
        JSValue cr = JS_Call(vm->ctx, rej_fn, JS_UNDEFINED, 1, &err);
        JS_FreeValue(vm->ctx, cr);
        JS_FreeValue(vm->ctx, err);
    } else {
        JSValue resp_obj = build_fetch_response_obj(vm->ctx, http_status, body, body_len);
        JSValue cr = JS_Call(vm->ctx, res_fn, JS_UNDEFINED, 1, &resp_obj);
        JS_FreeValue(vm->ctx, cr);
        JS_FreeValue(vm->ctx, resp_obj);
    }
    JS_FreeValue(vm->ctx, res_fn);
    JS_FreeValue(vm->ctx, rej_fn);
    pump_microtasks(vm);
}

void port_pump_microtasks(void* raw_vm, void*) {
    pump_microtasks(static_cast<QuickJsVmState*>(raw_vm));
}

void port_notify_layout_observers(void* raw_vm, void*) {
    auto* vm = static_cast<QuickJsVmState*>(raw_vm);
    if (vm == nullptr || vm->ctx == nullptr || vm->destroying ||
        !JS_IsFunction(vm->ctx, vm->notify_observers_fn)) {
        return;
    }
    JSValue r = JS_Call(vm->ctx, vm->notify_observers_fn, JS_UNDEFINED, 0, nullptr);
    if (JS_IsException(r)) record_js_exception(vm);
    JS_FreeValue(vm->ctx, r);
    pump_microtasks(vm);
}

void port_dispatch_message(void* raw_vm,
                           uint32_t channel_kind,
                           uint32_t worker_id,
                           const char* msg_json,
                           size_t msg_len,
                           const char* origin_utf8,
                           size_t origin_len,
                           void*) {
    auto* vm = static_cast<QuickJsVmState*>(raw_vm);
    if (vm == nullptr || vm->ctx == nullptr || vm->destroying ||
        !JS_IsFunction(vm->ctx, vm->dispatch_channel_fn)) {
        return;
    }
    JSValue wobj = JS_NULL;
    if (channel_kind == 1U) {
        if (auto wit = vm->active_workers.find(worker_id); wit != vm->active_workers.end()) {
            wobj = JS_DupValue(vm->ctx, wit->second);
        }
    }
    JSValueConst args[4] = {
        JS_NewUint32(vm->ctx, channel_kind),
        wobj,
        JS_NewStringLen(vm->ctx, msg_json != nullptr ? msg_json : "null",
                        msg_json != nullptr ? msg_len : 4U),
        JS_NewStringLen(vm->ctx, origin_utf8 != nullptr ? origin_utf8 : "",
                        origin_utf8 != nullptr ? origin_len : 0U),
    };
    JSValue r = JS_Call(vm->ctx, vm->dispatch_channel_fn, JS_UNDEFINED, 4,
                        const_cast<JSValue*>(args));
    if (JS_IsException(r)) record_js_exception(vm);
    JS_FreeValue(vm->ctx, r);
    for (int i = 0; i < 4; ++i) JS_FreeValue(vm->ctx, const_cast<JSValue&>(args[i]));
    pump_microtasks(vm);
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
    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityQuickJsAdapter), alignof(GravityQuickJsAdapter));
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
    gravity_free_aligned(alloc, adapter, sizeof(GravityQuickJsAdapter), alignof(GravityQuickJsAdapter));
}

GravityScriptRuntimePort gravity_script_quickjs_runtime_port(GravityQuickJsAdapter* adapter) {
    GravityScriptRuntimePort port{};
    port.create_vm = &port_create_vm;
    port.destroy_vm = &port_destroy_vm;
    port.eval_script = &port_eval_script;
    port.dispatch_event = &port_dispatch_event;
    port.eval_module = &port_eval_module;
    port.invoke_callback = &port_invoke_callback;
    port.resolve_fetch = &port_resolve_fetch;
    port.pump_microtasks = &port_pump_microtasks;
    port.notify_layout_observers = &port_notify_layout_observers;
    port.dispatch_message = &port_dispatch_message;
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
