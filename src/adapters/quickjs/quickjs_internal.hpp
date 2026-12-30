#ifndef GRAVITY_ADAPTERS_QUICKJS_INTERNAL_HPP
#define GRAVITY_ADAPTERS_QUICKJS_INTERNAL_HPP

#include "gravity/adapters/script_quickjs.h"
#include "gravity/css/css.h"
#include "gravity/dom/dom.h"
#include "gravity/encoding/encoding.h"
#include "gravity/html/html.h"
#include "gravity/url/url.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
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

namespace gravity::qjs {

inline constexpr uint32_t kHttpOkMin = 200U;
inline constexpr uint32_t kHttpOkMax = 299U;
inline constexpr size_t kMaxPromiseJobsPerTurn = 1024U;
inline constexpr int kJsGlobalEvalFlags = JS_EVAL_TYPE_GLOBAL;
inline constexpr float kCanvasDefaultFontPx = 16.0F;
inline constexpr float kCanvasDefaultLineW = 1.0F;
inline constexpr size_t kComputedStyleBufSize = 32768U;
inline constexpr int kDomNodeTypeElement = 1;
inline constexpr int kDomNodeTypeAttribute = 2;
inline constexpr int kDomNodeTypeText = 3;
inline constexpr int kDomNodeTypeCdataSection = 4;
inline constexpr int kDomNodeTypeProcessingInstruction = 7;
inline constexpr int kDomNodeTypeComment = 8;
inline constexpr int kDomNodeTypeDocument = 9;
inline constexpr int kDomNodeTypeDocumentType = 10;
inline constexpr int kDomNodeTypeFragment = 11;
inline constexpr uint32_t kDocPosDisconnected = 1U;
inline constexpr uint32_t kDocPosPreceding = 2U;
inline constexpr uint32_t kDocPosFollowing = 4U;
inline constexpr uint32_t kDocPosContains = 8U;
inline constexpr uint32_t kDocPosContainedBy = 16U;
inline constexpr uint32_t kDocPosImplSpecific = 32U;
inline constexpr uint8_t kUtf8ContVal = 0x80U;
inline constexpr uint8_t kUtf8TwoByteMin = 0xC0U;
inline constexpr uint8_t kUtf8ThreeByteMin = 0xE0U;
inline constexpr uint8_t kUtf8FourByteMin = 0xF0U;
inline constexpr size_t kUtf8LeadByte = 1U;
inline constexpr size_t kUtf8ThreeByteLen = 3U;
inline constexpr size_t kUtf8FourByteLen = 4U;
inline constexpr uint32_t kUtf16BmpSurrogateUnits = 2U;
inline constexpr uint32_t kUtf16SingleUnit = 1U;

struct QuickJsVmState;

struct JsListenerEntry {
    GravityNodeId target = GRAVITY_NODE_INVALID;
    std::string type;
    bool use_capture = false;
    bool once = false;
    bool passive = false;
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

struct DetachedDocRc;

struct JsMutationObserverWrap {
    QuickJsVmState* vm = nullptr;
    GravityMutationObserver* obs = nullptr;
    std::shared_ptr<DetachedDocRc> obs_rc;
    JSValue cb = JS_UNDEFINED;
    JSValue js_obj = JS_UNDEFINED; /* non-owning weak ref cleared on finalize */
    JSValue pinned_js_obj = JS_UNDEFINED; /* pins active observer until disconnect() or VM teardown */
    bool has_attr_filter = false;
    std::vector<std::string> attr_filter;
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
    bool owned = true;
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

struct DetachedDocRc {
    GravityDocument* doc = nullptr;
    bool owns = true;
    bool is_xml = false;
    bool has_browsing_context = false;
    std::string content_type = "text/html";
    uint64_t cache_id = 0ULL;
    ~DetachedDocRc() {
        if (owns && doc != nullptr) gravity_document_destroy(doc);
    }
};

struct JsDetachedDocWrap {
    QuickJsVmState* vm = nullptr;
    std::shared_ptr<DetachedDocRc> rc;
    GravityNodeId iframe_node = GRAVITY_NODE_INVALID;
};

struct JsDetachedElemWrap {
    std::shared_ptr<DetachedDocRc> rc;
    GravityNodeId node = GRAVITY_NODE_INVALID;
};

struct DetachedNodeKey {
    uint64_t doc_id = 0ULL;
    GravityNodeId node = GRAVITY_NODE_INVALID;
    bool operator==(const DetachedNodeKey& o) const noexcept {
        return doc_id == o.doc_id && node == o.node;
    }
};

struct DetachedNodeKeyHash {
    size_t operator()(const DetachedNodeKey& k) const noexcept {
        return static_cast<size_t>((k.doc_id * 11400714819323198485ULL) ^ k.node);
    }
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
    std::unordered_map<DetachedNodeKey, JSValue, DetachedNodeKeyHash> detached_wrappers;
    std::unordered_map<GravityNodeId, JSValue> iframe_doc_wrappers;
    std::unordered_set<GravityNodeId> pending_iframe_post_connect;
    std::unordered_map<DetachedNodeKey, std::shared_ptr<DetachedDocRc>, DetachedNodeKeyHash> nested_iframe_docs;
    std::unordered_map<uint64_t, JSValue> realm_wins_by_id;
    std::unordered_map<const GravityDocument*, uint64_t> doc_default_realm_id;
    std::unordered_map<DetachedNodeKey, uint64_t, DetachedNodeKeyHash> node_creation_realm_id;
    std::unordered_map<uint64_t, std::unordered_map<std::string, JsCustomElementDef>> scoped_custom_elements;
    std::unordered_map<std::string, JSValue> html_tag_protos;
    std::unordered_set<DetachedNodeKey, DetachedNodeKeyHash> upgraded_custom_nodes;
    std::unordered_set<DetachedNodeKey, DetachedNodeKeyHash> started_scripts;
    std::vector<GravityNodeId> script_exec_stack;
    std::unordered_set<DetachedNodeKey, DetachedNodeKeyHash> cdata_nodes;
    std::unordered_map<DetachedNodeKey, std::u16string, DetachedNodeKeyHash> cdata_utf16;
    std::unordered_map<DetachedNodeKey, std::string, DetachedNodeKeyHash> elem_prefixes;
    std::unordered_map<DetachedNodeKey, std::string, DetachedNodeKeyHash> elem_custom_ns_uri;
    std::unordered_map<DetachedNodeKey, std::vector<std::pair<GravityAtom, std::string>>, DetachedNodeKeyHash> attr_custom_ns;
    std::unordered_map<std::string, GravityNamespace> custom_ns_ids;
    std::unordered_map<uint32_t, std::string> custom_ns_names;
    uint32_t next_custom_ns_id = 0x1000U;
    std::unordered_set<const GravityDocument*> xml_docs;
    std::unordered_map<uint64_t, JSValue> detached_doc_wrappers;
    std::unordered_map<const void*, std::pair<std::shared_ptr<DetachedDocRc>, GravityNodeId>> adopted_host_elems;
    JSValue host_doc_obj = JS_UNDEFINED;
    std::vector<JSValue> active_dispatch_events;
    std::unordered_map<uint32_t, JSValue> active_workers;
    JSValue notify_observers_fn = JS_UNDEFINED;
    JSValue dispatch_channel_fn = JS_UNDEFINED;
    std::vector<std::pair<std::string, std::string>> local_storage;
    std::vector<std::pair<std::string, std::string>> session_storage;
    std::vector<JsWebSocketWrap*> open_websockets;
    std::vector<JsMutationObserverWrap*> active_observers;
    JSValue node_proto = JS_UNDEFINED;
    JSValue elem_proto = JS_UNDEFINED;
    JSValue char_data_proto = JS_UNDEFINED;
    JSValue text_proto = JS_UNDEFINED;
    JSValue cdata_proto = JS_UNDEFINED;
    JSValue comment_proto = JS_UNDEFINED;
    JSValue frag_proto = JS_UNDEFINED;
    JSValue shadow_root_proto = JS_UNDEFINED;
    JSValue mutation_record_proto = JS_UNDEFINED;
    JSValue doctype_proto = JS_UNDEFINED;
    JSValue pi_proto = JS_UNDEFINED;
    JSValue html_elem_proto = JS_UNDEFINED;
    JSValue html_body_proto = JS_UNDEFINED;
    JSValue html_unknown_proto = JS_UNDEFINED;
    JSValue svg_elem_proto = JS_UNDEFINED;
    JSValue event_proto = JS_UNDEFINED;
    JSValue pageshow_proto = JS_UNDEFINED;
    JSValue make_computed_style_fn = JS_UNDEFINED;
    std::vector<char> cs_buf;
    std::string document_cookie;
    uint64_t next_doc_cache_id = 1ULL;
    size_t last_synced_node_count = 0U;
    uint32_t next_cb_id = 1U;
    uint32_t next_detail_id = 1U;
    uint32_t interrupt_ticks = 0U;
    std::chrono::steady_clock::time_point perf_epoch = std::chrono::steady_clock::now();
    std::chrono::steady_clock::time_point eval_deadline{};
    uint64_t last_host_ms = 0ULL;
    bool has_eval_deadline = false;
    bool in_notify_observers = false;
    bool destroying = false;
};

struct ScopedEvalBudget {
    QuickJsVmState* vm = nullptr;
    bool prev_has = false;
    std::chrono::steady_clock::time_point prev_deadline{};
    explicit ScopedEvalBudget(QuickJsVmState* v) noexcept
        : vm(v),
          prev_has(v != nullptr && v->has_eval_deadline),
          prev_deadline(v != nullptr ? v->eval_deadline : std::chrono::steady_clock::time_point{}) {
        if (vm != nullptr && !prev_has) {
            const uint32_t timeout_ms =
                (vm->adapter != nullptr && vm->adapter->config.eval_timeout_ms > 0U)
                    ? vm->adapter->config.eval_timeout_ms
                    : static_cast<uint32_t>(GRAVITY_QUICKJS_DEFAULT_EVAL_TIMEOUT_MS);
            vm->interrupt_ticks = 0U;
            vm->eval_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
            vm->has_eval_deadline = true;
        }
    }
    ~ScopedEvalBudget() {
        if (vm != nullptr) {
            vm->has_eval_deadline = prev_has;
            vm->eval_deadline = prev_deadline;
        }
    }
};

inline QuickJsVmState* vm_from_ctx(JSContext* ctx) noexcept {
    return static_cast<QuickJsVmState*>(JS_GetContextOpaque(ctx));
}

inline void* encode_node_opaque(GravityNodeId node) noexcept {
    return reinterpret_cast<void*>(static_cast<uintptr_t>(node) + 1U);
}

inline GravityNodeId decode_node_opaque(JSValueConst val, JSClassID cls_id) noexcept {
    void* ptr = JS_GetOpaque(val, cls_id);
    if (ptr == nullptr) return GRAVITY_NODE_INVALID;
    return static_cast<GravityNodeId>(reinterpret_cast<uintptr_t>(ptr) - 1U);
}

inline DetachedNodeKey doc_node_key(const GravityDocument* doc, GravityNodeId node) noexcept {
    return DetachedNodeKey{static_cast<uint64_t>(reinterpret_cast<uintptr_t>(doc)), node};
}

inline GravityDocument* get_host_doc(QuickJsVmState* vm) noexcept {
    if (vm == nullptr || vm->host.get_document == nullptr) return nullptr;
    return vm->host.get_document(vm->host.host_ctx);
}

inline void def_prop(JSContext* ctx,
                     JSValue obj,
                     const char* name,
                     JSCFunction* getter,
                     JSCFunction* setter) {
    JSAtom a = JS_NewAtom(ctx, name);
    JS_DefinePropertyGetSet(
        ctx, obj, a,
        getter != nullptr ? JS_NewCFunction(ctx, getter, name, 0) : JS_UNDEFINED,
        setter != nullptr ? JS_NewCFunction(ctx, setter, name, 1) : JS_UNDEFINED,
        JS_PROP_CONFIGURABLE);
    JS_FreeAtom(ctx, a);
}

/* ======================== Core Shared Helpers (quickjs_core.cpp) ======================== */

size_t utf8_to_utf16_len(std::string_view sv) noexcept;
size_t utf16_to_utf8_offset(std::string_view sv, size_t target_u16, bool* out_ok) noexcept;
bool decode_utf8_cp(std::string_view s, size_t pos, uint32_t* out_cp, size_t* out_adv) noexcept;
bool is_xml_name_start_cp(uint32_t cp) noexcept;
bool is_xml_name_char_cp(uint32_t cp) noexcept;
bool is_xml_name_utf8(std::string_view s) noexcept;
bool is_dom_ascii_ws(unsigned char c) noexcept;
bool is_valid_dom_ns_prefix(std::string_view s) noexcept;
bool is_valid_dom_attr_local_name(std::string_view s) noexcept;
bool is_valid_dom_elem_local_name(std::string_view s) noexcept;
std::string ascii_lower_str(std::string_view s);

std::string js_to_std_string(JSContext* ctx, JSValueConst v);
std::u16string js_to_u16string(JSContext* ctx, JSValueConst val);
bool has_lone_surrogate_u16(const std::u16string& s) noexcept;
std::u16string utf8_to_u16_lossy(std::string_view s);
std::string u16_to_utf8_lossy(const std::u16string& s);

std::string format_js_error_value(JSContext* ctx, JSValueConst exc);
void record_js_error_value(QuickJsVmState* vm, JSValueConst exc);
void record_js_exception(QuickJsVmState* vm);
void report_uncaught_js_exception(QuickJsVmState* vm, JSValueConst origin_obj = JS_UNDEFINED);
JSValue throw_dom_exception(JSContext* ctx, const char* name, const char* msg);

void pump_microtasks(QuickJsVmState* vm);
GravityStatus eval_with_flags(void* raw_vm,
                              const char* source_utf8,
                              size_t source_len,
                              const char* source_url,
                              int eval_flags);
void eval_boot_script(QuickJsVmState* vm, std::string_view code, const char* filename);

/* ======================== DOM Module (quickjs_dom.cpp) ======================== */

bool is_cdata_node(const QuickJsVmState* vm, const GravityDocument* doc, GravityNodeId node) noexcept;
bool is_detached_doc_xml(const QuickJsVmState* vm, const GravityDocument* doc) noexcept;
bool is_node_connected_doc(const GravityDocument* doc, GravityNodeId node) noexcept;
GravityNodeId resolve_doc_node(QuickJsVmState* vm,
                               JSValueConst val,
                               GravityDocument** out_doc,
                               std::shared_ptr<DetachedDocRc>* out_rc = nullptr) noexcept;
GravityDocument* resolve_this_doc(QuickJsVmState* vm,
                                  JSValueConst this_val,
                                  std::shared_ptr<DetachedDocRc>* out_rc = nullptr) noexcept;
JSValue make_doc_node_js(JSContext* ctx,
                         GravityDocument* doc,
                         const std::shared_ptr<DetachedDocRc>& rc,
                         GravityNodeId node);
JSValue make_element_js(JSContext* ctx, GravityNodeId node);
void upgrade_node_if_custom(QuickJsVmState* vm, GravityDocument* doc, GravityNodeId node);
std::string collect_child_text_content(const GravityDocument* doc, GravityNodeId node);
bool elem_get_attr_ci(const GravityDocument* doc,
                      GravityNodeId node,
                      std::string_view name,
                      GravityStrSpan* out);
void elem_set_attr_ci(GravityDocument* doc,
                      GravityNodeId node,
                      std::string_view name,
                      std::string_view val);
void elem_remove_attr_ci(GravityDocument* doc, GravityNodeId node, std::string_view name);

void register_dom_classes(QuickJsVmState* vm);
void register_dom_bindings(QuickJsVmState* vm,
                           JSContext* ctx,
                           JSValue global,
                           JSValue* out_el_proto);
void install_dom_post_boot(QuickJsVmState* vm);

/* ======================== CSSOM Module (quickjs_cssom.cpp) ======================== */

void register_cssom_bindings(QuickJsVmState* vm, JSContext* ctx, JSValue global);
void install_cssom_post_boot(QuickJsVmState* vm);

/* ======================== SVG & URL Module (quickjs_svg_url.cpp) ======================== */

void register_svg_url_classes(QuickJsVmState* vm);
void register_svg_url_bindings(QuickJsVmState* vm, JSContext* ctx, JSValue global);
void install_svg_url_post_boot(QuickJsVmState* vm);

/* ======================== HTML Forms Module (quickjs_html_forms.cpp) ======================== */

void register_html_forms_bindings(QuickJsVmState* vm,
                                  JSContext* ctx,
                                  JSValue global,
                                  JSValue el_proto);
void install_html_forms_post_boot(QuickJsVmState* vm);

/* ======================== HTML Media & Canvas Module (quickjs_html_media_canvas.cpp) ======================== */

void register_html_media_canvas_classes(QuickJsVmState* vm);
void register_html_media_canvas_bindings(QuickJsVmState* vm,
                                         JSContext* ctx,
                                         JSValue global,
                                         JSValue el_proto);
void install_html_media_canvas_post_boot(QuickJsVmState* vm);

/* ======================== Domain JS Bootstrap Chunks ======================== */

/* core */
void append_core_boot_domexc_blob_js(std::string& out);
void append_core_boot_p24_abort_headers_js(std::string& out);
void append_core_boot_p24_fetch_js(std::string& out);
void append_core_boot_p24_date_locale_js(std::string& out);
void append_core_boot_p24_location_history_js(std::string& out);
void append_core_boot_p24_workers_observers_js(std::string& out);
void append_core_boot_observable_nav_js(std::string& out);
void append_core_boot_trav_xhr_js(std::string& out);

/* dom */
void append_dom_boot_dataset_events_html_js(std::string& out);
void append_dom_boot_collections_doc_mixin_js(std::string& out);
void append_dom_boot_p24_nodes_js(std::string& out);
void append_dom_boot_p24_html_ifaces_js(std::string& out);
void append_dom_boot_p24_selection_highlights_js(std::string& out);
void append_dom_boot_p24_nodefilter_js(std::string& out);
void append_dom_boot_extras_attr_range_js(std::string& out);
void append_dom_boot_extras_domimpl_events_js(std::string& out);
void append_dom_boot_extras_doc_ids_js(std::string& out);
void append_dom_boot_trav_node_pi_js(std::string& out);
void append_dom_boot_trav_shadow_ce_js(std::string& out);
void append_dom_boot_trav_walker_ni_eh_js(std::string& out);
void append_dom_boot_trav_slot_link_meta_js(std::string& out);
void append_dom_boot_trav_dialog_script_js(std::string& out);
void append_dom_boot_trav_user_fs_pointer_js(std::string& out);
void append_dom_boot_trav_scroll_focus_xpath_js(std::string& out);

/* cssom */
void append_cssom_boot_computed_style_js(std::string& out);
void append_cssom_boot_inline_style_proxy_js(std::string& out);
void append_cssom_boot_match_media_js(std::string& out);
void append_cssom_boot_p24_css_namespace_js(std::string& out);
void append_cssom_boot_extras_rules_sheets_js(std::string& out);
void append_cssom_boot_extras_fontface_js(std::string& out);
void append_cssom_boot_trav_anim_interp_js(std::string& out);

/* svg_url */
void append_svg_url_boot_blob_url_js(std::string& out);
void append_svg_url_boot_usp_iter_js(std::string& out);
void append_svg_url_boot_svg_core_js(std::string& out);
void append_svg_url_boot_svg_geom_js(std::string& out);
void append_svg_url_boot_svg_smil_viewbox_js(std::string& out);
void append_svg_url_boot_link_url_props_js(std::string& out);

/* html_forms */
void append_html_forms_boot_formdata_js(std::string& out);
void append_html_forms_boot_select_option_js(std::string& out);
void append_html_forms_boot_form_input_js(std::string& out);

/* html_media_canvas */
void append_html_media_canvas_boot_media_js(std::string& out);
void append_html_media_canvas_boot_img_iframe_src_js(std::string& out);
void append_html_media_canvas_boot_img_decode_js(std::string& out);
void append_html_media_canvas_boot_image_canvas_js(std::string& out);
void append_html_media_canvas_boot_iframe_realm_js(std::string& out);
void append_html_media_canvas_boot_canvas_dims_js(std::string& out);
void append_html_media_canvas_boot_iframe_attrs_js(std::string& out);

} /* namespace gravity::qjs */

#endif /* GRAVITY_ADAPTERS_QUICKJS_INTERNAL_HPP */
